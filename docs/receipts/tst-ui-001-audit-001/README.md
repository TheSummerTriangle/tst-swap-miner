<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# TST-UI-001-AUDIT-001 — Independent audit receipt (pre-remediation)

Independent review of the complete TST-UI-001 through R2 changes against the
shared design specification
([`docs/TST-UI-001-MOCHA-DESIGN.md`](../../TST-UI-001-MOCHA-DESIGN.md)).
This receipt is preserved **unchanged by the remediation** and records the state
that was audited. The remediation is TST-UI-001R3
([`../tst-ui-001r3/README.md`](../tst-ui-001r3/README.md)).

| Product | PR | Audited head | Verdict |
|---|---|---|---|
| TST Swap Miner | `TheSummerTriangle/tst-swap-miner#13` | `ec17d74f095bbe344aaf48fac382787d3c8fcb0a` | **CHANGES REQUIRED** |
| TST Swap MicroPool | `TheSummerTriangle/tst-micropool#61` | `6faba29bd3851666ad9f2667e9ab4aa7701526d7` | **CHANGES REQUIRED** (minor) |

Auditor: `claude/ui001-audit`. Date: 2026-12-24. Platform: Linux x86_64,
g++ 15.2.0, CMake 4.2.3, Ninja, Release, CUDA off. Fresh clones in separate
directories, builds at nice 19, only the targets needed by the audited tests;
the live endurance session (`swapd`, `mp-micropool-server`) was not touched.
Audit only: no fixes, merges, publishes or deployments were performed.

## Findings

### High

- **H-1 (miner) — default build does not link.** `tst-telemetry-tests` and
  `tst-aurel-tests` compile `console_panels.cpp` without `pool_display.cpp`.
  R2 added `render_dashboard` / `snapshot_from_telemetry_json` calls to
  `console_panels.cpp` (`case 'H'`), so both targets fail with undefined
  references. `CMakeLists.txt` was not changed; the base commit `c530146` had
  no such references. Blocks `telemetry-native-abi`, `telemetry-missing-runtime`,
  `telemetry-nvml-runtime`, `aurel-thermal-provider`; a plain `cmake --build`
  fails. With the object linked by hand the telemetry assertions pass (3,697).
  Evidence: `raw/miner_build_link_failure.txt`.
- **H-2 (miner) — multi-GPU per-device Energy overstated 3,600×.**
  `device_energy_line` printed `board.joules` as Wh; the aggregate divided by
  3600. `--preview multi-summary 100`: aggregate `2.66 Wh`, per device
  `4779.30 Wh`. Probe: 3600 J → `3600.00 Wh` (expected `1.00 Wh`). The compact
  `E` panel was correct. Gallery fixtures used 0 J and no test asserted device
  energy. Evidence: `raw/miner_preview_multi_summary_100.txt`,
  `raw/miner_probe_100_prefix.txt`.
- **H-3 (miner) — `constellation-session` ctest red.**
  `tests/check_constellation_session.py:410` still parsed the pre-UI-001 EXIT
  text (`N graphs … x g/s avg` after the last `EXIT`).

### Medium

- **M-1 (MicroPool) — no digit grouping at ≥10,000.** Overview showed
  `1234567`, `12345`, `123456` where spec §5 requires `1,234,567` etc.
- **M-2 (miner) — aggregate multi-GPU `Core` ignores the Guardian core limit.**
  `range_temperature(cores, {})` passed no limits; 85 °C against an 80 °C limit
  rendered neutral while `VRAM` was colored (spec §6.4).

### Low

- **L-1 (MicroPool)** RPC latency exactly 5.000 ms rendered yellow; spec §11.2
  and the code comment say ≤5 ms is healthy. Evidence: `raw/mp_probe_boundaries.txt`.
- **L-2 (miner)** failure-exit heuristic missed `device_lost`, `gpu_lost`,
  `reconnect_limit` (rendered neutral).
- **L-3 (miner)** JSON overview fallback showed the session average as
  `Current rate` when no rolling rate was present, and `00:00:00` for missing
  uptime instead of `N/A`.
- **L-4 (miner)** `render_panel('H')` read `PanelContext::endpoint/worker`,
  which production never populated (`N/A`).
- **L-5 (miner)** `docs/CONSOLE.md` `H` row still described the removed
  performance panel.
- **L-6 (MicroPool)** GCC 15.2 `-Wdangling-pointer` warning at
  `src/console.cpp:1102` (6 translation units), absent at base `7fa4934`.

### Informational / pre-existing (not remediated by R3)

- BLOCK event columns shift by one cell at ≥100 confirmations.
- MicroPool panels exceed the requested width at ≤24 columns and ASCII `B` at
  30 columns — identical at base `7fa4934` and head. Miner panel headers
  exceed 20 columns at width 20 (code unchanged by the branch).
- GCC warning and formatting items are listed in the R3 receipt.

## Reproduced counts at the audited heads

Miner: console-display 75,935; presentation-regression 147; keyboard-pty 37;
keyboard-controls 29; pool-display-cli PASS; (telemetry 3,697 with manual link).
MicroPool: `mp-console-tests` 1,224; `mp-console-cli` 53.
All receipt `SHA256SUMS` of R0/R1/R2 verified; 3,326 captured raw lines within
width. Independent layout sweep: 48,578 lines, widths 20–160, unicode/ASCII.

## Not covered by the audit

PNG galleries were not visually inspected; only ~8 of 66 miner ctests were run;
MicroPool ran the console subset; no Windows, GPU or live-monitor testing.

## Contents

- `probes/` — independent probe sources used (CPU-only, synthetic fixtures).
- `raw/` — raw outputs captured **before** remediation.
- `SHA256SUMS` — hashes of the above.
