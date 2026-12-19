# X10.17 dual-worker search relay — offline prototype

**Scope:** host-only research prototype for Supernova O1 (PR #63, finding F1/F2).
Host prototype plus a CUDA integration qualified on the reference host (`cuda/`, lease
`las_e219b761e50a4037`, released). No miner production change, no promotion.
TRC-40 remains a separate qualification candidate and is **not** part of this
change.

This directory generalizes the pinned X10.17 `run_tails` relay from one search
worker over two slots to **one to three independent inter-graph search workers**
over `workers + 1` slots. `workers = 3` (four slots) is the S3/W3 extension
authorized by Mav for the E2f 4-deep host pipeline; it is source-only on this
branch until it is built and qualified. W1/W2 remain the pinned fallbacks. The goal is to remove the single-worker host ceiling
(about 20 g/s on the reference host whatever the GPU) without changing per-graph search,
survivors or proofs.

## Pinned reference

The reference is X10.17 (`f0006198`, RP-039 r39d) plus the RP-046 D1 padfix.
The build stages these from the local the reference host archive and verifies them:

| File | Source | SHA-256 |
|---|---|---|
| `graph.hpp` | `rp-039/source/graph.r39b.hpp` | `923dcc1747cd4e28e56691e3ec08d2d28278d42ed2517bd0ebbf016974d06dd6` |
| `compress.hpp` | `rp-039/source/compress.r39.hpp` | `712dd7ef34296834cc78817f73af92c5063447eb3ad9fd775b464d168e7842d7` |
| `bitmap.hpp` | `cpu-rp-001/.../cuckaroo/bitmap.hpp` | `dcd2019aa5a0020ef790d86cd2d239b08c362eeb521de3540b06bc9826804626` |
| `x10_cycle_search.hpp` | `RP-048/source/x10_cycle_search.padfix.h` | `6dececef8f1331fb6286384f29ebcf438a68265aca818929dc720e859d3425b5` |
| baseline relay | `rp-039/source/tail_pipeline.r39d.hpp` | `2862bea0b587f144c40f9a10f2baf4199229f7da57242c1a3f970818fadd5959` |

`X10_REFERENCE_DIR` may instead point at a directory with the four headers
under their canonical names.

## What changes

- `run_tails(backend, count, RelayOptions{workers, async}, stop)`:
  - `workers == 0` or `async == false`: serial path, unchanged.
  - `workers == 1`: the pinned X10.17 relay with an uncontended recovery mutex.
  - `workers == 2`: two lanes over three slots.
  - `workers == 3`: three lanes over four slots (S3/W3; pending build and
    qualification).
- The existing `run_tails(backend, count, bool async, stop)` overload is kept and
  maps `async ? 1 : 0` workers, so the pinned backend compiles unchanged.
- Each graph owns one slot for its whole lifetime; `prepare(i, slot)` must return
  independent graph state and survivor storage per slot. The slot is not reused
  until the graph is published.
- Publication is ordered on the caller. `retry` and `publish` run on the caller.
- Async recovery stays in the search worker exactly as in X10.17 r39d, but a
  relay mutex serializes it, so two workers never enter GPU recovery together.
- A recoverable fault enters a DRAIN state: every lane is joined before the
  caller runs the fallback, so the shared search/recovery arena is quiescent.
- In-flight work is structurally bounded to `workers + 1` graphs. The caller
  blocks on the oldest join after the next trim, preserving trim/search overlap.
- `RelayStats` exposes publishes, retries, faults, trim faults, **measured**
  max in-flight and max active (caller-side counters, not formulas), join waits,
  search stalls vs recovery waits, and per-lane search vs total busy time for
  the Phase 3 measurements.

## What is preserved

- Per-graph search input/output and survivor/proof semantics are unchanged.
- Publication order, retry set and one-retry-per-graph are identical to the
  pinned harness (`check_host_compat.cpp`), including search/recovery faults
  that drain the freshly dispatched graph before retry as r39d does.
- A trim-fault retry is deferred by `workers` iterations; r39d finishes it
  synchronously. This is a timing difference only, not a correctness or
  retry-set change.
- Ordered publication, recovery ownership, retry-on-caller and explicit faults.

## What is not here

- No TRC-40 / padfix candidate selection: TRC-40 is qualified separately.
- No host completion (Supernova LHC), no K change, no autotune.
- No production integration or default-path change. The CUDA integration is
  research code in `cuda/`; it is qualified on the reference host (see
  `CUDA-QUALIFICATION.md`) but is not merged into the miner default path.

## CUDA integration (qualified)

`cuda/` contains the X10.17 + padfix backend with the relay wired in:
per-lane search graphs, `workers + 1` survivor buffers, a `workers + 1` copy-event
ring (three events for W2, four for W3), `cudaSetDevice` on the search lane,
stream quiescence before `fast_.reset()`, and the one-worker fallback. W3 is
source-only here; see `W3-EXTENSION.md` for the S3 scope, memory analysis and
required gates.

Qualified 2026-12-10 on the reference host under isolated `the reference host:exclusive` lease
`las_e219b761e50a4037` (released):

- exact 224/224 survivor/proof parity for workers 1 and 2 and against the
  pinned X10.17 trace reference;
- zero faults/retries; forced-capacity fallback exact on 5/5 nonces;
- memcheck 0 errors (4 runs), racecheck 0 hazards;
- cancellation clean at 100 ms and 600 ms;
- W2 vs W1: complete +0.353%, steady +1.411%, drain-excluded steady +1.426%;
- peak VRAM 8,598 MiB; queue occupancy 3, search stalls 1 (final drain),
  recovery waits 0, balanced lane busy time.

Receipt: `RELAY-QUALIFICATION.json`. Full report: `CUDA-QUALIFICATION.md`.
The 2×2 remains the joint system measurement and is not run here.

## Build and run (the reference host, offline)

```bash
cd research/x10.17-relay
./build_and_test.sh
```

or with CMake:

```bash
cmake -S . -B build-local -DX10_REFERENCE_DIR=/path/to/pinned/headers
cmake --build build-local
./build-local/x10_relay_check
./build-local/x10_host_compat_check
```

## Deterministic checks

`check_relay.cpp` covers:

| Check | What it proves |
|---|---|
| pinned compressor / cycle search | reference integrity |
| padfix padding and invalid endpoint | RP-046 D1 semantics |
| serial vs 1 vs 2 vs 3 workers | identical publication order, retries and results |
| overlap | multiple workers search different graphs concurrently; one worker does not |
| recovery serialization | `recover` never runs concurrently across workers |
| faults | trim, search and recovery faults retry once, on the caller, in order |
| backpressure | max in-flight is `workers + 1`; the caller blocks on a slow search |
| cancellation | stop propagates, no incomplete publish, no hang |
| worker / retry failure | failures propagate after a safe drain |
| capacity sweep | 224 graphs, both worker counts, exact order and retries |
| boundaries | `count` 0, 1, `workers`, `workers+1`, `workers+2` for workers 1..3 |
| prepare failure | trim-side throw propagates after a safe drain |
| adjacent faults | two faults in one window retry in publication order |
| recovery wait | caller wait on recovery is counted separately from search |
| bad worker count | more than three workers is rejected |

`check_host_compat.cpp` is the existing X10 host harness; it proves the
generalized relay still satisfies the pinned one-worker overlap, cancellation,
fault and retry checks, and now also runs a two-worker pass over the same
fault/retry fixture.

## Independent review

A fresh-context independent review of this directory was obtained. It found no
host-relay correctness blocker and confirmed the slot ring, lane mapping, final
drain, ordered publication, retry-on-caller and lifetime handling. It raised
host-metric and unwind findings (measured in-flight/active, search vs recovery
stalls, jthread stop on unwind, and the trim-fault equivalence wording), which
are addressed in the current revision. The CUDA-integration blockers B1–B4 are
implemented and qualified in `cuda/` (`CUDA-QUALIFICATION.md`); the review is
advisory and no self-merge is implied.

## Local result (the reference host, 2026-12-10)

Plain, ASan+UBSan and TSan builds all pass, and the plain suite passes 30/30
repeats. See `EVIDENCE.md` for commands, hashes and raw output. The reference host was not
contacted and no GPU work was performed.
