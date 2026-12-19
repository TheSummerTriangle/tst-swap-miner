<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# MOCHA-003 — STARLIGHT

Starlight is a presentation and usability refinement pass over the frozen RC-001
Mocha console. It does not add mining features, sensors, engines, launchers,
installers, lifecycle authority or hardware control.

- Starting source identity: `9599fbddc0e3a8318c3e62351ddadafa25649aec` (frozen RC-001).
- Presentation branch: `feat/mocha-003-starlight`.
- Starting base: isolated from frozen RC-001; the parallel AUREL-002-R2, D1-R2,
  OBS-005 Zephyr, Constellation C3-R1/R2 and native Windows C4 draft workstreams
  were not merged or modified. Their branch heads remain untouched.
- The final commit identity is the head of the draft presentation PR; the PR
  body records the exact starting and final commit hashes.

## M1 — Routine console output

- Short routine mining lines keep timestamp, GPU index, short GPU name, useful
  graph rate, board power, core temperature and efficiency when available.
- Narrow terminals (32/40 columns) keep the timestamp instead of dropping it,
  stack fields without a dangling separator, and stay within the width.
- Accepted-share and new-job notifications remain off by default with the
  existing `A`/`J` toggles preserved. Rejected, stale, connection, Guardian,
  watchdog and fault events stay visible.
- Single-GPU routine and compact output omits a redundant aggregate row.
- Multi-GPU routine and compact output keeps one line per device plus a compact
  `ALL` aggregate summary. Aggregate efficiency is omitted when any contributing
  rate or power measurement is unavailable.

## M2 — Detailed hardware panel (`G`)

The existing `G` panel is organized into compact, aligned groups using only
existing Observatory fields:

- **Identity** — GPU name, engine, architecture, selected layout, effective
  execution state and Guardian state.
- **Thermals** — core temperature, hotspot, generic memory temperature, VRAM
  junction, thermal delta, thermal margin, hardware limits and throttling.
- **Hardware** — core/memory clocks, fan percentage and individual fan
  speed/RPM/policy when those additive fields are supplied by OBS-005 Zephyr,
  VRAM usage and utilization.
- **Efficiency** — board power, optional instantaneous/driver/session/peak/p95
  details, graphs per joule, board energy, source provenance and energy coverage.

No new sensor poll, clock/fan query or telemetry provider was added. Missing,
unsupported, stale and partial readings are labelled honestly (`N/A (...)`).

## M3 — Panel consistency

`H`/`G`/`E`/`S`/`N`/`T`/`?` share the same 13-column compact label alignment,
Catppuccin Mocha semantic palette, unit formatting, heading rules, footer rules,
missing-value treatment and ASCII/colorless behavior. Terminal background colors
are never forced. Long values are clipped at narrow widths rather than pushing
rules or borders past the terminal width.

## M4 — Setup wizard and diagnostics

- The wizard welcome screen now explains detected GPU and driver compatibility,
  physical qualification state, recommended/selected layout, available mining
  configuration (`SCH1-64K` only; no automatic tuning), Guardian, Observatory
  and optional display-only Aurel telemetry.
- Driver-unavailable, driver-unsupported and compatible-but-physically-unqualified
  states are distinguished in the wizard summary and diagnostics report.
- The wizard discloses that Aurel is optional, display-only, disabled by default
  and not bundled. AUREL-002-R2 authenticated lightweight installation is
  available only with explicit user consent, uses private rootless paths and
  exact network accounting, makes no system changes and leaves NVML/Guardian/
  mining unaffected.
- Windows multi-GPU is explicitly described as experimental and physically
  unqualified; the wizard configures one GPU. Unsupported autotuning is not
  presented as operational.
- Diagnostics adds an explicit `Driver qualification` row separating a compatible
  driver API from unsupported drivers and from physical pairing qualification.
- Setup and diagnostics fields stack at narrow widths and remain redacted,
  actionable and free of credentials.

## M5 — Startup and shutdown presentation

Startup now shows structured fields for version (`Mocha 2.3`), active profile,
engine, selected GPU/layout/architecture, driver compatibility, physical
qualification state, Guardian, Observatory, optional Aurel, pool/worker and
redacted settings. Existing `profile:`, `login=<redacted>` and
`password=<redacted>` tokens are preserved.

Graceful shutdown continues to use authoritative session statistics and now
reports partial board-energy coverage explicitly (`Wh partial` plus
`Coverage N/M GPUs`) instead of fabricating full coverage. Compact shutdown
keeps rate, temperature, efficiency, shares and board energy. GPU board energy
is always labelled separately from unmeasured total-system electricity.

## M6 — Keyboard and terminal behavior

Existing controls and bindings are unchanged: `H G E S N T ?`, `A`, `J`, `V`,
`C`, `P`, `R`, `Q`. Sentinel/Guardian pause authority and mining lifecycle logic
were not modified. JSON output and API contracts are unchanged; `--color always`
with `--output json` still emits no ANSI escapes. Keyboard handling remains
interactive-TTY-only and terminal modes restore on normal exit, `Q`, SIGINT and
SIGTERM.

## M7 — Visual verification

Rendered previews are generated from the CPU-only console harness with synthetic
telemetry and committed for supervisor review:

- [HTML preview (before/after)](previews/mocha-003.html)
- `docs/previews/mocha-003/before/` — representative frozen RC-001 frames
- `docs/previews/mocha-003/after/` — Starlight frames:
  - single, dual, four and eight device routine/shutdown layouts;
  - compact and detailed modes;
  - startup banner and events;
  - all interactive panels at narrow/standard/wide widths;
  - missing sensors, partial energy coverage, thermal pause, worker recovery,
    optional fan telemetry and compatible/unqualified/unsupported states;
  - ANSI and ASCII/colorless (`NO_COLOR`/no-color) variants;
  - terminal widths 32, 40, 60, 80 and 120 columns.

Regenerate with:

```sh
cmake --build build --target tst-console-display-tests
python3 tests/collect_mocha003_previews.py build/tst-console-display-tests \
  docs/previews/mocha-003/after docs/previews/mocha-003/before \
  docs/previews/mocha-003.html
```

`COLUMNS`/terminal-width fallback, `NO_COLOR`, `TERM=dumb`, ASCII fallback,
JSON output and PTY restoration are exercised by the focused CPU tests.

## M8 — Verification

Focused CPU-only Release verification on the final presentation source:

| Check | Result |
| --- | --- |
| Full Linux CPU Release suite (`TST_ENABLE_CUDA=OFF`) | 54/54 passed |
| Console display, width sweep, panels, banner and compact assertions | passed |
| Setup wizard model and PTY flow | passed |
| Diagnostics redaction, export and compatibility rows | passed |
| Keyboard controls, PTY pause/resume, JSON isolation and terminal restore | passed |
| Linux terminal/SSH-like PTY, ASCII fallback and `NO_COLOR=1` auto-color behavior | passed |
| Observatory/telemetry rendering and rendering ABI tests | passed |
| Launcher/config/standalone regression | passed |

No CUDA kernels, solver sources, launcher selection/admission rules, driver
compatibility gates, installer behavior, Guardian policy, Sentinel lifecycle,
autotuning or GPU workloads were changed. No package was rebuilt and no RC-002
designation was made.

Native Windows Release regression and native Windows terminal rendering for the
new presentation source remain required before release publication; the
Linux-hosted Windows-compatible/ASCII previews are not a substitute for that
qualification.

## Convergence requirements

The parallel workstreams remain preserved and must converge after supervisor
review:

- **AUREL-002-R2 (#53)** owns the authenticated lightweight installer and its
  acquisition disclosure; Starlight's wizard text intentionally states only the
  current non-bundled boundary and does not modify installer behavior/security.
- **D1-R2 (#54)** owns the full capability/admission compatibility matrix;
  Starlight's concise startup/setup/diagnostics qualification wording should be
  reconciled with those helpers at convergence.
- **OBS-005 Zephyr (#55)** owns native fan telemetry fields. The `G` panel and
  preview harness already render optional additive fan fields when present, but
  no fan sensor query was added here.
- **C3-R1/R2 (#56/#57)** and **native Windows C4 (#58)** own multi-GPU
  production supervision; Starlight keeps the single-GPU base and explicit
  experimental/unqualified Windows multi-GPU policy.
- Native Windows CPU-only console rendering and Release regression on the reference host or
  another authorized Windows host remain required; no physical GPU
  qualification claim is made by this presentation pass.

FASTEST · DEPENDABLE · TRANSPARENT · ACCESSIBLE · EFFICIENT
