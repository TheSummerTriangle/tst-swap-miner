<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Mocha 2.3 release notes (development candidate)

Mocha 2.3 is a usability and first-run reliability release on top of the Mocha
2.2 console and standalone-launcher integration.

## Highlights

- `./tst-miner --setup`: a compact, keyboard-driven first-run wizard covering
  hardware compatibility, pools, wallet/login, worker credential, memory layout,
  Guardian, Observatory, statistics, electricity rate and console preferences.
- Atomic schema-v1 saves with named-profile preservation, explicit overwrite
  protection and a final configuration/start-command summary.
- `./tst-miner --diagnostics`: local, redacted health and package-integrity
  report that works without an NVIDIA driver.
- `--diagnostics-export PATH`: optional redacted JSON export with a preview.
- Shared Catppuccin renderer with 40-60 column layouts and ANSI/ASCII/colorless
  fallbacks for both new surfaces.
- Launcher dispatch and help updated on Linux and Windows source paths.
- Version `2.3.0-dev`.

## Quality

- 42/42 CPU tests pass, including new wizard model/PTY, diagnostics redaction,
  manifest integrity, launcher dispatch and terminal fallback tests.
- No CUDA source, kernel, solver binary, qualified image, tuning path or live
  deployment changed.

## Not included

- No native Windows build/qualification of the new commands.
- No 2.3 package was rebuilt or deployed; the 2.2 package identity is unchanged.
- No automatic tuning, multi-GPU mining or additional engines.
