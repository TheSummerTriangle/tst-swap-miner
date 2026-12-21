<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# TST Swap Miner 2.3 Early Access release notes

Mocha 2.3 is a usability and first-run reliability release on top of the Mocha
2.2 console and standalone-launcher integration. **Revision 2**
(`v2.3.0-early-access-r2`) replaces the original `v2.3.0-early-access` packages
and restores reliability fixes that were missing from that build.

## Revision 2 fixes

- Restores the SeedA producer-stream fault reset and productive-health
  remediation in the shipped solver path, so a recovered worker does not stay
  in a failed state.
- Adds bounded automatic solver reinitialization after sustained abnormal
  graphrate or persistent solver retries: a fresh worker process and CUDA
  context with exponential cooldowns and two attempts by default. Cumulative
  statistics and diagnostics are preserved across attempts. Exhausted recovery
  stops safely with `solver_recovery_failed`.
- Adds automatic Guardian VRAM protection. When reliable, physically qualified
  memory-junction telemetry is detected, the limit arms at a conservative 95 °C
  by default; configure it with `--guardian-memory-junction-c N` or
  `guardian.memory_junction_c` (30–120 °C). Unsupported or missing automatic
  telemetry is reported explicitly and does not block mining before a limit is
  armed; stale telemetry after arming, or with an explicit limit, pauses and
  then stops safely.
- Guardian thermal pauses and stops always take precedence over solver
  reinitialization. The console exposes `vram_protection` and `solver_recovery`
  events and the effective VRAM guard state in the GPU and network panels.
- Reports the established RTX 3080 12 GB (`sm_86`, 12 GiB) pairing as physically
  qualified in hardware, session and diagnostics output, suppresses the
  redundant initial auto-armed VRAM event, and forwards
  `--guardian-memory-junction-c` through the launcher CLI contract.
- The corresponding source archive and Linux and Windows release packages are
  built from the same committed revision, and the build pipeline verifies the
  required recovery/VRAM feature markers in the packaged binaries.

## Highlights

- `./tst-swap-miner --setup`: a compact, keyboard-driven first-run wizard
  covering hardware compatibility, pools, wallet/login, worker credential,
  memory layout, Guardian, Observatory, statistics, electricity rate and console
  preferences.
- Atomic schema-v1 saves with named-profile preservation, explicit overwrite
  protection and a final configuration/start-command summary.
- `./tst-swap-miner --diagnostics`: local, redacted health and package-integrity
  report that works without an NVIDIA driver.
- `--diagnostics-export PATH`: optional redacted JSON export with a preview.
- Shared Catppuccin renderer with 40-60 column layouts and ANSI/ASCII/colorless
  fallbacks for both new surfaces.
- Launcher dispatch and help updated on Linux and Windows source paths.
- Version `2.3.0-early-access`.

## Quality

- 65/65 CPU tests pass, including new SeedA fault-lifecycle, productive-health,
  Guardian automatic VRAM protection, RTX 3080 reporting, launcher dispatch,
  diagnostics redaction, manifest integrity and terminal fallback tests.
- Physical validation of the corrected solver path on one RTX 3080 12 GB
  checked exact non-timing golden-graph parity, loopback shares and independent
  proof verification, and VRAM pause/cooling/resume behavior.

## Limitations and not included

- Early Access packages are unsigned. Release qualification remains limited to
  ten-minute live sessions on one RTX 3080 12 GB; long-duration endurance,
  restart/failure drills and other RTX 30/40/50 cards are not fully qualified.
- Native Windows build and package verification are performed, but broad native
  Windows hardware qualification is not complete.
- Automatic tuning, physically qualified multi-GPU mining and additional engines
  are not included.
- The MicroPool mining protocol is plain TCP without TLS; keep it on a network
  you control.
