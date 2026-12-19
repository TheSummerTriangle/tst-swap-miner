# K′ — K20 hand-off build (research; do not merge)

**Status:** research prototype on top of the W3 relay (`research/s3-w3-relay`, PR #2). Not a production change and not qualified until the tst-research predeclaration passes. It must not be merged into a production path.

## What K′ changes

The S3 `control_k20_relay` build (K) trimmed to half-round 20, then ran the CPU cycle search on the whole 4.3 M-edge cut, which took 536–588 ms per graph. K′ is the intended hand-off:

1. **GPU trim stops after half-round 19.** This is the unchanged K20 trim (`TARI_C29_DEFAULT_NTRIMS=20`, `IDXSHIFT=6`).
2. **The cut leaves the aliased buffer before the next SeedA.** The tail writes the cut into `bufferB`, and the next graph's SeedA writes the same memory through `bufferAB`. A 34 MB K20 cut spans SeedA groups 5543–5669 (rows 43–44). A D2H still reading `bufferB` when SeedA reaches those rows copies SeedA records into the cut. That injects edges whose U endpoints crowd one compressor window, which is the desk explanation for K's six W1 fault-64s (`X10_COMPRESSOR`) on graphs 0, 2, 4, 96, 98 and 100. D's 6 MB tail usually finishes copying before SeedA gets there. K′ therefore copies the cut device-to-device into a dedicated `cutDev` on the **trim stream**, which the next SeedA follows in stream order (about 0.1 ms, counted in `trim_s`).
3. **Async D2H on the copy stream.** The cut goes from `cutDev` to the slot's pinned host buffer on `copyStream`, overlapping the next trim. Round 0 no longer waits for the D2H, because `bufferB` is free once the D2D has run. The next D2D waits for the D2H that last read `cutDev`, which by then is about 66 ms old.
4. **No GPU search or recovery on the cut.** The relay lane waits for the D2H, then runs **Keystone K20→K50** in-process. That is an exact host completion of half-rounds 20–49, and its result is bit-identical to D's 50-half-round survivors. The lane then runs the **unchanged** cycle search on the K50 survivors (~0.77 M edges), followed by the unchanged GPU proof recovery for any cycles found.
5. **Edge- and node-cap guard.** The search graph's `add_edge` does not bound-check. Its arrays hold `MAXEDGES` edges (`2*MAXEDGES` links) and `MAXNODES` nodes per side, and its compressor holds `2^(EDGEBITS-IDXSHIFT)` nodes per side. Distinct nodes per side never exceed the edge count, so the guard caps the edge list at the smallest of the three (`k_graph_cap`). A longer list faults with `X10_TAIL_CAPACITY` instead of being inserted. The guard prints `x10-search-cap`, and the relay drains and takes the exact V2 fallback. Keystone's own output is capacity-checked too: nothing is written past `out_cap`. A cut endpoint outside the 29-bit node range, such as a padding record, fails the completion with `X10_INVALID_TAIL` instead of being masked.

Capacities in these builds:

| Build | `IDXSHIFT` | `MAXEDGES` | `MAXNODES` | Compressor, nodes/side | K20 cut |
|---|---:|---:|---:|---:|---|
| D (`control_trc40_relay`) | 9 | 1,048,576 | 1,048,576 | 1,048,576 | would **not** fit: 2.30 M U / 2.12 M V nodes |
| K, K′ (`control_k20_relay`) | 6 | 8,388,608 | 8,388,608 | 8,388,608 | fits (4.28–4.33 M edges) |

The 262,144 figure does not apply to either build. It is the reference geometry, where `2*MAXEDGES` is 2^19 links. A K20 cut must never be searched in a D-geometry binary: its 2,303,610 U and 2,115,838 V nodes (nonce-0 dump; nonce 128: 2,302,262 / 2,114,956) exceed D's 2^20. K′ peels to K50 (~0.77 M edges) before any search, and the guard enforces the node bound as well as the edge bound. The S3 K binary did search all 224 cuts directly (in its 2^23 graph), with 0 faults in the traced W3 run. Its proof set equals D's (6 proofs), which is a C29-scale data point that searching the cut and searching K50 give the same solutions.

Fault 64 (`X10_COMPRESSOR`) also fires when a probe chain exceeds 256 slots, not only on a full table. The six K W1 faults hit graphs 0, 2, 4, 96, 98 and 100: the first three even graphs of each process. With 2.30 M U nodes in 2.02 M distinct home slots (out of 2^23), random keys practically never build a 256-slot chain. SeedA records copied into the cut cluster by bucket, and those can. So the guard does not explain the faults; the D2D staging in item 2 addresses them.

### Guards already in the shared path (unchanged, D and K′)

- **MAXSOLS (4).** The finder stops and faults with `X10_CANDIDATE_LIMIT` when it reaches 4 cycles. No candidate is dropped silently: the relay drains and takes the V2 fallback. V2 runs with a solution limit of 64; how V2 behaves past 64 is **unknown** (its source is not in this tree).
- **Search limit.** 16 M DFS steps, else `X10_SEARCH_LIMIT`, then V2.
- **Compressor.** A full table or a 256-slot probe chain gives `X10_COMPRESSOR`, then V2. Overflowed nodes get no slot.
- **Recovery.** It sorts each proof's 32 edge indices ascending. A missing edge gives `X10_RECOVERY_MISSING`. An edge with a duplicate (same endpoints) gives `X10_RECOVERY_AMBIGUOUS`. Either way the graph goes to V2.
- **Verify before publish.** `recover_fast` runs `tst::c29s::verify` on every recovered proof, and faults on an invalid or duplicate proof. V2 verifies every candidate. Every `proof` line the relay prints has therefore been sorted and verified.

## Correctness gate: solution-set parity (Mav, 2026-12-11)

The K20 correctness gate is now **solution-set parity**, not bit-identical 50-round survivors. The verifier checks only the 32-edge proof, and degree-1 trimming never removes a cycle edge. K′ still produces the exact K50, which is stronger than the gate needs. The host may peel to the 2-core or to any round count, provided the search input fits the finder's capacity. The tst-research predeclaration (`K20-HANDOFF-PREREG.md`) checks:
- parity on the same 10,000 C29 graphs against exact-50 D;
- the small-graph ground truth below;
- negative controls.

## D stays bit-identical

Every change is an `#if X10_K_HANDOFF` block, and the D build never defines the macro. `check_k_gating.py` reduces each source with the macro at 0 and requires byte identity with the base:

```sh
git show d008f7d:research/x10.17-relay/cuda/swap_sm86.relay.cu > /tmp/base_swap.cu
git show d008f7d:research/x10.17-relay/cuda/mean_c29.relay.cu > /tmp/base_mean.cu
python3 research/x10.17-relay/check_k_gating.py \
  /tmp/base_swap.cu research/x10.17-relay/cuda/swap_sm86.relay.cu \
  /tmp/base_mean.cu research/x10.17-relay/cuda/mean_c29.relay.cu
```

Result: `swap_sm86.relay.cu` (12 K-blocks) and `mean_c29.relay.cu` (8 K-blocks) are **IDENTICAL** to d008f7d after reduction. `tail_pipeline.hpp` is unchanged. The checker also rejects `#elif` in a K block and any other spelling of the macro, and it fails on a one-character ungated edit (negative test).

## Build

This is the S3 build with three additions, all only when `X10_K_HANDOFF=1`:
- `-DX10_K_HANDOFF=1` on the `swap_sm86` nvcc command;
- `host/keystone_engine.cpp` compiled by the host compiler (`/std:c++17 /O2 /EHsc /DNDEBUG /DKEYSTONE_LIBRARY`) and linked into `tst_x10_swap`, with `psapi`;
- `host/keystone_engine.hpp` staged next to `swap_sm86.cu`, like `tail_pipeline.hpp`.

The tst-research predeclaration carries the build driver.

## Runtime knobs (K′ only; environment)

| Variable | Meaning | Default |
|---|---|---|
| `X10_HANDOFF_PINS` | per-lane Keystone pin modes, `;`-separated (E2f: `cpus:0-7;cpus:8-15;cpus:16-23`) | unpinned |
| `X10_HANDOFF_THREADS` | engine threads per lane | 8 |
| `X10_HANDOFF_RESERVE` | edges pre-sized and pre-faulted per lane at startup | 4,500,000 |
| `X10_HOST_CPUS` | CPU list for the GPU (main) thread and the lane search, e.g. `24-30` | unpinned |
| `X10_K_SEARCH_CAP` | **test hook**: lowers the edge-cap guard to force the fault/fallback path | MAXEDGES |

## Output

- The `graph` line format is unchanged. In K′, `survivors` is the K50 count, as in D.
- Under `X10_SURVIVOR_DIGEST`:
  - `survivor-digest` is the K50 result, in the same format and digest as D, so a D/K′ digest compare needs no new parser;
  - `k20-digest` is the cut, read after the copy wait.
  - Under `X10_PADDING_TRACE`, `survivor-trace` is the K50 result.
- At startup, `k-handoff lane=…` and `k-handoff host_cpus=…` record the configuration.
- One `handoff` line per graph, printed after the `graph` line:

```
handoff NONCE CUT K50 COPY_WAIT_MS COMPLETE_MS CORE_MS RENAME_MS PEEL_MS COMPACT_MS ENGINE_MS
        GPU_TRIM0 GPU_TRIM1 GPU_D2D1 GPU_D2H0 GPU_D2H1
```

`CORE_MS` is the core time of the lane thread plus every engine worker (QueryThreadCycleTime with a calibrated TSC on Windows; thread CPU time elsewhere). The `GPU_*` fields are CUDA event times in ms after the trimmer's reference event:
- trim begin (before SeedA);
- trim end (= D2D begin);
- D2D end;
- D2H begin;
- D2H end.

They give the D2D cost, the D2H time, and the D2H overlap with the next trim. `-1` means unavailable.

## Keystone engine provenance

`host/keystone_engine.cpp` is generated by `host/adapt_keystone.py` from tst-research `research/cpu/supernova-keystone/engine/keystone.cpp` (SHA-256 `396ec6c92a6bfeb72b1cbe56267f8aa39173944412c6ff8a6b0c5e4dc5689e6a`, GPL-3.0-or-later, same licence as this tree). Every replacement is an exact match with an asserted count. The peel, rename and compaction algorithms are unchanged. The additions are:
- thread-local pinning that engine worker threads inherit, so three lanes can pin to disjoint sets in one process;
- per-run thread core-time accounting;
- an input stride (the interleaved `uint2` cut is read in place);
- an interleaved, capacity-checked output;
- an endpoint range check, used only by the hand-off lane;
- `reserve()` to pre-size the engine before the first graph;
- the `keystone::Lane` API, which passes no C++ library types across the nvcc/host-compiler boundary;
- `KEYSTONE_LIBRARY`, which compiles out the CLI.

To regenerate:

```sh
python3 research/x10.17-relay/host/adapt_keystone.py <tst-research>/research/cpu/supernova-keystone/engine/keystone.cpp \
  research/x10.17-relay/host/keystone_engine.cpp
```

## Small-graph ground truth (`host/gt_small.cpp`, no GPU)

On synthetic cuckoo graphs with 2^19 edges and 2^19 nodes per side (the C29 density), `gt_small` compares the 32-cycle sets, as sorted edge-index lists, found four ways:
- **GT:** exhaustive DFS over the untrimmed graph (tree components skipped);
- **E50:** a reference trimmer for half-rounds 0..49, then DFS;
- **K20:** the reference trimmer for 0..19, then `keystone::Lane` K20→K50 (the K′ engine), then DFS;
- **CORE:** the K20 cut peeled to its 2-core, then DFS.

It also reports whether the lane's K50 equals E50's survivors, along with multi-edges and cycles through them, and the maximum set sizes. It runs four negative controls:
- **N1:** a cycle edge is dropped, and the cycle must be reported missing;
- **N2:** an over-trimming round, which must lose cycles and never gain one;
- **N3:** a cut endpoint beyond 29 bits, which the lane must refuse;
- **N4:** an output capacity one below K50, which the lane must refuse, writing nothing past it.

Built with `-DGT_X10_FINDER`, it also runs the **production cycle finder** on E50's and the lane's K50 sets: `graph.r39b` + `compress.r39` + `x10_cycle_search.padfix` (GPL-2.0-or-later), `MAXSOLS` 4. It compares the cycles in `(u,v)` form. The finder sources come from tst-research blobs:
- `rp-039/source/graph.r39b.hpp` `923d5990…`;
- `rp-039/source/compress.r39.hpp` `d63ec052…`;
- `research/nvidia/RP-048/source/x10_cycle_search.padfix.h` `2df3579d…`;
- `RP-049/atlas_work/harness_ctl/native/solver/bitmap.hpp` `bde8a15b…`.

These are the K build's own `graph.hpp`/`compress.hpp`/`x10_cycle_search.hpp`.

```sh
mkdir -p x10inc && R=<tst-research checkout>
git -C $R show 923d59906977893ec483970d71254a3e018b5fa6 > x10inc/graph.hpp
git -C $R show d63ec05272c12a196e9f21847defd9120333c31d > x10inc/compress.hpp
git -C $R show bde8a15b008d843272c9eee9baae0e999b7c385b > x10inc/bitmap.hpp
git -C $R show 2df3579d576039602b05b414914b136901d14383 > x10inc/x10_cycle_search.hpp
g++ -O2 -std=c++17 -pthread -DNDEBUG -DKEYSTONE_LIBRARY -DGT_X10_FINDER -Ihost -Ix10inc \
  host/keystone_engine.cpp host/gt_small.cpp -o gt_small_x10
./gt_small_x10 FIRST COUNT [threads] [edgebits=19] [json]   # exit 0 = parity and negative controls PASS
```

**Development run** on seeds 1,000,000–1,000,599, outside any gate range:
- 22 cycles in 22 graphs (expected about 600/32);
- GT = E50 = K20 = CORE on every graph, and the production finder agrees on every graph with 0 faults;
- the lane's K50 equals the reference trimmer's survivors on all 600;
- N1 22/22, N2 22/22 (0 gained), N3 200/200, N4 200/200.

## Host validation (no GPU)

`host/lane_selftest.cpp` runs `keystone::Lane` on the two recorded K20 hand-off dumps (`handoff_0_K20.bin` `abef4efd…2a61`, `handoff_128_K20.bin` `52c17a57…ea19`; 34 MB each, not committed). It checks the K50 result with the relay's own `rp044_survivor_digest` against D's traced S3 receipts:
- nonce 0: 765,940 survivors, `487f92bdf1608111 ba00e9e5b812b0a6`;
- nonce 128: 761,102 survivors, `09d4eba9db9878b6 bd8db4672f5d4029`.

It does this for a single lane and for three concurrent lanes. It also checks the capacity guard (fails, sentinel tail untouched) and the invalid-cut rejection.

```sh
g++ -O2 -std=c++17 -pthread -DKEYSTONE_LIBRARY host/keystone_engine.cpp host/lane_selftest.cpp -o lane_selftest
./lane_selftest handoff_0_K20.bin handoff_128_K20.bin 8 cpus:0-7 cpus:8-15 cpus:16-23 2
```

**Local results** on a Linux workstation with GCC 15 (not the reference host toolchain):
- `lane_selftest PASS`;
- the Keystone CLI digests are unchanged (`c2280db5…/6909f90f…`, `484341d6…/64e9027f…`);
- `selfcheck` passes (300 cases);
- AddressSanitizer and UBSan are clean.
- ThreadSanitizer is clean after one suppression. The suppressed race is the **pre-existing** plain initial read in the engine's CAS loops (`node_add_xor_atomic`, `node_sub_xor_atomic`). The unmodified `keystone.cpp` reports the same race under its own `selfcheck`. The CAS validates the read, and it is benign on x86-64.

## Known limits

- **Relay depth.** K′ completes and searches in the relay lane, so per-lane service is completion (~175–200 ms at 8T) plus K50 search (~45 ms). With the W3 relay (4 slots), K′ is expected to be host-bound below 15 g/s. Keeping pace needs depth for completion **and** search. That is a finding for the E2f design, not something this build changes.
- **Search graph.** The K50 search keeps the K build's search graph (`MAXEDGES` 2^23, `IDXSHIFT` 6). D's smaller graph would be an optional follow-up.
- **Transfer size.** The hand-off copies the compact cut: 34.3–34.7 MB, with 0 padding records in the S3 dumps. A lossless 6 MB transfer at K20 is not possible, because 6 MB is about the size of the K50 result.

## Status (2026-12-11)

Parked by the supervisor after the RP-052 Step 3 STOP (tst-research PR #105).
The guard and the tail staging now also run in D; see `D-SHIP.md`. With the
flag off, D reduces to d008f7d + `D-SHIP.patch` (`check_d_ship.py`), not to
d008f7d itself.
