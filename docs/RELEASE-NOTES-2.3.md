<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# TST Swap Miner 2.3 Early Access release notes — Revision 6

**Official Community Beta — Revision 6** of TST Swap Miner (`v2.3.0-early-access-r6`): open-source, zero-developer-fee Swap (XWP) mining on NVIDIA GPUs. This is an unsigned community beta for testers. It is **not** a final stable release and not a universal hardware qualification.

### Downloads

- **[Linux x86_64](https://github.com/TheSummerTriangle/tst-swap-miner/releases/download/v2.3.0-early-access-r6/tst-swap-miner-linux-x86_64.tar.zst)** — glibc 2.35 or newer
- **[Windows x64](https://github.com/TheSummerTriangle/tst-swap-miner/releases/download/v2.3.0-early-access-r6/tst-swap-miner-win64.zip)**
- [Checksums](https://github.com/TheSummerTriangle/tst-swap-miner/releases/download/v2.3.0-early-access-r6/SHA256SUMS) · [Corresponding source](https://github.com/TheSummerTriangle/tst-swap-miner/releases/download/v2.3.0-early-access-r6/tst-miner-corresponding-source.tar.zst)

### Changes since Revision 4

- **Automatic mining recovery.** The miner waits through a pool-side mining pause and resumes, retries with bounded backoff, fails over between pools and keeps the watchdog informed while it has no work, so only a hung worker is restarted.
- **Solver and watchdog reliability.** Eight consecutive graph faults, or sustained degradation that job churn or an operating limit does not explain, end the worker. The supervisor reinitializes the solver at most twice, then stops with exit code 7. A failure that arrives as the solver pipeline finishes is now reported as that failure instead of a generic exit. Stopping during a fallback solve exits cleanly.
- **Settings migration.** The one-time copy of a legacy `tst-miner` folder is published atomically and never overwrites an existing folder.
- **Mocha console.** The unified dashboard and console presentation.

### Supported hardware and drivers

- NVIDIA only, official driver R580 series or newer. No CUDA toolkit needed. AMD and mixed-vendor systems are not supported.
- Physical results exist for one card, the RTX 3080 12 GB. Physical 8 GB cards, other RTX 30-series cards, RTX 40 and 50 series, and multi-GPU are **not** qualified; building for a card is not qualification.
- **Automatic VRAM junction protection (95 °C) covers only the RTX 3080 12 GB (device `0x220A`) on Windows driver `621.01` or conventional Linux driver `620.70.10`.** With any other card or driver the junction reading is display-only or unavailable and Guardian is not armed automatically. Set your own limits and watch temperatures.

### Testing status

- **Maintainer-reported:** both final Revision 6 packages mined on one RTX 3080 12 GB test system under Linux and under Windows, and went idle and recovered automatically. No independent receipt of those runs is published.
- Package checks: release verification and smoke test passed on both platforms; the GPU code is byte-identical to the Revision 5 community beta build.
- **Endurance is still open.** A persistent solver fallback once held a miner near 1 graph per second for hours. The probable cause was fixed in Revision 3 and checked by fault injection, but the endurance run that closes this item has not been done.
- The README inside each package says no binary had completed GPU qualification or endurance **when it was packaged**.

### Source

Packages were built from development commit `9503113982b30f55c80c575f79807e3788558e11`. The corresponding source archive is a public export of that revision: every source file compiled into the shipped executables is byte-identical; internal notes, research material and infrastructure identifiers are removed. The `manifest.json` inside the packages records the development commit.

### Feedback

Please report problems and results at [Issues](https://github.com/TheSummerTriangle/tst-swap-miner/issues). Include GPU model, driver version, operating system and the output of `--diagnostics`. Do not post wallet secrets.

---

## Earlier revisions

Mocha 2.3 is a usability and first-run reliability release on top of the Mocha
2.2 console and standalone-launcher integration. **Revision 4**
(`v2.3.0-early-access-r4`) packages the unified Mocha dashboard and console
presentation with its independent audit-remediation fixes on top of Revision 3's
reliability corrections. It is an unsigned Early Access preview, not
production-ready.

### What changed in Revision 4 (`TST-UI-001`)

- **Unified Mocha dashboard and console presentation.** The Overview (`H`)
  renders the same shared two-column dashboard as periodic summaries and
  shutdown output, with compact and detailed modes, multi-GPU per-device blocks
  preserving state, Guardian state/reason, temperatures, fan, shares, rates,
  graphs, efficiency, power and energy. Guardian threshold/hysteresis-aware
  temperature coloring uses the effective console policy; unavailable sensors
  remain explicit yellow `N/A`. Shared semantic Mocha colors, Help labels
  (`Overview`, `Accepted shares`, `New jobs`, `Verbosity`, `Display`) and
  notification feedback are unified. JSON/ANSI/ASCII fallbacks, keyboard
  controls and preferences are preserved.
- **Independent audit remediation.** `pool_display.cpp` is linked into the
  telemetry and Aurel test targets; per-device Energy is reported in Wh
  (`joules / 3600`); the constellation session EXIT parser matches the shared
  layout; aggregate Core range uses the Guardian core limit; exit failure
  reasons distinguish lost/reconnect/timeout faults; JSON overviews no longer
  present an average as the current rate and report unknown uptime as `N/A`;
  Overview endpoint/worker context is honored; `CONSOLE.md` documents the `H`
  Overview. Regression tests cover each finding, and the build-input inventory
  was refreshed.
- **Retained Revision 3 reliability fixes.** Epoch-telemetry hardening and
  stale-job-generation rejection (`MINER-REL-004R1`), qualified VRAM authority
  reporting and automatic protection states (`MINER-THERMAL-001R1`), SeedA fault
  reset, bounded solver recovery and Guardian VRAM protection
  (`MINER-REL-003`).
- **Known non-blocking test exception.** The `setup-wizard-aurel` test fails
  identically on the Revision 3 base and Revision 4 head due to an outdated
  fixture, not an identified production defect. It is documented in
  `docs/receipts/tst-ui-001r3/PRE-EXISTING-ISSUES.md`; Guardian and its tests
  were not changed, and the exception is accepted for Early Access.
- **Deferred cosmetic item.** The miner uptime text color/readability
  improvement is deferred to the first post-1.0 update.

### What changed in Revision 3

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

### Highlights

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

### Quality

- 65 of 66 CPU tests pass on the Revision 4 candidate; the only failure is the
  documented pre-existing `setup-wizard-aurel` fixture exception above.
  Regression coverage includes the shared dashboard, multi-GPU attribution,
  Guardian-aware coloring, energy conversion, constellation EXIT layout, failure
  needles, `N/A` uptime, endpoint/worker context, launcher dispatch, diagnostics
  redaction, manifest integrity and terminal fallback checks.
- Package verification passed 9,453 combined checks (9,341 Linux, 9,266 native
  Windows), including corresponding-source, feature-marker and CUDA identity
  checks.
- Packaged binaries carry the required Revision 2/3 reliability markers on both
  Linux and Windows and preserve the qualified CUDA SASS/PTX identities.

### Live smoke observation (2026-12-24)

A 5-cycle live smoke ran for 335 s on one Windows RTX 3080 12 GB miner paired
with the upgraded reference MicroPool:

- 128 shares accepted by both miner and pool, 0 rejected and 0 stale; 14 pool
  blocks confirmed; miner 4,614 graphs completed at 13.724 g/s.
- Guardian remained armed with the GPU power limit unchanged; configuration,
  database integrity and live service processes were preserved.
- Two pre-smoke transport errors from aborted clean-start attempts occurred
  before the smoke session and remained constant across all five cycles.

This is a short smoke and deployment check, not an endurance or production
qualification. The tested production source is the UI-001R3 revision; the
subsequent MicroPool test-only Windows assertion change does not alter miner
binaries.

### 24-hour live observation (2026-12-22)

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
  qualify the final Revision 3 or later binaries, close seven-day endurance, or
  replace restart/failure/power-loss drills and other-card qualification.

### Limitations and not included

- Early Access packages are unsigned. Qualification remains limited to the
  existing ten-minute live sessions on one RTX 3080 12 GB, the scoped 24-hour
  observation on the `MINER-REL-003` candidate and the 5-cycle live smoke on the
  UI-001 candidate; long-duration qualification of the final Revision 4
  binaries, restart/failure drills and other RTX 30/40/50 cards are not fully
  qualified.
- Native Windows build and package verification are performed, but broad native
  Windows hardware qualification is not complete.
- Automatic tuning, physically qualified multi-GPU mining and additional engines
  are not included.
- The MicroPool mining protocol is plain TCP without TLS; keep it on a network
  you control.
