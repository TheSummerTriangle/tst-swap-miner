<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# TST Swap Miner 2.3 Early Access release notes — Revision 3

Mocha 2.3 is a usability and first-run reliability release on top of the Mocha
2.2 console and standalone-launcher integration. **Revision 3**
(`v2.3.0-early-access-r3`) packages the reliability corrections and
documentation improvements since Revision 2. It is an unsigned Early Access
preview, not production-ready.

## Downloads

Packages, `SHA256SUMS`, the provenance ZIP and the corresponding source are on the
[release page](https://github.com/TheSummerTriangle/tst-swap-miner/releases/tag/v2.3.0-early-access-r3).
Both platform packages are built from the same verified source revision.

## What changed in Revision 3

- **Epoch telemetry and candidate rejection (`MINER-REL-004R1`).** Worker epoch
  telemetry ignores late-epoch heartbeats, and candidates from a stale job
  generation are rejected before proof verification. The packaged binaries are
  checked for the `heartbeat_late_epoch_ignored` and `stale_job_generation`
  markers.
- **VRAM authority and protection reporting (`MINER-THERMAL-001R1`).**
  Display-only or unqualified memory-junction telemetry is reported explicitly
  and never arms automatic VRAM protection; WSL2 driver stacks are classified
  as `unsupported_wsl2`. Protection state reporting is qualified and checked in
  the packaged binaries.
- **Retained Revision 2 reliability corrections.** SeedA producer-stream fault
  reset and productive-health remediation, bounded automatic solver
  reinitialization with fresh worker and CUDA context, and Guardian VRAM
  protection at a conservative 95 °C default when authoritative telemetry is
  available.
- **Documentation.** The MicroPool node prerequisite, updated MicroPool and
  troubleshooting guidance, resolved pinned-workspace documentation links and
  the current security policy.

## Highlights

- `./tst-swap-miner --setup`: a compact, keyboard-driven first-run wizard
  covering hardware compatibility, pools, wallet/login, worker credential,
  memory layout, Guardian, Observatory, statistics, electricity rate and console
  preferences.
- Atomic schema-v1 saves with named-profile preservation, explicit overwrite
  protection and a final configuration/start-command summary.
- `./tst-swap-miner --diagnostics`: local, redacted health and package-integrity
  report that works without an NVIDIA driver.
- Shared Catppuccin renderer with 40-60 column layouts and ANSI/ASCII/colorless
  fallbacks; launcher dispatch and help updated on Linux and Windows.
- Version `2.3.0-early-access`.

## Quality

- 65/65 CPU tests pass, including SeedA fault-lifecycle, productive-health,
  Guardian automatic VRAM protection, VRAM authority classification, epoch
  telemetry, stale-generation rejection, launcher dispatch, diagnostics
  redaction, manifest integrity and terminal fallback tests.
- Packaged binaries carry the required reliability markers on both Linux and
  Windows and preserve the qualified CUDA SASS/PTX identities.

## 24-hour live observation (2026-12-22)

An owner-confirmed 24-hour live mainnet observation ran on Windows 11 x64 with
one NVIDIA GeForce RTX 3080 12 GB (driver 621.01) against TST Swap MicroPool
`0.1.0-early-access` (source `6a9698c2b4bb`) on a local mainnet node:

- 24.13 h session, 1,196,815 graphs completed (13.78 g/s cumulative average),
  37,489 shares accepted, 0 rejected, 13 remote stale, 0 lost, 0 queue-full.
- The pool confirmed 4,498 blocks with 0 rejected or unknown outcomes and 9
  orphaned; 0 daemon reconnects, timeouts, RPC errors, transport/protocol
  errors or persistence commit errors.
- Two bounded in-process solver retries/fallbacks/recoveries occurred at about
  12.8 h and 18.1 h; each resumed mining. No process restarts or hangs were
  recorded. Measured GPU energy was 5.809 kWh; stop was a graceful Ctrl+C
  (`exit_code` 130).
- Scope: the tested package was the installed `MINER-REL-003` candidate built
  from commit `7d79114800eef4037b7d48a4ce6b2a37888d3a02`, before
  `MINER-REL-004R1` and `MINER-THERMAL-001R1`. This observation does not
  qualify the final Revision 3 binaries, close seven-day endurance, or replace
  restart/failure/power-loss drills and other-card qualification.

## Limitations and not included

- Early Access packages are unsigned. Qualification remains limited to the
  existing ten-minute live sessions on one RTX 3080 12 GB; long-duration
  endurance, restart/failure drills and other RTX 30/40/50 cards are not fully
  qualified.
- Native Windows build and package verification are performed, but broad native
  Windows hardware qualification is not complete.
- Automatic tuning, physically qualified multi-GPU mining and additional engines
  are not included.
- The MicroPool mining protocol is plain TCP without TLS; keep it on a network
  you control.
