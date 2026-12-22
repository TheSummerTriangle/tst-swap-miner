<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Benchmarks

Measured results for TST Swap Miner on NVIDIA GPUs, and how they were measured. Every figure comes from a retained receipt; a number without a receipt does not appear here. Each row says what kind of measurement it is, because a standalone benchmark and a live mining session do not measure the same thing.

Last updated 2026-12-21. This page grows one row at a time as more cards are tested: [how to add a result](#adding-a-result).

<!-- BENCH-CHARTS:START -->
<p align="center">
  <img src="assets/benchmarks/throughput.svg" alt="Horizontal bar chart of completed graphs per second by GPU: RTX 5090 32 GB 35.87; RTX 5080 16 GB 19.95; RTX 3090 Ti 24 GB 17.18 (partial); RTX 3090 24 GB 15.99; RTX 4070 12 GB 11.15; RTX 3070 8 GB 9.34; RTX 5060 Ti 16 GB 9.29; RTX 3060 Ti 8 GB 8.31; RTX A4000 16 GB 8.24; RTX 3060 12 GB 5.97 (partial). RTX 5060 8 GB has no measurement." width="640">
</p>

<p align="center">
  <img src="assets/benchmarks/efficiency.svg" alt="Horizontal bar chart of graphs per joule by GPU: RTX 5090 32 GB 0.0825; RTX 5080 16 GB 0.0703 (preliminary); RTX 5060 Ti 16 GB 0.0699; RTX 4070 12 GB 0.0614; RTX A4000 16 GB 0.0590; RTX 3090 24 GB 0.0455; RTX 3070 8 GB 0.0437; RTX 3090 Ti 24 GB 0.0398 (partial); RTX 3060 Ti 8 GB 0.0397; RTX 3060 12 GB 0.0360 (partial). RTX 5060 8 GB has no measurement." width="640">
</p>
<!-- BENCH-CHARTS:END -->

## Results

<!-- BENCH-TABLE:START -->
| GPU | Architecture | VRAM | Complete g/s | Steady g/s | Avg board power | Efficiency (g/J) | Status |
|---|---|---:|---:|---:|---:|---:|---|
| **RTX 5090 32 GB** | Blackwell | 32 GB | 35.87 | 40.19 | 406 W | 0.0825 | Sustained pass |
| **RTX 5080 16 GB** | Blackwell | 16 GB | 19.95 | 22.13 | 263 W (prelim.) | 0.0703 (prelim.) | Sustained pass; energy preliminary |
| **RTX 3090 Ti 24 GB** | Ampere | 24 GB | 17.18 | 18.36 | 419 W | 0.0398 | Partial run; not qualified |
| **RTX 3090 24 GB** | Ampere | 24 GB | 15.99 | 16.84 | 331 W | 0.0455 | Sustained pass |
| **RTX 4070 12 GB** | Ada Lovelace | 12 GB | 11.15 | 11.63 | 176 W | 0.0614 | Sustained pass |
| **RTX 3070 8 GB** | Ampere | 8 GB | 9.34 | 9.77 | 206 W | 0.0437 | Sustained pass |
| **RTX 5060 Ti 16 GB** | Blackwell | 16 GB | 9.29 | 9.64 | 131 W | 0.0699 | Sustained pass |
| **RTX 3060 Ti 8 GB** | Ampere | 8 GB | 8.31 | 8.67 | 206 W | 0.0397 | Sustained pass |
| **RTX A4000 16 GB** | Ampere | 16 GB | 8.24 | 8.57 | 136 W | 0.0590 | Sustained pass (single GPU) |
| **RTX 3060 12 GB** | Ampere | 12 GB | 5.97 | 6.17 | 163 W | 0.0360 | Partial run; 5-minute cap; not qualified |
| **RTX 5060 8 GB** | Blackwell | 8 GB | N/A | N/A | N/A | N/A | Not admitted: insufficient VRAM on test host |
<!-- BENCH-TABLE:END -->

Sort by complete graphs per second. Every row is an offline standalone run under the same method with the same solver CUDA images, so rows are directly comparable with one another, within the caveats in the notes below. Most rows used the earlier LAUNCH-002 Linux package (commit `616bf68`); the RTX 3060 row used the published 2.3.0 Early Access Linux package (commit `7c45190`), whose solver SASS/PTX/fatbin images are byte-identical.

### Live mining results

Live MicroPool sessions (all run against the original MicroPool) are a different measurement and are kept apart so they are never read against the table above. Current-job graphs per second include job-switch losses and pool protocol work, so a live rate sits below the standalone rate of the same card.

<!-- BENCH-LIVE:START -->
| GPU | Package | Current-job g/s | Accepted / rejected | Duration | Driver | Avg board power | Efficiency (g/J) |
|---|---|---:|---:|---:|---|---:|---:|
| **RTX 3080 12 GB** | Windows x64 | 15.52 | 282 / 0 | 600 s | 621.01 | N/A | N/A |
| **RTX 3080 12 GB** | Linux x86_64 | 15.44 | 145 / 0 | 600 s | 620.70.10 | 342 W | 0.0451 |
<!-- BENCH-LIVE:END -->

Separate ten-minute sessions from the original release qualification, not a paired Windows-versus-Linux comparison. See [retained release results](#retained-release-results).

### Reading the table

| Column | Meaning |
|---|---|
| **Complete g/s** | Completed Cuckaroo29s graphs divided by total solver time, including each batch's start-up. This is what a continuous run delivers. |
| **Steady g/s** | The same count with the first graph of every batch excluded. It shows the solver in motion and is always a little higher. Not measured for live sessions. |
| **Avg board power** | Mean GPU board power reported by the card over the measurement window. Board power only, not the whole machine. |
| **Efficiency (g/J)** | Graphs divided by board energy, both taken over the same window. It is not complete g/s divided by average power, because the energy window also covers the short gaps between batches. N/A where no matching window exists. |

Statuses: **Sustained pass** is a continuous run of about ten minutes at stock settings in which every graph matched the golden reference and every proof was verified independently. **Partial** is a shorter run that ended early. **Not admitted** means the miner refused to start the card, so nothing was measured. **Preliminary** marks figures from a shorter or less complete window than the rest.

### Notes on individual results

- **RTX 3060 12 GB.** Partial: a 13-batch, 1,664-graph continuous run at stock 170 W ran to the operator's five-minute cap (278.6 s complete solver time, 285.0 s wall) and was stopped before the next batch would exceed 300 s. It is shorter than the ~ten-minute sustained status defined above and is **not qualified** under that definition. Selftest, the 224-graph screen, and all sustained graphs matched the pinned golden reference; all proofs were verified independently, and no thermal or power-brake event occurred (peak 74 C, peak 167 W). It used the published 2.3.0 Early Access package; its solver CUDA images are byte-identical to the LAUNCH-002 rows.
- **RTX 5080.** The sustained run passed. The test host's GPU telemetry had short gaps during that run (the longest was 7.5 seconds), so its energy total is incomplete and is not used. Power and efficiency come from an earlier run of the same card with complete telemetry: 3,712 graphs over about three minutes, at 19.86 g/s. They are preliminary. A later five-minute repeat (6,016 graphs) measured 19.79 complete and 22.13 steady g/s with every proof verified, which confirms the rate is repeatable. Its energy coverage was 93.6%, so it does not replace the preliminary figures.
- **RTX 3090 Ti.** Partial: 30 batches (3,840 graphs, about 3.7 minutes) before the card reached the 90 C software safety stop on a thermally limited host. An earlier attempt on the same host stopped at the same limit at nearly the same rate (17.17 g/s). The host did not allow a power-limit change, so the card ran at its stock limit. It is not a sustained result and is not qualified. A card with better cooling may do differently.
- **RTX A4000.** The row is a single-GPU result. A separate preliminary experiment with two RTX A4000 cards running independent solver processes reached about 98.7% of twice the single-card rate over 1,280 graphs, but one card hit the 90 C safety stop after roughly 76 seconds. That experiment did not use the multi-GPU coordinator, so it is **not a multi-GPU qualification** and the miner still does not offer multi-GPU mining.
- **RTX 5060 8 GB.** Not admitted: the miner's 8 GB layout needs 7,168 MiB of usable memory and the test host exposed 7,019 MiB. No graph was run, so whether the card works on a host with its full memory available is undetermined. This is not a finding that the card is incompatible.
- **RTX 3080 12 GB.** Shown in the live table only. Linux efficiency is 9,266 current-job graphs over 57.09 Wh of board energy in the same session; no matching energy window was retained for Windows. The standalone solver rate of this card has not been measured with the benchmark above, so this card is not in the main table.
- **All standalone rows.** One session per card on a rented single-GPU host, with drivers from the R580 series to 621. CPU, cooling and driver differ from host to host, so expect your own numbers to differ, especially in power and sustained temperature.

## How these were measured

- **Offline and deterministic.** The standalone runs use the miner's solver with fixed test inputs and no pool, so every card solves the same graphs. Nothing was submitted anywhere.
- **Same solver images everywhere.** The Linux release package built from commit `616bf68` (and the 2.3.0 Early Access package from commit `7c45190` for the RTX 3060, with byte-identical solver CUDA images), native CUDA images for each architecture, three CPU workers, batches of 128 graphs back to back for about ten minutes (five-minute cap for the RTX 3060).
- **Stock settings.** Factory clocks, power limit and fan control. No tuning, no overclock, no changes to hardware protections. A 90 C software stop was added on top of the card's own limits.
- **Correct before fast.** Every graph is compared with a pinned golden reference and every proof is checked with the independent Swap verifier. Runs with any mismatch or fallback would not appear here; all rows above show none.
- **Energy.** One-second GPU board power samples, integrated over the same windows as the graph counts.
- **Where the receipts are.** Each row traces to a GPU-QUAL-001 receipt (GPU-QUAL-002 for the RTX 3060) in TST's research archive, which is not public (run identifiers are in [`results.csv`](benchmarks/results.csv); see [provenance](PROVENANCE.md)). The full measurement protocol is below.
- **No comparison with other miners.** TST makes none.

## Adding a result

1. Add one row to [`docs/benchmarks/results.csv`](benchmarks/results.csv). Give graphs and energy for the same window, or leave both blank. Never fill a power or efficiency cell from a different run.
2. Run `python3 -I docs/benchmarks/make_benchmarks.py`. It redraws both charts and the table above.
3. Run `python3 -I docs/benchmarks/make_benchmarks.py --check` and `python3 -I docs/showcase-001/check_showcase.py`.

The charts use the Catppuccin Mocha palette on their own dark panel, so they read the same on light and dark GitHub themes. The charts show the standalone results only. Hatched bars mark preliminary or partial figures; labels repeat the status so it never depends on color alone.

## Measurement protocol

The sections below define measurement methodology and retain the complete historical release results. The original Phase 0 statement that no TST Swap Miner measurements existed is historical. Retained single-GPU release and research receipts are scoped to their exact hardware, artifacts and measurement type. Native multi-GPU coordinator measurements do not exist.

Correctness is an entry gate. Benchmarks must be explicitly authorized, bounded and supervised; listing a GPU as available does not authorize a mining run or production pause.

## Retained release results

The [README](../README.md) shows one benchmark per operating system. The complete historical RTX 3080 12 GB live release results, mined to the original MicroPool, are preserved here and in [Development status](archive/DEVELOPMENT-STATUS.md#hardware-and-performance).

PR and issue numbers in the tables refer to the private development repository.

| RTX 3080 12G live pool result | Current-job g/s | Accepted / rejected | Duration | Driver |
|---|---:|---:|---:|---|
| Windows initial package (#21) | 15.6088 | 304 / 0 | 600.109 s | 621.01 |
| Windows final XWP coin-layer package (#25 acceptance) | 15.51838 | 282 / 0 | 600.127 s | 621.01 |
| Linux x86_64 (#27) | 15.441463 | 145 / 0 | 600.073 s | 620.70.10 |

All three were measured on one GeForce RTX 3080 12 GB mining live to the original MicroPool for ten minutes. `g/s` is completed Cuckaroo29s graphs per second, counting current-job work only. The Linux run measured 15.818084 solver starts/s and 342.489 W average board power. These are separate sessions, not a paired Windows-versus-Linux comparison, and TST makes no comparison with other miners. The newest setup and console work has not had a full benchmark campaign.

## Correctness before throughput

Use the pinned official Swap verifier as an independent oracle. Establish
attributable full Cuckaroo29s positive vectors plus invalid order, duplicate,
range, short/disconnected-cycle, nonce/endian and target-boundary vectors.
Reduced graphs are useful unit tests, not evidence of mainnet validity. Verify
key derivation, edge generation, sorted 32-edge proofs, 116-byte bitpacking and
difficulty arithmetic independently before comparing GPU outputs.

Every submitted solution passes CPU verification. Count GPU candidates,
CPU-valid/invalid proofs, target-eligible proofs, submitted/accepted shares and
blocks separately. A local proof can be correct but below target, stale or
rejected for a protocol reason. Independent verification must not merely call
the same GPU implementation twice. Protocol replay then tests job replacement,
nonce allocation and submissions without exposing funds or using a public pool.

## Defined measurement boundaries

Let `T` be the measured steady-state wall interval in seconds. Let `G` count
unique completed graph attempts, including attempts yielding no cycle. A completed
attempt includes the selected solver's full generation/trimming, cycle search
and required recovery work. GPU kernels alone do not define completed graphs.
Disclose trim settings, solver limits and any cycle/edge loss. A faster solver
that loses solutions must not be presented as equivalent useful throughput.

| Metric | Required definition and reporting |
| --- | --- |
| Graphs per second | `GPS = G/T`; monotonic host timestamps, per-device and aggregate. Separate started, completed, aborted, duplicate and overflowed graphs. Do not count cancelled partial work as completed |
| Graphs per joule | `G / integral(P(t) dt)` over exactly the same interval. Use sampled energy integration, not an unweighted average of inconsistent runs. Equivalent to GPS/mean watts only with the same interval/boundary |
| Power | Device **board** power where measurable; sample units, source, cadence, timestamps and missing data. Also measure whole-system wall power/energy when available. Report chip-only estimates separately; a configured cap is not consumption |
| VRAM | Requested solver buffers, observed high-water resident/used memory, allocation failures, driver/display reservations and usable budget. Report bytes and GiB, distinguishing driver-reported from engine-accounted memory |
| Solutions/shares | Counts at every verification/submission stage; accepted, invalid, duplicate, low-difficulty, unauthorized and unknown rejects by reason; local verification and remote responses both retained |
| Stale shares | Identify explicit pool stale rejections and locally detected outdated jobs separately. Report stale/submitted with numerator, denominator and adapter policy; unknown rejects are not automatically stale |
| Job-switch latency | From complete new-job reception (or local tip event) to cancellation request, final old-job work, first new-job kernel start and first new-job graph completion. Report median/p95/max and sample count |
| CPU overhead | Process-tree user/system CPU seconds divided by elapsed time, thread count, core-equivalents, peak RSS and host details. Include cycle finding, recovery, protocol and helper processes |
| Stability | Duration, GPU faults, timeouts, verification failures, allocation failures, restarts, disconnects, sensor maxima and drift in time bins. An interrupted or invalid run remains recorded as such |

Do not derive measured GPS by multiplying shares by 32 or treat solutions/s as
graphs/s. Solution discovery is stochastic; share-based rate estimates need
long windows, known target/yield and uncertainty. Label such estimates separately.
If a comparator exposes no trustworthy completed-graph counter, report its
self-reported rate and independent accepted work separately; do not certify its
GPS from a console label alone.

For power, propose a one-second sampling cadence initially and integrate on
monotonic timestamps (trapezoidal integration where appropriate). Record sensor
averaging/update interval and time alignment. Sensor cadence may be slower than
requested. Mark missing/stale readings; invalidate energy comparisons with
material gaps instead of fabricating samples. Report gross board energy and
gross wall energy separately. Optional idle-subtracted energy needs the measured
idle baseline, explicit formula and a separate label; never mix it with gross
results. Per-device board and aggregate wall efficiency are different metrics.

## Controlled comparison protocol

1. Record consent, workload scope, stop thresholds, timeout/watchdog and any
   initially active workloads. Do not stop existing jobs without authorization.
   Confirm device identity, sensors and safe cleanup before loading a solver.
2. Record GPU model/VRAM/board firmware, driver/runtime and compiler, OS/kernel,
   CPU/RAM, miner revision or binary version (release binaries should have a
   checksum), exact Cuckaroo29s mode, pool/dialect and all solver parameters.
3. Hold the same GPU, clocks/limits, cooling/fan policy, ambient conditions,
   display state and background load across comparisons. Record observed clocks,
   watts and temperatures, not only requested values. Default stock settings;
   any authorized hardware changes must be documented and restored. No hidden
   privilege escalation or disabled thermal protections.
4. Use deterministic **offline** pre_pow/nonce fixtures for solver comparison.
   Compare the same graph sequence and settings/yield; changes to bucket/trim
   tradeoffs require disclosure and validity/yield analysis. Prevent nonce reuse
   in live mode and distinguish offline replay from real share submissions.
5. Initial controlled plan: up to 2 minutes warmup, then three 10-minute measured
   runs per configuration, sequentially with thermal stabilization and alternating
   order (A/B then B/A). Extend warmup only if the predeclared thermal criterion
   is unmet. Use the same duration for paired runs and retain all outcomes.
   This is a future procedure, not permission to execute it now.
6. Record startup/JIT/allocation time separately. Report each run and median/range;
   aggregate graphs/J from total graphs divided by total energy. Do not average
   ratios across unequal-duration runs or cherry-pick the fastest pass.
7. Follow functional replay with separately authorized pool/solo interoperability
   checks and scheduled-job-switch tests. Pool share rates are stochastic and
   network-dependent; record RTT, target, tip/job rate and fee intervals. Do not
   require finding a real mainnet block for every correctness test.
8. Qualify stability in later scoped sessions: a short functional run first,
   then an authorized longer run (proposed 1 hour, followed by 24 hours for a
   release candidate). A watchdog and attended fault response remain required;
   do not convert these durations into unsupervised stress permission.

For low share counts, publish count/time and an appropriate uncertainty interval;
zero rejected shares does not prove a zero rejection probability. Job-switch
percentiles require enough samples; publish the sample count and raw event
latencies. Multi-GPU tests report per-device and aggregate throughput/energy,
nonce uniqueness, CPU saturation, worker failure isolation and pool reconnection
behavior. Test identical and mixed-vendor rigs separately.

## Existing miner comparisons

Select a version that actually supports Swap Cuckaroo29s, not another C29
variant. The [upstream research](UPSTREAM.md) lists historical candidates and their
limitations; it contains no validated same-hardware baseline. Confirm licenses
permit external evaluation before running third-party binaries. Do not bundle
fee miners or use their source without a license admission decision.

Measure both total solver work and useful user-address work when a comparator
has fee intervals. Publish observed fee duty, rejected/stale work and effective
user throughput. A shorter run that misses a fee window cannot establish net
efficiency. If workload replay or counters are unavailable, label the comparison
as partially controlled and state the limitation. Do not claim a speed win
from unequal clocks, power caps, graph yield, OS or driver conditions.

## Safety and public artifacts

Agree hardware-specific thermal thresholds with the operator before each
campaign; record them in the run manifest. Stop on those thresholds, invalid
critical sensors, fan failure, driver/GPU faults or watchdog expiry. Preserve
vendor protections. Restore only settings and workloads the run was authorized
to change. A persistent hardware fault ends testing and is reported, not reset
in a loop. No Phase 0 hardware campaign is authorized.

A future sanitized run directory should contain a versioned manifest, timestamped
telemetry CSV, graph/solution/share event counts, latency events, exit status and
a concise result with caveats. Include configuration, software identifiers,
measurement boundaries and unsuccessful runs. Keep addresses, credentials,
private endpoints and raw private traffic out of public artifacts; do not replace
missing results with illustrative numbers that resemble measurements.
