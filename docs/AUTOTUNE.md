<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Host autotuner

`tst_autotune` is a CPU-only library. The package launcher, session entry point,
CUDA relay and mining defaults run through their existing paths. Runtime
activation requires a separate integration change and Linux qualification.
Accordingly `autotune.mode` other than `off` remains rejected by configuration
and validation (reconciled C3 behavior); no unqualified tuning is silently
enabled.

## Package reconciliation

The [desk study in research PR #151](https://github.com/TheSummerTriangle/tst-research/pull/151)
used `491b8ca608202257e7771b73e814ffb6b77062f9`. This implementation was
reconciled against miner main at `98b4492354c9a009d3b874f2b169dd2d4a877116`.

| Current package or control | Autotuner treatment |
| --- | --- |
| `tst-miner.exe`, `tst-miner-12g.exe`, `tst-miner-8g.exe` | The Windows packaging recipe supplies the launcher and two SCH1-64K pool executables. The host library can admit a packaged layout after qualification for the exact target and artifact identities. |
| `track-a-reference.exe` | Pinned reference for release evidence. It has no tuner entry. |
| SASS `sm_86`, `sm_89`, `sm_120` and PTX `compute_86`, `compute_120` | The package already carries these images. The tuner keeps a single release variant and requires an exact qualification record. |
| Schedule 0, dship2, device-loop and geometry arms | Outside the current package's tuner search space. The package tooling and CUDA pins are intact. |
| Workers 1–3, default 3 | Available in release pool mode. An autotune baseline clamps workers to the CPUs available to the process. Declining a profile delegates to the existing launch path. |
| Auto memory selection | Uses the coin catalog's 9,216 MiB standard and 7,168 MiB compact thresholds. The launcher computes effective usable memory as the smaller of capped free memory and total memory minus the 512 MiB reserve. An alternate layout requires current headroom and qualification. |

Main's XWP coin adapter did not extend the tuning controls. The Windows
packager checks the previous `sm_86` cubins and can validate the entire
`.nv_fatb` section against the pinned Swap ZIP. The repository has no
published GitHub release assets at the reconciliation point. Package contents
above describe the checked-in [packaging recipe](../research/x10.17-relay/cuda/ship_package.py).
There is no tune-only entry point on this base. Release worker flags require
pool mode, so runtime integration needs a local entry point before pool
connect.

Read-only inspection of the retained [PR #21 Windows ZIP](https://github.com/TheSummerTriangle/tst-miner/pull/21)
and the Windows coin-layer ZIP built from `65a7423d48ab6882fe546fb72f2234e472aa1bda`
confirmed the same entry names and image targets. All executable digests
matched their manifests. The Track A executable and both raw per-layout
`.nv_fatb` sections matched byte for byte across the ZIPs. The pool executable
digests differed, so the cache binds the full executable and GPU image
identities separately. The coin-layer ZIP SHA-256 is
`0bdb5d51842f674286cf4f9d0acdd8facc889cc7df7fb2dada0f5e473bdc1e2c`.
This package comparison did not execute an artifact.

## Host provider contract

The integration supplies a read-only hardware provider, an offline benchmark
provider, and a trusted package inventory. Each admission record binds the
binary and GPU image digests to a layout and qualified OS, GPU, VRAM, driver and
runtime combination. The hardware probe supplies UUID, CPU identity,
topology/affinity and available CPUs. Device and artifact identities are
represented per assignment so future designs can add variant and multi-device
policies. The current policy selects one dedicated device and SCH1-64K.

Automatic mode and retune are explicit. Manual workers or layout take
precedence and use admission without timing or cache access. Invalid manual
settings return an error for the caller. A disabled, unsupported or failed
automatic selection returns the normal launcher path. Benchmarks must honor a
single monotonic deadline and cancel and clean up before returning. The
configured default and maximum are 110 seconds. A provider that blocks inside
a driver call needs an externally enforceable timeout before runtime activation.

A cold run validates the pinned 16-graph panel, takes a baseline warmup, sizes
blocks between 16 and 32 graphs and screens workers and the alternate layout.
It measures one combined arm when both individual changes improve the screen,
then rechecks the finalist and confirms against the baseline in ABBA and BAAB
quartets. Two ordered block pairs per quartet produce four relative effects.
Selection requires median gain above both 0.5% and twice MAD, a positive lower
bound from exact bootstrap resampling of the four effects, and no pair losing
more than 0.5%. The small startup sample supports conservative selection.
Hardware release qualification uses the longer protocol in the desk study.

Fixture correctness requires identical sorted per-nonce solution sets and
independent CPU verification of each proof. The pinned panel has at least two
positive graphs. Repeated nonces for the same header, duplicates, output
truncation, changed solution limits, retries, fallbacks and faults all prevent
selection of the affected trial. Each timing block also requires healthy
operating conditions and at most 3% sample variation.

The cache is a versioned hint in a local per-user directory. Its fingerprint
binds hardware, affinity, driver/runtime, the package fixture digest and the
currently admissible profiles with their executable and kernel hashes. Free
VRAM is checked on each start and affects the key when it changes admission.
A cache hit rechecks the chosen profile against the fixture and skips timing.
Entries are promoted by same-directory atomic rename. Failed reads and writes
are recoverable. Use retune to bypass a cache entry.

## Hardware gates before activation

For each proposed Linux target, pin the built artifact and image identities,
verify the selected SASS and supported layouts, run offline self-test and
full-size proof parity, validate the first-run deadline and VRAM headroom, and
demonstrate paired confirmation and cache reload on hardware. Use the desk
study's 10,000-graph parity, independent proof verification and pool stability
criteria. The packaged production panel, real providers, offline runtime
entry point and startup wiring depend on that release qualification. Mock
results establish host behavior only.
