<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# TST Swap Miner documentation

Start with the guides below. Everything after them is reference material for operators, contributors and anyone checking the evidence.
Back to the [project README](../README.md).

## Use the miner

| Guide | What it covers |
|---|---|
| [Installation](INSTALLATION.md) | Requirements, download, checksum, update and removal |
| [Quick start](QUICK-START.md) | From a package to mining in a few minutes |
| [Configuration](CONFIGURATION.md) | Profiles, settings files and command-line options |
| [Hardware](HARDWARE.md) | Supported GPUs, memory and drivers |
| [Thermal protection](THERMAL-PROTECTION.md) | What Guardian does and how to set it up |
| [Troubleshooting](TROUBLESHOOTING.md) | Common problems and what to try |
| [MicroPool](MICROPOOL.md) | Mining to your own personal pool, and the Swap node it needs |
| [Console guide](CONSOLE.md) | Reading the console and using its keyboard controls |
| [Privacy audit](PRIVACY-AUDIT.md) | What the miner stores, sends and logs |

## Reference for operators

For people running the miner day to day, on one or several machines.

| Document | What it covers |
|---|---|
| [Naming transition](NAMING-TRANSITION.md) | The move from tst-miner to tst-swap-miner and what stays compatible |
| [Compatibility record](COMPATIBILITY.md) | Which hardware is qualified, and which is only a target |
| [Hardware admission](HARDWARE-ADMISSION.md) | How the memory layout is chosen from usable VRAM |
| [Driver compatibility](DRIVER-COMPATIBILITY.md) | NVIDIA driver requirements and admission rules |
| [Guardian](GUARDIAN.md) | Optional thermal protection, pause controls and recovery |
| [Optional thermal telemetry (Aurel)](OBS-003D-THERMAL.md), [installer](AUREL-INSTALLER.md) | Extra display-only temperature readings and how they are installed, with consent |
| [Hardware telemetry](OBS-003B-TELEMETRY.md), [fan telemetry](OBS-005-ZEPHYR.md) | What is measured, from which source |
| [Statistics](STATISTICS.md) | Optional local session and lifetime records |
| [Mocha console previews](CONSOLE-PREVIEW.md) | Rendered console panels at several widths |
| [Observatory](OBSERVATORY.md), [Observatory 2.0](OBSERVATORY-2.md), [API](OBSERVATORY-API.md) | Optional local monitoring API and web dashboard (loopback only) |
| [Coordinator contract](COORDINATOR-CONTRACT.md) | Read-only integration with the TST GPU Control Center |
| [Standalone audit](STANDALONE.md) | Runtime dependencies, writable state, package contents |
| [Stratum](STRATUM.md), [Node status in the miner](MICROPOOL-NODE.md) | Pool protocol behaviour and the optional read-only node panel |
| [Constellation C1](CONSTELLATION-C1.md), [C2](CONSTELLATION-C2.md), [C3](CONSTELLATION-C3.md), [C4](CONSTELLATION-C4.md) | Multi-GPU supervision (not qualified for production multi-GPU mining) |

## Build and extend

For contributors and reviewers.

| Document | What it covers |
|---|---|
| [Architecture](ARCHITECTURE.md) | Module boundaries and backend decisions |
| [Build and verification](BUILD-RELEASE.md) | Linux and Windows source builds and integrity checks |
| [Build inputs](BUILD-INPUTS.md), [inventory](build-input-inventory.json) | Pinned public dependencies, hashes and licenses |
| [Distribution engineering](DISTRIBUTION.md) | Deterministic packages and corresponding source |
| [Release signing](RELEASE-SIGNING.md) | Signing design (not yet in use) |
| [License audit](LICENSE-AUDIT.md), [Upstream research](UPSTREAM.md) | Third-party code, licenses and consensus references |
| [CPU solver](CPU-SOLVER.md), [Verifier](VERIFIER.md) | Correctness reference and offline proof verification |
| [CUDA solver](CUDA.md), [CUDA V2](CUDA-V2.md) | GPU solver design |
| [Autotuning](AUTOTUNE.md) | Host autotuner design (activation gated) |

## Evidence and qualification

Records of what was tested and when, kept as written. They describe the build at the time, not necessarily the current one.

| Document | What it covers |
|---|---|
| [Benchmarks](BENCHMARKS.md) | Graph rate and energy efficiency by GPU, with charts, status of each card and how they were measured |
| [CUDA validation](CUDA-VALIDATION.md) | Native CUDA validation record |
| [Hardware qualification matrix](HARDWARE-QUALIFICATION-MATRIX.md), [Windows qualification](WINDOWS-QUALIFICATION.md) | Packaging and platform qualification |
| [Sentinel QA](SENTINEL.md) | Failure-resilience testing |
| [Two-screen wizard](MOCHA-006-WIZARD.md), [wizard previews](MOCHA-006-WIZARD-PREVIEWS.md) | The current setup flow and its terminal captures |
| [Starlight console presentation](MOCHA-003-STARLIGHT.md), [Mocha 2.3](MOCHA-2.3.md) | Console design record |
| [Unified Mocha design](TST-UI-001-MOCHA-DESIGN.md), [screenshots](TST-UI-001-SCREENSHOTS.md), [R1 gallery](TST-UI-001R1-GALLERY.md), [R2 gallery](TST-UI-001R2-GALLERY.md) | Shared dashboard design, captured screens and panel galleries |
| [Routine console previews](MOCHA-008-R1-PREVIEWS.md), [Panel refinement previews](MOCHA-009-PREVIEWS.md) | Captures of the routine display and adaptive panels |
| [Release notes 2.3](RELEASE-NOTES-2.3.md) | What is in the release and its known limitations |
| [Research notes](../research/) | Solver research and build qualification |

### Archive

Superseded pages, kept for the record. They describe the project as it was and are not current instructions.

| Document | What it covers |
|---|---|
| [Development status](archive/DEVELOPMENT-STATUS.md) | The 2026-12-14 engineering checkpoint; current figures are in [Benchmarks](BENCHMARKS.md) |
| [Release readiness 2.3](archive/RELEASE-2.3-READINESS.md) | The 2026-12-14 candidate checklist |

This repository starts from a clean snapshot of the TST Miner development repository. See [Provenance](PROVENANCE.md) for the source commit and what was left out.
