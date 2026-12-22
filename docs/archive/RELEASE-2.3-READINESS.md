<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Mocha 2.3 release readiness checklist

> **Archived.** This checklist records the state on 2026-12-14. For the current release see the [release notes](../RELEASE-NOTES-2.3.md).

Updated 2026-12-14. Release preparation only; not a public announcement or tag.

## Completed

- [x] Implemented `./tst-miner --setup` as a keyboard-driven first-run wizard
  using the shared Mocha renderer.
- [x] Added driverless GPU/driver discovery, recommended memory layout, primary
  and backup pools, login, optional worker credential, Guardian, Observatory,
  persistent statistics/electricity and console preferences.
- [x] Added back/cancel/retry navigation, inline validation, context help and
  advanced defaults.
- [x] Preserved existing named profiles and added explicit collision gates;
  writes are atomic and never silently replace a profile.
- [x] Added optional, explicitly authorized, three-second-bounded TCP
  reachability checking with no login, job request or share submission.
- [x] Implemented `./tst-miner --diagnostics` with identity, hardware, engines,
  layouts, configuration, runtime, Guardian sensor, Observatory/statistics and
  package-integrity checks plus recommendations.
- [x] Added `--diagnostics-export PATH` for a redacted structured JSON file with
  a printed preview.
- [x] Redacted wallet/login, worker credentials, endpoints, GPU UUIDs, personal
  paths, hostname, username and environment values.
- [x] Routed both commands through the Linux and Windows launchers; updated help,
  version (`2.3.0-early-access`) and package README sources.
- [x] Preserved ANSI, ASCII, colorless and narrow-terminal behavior; added
  rendered 40/60/80-column previews for error, cancellation and success states.
- [x] Combined CPU suite: **42/42 passed** (`TST_ENABLE_CUDA=OFF`, Release).
- [x] Qualified CUDA kernels, solver binaries and images unchanged.
- [x] Live the reference host Mocha 2.1 session observed read-only; not stopped, paused,
  restarted, reconfigured or redeployed.
- [x] CPU receipt recorded:
  `docs/receipts/2026-12-14-mocha-2.3/README.md`.

## Required before public release

- [ ] Native Windows build of `tst-cli.exe` including setup/diagnostics, ZIP
  packaging and native terminal/keyboard fallback qualification.
- [ ] Fresh reproducible 2.3 Linux and Windows packages with published SHA-256
  manifests and corresponding source.
- [ ] Final license/NOTICE and privacy review of the diagnostics export.
- [ ] Endurance/live evidence for the eventual public candidate.
- [ ] Decide whether/when to deploy a 2.3 package to the reference host.
- [ ] Final version/tag and public distribution decision.
- [ ] Revise the pre-release notices when the first public release is published:
  the README status note, the INSTALLATION notice and the "has not been published"
  requirement in `docs/showcase-001/check_showcase.py`; point the Download links at the
  Releases page and release assets; replace `docs/assets/showcase/console.png` with a render from the
  publicly released runtime; refresh the TST Swap MicroPool Early Access note in the README
  and `docs/MICROPOOL.md` if that product's status has changed. Rehash the build-input
  inventory in the same change.
- [ ] Review/merge the dependency PRs and this integration branch in the decided
  order; do not self-merge.
- [ ] Include **both** mandatory corrections in the next public release source
  before rebuilding packages: MINER-REL-004R1 (draft PR #9: epoch telemetry and
  candidate rejection hardening) and MINER-THERMAL-001R1 (qualified VRAM
  protection authority, Constellation VRAM protection reporting and WSL2
  driver-stack detection). Rebase/merge both onto the release base as required,
  rebuild packages, and regenerate release provenance/source archives from the
  merged commit.
- [ ] Packaging gate: `tools/verify-release-features.py` (run by
  `tools/build-release.sh`/`.ps1`) requires each mandatory correction's markers
  in `tst-cli`, `tst-miner-12g` and `tst-miner-8g` and fails naming any missing
  correction or binary; `release-feature-markers` (CTest) guards the gate itself.
  MINER-RELEASE-AUDIT-002 (2026-12-21) findings and closure are tracked on PRs
  #9 and #10.

## Historical and provenance items retained

- The 2.2 Linux package `tst-miner-linux-x86_64-mocha22.tar.zst`
  (`730f6a9e...`) remains the last built package and was not deployed.
- Historical Windows and Linux lookalike package identities remain documented
  provenance items; use byte-matching receipts only.
- Automatic tuning, RTX 40/50 production qualification, additional engines and
  multi-GPU orchestration remain separate efforts.
