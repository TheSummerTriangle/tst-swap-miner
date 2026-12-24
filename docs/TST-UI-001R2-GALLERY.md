<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# TST-UI-001R2 — H/Overview compact and detailed gallery

Small, direct gallery for R2 interaction-consistency review. Images are genuine
terminal renders from built local executables with isolated synthetic snapshots
under identical xterm settings (`DejaVu Sans Mono` 11, `#1e1e2e`, `#cdd6f4`,
truecolor, Unicode, hidden cursor) at 80, 100 and 120 columns. They are display
previews, not hardware measurements.

Shared design contract: [TST-UI-001-MOCHA-DESIGN.md](TST-UI-001-MOCHA-DESIGN.md)
(section 12). Raw captures, capture script, checksums and verification:
[`receipts/tst-ui-001r2/README.md`](receipts/tst-ui-001r2/README.md).

H/Overview is byte-identical to the periodic dashboard in compact and detailed
modes at 80/100/120 columns in both products; the parity assertions are in the
affected console test suites.

## 80 columns

### Miner and MicroPool Overview · compact vs detailed — 80 columns

![Miner and MicroPool Overview compact vs detailed — 80 columns](receipts/tst-ui-001r2/overview-compact-detailed-80.png)

## 100 columns

### Miner and MicroPool Overview · compact vs detailed — 100 columns

![Miner and MicroPool Overview compact vs detailed — 100 columns](receipts/tst-ui-001r2/overview-compact-detailed-100.png)

## 120 columns

### Miner and MicroPool Overview · compact vs detailed — 120 columns

![Miner and MicroPool Overview compact vs detailed — 120 columns](receipts/tst-ui-001r2/overview-compact-detailed-120.png)
