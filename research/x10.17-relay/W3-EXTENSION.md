# W3 relay extension — S3 build scope (pre-build)

**Status: SOURCE CHANGE ONLY. NOT BUILT, NOT QUALIFIED, NOT RUN.** This branch
implements the supervisor-authorized W3 extension for S3. No binary is produced
here, no the reference host lease is held, and no performance claim is made.

**Agent:** `opencode/nvidia-15gs`. **Date:** 2026-12-11.
**Authority:** Mav, recorded by the lead researcher in issue #24 on 2026-12-11:
*"Mav authorizes extending the tst-miner relay from 2 to 3 workers / 4 slots as
part of S3 (#86): lift the clamp to 3, add a third search graph, a fourth
survivor buffer and a fourth copyDone/event, on a tst-miner branch with a PR.
W3 must pass the full correctness gates (224/224 parity, proofs, forced-cap,
memcheck/racecheck, cancellation), and W1/W2 must stay bit-identical."*
**Parent scope:** `tst-research` PR #86 and its binding §10 amendment;
`S3-W3-PREBUILD-BLOCKER.md` (PR #99). **Pins:** tst-miner
`research/supernova-dual-worker-relay` commit
`10ae9604289b6f5eab51175446d0bd54034a2b6f`.

## 1. What changes

| File | Change |
|---|---|
| `tail_pipeline.hpp` | clamp 2 → 3; `Lane` array 2 → 3; per-lane stat arrays 2 → 3 |
| `cuda/mean_c29.relay.cu` | `copyDone[3]` → `copyDone[4]`, create/destroy the fourth event |
| `cuda/swap_sm86.relay.cu` | `workers` 1..3; one extra search graph per extra lane (`extra_graphs_[2]`); three extra survivor buffers (`extra_survivors_[3]`); lane → graph binding; relay stats print three lanes; CLI accepts `--workers 3` |

The K20 build also needs the S3 hand-off dump. `trim_fast` now supports a
research-only dump selected by `X10_K_DUMP_DIR` and `X10_K_DUMP_NONCES`; it
writes the post-trim `uint2` survivor list for the named nonces and prints
`k-dump <nonce> <count> <path>`. The variables are unset in every timing and
normal run, so W1/W2 behavior is unchanged.

No production target, `src/`, `apps/`, root CMake, CI or service file is touched.
W1 (`workers=1`) and W2 (`workers=2`) use the same code paths as before; the
only shared-file difference for them is the larger fixed arrays and the extra
(unused) fourth CUDA event.

## 2. Memory / VRAM check before build

The search graphs (`graph<word_t>`) and survivor buffers are **host** memory,
not GPU allocations (see `CUDA-INTEGRATION-REVIEW.md` §0/§5). The relay change
therefore does not add VRAM:

| Item | W2 | W3 | Delta |
|---|---:|---:|---:|
| search graphs | 2 × ≈80.25 MiB host | 3 × ≈80.25 MiB host | +≈80.25 MiB host |
| survivor buffers | 3 × 8 MiB host | 4 × 8 MiB host | +8 MiB host |
| copy events | 3 | 4 | negligible |
| GPU trim/solver VRAM | measured W2 peak **8,598 MiB** | unchanged by relay code | ≈0 |

The W2 measured peak is 8,598 MiB of 12,288 MiB (headroom ≈3,690 MiB). The W3
build's GPU trim context count is unchanged, so the predicted peak is the same
8,598 MiB and headroom remains far above the 1 GiB stop line. The actual peak
must still be measured in qualification (the 24-thread load and three concurrent
search lanes can change driver/host allocations); if measured peak leaves
<1 GiB headroom, the build stops. This table is an analysis, not a measurement.

## 3. Correctness gates (must pass before any E2f run)

- W3 exact 224/224 survivor counts/digests vs the W1 reference, and exact proof
  sets; six proofs accepted by the RP-047 verifier `25525bdb…`.
- W1 and W2 bit-identical behavior to the pinned relay: same publication order,
  retry set, one-retry-per-graph, survivor/proof outputs, and unchanged
  fallbacks when `workers ≤ 2`.
- Forced-cap exact at W3 on the predeclared known nonces.
- CUDA memcheck and racecheck clean at W3.
- Cancellation clean at 100 ms and 600 ms.
- Zero faults/retries/fallbacks on the normal W3 path; relay counters
  (occupancy, stalls, per-lane busy) and host RSS reported for W2 and W3.
- VRAM peak measured; stop if headroom <1 GiB.

## 4. Qualification and build (not done here)

The S3 build uses the PR #86 recipe and its own `the reference host:exclusive` lease. The D
(`control_trc40_relay`) and K (`control_k20_relay`) binaries must be built with
the relay supporting `workers=3`, and the qualification must pass every gate in
PR #86 plus the §3 gates above. The K20 hand-off dumps and binary hashes are
then posted in #24.

## 5. What this PR is not

No build, binary, lease, benchmark, K20 dump, E2f run, production or registry
change. No promotion; no self-merge. Revert/close is safe: W1/W2 and the pinned
relay remain.
