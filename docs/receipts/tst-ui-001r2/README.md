<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# TST-UI-001R2 — Interaction-consistency receipt

## Scope

R2 follow-up on the existing draft branches:

- TST Swap Miner `H` now opens the shared periodic/shutdown overview dashboard.
  The standalone `performance_panel` and `PERFORMANCE` H presentation were
  removed; `render_panel('H')` parses the Observatory envelope/worker JSON and
  calls the shared `render_dashboard` renderer. Interactive supervised H uses
  the same renderer through the JSON overload of `Display::dashboard(...)`.
- Miner compact overview keeps the R1 dashboard geometry; detailed overview adds
  `Throughput diagnostics`, `Job diagnostics`, and per-device `Utilization`
  when telemetry provides it. Compact mode omits developer-only diagnostics.
- MicroPool `H` remains the same `home_block` renderer as the periodic summary;
  R2 adds byte-for-byte H/periodic parity tests for compact and detailed modes
  at 80, 100 and 120 columns.
- Shared shortcut names/feedback are aligned in both Help panels and interactive
  consoles: `Overview`, `Accepted shares`, `New jobs`, `Verbosity`, `Display`;
  `Display compact` / `Display detailed`; `Accepted shares On/Off`;
  `New jobs On/Off`. Miner Constellation now handles `C` and `V` toggles with
  preference persistence like the single-session path. MicroPool A/J feedback
  now uses the shared `Accepted shares` / `New jobs` wording.
- Shared design specification updated:
  [`docs/TST-UI-001-MOCHA-DESIGN.md`](../../TST-UI-001-MOCHA-DESIGN.md)
  (section 12). R2 gallery:
  [`docs/TST-UI-001R2-GALLERY.md`](../../TST-UI-001R2-GALLERY.md).

## Source identities

| Product | Base R1 commit on existing branch |
|---|---|
| TST Swap Miner R3 | `4b9d0846a3dd3ce15710a3aae4b20e0c92f179d5` (`console/tst-ui-001`, PR #13) |
| TST Swap MicroPool R4 | `3399b1c5d986585309ec17b20663ef560811b8f5` (`console/tst-ui-001`, PR #61) |

R2 commits are recorded in the updated draft PRs; no merge or deployment was
performed.

## Environment and verification

Polaris Linux x86_64, g++ 15.2.0, CMake 4.2.3, isolated Release builds in
`/tmp/opencode/build-ui-miner` and `/tmp/opencode/build-ui-micropool`.

- Miner:
  - `tst-console-display-tests`: **PASS: 75935 console display, panel and
    formatting assertions** (compact/detailed dashboard density, H/periodic
    parity through `Display::dashboard`, shared Help labels, JSON H parser,
    existing panel/event/color coverage).
  - `presentation-regression`: **PASS: 147 assertions** (including
    Constellation A/J/V/C persistence and detailed H dashboard).
  - `keyboard-pty`: **PASS: 37 assertions** (including H overview, lowercase
    `Display detailed` feedback and detailed H diagnostics).
  - `keyboard-controls`: **PASS: 29 assertions**.
  - `pool-display-cli`: **PASS**.
- MicroPool:
  - `mp-console-tests`: **1224 checks passed** (including byte-for-byte
    H/periodic parity in both modes at 80/100/120 and shared Help labels).
  - `mp-console-cli`: **53 checks passed** (including shared A/J feedback,
    detailed/compact C toggle and preference reload).
- R2 gallery validation:
  - 3 consolidated PNG composites at 80/100/120 columns and 12 raw pane
    captures per format (`.ansi`/`.txt`), all inside the repository receipt.
  - Raw pane text width-checked at its target column width; all three composites
    visually inspected for clipping, alignment, density and color feedback.
  - Miner captures come from the built CPU-only console preview executable with
    synthetic fixture telemetry; MicroPool captures come from the built
    `mp-micropool-console` with an isolated snapshot. None is a live measurement.

Capture command:

```sh
python3 docs/receipts/tst-ui-001r2/capture_r2_gallery.py \
  --miner-preview /tmp/opencode/build-ui-miner/tst-console-display-tests \
  --mp-console /tmp/opencode/build-ui-micropool/mp-micropool-console \
  --mp-source /tmp/opencode/tst-ui-001-micropool \
  --out docs/receipts/tst-ui-001r2 \
  --widths 80,100,120
```

## Operational behavior confirmation

Presentation-only changes. No mining, consensus, proof validation, persistence,
submission/reconciliation scheduling, protocol, Guardian, recovery, telemetry
calculation or daemon synchronization/authority logic changed. No Beta folder,
release package, live service, Atlas/Polaris process or ongoing 48-hour
MicroPool endurance installation was modified, restarted, paused or
interrupted.

## Remaining limitations

- Gallery values are synthetic snapshot fixture values, not hardware
  measurements.
- Native Windows qualification, release distribution rebuild, deployment and
  live/endurance interruption remain out of scope and **NOT RUN**.
- **Owner visual acceptance for R2 remains pending.**
