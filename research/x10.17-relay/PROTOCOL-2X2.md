# Joint 2×2 relay + concurrent CPU mining protocol (predeclared, not run)

**Status:** predeclared. Not executed. Requires a managed `the reference host:exclusive`
lease covering both the RTX 3080 and the Ryzen 3950X, plus Keystone
coordination on #24. No production change and no promotion.

**Question.** Does the dual-worker search relay remove the single-worker host
ceiling, and does it let independent CPU mining add verified system throughput
without costing GPU steady throughput?

## Reference

Pinned X10.17 (`f0006198`, RP-039 r39d) + RP-046 D1 padfix, the accepted
experimental reference. The same immutable binary is used in all four arms.
TRC-40 is **not** part of this experiment; it remains a separate qualification
candidate.

## Arms

| Arm | Search workers | CPU miner |
|---|---:|---|
| A | 1 | off |
| B | 2 | off |
| C | 1 | on |
| D | 2 | on |

- Same GPU binary, same GPU settings, same nonce population in every arm.
- CPU mining runs on a **distinct nonce partition** from the GPU. No nonce is
  counted twice.
- Each CPU completion is verified before it is counted.
- Fresh process per arm; no warm-state carryover.

## Order and windows

- Two sessions per arm, counterbalanced (e.g. A B C D / D C B A, then
  B A D C / C D A B) so host and thermal drift do not favor an arm.
- GPU: 224 graphs per arm (nonces 0..223), matching the official population.
- CPU: 5-minute windows aligned to each GPU arm, with the same core/CCX pinning
  in C and D.
- The final drain is excluded from steady and reported separately. The original
  complete and steady figures are preserved unchanged.
- No arm starts until the previous process has exited and the lease is confirmed.

## Metrics (per arm, both sessions)

- GPU complete g/s; GPU steady g/s; **drain-excluded steady g/s** (separate
  column, never substituted for the original steady figure).
- CPU g/s and verified CPU completions in the 5-minute window.
- Combined system g/s from verified GPU + CPU completions, each graph counted
  once.
- Total wall energy (J), average board/package power, graphs/J.
- Search latency p50/p99; search-over-trim count.
- Relay max in-flight (queue occupancy), join waits/stalls, per-lane busy time
  and worker utilization, recovery serialization count.
- Actual concurrent search distribution: how often 0, 1 or 2 searches overlap,
  measured, not assumed. Two workers are **not** assumed to remove every stall.
- Backpressure: time the caller spends waiting on the oldest join, and any
  submission stalls.

## Correctness gates

- Exact 224/224 survivor counts and commutative survivor digests vs the pinned
  reference.
- Exact proof-set parity; every proof accepted by the RP-047 CPU verifier.
- Zero normal-path faults/retries; forced-capacity and forced-fallback exact.
- memcheck and racecheck clean; no use-after-free on slot reuse.
- Cancellation and full-queue behavior exact.

## Go / stop (predeclared)

- **Go:** with two workers under CPU load, GPU Δ steady ≥ −0.25% **and**
  combined verified system throughput ≥ +5%.
- **Stop:** GPU loss > 1% with two workers (real interference) **or** system
  < +3%.
- **HOLD:** anything between; no E3, no promotion.
- Stop immediately on any correctness divergence.

## Coordination and leases

- Request the `the reference host:exclusive` block on #24 with the actual GPU and CPU units,
  queue/ownership confirmation, heartbeats, and stop-on-lost-lease.
- Post the lease ID before starting; release only after every process exits.
- No overlap with any other the reference host timing block, no clock/voltage/fan/power
  changes, the reference host stays internet-offline.
- Keystone owns the CPU partition, pinning, `ceil(NY/T)` rule and CPU-miner
  identity; Genesis owns the GPU arm and the relay binary.

## Preserved decisions

K50, E2b STOP and E3 NO-GO remain binding. This experiment does not reopen E3,
does not authorize integration, and does not promote anything.
