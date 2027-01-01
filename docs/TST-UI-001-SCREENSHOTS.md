<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# TST-UI-001 — Side-by-side screenshot gallery

Genuine terminal output captured from both built console executables under the
same terminal settings: `xterm`, `DejaVu Sans Mono` 11, background `#1e1e2e`,
foreground `#cdd6f4`, truecolor ANSI SGR, Unicode mode, cursor hidden during
capture. Widths are exactly 80, 100 and 120 columns.

All runs used isolated fixtures: synthetic CUDA/NVML drivers, loopback mock
pool services, local snapshots and a mock ephemeral-port MicroPool server. No
live service, daemon, miner, wallet, GPU, <redacted-host> process or endurance
installation was contacted. Values are illustrative synthetic fixture data, not
measurements.

Shared design contract: [TST-UI-001-MOCHA-DESIGN.md](TST-UI-001-MOCHA-DESIGN.md).
Raw ANSI/plain captures, the capture script and checksums are in
[`receipts/tst-ui-001/`](receipts/tst-ui-001/README.md).


## 80 columns

### Side-by-side startup

![Side-by-side startup — 80 columns](receipts/tst-ui-001/gallery/startup-80.png)

### Side-by-side periodic dashboards

![Side-by-side periodic dashboards — 80 columns](receipts/tst-ui-001/gallery/periodic-dashboard-80.png)

### Healthy mining events

![Healthy mining events — 80 columns](receipts/tst-ui-001/gallery/events-80.png)

### MicroPool block effort colors (<100%, 100–200%, >200%)

![MicroPool block effort colors (<100%, 100–200%, >200%) — 80 columns](receipts/tst-ui-001/gallery/block-effort-80.png)

### MicroPool block-height synchronization states

![MicroPool block-height synchronization states — 80 columns](receipts/tst-ui-001/gallery/sync-states-80.png)

### Genuine warnings and unavailable telemetry

![Genuine warnings and unavailable telemetry — 80 columns](receipts/tst-ui-001/gallery/warnings-unavailable-80.png)

### Miner single-GPU and representative multi-GPU layouts

![Miner single-GPU and representative multi-GPU layouts — 80 columns](receipts/tst-ui-001/gallery/miner-single-multi-80.png)

### Graceful shutdown

![Graceful shutdown — 80 columns](receipts/tst-ui-001/gallery/graceful-shutdown-80.png)

## 100 columns

### Side-by-side startup

![Side-by-side startup — 100 columns](receipts/tst-ui-001/gallery/startup-100.png)

### Side-by-side periodic dashboards

![Side-by-side periodic dashboards — 100 columns](receipts/tst-ui-001/gallery/periodic-dashboard-100.png)

### Healthy mining events

![Healthy mining events — 100 columns](receipts/tst-ui-001/gallery/events-100.png)

### MicroPool block effort colors (<100%, 100–200%, >200%)

![MicroPool block effort colors (<100%, 100–200%, >200%) — 100 columns](receipts/tst-ui-001/gallery/block-effort-100.png)

### MicroPool block-height synchronization states

![MicroPool block-height synchronization states — 100 columns](receipts/tst-ui-001/gallery/sync-states-100.png)

### Genuine warnings and unavailable telemetry

![Genuine warnings and unavailable telemetry — 100 columns](receipts/tst-ui-001/gallery/warnings-unavailable-100.png)

### Miner single-GPU and representative multi-GPU layouts

![Miner single-GPU and representative multi-GPU layouts — 100 columns](receipts/tst-ui-001/gallery/miner-single-multi-100.png)

### Graceful shutdown

![Graceful shutdown — 100 columns](receipts/tst-ui-001/gallery/graceful-shutdown-100.png)

## 120 columns

### Side-by-side startup

![Side-by-side startup — 120 columns](receipts/tst-ui-001/gallery/startup-120.png)

### Side-by-side periodic dashboards

![Side-by-side periodic dashboards — 120 columns](receipts/tst-ui-001/gallery/periodic-dashboard-120.png)

### Healthy mining events

![Healthy mining events — 120 columns](receipts/tst-ui-001/gallery/events-120.png)

### MicroPool block effort colors (<100%, 100–200%, >200%)

![MicroPool block effort colors (<100%, 100–200%, >200%) — 120 columns](receipts/tst-ui-001/gallery/block-effort-120.png)

### MicroPool block-height synchronization states

![MicroPool block-height synchronization states — 120 columns](receipts/tst-ui-001/gallery/sync-states-120.png)

### Genuine warnings and unavailable telemetry

![Genuine warnings and unavailable telemetry — 120 columns](receipts/tst-ui-001/gallery/warnings-unavailable-120.png)

### Miner single-GPU and representative multi-GPU layouts

![Miner single-GPU and representative multi-GPU layouts — 120 columns](receipts/tst-ui-001/gallery/miner-single-multi-120.png)

### Graceful shutdown

![Graceful shutdown — 120 columns](receipts/tst-ui-001/gallery/graceful-shutdown-120.png)
