<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# TST-UI-001R1 — Secondary-panel refinement receipt

## Scope

Owner-approved follow-up to TST-UI-001 on the existing draft branches:

- Miner normal compact **Energy** panel redesigned as a balanced
  `Session Energy` / `GPU N · <name>` view with no repeated identical
  single-GPU device energy; detailed telemetry retained in detailed mode.
- MicroPool normal compact **Network** panel balanced to three rows per column
  (`Node`: Status, Height, RPC latency; `Network`: Difficulty, Network rate,
  Time to find) with documented semantic colors and RPC-latency thresholds.
- Secondary-panel review across both products, including compact Miner `H`
  removal of developer-only fields (retained in detailed mode), detailed
  Network avoiding duplicate healthy height rows, and preservation of warnings,
  safety conditions, navigation, help, startup, events and shutdown behavior.
- Shared design specification updated:
  [`docs/TST-UI-001-MOCHA-DESIGN.md`](../../TST-UI-001-MOCHA-DESIGN.md)
  (section 11).
- Small consolidated screenshot gallery:
  [`docs/TST-UI-001R1-GALLERY.md`](../../TST-UI-001R1-GALLERY.md).

## Source identities

| Product | Base R0 commit | R0 implementation branch | R1 work |
|---|---|---|---|
| TST Swap Miner R3 | `c530146b18d4c41137c8306396cdd2ef61981d57` (`v2.3.0-early-access-r3`) | `console/tst-ui-001` @ `f35c58bc5f6ba8c7f36f2e98882ca12e81ae434e` | R1 commit on existing branch/PR #13 |
| TST Swap MicroPool R4 | `7fa49340179cf984fc51873bad5e9d64f09164f1` (`origin/main`) | `console/tst-ui-001` @ `8107f9be20e6a14f4c257bfa112c1b8c0d8ec49c` | R1 commit on existing branch/PR #61 |

Exact R1 head commits are recorded in the updated draft PRs.

## Environment and verification

Polaris Linux x86_64, Ubuntu 26.04.1 LTS, g++ 15.2.0, CMake 4.2.3, isolated
Release builds in `/tmp/opencode/build-ui-miner` and
`/tmp/opencode/build-ui-micropool`.

- MicroPool:
  - `mp-console-tests`: **1216 checks passed** (new compact Network balance,
    latency threshold colors, missing/invalid telemetry N/A, status/lag colors,
    existing overview/events/effect/height tests).
  - `mp-console-cli`: **53 checks passed**.
- Miner:
  - `tst-console-display-tests`: **PASS: 65442 console display, panel and
    formatting assertions** (compact Energy single/multi, identical-energy
    omission, differing device energy, partial/missing state, detailed
    telemetry retained, semantic colors, compact H trim, existing panels).
  - `presentation-regression`: **PASS** (141 assertions).
  - `pool-display-cli`: **PASS**.
  - `telemetry-native-abi`, `telemetry-missing-runtime`, `telemetry-nvml-runtime`:
    **3/3 passed**.
- R1 gallery validation:
  - 12 consolidated PNG composites at 80/100/120 columns plus raw ANSI/text
    pane captures, captured with identical xterm settings (`DejaVu Sans Mono`
    11, `#1e1e2e` background, `#cdd6f4` foreground, truecolor, Unicode, hidden
    cursor).
  - All raw pane text width-checked at 80/100/120; images visually inspected
    for clipping, duplicate fields, alignment and color feedback.
  - Miner panel captures come from the built CPU-only console preview
    executable with synthetic fixture telemetry; MicroPool captures come from
    the built `mp-micropool-console` with isolated snapshots. None is a live
    measurement.

Capture command:

```sh
python3 docs/receipts/tst-ui-001r1/capture_r1_gallery.py \
  --miner-preview /tmp/opencode/build-ui-miner/tst-console-display-tests \
  --mp-console /tmp/opencode/build-ui-micropool/mp-micropool-console \
  --mp-source /tmp/opencode/tst-ui-001-micropool \
  --out docs/receipts/tst-ui-001r1 \
  --widths 80,100,120
```

## Operational behavior confirmation

Presentation-only changes. No mining, consensus, proof validation, persistence,
submission/reconciliation scheduling, protocol, Guardian, recovery, telemetry
calculation or daemon synchronization/authority logic changed. Height, effort
and latency colors are presentation-only derivations with documented display
thresholds. No Beta folder, release package, live service, Atlas/Polaris
process or ongoing 48-hour MicroPool endurance installation was modified,
restarted, paused or interrupted.

## Remaining limitations

- Miner Energy panel gallery values are synthetic fixture values, not hardware
  measurements.
- Native Windows qualification, release distribution rebuild, deployment and
  live/endurance interruption remain out of scope and **NOT RUN**.
- **Owner visual acceptance for R1 remains pending.**
