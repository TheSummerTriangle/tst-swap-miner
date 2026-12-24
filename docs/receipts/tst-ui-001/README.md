<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# TST-UI-001 — Unified Mocha design receipt

## Scope

Coordinated presentation-only refinement of **TST Swap Miner** and **TST Swap
MicroPool**. The shared design contract is
[`docs/TST-UI-001-MOCHA-DESIGN.md`](../../TST-UI-001-MOCHA-DESIGN.md) and the
side-by-side rendered gallery is
[`docs/TST-UI-001-SCREENSHOTS.md`](../../TST-UI-001-SCREENSHOTS.md).

No solver algorithm, mining protocol, consensus or proof validation, daemon
synchronization predicate, submission/reconciliation scheduling, persistence or
database schema, Guardian safety policy or recovery logic was modified.

## Source identities

| Product | Base source identity | Development branch |
|---|---|---|
| TST Swap Miner R3 | `c530146b18d4c41137c8306396cdd2ef61981d57` (`v2.3.0-early-access-r3`, `origin/main`; R3 release build source `3fe71ce41f4cc17979a42df391e7e1c63266e74f`) | `console/tst-ui-001` |
| TST Swap MicroPool R4 | `7fa49340179cf984fc51873bad5e9d64f09164f1` (`origin/main`; R4 code build source `3eb0f996c886c2d9019a292e463e8d79d47ccd01`) | `console/tst-ui-001` |

Exact implementation head commits are recorded in the two draft PRs.

## Environment

- Host: Polaris Linux x86_64, Ubuntu 26.04.1 LTS
- Compiler: g++ 15.2.0
- CMake: 4.2.3
- Python: 3.14.4 (gallery capture)
- Builds: isolated `/tmp/opencode/build-ui-miner` and
  `/tmp/opencode/build-ui-micropool` Release builds. No release distribution,
  deployment, Beta folder, Atlas process or endurance session was touched.

## Verification results

Directly affected targets built and tested:

- MicroPool:
  - `mp-console-tests`: **1193 checks passed** (including new seven-row overview
    balance, independent effort colors and boundaries, height synchronization
    thresholds and `target_height=0`, BLOCK prefix/column alignment, hash cap,
    retry and millisecond ages, ANSI spans, 80/100/120 widths).
  - `mp-console-cli`: **53 checks passed**.
  - Focused CTest `mp-console` + `mp-console-cli`: **2/2 passed**.
- Miner:
  - `tst-console-display-tests`: **PASS: 65487 console display, panel and
    formatting assertions** (structured dashboard geometry, periodic/EXIT state,
    multi-GPU per-device blocks, Guardian/telemetry reporting, temperature
    threshold colors, new focused assertions and existing panel/routine tests).
  - `tst-pool-display-tests` presentation regression:
    **PASS: 141 presentation, notification, protocol-logging and Attribution
    regression assertions**.
  - `pool-display-cli`: **PASS**.
  - `telemetry-native-abi`, `telemetry-missing-runtime`, `telemetry-nvml-runtime`:
    **3/3 passed**.
  - `observatory-api` and `keyboard-pty`: passed in the combined focused run
    before the final test-only wording adjustment.
- Gallery validation:
  - Captured from both built console paths with the same xterm settings
    (`DejaVu Sans Mono` 11, background `#1e1e2e`, foreground `#cdd6f4`,
    truecolor ANSI, Unicode, cursor hidden during capture).
  - All 60 raw plain-text pane captures at 80/100/120 columns fit their requested
    width (no line wider than 80/100/120).
  - 24 composite PNGs inspected visually for clipping, excessive padding,
    mismatched columns, duplicate wording and color contrast; no black cursor
    artifacts remain.

## Gallery and raw captures

- `gallery/*.png`: 24 side-by-side / multi-state screenshots covering 80, 100
  and 120 columns:
  - startup, periodic dashboards, healthy mining events
  - block effort below 100%, 100–200% and above 200%
  - synchronized, slightly-behind, substantially-behind and unknown-distance
    height states
  - genuine warnings and unavailable telemetry
  - miner single-GPU and representative multi-GPU layouts
  - graceful shutdown
- `raw/<width>/*.ansi` and `*.txt`: raw terminal captures and plain-text
  equivalents for each pane.
- `capture_gallery.py`: reproducible isolated capture script. It uses local
  built binaries, compiled fake CUDA driver, fake NVML fixture, loopback mock
  pool and synthetic snapshot fixtures only. It never contacts a live service,
  daemon, miner, MicroPool instance, wallet or GPU.
- `gallery/SHA256SUMS` and root `SHA256SUMS`: integrity manifests.

Capture command used (paths relative to the isolated build roots):

```sh
python3 docs/receipts/tst-ui-001/capture_gallery.py \
  --miner-ship /tmp/opencode/build-ui-miner/tst-pool-display-tests \
  --miner-multi /tmp/opencode/build-ui-miner/tst-constellation-session-runner \
  --miner-worker /tmp/opencode/build-ui-miner/tst-constellation-mock-worker \
  --miner-build /tmp/opencode/build-ui-miner \
  --miner-source /tmp/opencode/tst-ui-001-miner \
  --mp-console /tmp/opencode/build-ui-micropool/mp-micropool-console \
  --mp-server /tmp/opencode/build-ui-micropool/mp-micropool-server \
  --mp-source /tmp/opencode/tst-ui-001-micropool \
  --out docs/receipts/tst-ui-001 \
  --widths 80,100,120
```

The captures are synthetic fixture renders, not measurements from a GPU,
wallet, daemon, pool, or network. The stop-snapshot capture uses an isolated
mock `mp-micropool-server` instance on an ephemeral loopback port; no running
Production/Live/Beta installation was started, stopped, signaled or changed.

## Operational behavior confirmation

- Presentation-only changes; no operational behavior changed.
- Miner Guardian thresholds/hysteresis are copied into the existing console
  startup display model only to color readings by the applicable configured
  policy; Guardian safety policy is untouched.
- MicroPool height colors are derived from the existing authoritative
  `daemon.synchronized`/freshness/height fields; synchronization admission,
  chain authority and block validation are untouched.
- MicroPool effort colors are presentation-only; effort calculations and round
  tracking are untouched.
- Existing navigation keys, preferences, window titles, JSON output, shutdown
  help, pending-yellow/genuine-red semantics, launcher suppression, logo-first
  startup and compact panels are preserved.
- Existing running MicroPool endurance installation (`/home/gc/Projects/tst-swap-micropool-0.1.0-live`,
  PID 159135/172806 at inspection) was not interrupted or modified. Atlas and
  Polaris endurance work were not disturbed.

## Owner visual acceptance

**Pending.** This receipt records the implementation and automated checks;
supervisor/owner visual acceptance remains required before merge.
