# CUDA integration review — dual-worker relay into X10.17 + padfix

**Status:** review prepared. Not executed. The reference host connectivity and a managed
`the reference host:exclusive` lease are still required. No production change, no promotion,
no self-merge. K50, E2b STOP and E3 NO-GO remain binding.

**Reference:** X10.17 `f0006198` (RP-039 r39d) + RP-046 D1 padfix.
**Relay:** `research/x10.17-relay/tail_pipeline.hpp` (host prototype, accepted
for its tested scope). **Backend:** `rp-039/source/swap_sm86.r39d.cu` and
`rp-039/source/mean_c29.r39d.cu`.

This review covers the seven integration areas requested by the supervisor and
records the independent-review findings. The host relay is accepted. The
backend blockers B1–B4 and requirements R1–R9 are now **implemented and
qualified** in `cuda/`; see `CUDA-QUALIFICATION.md` and
`RELAY-QUALIFICATION.json`.

## 0. Facts that drive the review

- `MAXEDGES = NEDGES >> IDXSHIFT = 2^29 >> 9 = 2^20` (`mean_c29.r39d.cu:36`).
- The solver owns **one** search graph `graph<word_t> cg`
  (`mean_c29.r39d.cu:2842`, constructed at `:2855`).
- `Batch` has **one** primary survivor buffer `solver.edges` and **one** optional
  second buffer `other_survivors_` (`swap_sm86.r39d.cu:191,293`).
- The trimmer has **two** copy-completion events `copyDone[2]`, indexed
  `slot & 1u` (`mean_c29.r39d.cu:2192,2396-2405`).
- Recovery uses shared members `recoverStream`, `recoverIndexes`, `recoverHost`
  and the device symbol `recoveredges` (`mean_c29.r39d.cu:2850-2860,2909-2925`).
- `retry` calls `fast_.reset()` before the fallback (`swap_sm86.r39d.cu:225`).

## 1. Independent per-worker search state — **BLOCKER B1**

**Current.** `prepare` binds every attempt to `&solver.cg`
(`swap_sm86.r39d.cu:113`); `search` calls
`x10_find_cycle_candidates(*attempt.search_graph, ...)` (`:202`). That function
mutates the graph (`cg.reset()`, `add_compress_edge`, `nsols`/`sols`). With two
lanes, two graphs mutate one `cg` concurrently: data race, corrupted survivors,
wrong proofs.

**Required.** Give each lane its own search graph:
`std::array<std::unique_ptr<graph<word_t>>, 2> search_graphs`, allocated with the
same `(MAXEDGES, MAXEDGES, MAXSOLS, IDXSHIFT)` arguments. `prepare` binds the
graph for the lane that will search the attempt (`index % workers`; the relay
already guarantees one search per lane at a time). The relay's `slot` alone is
not enough: slots outnumber lanes, and a per-slot graph would triple memory.

**Invariants.** No two lanes touch one graph. A graph is reset at the start of
each search (`x10_find_cycle_candidates` already calls `cg.reset()`), so a
per-lane graph is reusable across graphs.

**Test.** TSan/racecheck on a two-worker 224-graph run; assert `search_graph`
identity per lane; compare survivors/proofs to the one-worker reference.

## 2. Three-slot survivor storage and ownership — **BLOCKER B2**

**Current.** `slot == 0 ? solver.edges : other_survivors_->data`
(`swap_sm86.r39d.cu:191`). Slots 1 and 2 alias one buffer. The relay prepares
graph `i` **before** joining graph `i-workers`, so `prepare(2)` can overwrite the
buffer slot 1's worker is still reading.

**Required.** `workers+1` independent host survivor buffers, indexed by slot,
owned by the slot for the graph's whole lifetime. Replace the `solver.edges` +
`other_survivors_` pair with `std::array<X10HostSurvivors, 3>` (or
`workers+1`). Keep the pinned `X10HostSurvivors` allocation policy
(`cudaMallocHost` with a heap fallback, `mean_c29.r39d.cu:2810-2834`). Bind
`attempt.edges` in `prepare`; the worker must not read a slot after publish.

**Memory.** A survivor buffer is `8 B * 2^20 = 8 MiB`. Three buffers = 24 MiB
vs 16 MiB for two; `+8 MiB` host memory. Report host RSS and pinned memory in
the 2×2.

**Test.** A backend-shaped mock that fails if two slots share a buffer; ASan
and racecheck on slot reuse; forced-capacity on the last graph.

## 3. CUDA context and shared recovery-arena safety — **BLOCKER B3 + R7**

**Current.** Recovery uses shared `recoverStream`/`recoverIndexes`/`recoverHost`/
`recoveredges`; the relay mutex serializes `backend.recover`, which is correct.
But:
- `copyDone[2]` / `slot & 1` collapses slot 2 onto slot 0's event
  (`mean_c29.r39d.cu:2192,2396-2405`). With three slots, slot 2 can re-record
  slot 0's event while slot 0's worker is in `cudaEventSynchronize`
  (`swap_sm86.r39d.cu:198`), so a worker waits on the wrong transfer.
- `search` calls `cudaEventSynchronize` before any `cudaSetDevice`
  (`swap_sm86.r39d.cu:196-199`). Lanes are distinct host threads; each must set
  the device before its first CUDA call. `recover` already calls
  `cudaSetDevice(0)`.
- `cudaGetLastError` is per-thread; the caller's final check does not cover
  worker errors. Worker failures must propagate through the relay's
  `lanes[lane].error` (the relay already rethrows them).

**Required.** Size the event ring to `workers+1` and index by `slot` (never
`slot & 1`); update `copy_event`. Keep `copyStream` non-blocking and serialized;
`pending_copy` may stay a single latest event because one copy stream orders the
copies. Call `cudaSetDevice(0)` at the start of `search` (or once at lane start)
and before every lane-side CUDA call. Never rely on a cross-thread
`cudaGetLastError`.

**Test.** Racecheck on three live slots; assert each slot's `copy_event` is
distinct; assert a slot's copy completes before its search reads the buffer;
assert worker CUDA errors surface as exceptions.

## 4. Recovery-mutex contention and lock ordering — **R4, R6**

**Current.** The relay holds `recovery_mutex` only around the async worker's
`backend.recover`; the serial path recovers inline (no workers, no concurrency).
The mutex is the only relay lock. A recovery owner never waits on the caller, so
`drain_all` joining a worker blocked on the mutex always makes progress. No
lock-order inversion was found.

**Required.** Keep the relay mutex as the **single** serialization point for
`backend.recover` (async, serial, and any future call site). Do not add a second
backend recovery lock. Measure contention:
`RelayStats.worker_recovery_wait_seconds[lane]` is the time a worker spent
acquiring the mutex; `RelayStats.recovery_waits` is the caller waiting on a lane
whose search finished but recovery did not. Report both in the 2×2.

**Risk.** A full GPU recovery inside the mutex is a convoy: the second worker
cannot start recovery until the first finishes. This is the intended
serialization; it must be measured, not assumed away. If it ever dominates,
per-worker recovery resources are a separate, explicit change (not in scope).

**Test.** Two concurrent recoveries with an injected delay; assert
`recover_max == 1`, `recover_entries >= 2` (the negative control), and
`worker_recovery_wait_seconds` is finite and attributable.

## 5. Drain-before-fallback correctness — **B4, R5, R9**

**Current.** The relay's `drain_all` joins every lane, so no host thread is in
`search`/`recover` when `backend.retry` runs. It is **not** a CUDA-stream
barrier.

**Required.** `retry` must quiesce every solver-owned stream
(`copyStream`, `trimmer.stream`, `recoverStream`) **before** `fast_.reset()`,
and the fallback must use only owned recovery inputs (job, keys, candidate
endpoints, proofs). The pinned `Batch::search` already nulls
`attempt.edges`/`search_graph`; keep that so drained attempts do not hold
dangling pointers after reset.

**B4.** `trim_fast` can start the survivor D2H copy and then flag
`X10_TAIL_CAPACITY` from `uncapped_nedges`, returning before
`attempt.copy_done` is stored (`swap_sm86.r39d.cu:98-113`). The copy is drained
only by the next trim's `wait_pending_copy`. On the last graph, or before
`fast_.reset()`, teardown ordering is undefined. Fix: store `copy_done`
whenever a copy was issued, and synchronize `copyStream` in `retry`/`close`.

**R9.** The drain guarantee is void if any call site invokes `backend.retry`
without the relay's drain. The backend must not assume the relay drained.

**Test.** Forced capacity on the last graph, then retry/reset and teardown;
memcheck/racecheck; assert no stream is destroyed with work in flight.

## 6. Ordered publication and exact proof-set preservation — **R6**

**Current.** The relay publishes on the caller in graph order; the backend's
`publish` enforces nonce and identity order (`swap_sm86.r39d.cu:230-249`).
Proofs are owned per attempt and sorted/deduplicated in `recover_fast`.

**Required.** Keep publication on the caller and the backend's order check.
Ensure a drained attempt's proofs/cycles are owned, and that `publish` never
reads `edges`/`search_graph` (pinned `publish` does not). The exact 224/224
survivor multiset and six-proof set must match the one-worker reference at
`workers == 2`.

**Test.** 224-graph run at `workers == 1` and `workers == 2`; compare
commutative survivor digests, ordered graph lines and proof sets; six
independent CPU proofs with the RP-047 verifier; zero normal-path faults.

## 7. Cancellation, worker failure and resource cleanup — **R6, R7**

**Current.** The relay now passes the jthread's own `stop_token` to
`backend.search` and requests stop on every joinable lane during unwind, so
unwinding can cancel a running search instead of only joining it. Worker
exceptions are stored in `lanes[lane].error` and rethrown after the join. The
serial path has no workers.

**Required.** `backend.search` must observe the token it is given. Recovery is a
synchronous GPU call; cancellation during recovery completes that recovery
(bounded) and skips the next one. On cancellation/worker failure, the caller
unwinds, the scope guard requests stop, lanes join, and the Batch destructor
resets the solver and all `workers+1` survivor buffers. Extend `close()` to
reset all three buffers and to synchronize solver streams before destroying
them.

**Test.** Cancel during search, during recovery, while a worker waits on the
recovery mutex, and during a trim throw; assert prompt unwind, no incomplete
publish, no hang, no leak (ASan/valgrind), and clean stream/event teardown.

## Memory budget (host; VRAM unchanged)

| Item | Per unit | Count | Total |
|---|---:|---:|---:|
| search graph (`visited` + `adjlist` + `links` + `uf*` + 2 compressors) | ≈ 80.25 MiB | 2 | ≈ 160.5 MiB |
| survivor buffer | 8 MiB | 3 | 24 MiB |
| copy events | negligible | 3 | — |

Two workers cost roughly **+88 MiB host memory** over the one-worker reference
(one extra graph plus one extra survivor buffer). This is host memory, not VRAM;
the 2×2 must report host RSS and pinned bytes. The GPU trim path and VRAM are
unchanged.

## Required backend changes (implementation outline)

1. `edgetrimmer`: `copyDone[workers+1]`; `copy_to_host_async`/`copy_event` index
   by `slot`; keep one `pending_copy` (one copy stream orders copies).
2. `Batch`: `std::array<std::unique_ptr<graph<word_t>>, 2> search_graphs`;
   `std::array<X10HostSurvivors, 3> survivors`; bind `search_graph` by lane and
   `edges`/`copy_done` by slot in `prepare`.
3. `search`: `cudaSetDevice(0)` first; use the supplied stop token; null
   `edges`/`search_graph` at the end.
4. `retry`: synchronize `copyStream`, `trimmer.stream`, `recoverStream` before
   `fast_.reset()`; keep the fallback on owned inputs.
5. `close`: reset all survivor buffers and search graphs; synchronize streams;
   destroy events with the trimmer.
6. `RunOptions`: `workers` (1 or 2); pass `RelayOptions{workers, async}` to
   `run_tails`. Keep `workers == 1` as the pinned reference path.
7. Error handling: lane exceptions propagate via the relay; no cross-thread
   `cudaGetLastError`.

The relay does not need an interface change: the backend derives
`lane = index % workers` and `slot = index % (workers+1)` from the values it
already receives.

## Test plan

**Host (already passing).** Plain, ASan+UBSan, TSan; 30/30 repeats; one- and
two-worker equivalence; overlap; recovery serialization with negative control;
faults (trim/search/recovery, adjacent, 224-graph capacity); backpressure with
measured in-flight/active; cancellation; worker/retry/prepare failure; boundary
counts; dual-worker pass over the pinned host harness.

**CUDA (the reference host, gated).**
1. Build `workers == 1` and `workers == 2` from the same pinned source; record
   toolchain, flags, binary hashes.
2. 224-graph parity at both worker counts vs the pinned one-worker reference:
   survivor counts/digests, ordered graph lines, exact proof set, six
   independent RP-047 verifier acceptances, zero normal-path faults.
3. memcheck and racecheck at `workers == 2`, including three live slots and two
   concurrent recoveries.
4. Forced capacity, forced fallback, last-graph capacity fault (B4), invalid
   endpoint, duplicate proof, cancellation at every stage.
5. Measure memory overhead (host RSS/pinned), worker utilization, queue
   occupancy, search stalls vs recovery waits, recovery-mutex wait, and the
   actual concurrent search distribution.
6. Only then run the 2×2 in `PROTOCOL-2X2.md`.

## Reference host-gated execution order

1. **TRC-40 official gate — independent.** Run `RP-048/OFFICIAL-GATE-PROPOSAL.md`
   with its pinned candidate/control binaries and its own acceptance gates.
   Report complete, steady and drain-excluded steady separately; report energy.
   This binary contains **no relay change**.
2. **Relay integration — independent.** Build the X10.17+padfix reference with
   the dual-worker relay at `workers == 1` and `workers == 2`; pass the CUDA
   test plan. This binary contains **no TRC-40 change**.
3. **Joint 2×2.** Coordinate with Keystone per `PROTOCOL-2X2.md` using the
   verified relay reference.

TRC-40 and the relay remain independently attributable: separate branches,
separate binaries, separate receipts, separate gates. A later combination, if
ever authorized, is a third change with its own attribution.

## Non-goals and preserved decisions

- No host completion (LHC), no K change, no autotune, no E3 integration.
- No additional architectural research or unrelated optimization.
- No production change, no promotion, no self-merge.
- K50, E2b STOP and E3 NO-GO remain binding.

## Independent-review disposition

| Finding | Disposition |
|---|---|
| B1 shared search graph | Implemented in `cuda/` (per-lane graph); qualified |
| B2 aliased survivor slot | Implemented in `cuda/` (`workers+1` buffers); qualified |
| B3 `copyDone[2]` / `slot & 1` | Implemented in `cuda/` (`copyDone[3]`, slot-indexed); qualified |
| B4 unobserved async copy on trim fault | Implemented in `cuda/` (device sync before reset/teardown); qualified |
| H1 formula-based in-flight | Fixed: measured `max_in_flight`/`max_active` |
| H2 meaningless waits/stalls | Fixed: `stalls` vs `recovery_waits`, measured counters |
| H3 unwind does not cancel | Fixed: own stop token + `StopOnExit` guard |
| H4 trim-fault equivalence overclaim | Fixed wording; timing difference stated |
| M1 fault drains future work | Documented as intended DRAIN cost |
| M2 mutex scope | Documented single serialization point (R4) |
| M3/M4 test gaps | Fixed: boundaries, adjacent faults, prepare throw, recovery wait, dual-worker compat, slot-active check, recover-entry negative control |
| M5 N-worker wording | Fixed to "one or two" |
| L1–L5 | Addressed where applicable (explicit counters, comments, boundary tests) |

The independent review is advisory; the supervisor retains merge and execution
authority. No self-merge.
