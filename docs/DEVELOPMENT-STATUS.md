<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
> **Archived engineering status.** This is the previous project README, preserved
> with its content unchanged (relative links adjusted) when the landing page was
> redesigned in DOC-001. It records the development checkpoint it was written at
> and has **not** been updated for later Mocha work. For current setup instructions
> see [Getting started](GETTING-STARTED.md); for the full document map see the
> [documentation index](README.md).

# TST Swap Miner

A community mining suite for **Swap (XWP), Cuckaroo29s**, from **The Summer Triangle**.

Our goal is the highest-performing, most energy-efficient and user-friendly
open-source Swap miner we can build and validate. TST Swap Miner is completely free,
with **permanently zero developer fees**. There will be no fee mining, mandatory
accounts, telemetry, advertisements or required proprietary services.

**Zero developer fees · Standalone CLI · NVIDIA CUDA · Windows & Linux**

**Development checkpoint — 2026-12-14.** The original single-GPU SCH1-64K
Windows x64 and Linux x86_64 packages are qualified on the tested RTX 3080
configuration. The live **Mocha 2.1** candidate (compact console, Observatory 2.0,
Guardian reporting and partial board-energy accounting) continues to mine XWP
on the tested reference RTX 3080. **Mocha 2.2** added the redesigned interactive
panels, quiet notification defaults and launcher dispatch fixes; its Linux
package is built and staged but not deployed. **Mocha 2.3** adds the interactive
`--setup` wizard and driverless `--diagnostics` report on the same shared
renderer; the CPU suite passes 42/42, and an Early Access 2.3 package is built and
staged for release without being deployed. Public distribution of the combined feature set is not yet qualified.
This project is independent of Vega.cpp and Vega Control Center.

## Quick start

Extract the appropriate qualified package, verify its manifest/checksum and use
an official NVIDIA R580+ driver with CUDA 13.x driver API support (API 13000+;
native cubins use 13.x minor-version compatibility; PTX fallback requires API
13050+). API 13050 is the release baseline only; physical driver-pairing
qualification remains pending unless the exact GPU/OS/driver-release pairing is
receipted; see [Driver compatibility](DRIVER-COMPATIBILITY.md). The Linux build
targets glibc 2.35 or newer. The extracted package does not require a CUDA
toolkit, local blockchain node, private coordinator or developer account.

```sh
./tst-miner --setup
./tst-miner --diagnostics
./tst-miner --run --config ~/.config/tst-miner/config.json --profile default
```

`--setup` asks for a pool address and public wallet/login, then recommends hardware
and Guardian settings. Choose **Save and start mining** to save and launch in
the foreground, or **Save and exit** to save without mining. Other settings
are under **Customize settings**. `--diagnostics` prints a
redacted local health summary and works without an NVIDIA driver; add
`--diagnostics-export PATH` for a structured JSON file. Optional advanced
thermal telemetry can be checked, privately installed from the authenticated
official lightweight `libnvidia-api1` package with explicit consent, or removed
with `--check-advanced-thermal`, `--install-advanced-thermal` and
`--remove-advanced-thermal`; `--advanced-thermal-run-fallback` is separate
explicit consent for the larger `.run` fallback. See
[Aurel installer](AUREL-INSTALLER.md).

On Windows, use `tst-miner.exe` in the extracted directory. Replace the
placeholders with your chosen pool's endpoint and public receiving address or
pool-required login. Mining starts only when explicitly requested. The launcher
selects a memory layout from usable VRAM after resolving effective
configuration/profile/preferences/CLI overrides; use `--mem-mode auto|12g|8g`
to override when needed. See [Hardware admission](HARDWARE-ADMISSION.md).
Use Ctrl+C to stop.

The original qualified packages predate continuous mining and the newer
production interface. Current development source removes the implicit ten-minute
live-session limit; do not assume an older executable includes that change.
See [Linux build and qualification](../research/x10.17-relay/LINUX-BUILD.md)
and [Windows package](../research/x10.17-relay/SHIP-BUILD.md#windows-auto-mode-package)
for build identities and evidence.

## Building from source

Independent public builds use only the repository and pinned public inputs:

```bash
./tools/build-release.sh
./tools/verify-release.sh
```

```powershell
.\tools\build-release.ps1
.\tools\verify-release.ps1
```

See [Developer build and verification](BUILD-RELEASE.md),
[Distribution engineering](DISTRIBUTION.md) and
[Build inputs](BUILD-INPUTS.md).

## Mining experience

| Component | Capability | Status |
|---|---|---|
| SCH1-64K | Adaptive CUDA solver with host completion; automatic 8G/12G layout selection | Qualified single-GPU release on the tested RTX 3080 |
| Production core | Continuous mining, pool failover, watchdog, timestamped console, machine-readable output | Integrated; live-deployed on the reference host candidate |
| Guardian | Optional thermal protection, manual pause, bounded recovery and diagnostics; console now reflects authoritative state | Integrated and live-deployed; physical-sensor coverage depends on hardware |
| Observatory v1 | Optional loopback telemetry API, graphrate, GPU board power and efficiency | Integrated; live-deployed on the reference host candidate |
| Mocha Console 2.0 / 2.1 / 2.2 / 2.3 + Starlight | Named JSON profiles, keyboard controls, compact GPU lines, 60-second summaries, grouped H/G/E/S/N/T panels, A/J/V/C notification controls, bounded history, interactive setup and diagnostics, structured startup/shutdown summaries | 2.1 live-deployed; 2.2 package staged; 2.3 CPU-tested 42/42; Early Access package built for staging; [MOCHA-003 Starlight](MOCHA-003-STARLIGHT.md) CPU-tested 54/54, package rebuild and native Windows regression pending |
| Observatory 2.0 | Embedded offline-capable web dashboard, history, CSV/JSON, node monitoring and read-only integration API | Integrated; 37/37 integrated CPU tests; live dashboard on the reference host candidate |
| Advanced thermal (Aurel) | Optional display-only native NVAPI hotspot and VRAM junction supplement to primary NVML; disabled by default; Guardian isolated | Integrated and CPU/fake-runtime tested; physical production smoke depends on authorized host state; see [OBS-003D-THERMAL.md](OBS-003D-THERMAL.md) |
| Constellation C1/C2/C3/C4 | Device ownership, worker IPC, process isolation, durable recovery, Linux N-device production supervisor and native Windows C2/C4 implementation | Merged C1/C2; Linux C3 integrated and CPU/mock-worker/loopback tested; C4 native Windows process/IPC/session/worker path implemented, CPU/process-qualified and physically validated on single-GPU RTX 3080; physical multi-GPU qualification pending |
| Adaptive engine | Host autotuner, fingerprinting and cached tuning foundation | [PR #26](https://github.com/TheSummerTriangle/tst-miner/pull/26) merged; automatic production activation gated |

The integrated 12G Mocha 2.1 candidate is mining on the reference host Linux with accepted
pool shares, the compact console, Guardian reporting and the local dashboard.
Mocha 2.2 was built and staged side-by-side without stopping or redeploying the
live miner; the live session continued undisturbed during the 2.2 campaign.
Mocha 2.3 development and CPU testing remained separate: the live session was
observed read-only and was not reconfigured, restarted or redeployed.
The reported 10,000-graph/346-proof parity result and live sessions remain
candidate evidence, not a replacement for the pinned release receipts.
Controlled overhead, endurance, complete candidate 8G and native Windows
qualification are still outstanding. See the
2.1 deployment receipt,
2.2 build receipt,
[2.3 campaign](MOCHA-2.3.md) and
[2.3 release checklist](RELEASE-2.3-READINESS.md).

### Observatory dashboard — development preview

![Observatory 2.0 simulated dashboard preview](https://github.com/TheSummerTriangle/tst-miner/blob/d2f9e3ea3408bb7f589c1b2dca5a6fb70a7332f6/docs/receipts/2026-12-14-observatory-2/dashboard-desktop.png?raw=true)

*Simulated multi-device preview from PR #33, not a live multi-GPU support claim.
The optional dashboard is served locally and requires no external web assets.*

For a build containing Observatory, enable it with `--monitor-port 9410`.
Observatory 2.0 serves its dashboard at `http://127.0.0.1:9410/` and is
read-only. Configuration, keyboard controls, the Mocha 2.2 console and the 2.3
setup/diagnostics surfaces are described in [CONSOLE.md](CONSOLE.md);
rendered ANSI/HTML previews for every panel, width and 2.3 wizard state are in
[CONSOLE-PREVIEW.md](CONSOLE-PREVIEW.md) and
[docs/previews/mocha-2.3.html](previews/mocha-2.3.html). The standalone
dependency and packaging audit is in [STANDALONE.md](STANDALONE.md).

## Hardware and performance

The following records apply to the **original qualified packages**, not every
subsequent development build.

| GPU | Packaged CUDA images | Windows x64 | Linux x86_64 |
|---|---|---|---|
| GeForce RTX 3080 (12 GB) | `sm_86` SASS, `compute_86` PTX | Qualified on driver 621.01: both layouts 10,000-graph parity; 15.6088 current-job g/s (initial release) | Qualified on driver 620.70.10: 10,000 exact graphs and 346 independently verified proofs per layout; 15.441 current-job g/s |
| GeForce RTX 40 series | `sm_89` SASS | Built; physical qualification pending | Built; physical qualification pending |
| GeForce RTX 50 series | `sm_120` SASS, `compute_120` PTX | Built; physical release qualification pending | Built; native 5060 Ti exploratory evidence available, release qualification pending |

| RTX 3080 12G live pool result | Current-job g/s | Accepted / rejected | Duration |
|---|---:|---:|---:|
| Windows initial package ([#21](https://github.com/TheSummerTriangle/tst-miner/pull/21)) | 15.6088 | 304 / 0 | 600.109 s |
| Windows final XWP coin-layer package ([#25 acceptance](https://github.com/TheSummerTriangle/tst-research/issues/24#issuecomment-7669269807)) | 15.51838 | 282 / 0 | 600.127 s |
| Linux ([#27](https://github.com/TheSummerTriangle/tst-miner/pull/27)) | 15.441463 | 145 / 0 | 600.073 s |

The Linux run measured 15.818084 solver starts/s and 342.489 W average board
power. These are separate sessions, not a paired Windows-versus-Linux comparison.
The Linux package reproduced all 14 extracted SASS images from the Windows
release. See [benchmark methodology](BENCHMARKS.md) and
[compatibility](COMPATIBILITY.md).

The original 8G layout passed a constrained-memory gate on a 12 GB card;
this does not qualify every physical 8 GB GPU. Independent Blackwell research
has reported native RTX 5060 Ti and dual-GPU exploratory results, and an RTX
5080 WSL2 result is under review. These are not release support claims.

## Standalone by design

Normal pool mining should require only the miner, a compatible GPU and driver,
and the user's chosen pool. Guardian and the internal watchdog are local miner
features; the research coordinator and its external reservations are optional
operational tools, not required services. The standalone package and supported
official-driver combinations are being audited for public distribution.

No mandatory accounts, cloud services or external telemetry. Local monitoring
is opt-in; APIs bind to loopback by default. A local Swap node is not required
for ordinary pool mining.

## Roadmap — planned capabilities

- Native NVIDIA and AMD engines; Windows and Linux; single, multiple and mixed
  vendor GPUs, with modern and legacy support where validated and practical.
- Broader pool compatibility, integrated solo mining and an integrated personal LAN pool.
- Automatic official Swap node installation, synchronization and management.
- Official wallet handoff using **public receiving addresses only**. Never enter
  a private key, view key, wallet password or recovery seed into TST Swap Miner.
- A graphical setup wizard and an independently usable headless CLI.
- GPU detection and consent-based tuning with Efficiency, Balanced and Maximum
  Performance profiles.
- Qualified hardware-specific and system-wide autotuning, with interchangeable mining engines.

Mining always requires an explicit user start. Installation, opening the GUI,
node synchronization and device discovery must never start mining.
Node RPC, local control and pool listeners bind to localhost by default. LAN pool
access requires an explicit interface selection and access configuration.

Solo and personal LAN modes use a local Swap node and pay its configured public
address directly. They require no external mining service. Internet access is
needed for blockchain synchronization and peers, optional downloads and public
pool connections; an isolated node cannot follow the public chain.
Public pool operator fees and blockchain transaction fees are external costs,
not TST Swap Miner developer fees, and must be shown when known.

## Technical direction

A C++20 core, a CPU correctness reference, CUDA for the first NVIDIA backend and
OpenCL for the first AMD backend. Vulkan remains an evaluated future option.
The engine is designed to remain independent of GUI, node, wallet and pool services.
Ampere and Vega are initial priorities; extensibility is a design goal, not a
compatibility claim.

## Project documents

- [Roadmap](../ROADMAP.md): staged milestones and acceptance gates.
- [Architecture](ARCHITECTURE.md): module boundaries and backend decisions.
- [Configuration](CONFIGURATION.md): versioned JSON schema, named profiles, discovery, validation and credential redaction.
- [Hardware admission](HARDWARE-ADMISSION.md): shared VRAM policy, config-driven launcher dispatch and cross-platform hardware discovery contract.
- [Mocha Console 2.0 / 2.1](CONSOLE.md): keyboard controls, pause/resume safety, multi-device display and terminal formatting.
- [Mocha 2.2 console previews](CONSOLE-PREVIEW.md): rendered ANSI/HTML previews for panels, events and single/multi-GPU layouts.
- Mocha 2.2 campaign: panel redesign, notification controls, launcher dispatch/deferred driver loading, tests and package identity.
- [Persistent statistics](STATISTICS.md): optional bounded session/lifetime record, atomic writes and corruption recovery.
- Mocha Console 2.0 campaign: implementation summary, CPU receipt and remaining qualification.
- [Guardian](GUARDIAN.md): opt-in thermal/pause/watchdog protection and diagnostics.
- [Observatory](OBSERVATORY.md): local telemetry snapshots and loopback monitoring API.
- [Observatory 2.0](OBSERVATORY-2.md): embedded Catppuccin Mocha dashboard, historical telemetry, optional read-only node integration and coordinator contract.
- [Observatory API](OBSERVATORY-API.md): read-only HTTP contract, exports, history/node schemas and security bounds.
- [Coordinator contract](COORDINATOR-CONTRACT.md): miner-side read-only integration for the TST GPU Control Center.
- [MicroPool and node integration](MICROPOOL-NODE.md): inspected interfaces, supported/unavailable data and block semantics.
- Production handoff: preserved commits, release artifact hashes, CPU test receipt and remaining qualification boundaries.
- [Constellation C1](CONSTELLATION-C1.md): CPU-only N-device supervisor and deterministic ownership harness (not a GPU or pool integration).
- [Constellation C2](CONSTELLATION-C2.md): OS worker supervision, stable GPU UUID selection, IPC, recovery, and single-GPU pass-through (CPU-only and mock-worker tested; not live-qualified).
- [Constellation C4](CONSTELLATION-C4.md): native Windows process containment, bounded IPC, worker adapter, production session integration and physical single-GPU validation.
- [Host autotuner](AUTOTUNE.md): admission, fingerprinting, screening and confirmation design; production activation gated.
- [Mocha Console 2.0 review](https://github.com/TheSummerTriangle/tst-miner/pull/32) and [Observatory 2.0 review](https://github.com/TheSummerTriangle/tst-miner/pull/33): new production interface and monitoring, pending integration review.
- [Upstream research](UPSTREAM.md): consensus, protocols, reuse and licenses.
- [Benchmark methodology](BENCHMARKS.md): correctness and reproducibility.
- [Compatibility](COMPATIBILITY.md): targets versus verified support.
- [Standalone release audit](STANDALONE.md): public runtime dependencies, writable state, packaging findings and remaining release blockers.
- [Mocha 2.3 campaign](MOCHA-2.3.md): interactive setup, diagnostics, privacy, validation and previews.
- [Mocha 2.3 setup and diagnostics previews](previews/mocha-2.3.html): rendered error, cancellation and success states at 40/60/80 columns.
- [Mocha 2.3 release readiness](RELEASE-2.3-READINESS.md): completed work, package status and remaining blockers.
- [Mocha 2.3 release notes](RELEASE-NOTES-2.3.md): candidate highlights and limitations.
- Mocha 2.3 CPU receipt: 42/42 validation, previews, private-log hashes and read-only the reference host continuity.
- Mocha 2.2 release readiness: completed release prep, required fixes and future research.
- Mocha 2.2 release notes: candidate highlights, package identity and known limitations.
- Mocha 2.1 the reference host deployment receipt: package identity, CUDA comparison and live transition (still the running build).
- Mocha 2.2 build receipt: package identity, SASS/PTX comparison, CPU and package smoke tests.
- [Linux build and qualification](../research/x10.17-relay/LINUX-BUILD.md): reproducible glibc 2.35 build, package and qualification receipts.
- [Distribution engineering](DISTRIBUTION.md): independent builds, source provenance and deterministic packages (DIST-001).
- [Developer build and verification](BUILD-RELEASE.md): Linux/Windows source build, integrity verification and common failures.
- [Build inputs](BUILD-INPUTS.md) and [machine-readable inventory](build-input-inventory.json): pinned public dependencies, hashes, licenses and historical comparisons.
- [License audit](LICENSE-AUDIT.md), [privacy audit](PRIVACY-AUDIT.md) and [release signing design](RELEASE-SIGNING.md).
- Agent guidance: scope and development rules.

## Repository layout

`src/` is reserved for native engine and CLI work; `services/` for node and pool
adapters; `apps/` for the future GUI; `tests/fixtures/` for public correctness and
protocol fixtures; `benchmarks/` for the future harness; and `third_party/` for
explicitly reviewed dependencies.

## Contributing and license

Start with the [next scoped milestone](../ROADMAP.md). Contributions must preserve
zero fees, public-address-only wallet integration, explicit mining consent and
upstream notices. Publish evidence before making speed or compatibility claims.

Copyright (c) 2026 TST Miner contributors.

Original TST Miner contributions, including these documents, are licensed under
**GPL-3.0-or-later**; see [LICENSE](../LICENSE). The zero-fee promise is project policy,
not an extra restriction on recipients' GPL rights. Upstream components retain
their own licenses. Research implementations are admitted only through the project's correctness, provenance and licensing gates.
