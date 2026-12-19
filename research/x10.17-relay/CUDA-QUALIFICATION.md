# CUDA relay qualification — X10.17 + padfix reference

**Status: PASS for W1/W2.** Executed 2026-12-10 on the reference host under managed
isolated lease `las_e219b761e50a4037` (`the reference host:exclusive`, owner `miner`;
released). This qualifies the relay for the joint 2×2. It is not a production
change. **W3 is not covered by this receipt**; the S3/W3 source extension on
this branch needs its own build and qualification (`W3-EXTENSION.md`).

## Reference and build

X10.17 `f0006198` (RP-039 r39d) + RP-046 D1 padfix + the dual-worker relay.
Build: `S=0, TPB=512, BPSM=2`, C16 register cap, padfix header. The pinned
X10.17 anchors were verified before build. Two binaries:

| Binary | SHA-256 |
|---|---|
| `control_padfix_relay` | `929a2807af46f275cd459a82e71f9682b283d20a6ef1b39c4043baf4df3ba1b5` |
| `control_padfix_relay_cap` (`X10_R0_OV_CAP=256`) | `04255a8632193c33d083371dc5aec4f5fd98f021f876bfbc6d319d0b51544b2a` |

Sources: `cuda/swap_sm86.relay.cu` (`31988555…`), `cuda/mean_c29.relay.cu`
(`6797a668…`), `tail_pipeline.hpp` (`1ba0e074…`). Build manifest:
`relay-manifest.json` (`9f0c2024…`).

## Integration (B1–B4, R1–R9)

- **B1/R1 per-lane search state:** lane 0 uses the solver's `cg`; lane 1 uses a
  Batch-owned `extra_graph_`. Each lane mutates only its own graph.
- **B2/R2 survivor storage:** slot 0 uses `solver.edges`; slots 1 and 2 use two
  Batch-owned `X10HostSurvivors`. No slot aliases another.
- **B3/R3 copy events:** `copyDone[3]`, indexed by slot (no `slot & 1`).
- **R4 recovery serialization:** the relay mutex is the single serialization
  point; measured mutex wait is ~0.02–3.6 ms total per 224-graph arm.
- **B4/R5 drain and quiescence:** the relay joins every lane before `retry`;
  `retry` and `close` call `cudaDeviceSynchronize()` before `fast_.reset()`.
  A `~Batch()` quiesce covers unwind.
- **R6 cancellation:** the relay passes the jthread stop token and requests
  stop on unwind.
- **R7 CUDA context:** `search` calls `cudaSetDevice(0)` before its first CUDA
  call; `recover` already did.
- **R8 memory:** one extra search graph (≈80 MiB host) plus two extra survivor
  buffers (16 MiB). VRAM is unchanged at 8,598 MiB peak. Host RSS was not
  instrumented in this block.
- **R9 drain precondition:** `retry` is only reached through the relay's
  `complete()` after `drain_all()`.

The `workers == 1` path remains the pinned reference path.

## Correctness

- Exact 224/224 survivor counts and digests: **W=1 vs W=2** and **W=1 vs the
  pinned X10.17 trace reference**.
- Exact proof-set parity; six proofs (nonces 41, 43, 52, 217×2, 221).
- Zero faults, retries and fallbacks in every arm.
- Forced capacity at W=2: fault 16, reference fallback, exact proofs on
  **5/5** nonces (0, 41, 73, 75, 222).
- memcheck: **0 errors** (W=2 nonces 0 and 41, W=2 serial 41, W=1 41).
- racecheck: **0 hazards** (`RecoveryHashed`, W=2 nonce 41).
- Cancellation at W=2: clean at 100 ms and 600 ms; no incomplete publish.

## Timing and relay metrics (GPU-only, 448 graphs per arm over two sessions)

| Workers | Complete g/s | Steady g/s | Drain-excluded steady g/s | GPU board W | Peak VRAM |
|---|---:|---:|---:|---:|---:|
| 1 | 12.9154 | 13.6862 | 13.7630 | 310.96 | 8,598 MiB |
| 2 | **12.9610** | **13.8794** | **13.9593** | 312.95 | 8,598 MiB |
| Δ | +0.353% | +1.411% | +1.426% | +0.64% | — |

Relay counters (typical 224-graph run):

| Workers | Max in flight | Max active | Search stalls | Recovery waits | Caller wait (s) | Lane busy (s) | Mutex wait (s) |
|---|---:|---:|---:|---:|---:|---|---:|
| 1 | 2 | 1 | 1 (final drain) | 2–3 | 0.088 | 4.7–6.2 | 0.00005 |
| 2 | 3 | 2 | 1 (final drain) | 0 | 0.046 | 2.34 / 2.41 | 0.00002–0.0036 |

At 13.7 g/s the single search is already mostly hidden by the next trim, so the
GPU-only gain is small. The relay's value is the removed single-worker ceiling
and the headroom for concurrent CPU mining; the 2×2 measures that.

## Limits

- GPU-only. No CPU miner and no joint 2×2 in this block.
- Host RSS/memory overhead is not instrumented here; the extra graph and two
  survivor buffers are the expected cost.
- GPU board energy only; no wall/PSU claim.
- No production change, no promotion, no merge.

## Reproduce

`cuda/build_and_qualify.sh`, `cuda/rp050_build.py`, `cuda/rp050_qualify.py`,
`cuda/rp050_sanitizer.cmd`. Results: `relay-qualify.json`, `relay-manifest.json`,
`sanitizer/*.log`, `cancel-w2-*.log`. The 2×2 receipt is
`RELAY-QUALIFICATION.json`.
