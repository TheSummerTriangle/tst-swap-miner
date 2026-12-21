<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Mocha 2.3 - interactive setup and diagnostics

Mocha 2.3 adds the first-run setup wizard and a local diagnostic summary to the
Mocha console family. Both surfaces reuse the shared Catppuccin renderer, keep
the compact 40-60 column presentation, and never start mining, allocate solver
resources, tune hardware or open a pool connection without an explicit,
bounded user request.

- Source base: `release/mocha-2.1-integration` at `422efe1` (2.2 integration).
- Version: `2.3.0-early-access`.
- CPU suite: **42/42 passed** (`TST_ENABLE_CUDA=OFF`, Release).
- Qualified CUDA images: **unchanged**. No CUDA source, kernel, solver binary or
  build script was modified.

## Public commands

```sh
./tst-miner --setup
./tst-miner --diagnostics
./tst-miner --diagnostics --diagnostics-export diagnostics.json
```

`--setup` is intentionally interactive and requires a terminal. It is routed by
the public launcher to the CPU-only `tst-cli` and works without an NVIDIA
driver. `--diagnostics` also runs without a driver and never starts a session.
`--diagnostics-export` is the dedicated structured-export flag and does not
conflict with `--output`, which remains the console output selector.

## Setup wizard

The wizard guides a new user through:

1. GPU and driver compatibility (eligible/blocked kernel, API and compatibility
   status, separate pending/unqualified physical qualification), with the
   recommended memory layout and actionable block reason.
2. Primary pool endpoint and optional failover endpoint.
3. Public wallet address or pool login (never a private key).
4. Optional worker credential.
5. Automatic or forced 12G/8G memory layout.
6. Opt-in Guardian protection and watchdog recovery.
7. Optional loopback Observatory dashboard.
8. Optional persistent statistics and an electricity rate estimate.
9. Console density and notification preferences.
10. Review, optional bounded TCP reachability check, and save.

Navigation uses arrow keys, `Enter`, `Left` (back), `Esc` (cancel with a
confirmation screen) and `?` for context help. `a` toggles advanced defaults;
advanced mode can edit the Observatory port and the configuration path.
Validation errors are shown inline and the current field is retained for
correction.

### Safety and profile behavior

- Saving is atomic and uses the existing schema-v1 JSON format.
- An existing configuration is never overwritten silently: the review screen
  states that the file will be updated, and a profile-name collision opens an
  explicit replace/new/path/cancel gate.
- Existing named profiles keep their effective behavior when a new profile is
  added. The wizard re-serializes preserved profiles so they remain independent
  of changed defaults.
- Cancelling or pressing `Ctrl+C` leaves existing files untouched.
- The optional connectivity check is authorized per run, uses one TCP
  connection with a 3.5-second total bound (including DNS), sends no protocol bytes and submits no
  shares.
- The final screen prints the configuration location and the exact startup
  command. Mining starts only when the user runs that command. The launcher
  resolves effective configuration/profile/preferences/CLI overrides and the
  shared VRAM admission policy before selecting the 8G or 12G solver.

## Diagnostics

`--diagnostics` prints a human-readable report covering:

- version, build identity, platform and package mode;
- driver availability and measured driver API version, GPU model/index,
  architecture/compute capability, total/free/reserved/usable VRAM,
  multiprocessor count, engine compatibility and shared memory-layout
  eligibility;
- explicit separation of detected capabilities from physical hardware
  qualification;
- implemented engines and available memory layouts;
- configuration validity, profile, pool endpoint count and protection settings;
- runtime components, package manifest and SHA-256 verification;
- NVML/Guardian sensor availability;
- Observatory and persistent-statistics status;
- actionable recommendations.

Package integrity is verified automatically when `manifest.json` is present
beside the tool. Missing files and SHA-256 mismatches fail closed with exit code
1; a driverless host remains exit code 0.

### Privacy

The report and the optional JSON export redact wallet/logins, worker
credentials, pool endpoints, GPU UUIDs, personal filesystem paths, hostname,
username and environment values. The tool never copies wallet files, reads
unrelated files, requires an account, or uploads anything. The export preview is
printed before the user-selected file is written.

## Shared rendering

Setup screens and diagnostics use the same `console_style` primitives as the
running console: Catppuccin Mocha palette, aligned label/value fields, rules,
wrapped values, `NO_COLOR`/`TERM=dumb` support, ASCII fallback for non-UTF-8
locales, and `COLUMNS`/terminal-width adaptation.

Rendered states (welcome, validation error, review, cancel, cancelled, success,
diagnostics at 40/60/80 columns and ASCII/colorless):

- [docs/previews/mocha-2.3.html](previews/mocha-2.3.html)
- `docs/previews/mocha23-*.ansi` and `.txt`

## Validation

| Check | Result |
| --- | --- |
| Combined CPU suite | 42/42 passed |
| Setup model/rendering/profile preservation | 355 assertions |
| Setup wizard PTY (cancel, error, back, save, collision, driverless) | 78 assertions |
| Diagnostics redaction/rendering/SHA-256 | 581 assertions |
| Diagnostics CLI, export and manifest integrity | 35 assertions |
| Launcher help/version/dispatch | 21 assertions; both new commands routed |

Receipt: `docs/receipts/2026-12-14-mocha-2.3/`.

## Package status

No 2.3 release package was rebuilt in the original 2026-12-14 campaign. The
2.3 Early Access package is now built from the release commit for draft release
staging; the Linux 2.2 package identity remains `730f6a9e...` and is untouched.
The qualified solver images are unchanged. No 2.3 package was deployed and the
live session on the reference host remains on Mocha 2.1.

## Reference host continuity

The live `tst-miner-live` session on the reference host was observed read-only with
`tmux capture-pane` throughout. It continued mining on Mocha 2.1 with Guardian
armed and zero rejected shares. No command was sent to the session, and no
configuration, statistic, lease or heartbeat was changed.

## Remaining blockers

- Native Windows build and terminal/keyboard qualification for `--setup` and
  `--diagnostics`.
- A fresh reproducible 2.3 Linux + Windows package build with published hashes (Early Access draft packages built; public publication pending).
- Final corresponding-source, license and release-note review.
- Decision on deploying a later package to the reference host; the current session is
  intentionally untouched.
