<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# OBS-003B native hardware telemetry

This document records the production integration of the audited OBS-003B
telemetry prototype. An independent NVML ABI compatibility layer lives in
`src/cli/nvml_abi.hpp` and is exercised through the existing `BoardMonitor`
backend in `src/cli/pool_telemetry.cpp`. No second telemetry worker or
separate configuration format was added.

## Ownership and data flow

- `BoardMonitor` remains the single polling owner per GPU. It runs one bounded
  jthread, loads NVML dynamically, initializes/shuts down the runtime once per
  process, and publishes immutable `BoardSample` snapshots under a mutex.
- `Feed` consumes those snapshots off the solver/transport threads and extends
  the existing Observatory snapshot/JSON flow. `Feed` passes the authoritative
  session mining state (`pool_state == active` and no exit reason) to
  `BoardMonitor::set_active`; no second activity state machine exists.
  `Guardian` keeps its existing `ThermalGate` behavior and PCI-bound monitor.
- The corrected `EnergyAccounting` helper tracks driver-counter, integrated
  power and unknown intervals separately. Every interval is assigned once, so
  source switching or a counter discontinuity cannot double count energy.
  Counter decreases are treated as discontinuities unless rollover behavior is
  established externally; no magnitude heuristic guesses rollover.
- `observatory::Store` continues to provide the loopback web API. Hardware and
  energy fields are additive v1 fields; existing fields, units, null semantics,
  and history/statistics contracts are preserved.

## Sensor semantics

- `GPU_TEMP` / `GetTemperatureV(GPU)` is core temperature.
- `NVML_TEMPERATURE_GPU_MAX` is maximum current die temperature (display-only
  hotspot; experimental qualification). It is never derived from a threshold or
  an undocumented thermal target.
- `NVML_FI_DEV_MEMORY_TEMP` or `GetThermalSettings` target `MEMORY` is VRAM
  temperature (display-only; experimental qualification).
- Thresholds remain separate from measurements. On Ada and later, documented
  `NVML_FI_DEV_TEMPERATURE_*_TLIMIT` fields are preferred and legacy
  `GetTemperatureThreshold` is the fallback.
- Optional sensors degrade to null values with explicit validity metadata
  (`unsupported`, `missing_symbol`, `invalid`, `version_mismatch`, etc.).

## Power sources and freshness

Advanced wattage monitoring collects independent measurements with explicit
provenance:

- conventional `nvmlDeviceGetPowerUsage` (`power_watts` / `power_usage_w`) with
  `power_usage_semantics` (`driver_averaged_1s` on Ampere except GA100 and
  newer, `instantaneous` on older/GA100, `unknown` when architecture unknown);
- `NVML_FI_DEV_POWER_AVERAGE` (GPU scope 0, mW -> W, explicitly a 1-second
  averaged field) as `power_driver_average_w`;
- `NVML_FI_DEV_POWER_INSTANT` (GPU scope 0, mW -> W) as
  `power_instantaneous_w`;
- miner-calculated `power_sample_average_w`, `power_session_average_w`,
  `power_rolling_average_w` (60 s bounded window), `power_peak_w` and
  `power_p95_w` (bounded 3600-sample history).
 
 
Energy integration chooses one source per sample: fresh driver-averaged field,
then conventional driver power (averaged semantics preferred by the ordering),
then field instantaneous. It never labels conventional power usage as
instantaneous when its semantics are averaged. When complete energy coverage is
available, session average power is energy divided by elapsed time; partial
coverage falls back to sampled power and is labelled accordingly.

Field values include `timestamp`, `latencyUsec` and per-field freshness.
Collection timestamps use the miner monotonic clock for accounting; NVML field
timestamps are Unix-epoch CPU timestamps and are compared with wall-clock
collection time to compute age. Stale (>5 s), future-invalid, repeated-cached
(identical field timestamp) and unsupported readings are marked explicitly and
are not counted as independent physical updates. Conventional API readings have
no driver timestamp (`freshness: collection_time_only`,
`timestamp_known: false`).

## Energy continuity and accounting

- `EnergyAccounting` assigns each interval to exactly one source: driver
  counter, timestamped power integration, or explicit unknown. Counter decreases
  are discontinuities; no rollover magnitude heuristic is used.
- Device loss, temp reader failure, missing handle/handle reacquisition and
  missing power/counter observations call `on_unavailable`: anchors clear,
  elapsed outage intervals are recorded unknown, and previously accumulated
  valid energy is preserved. A matching UUID after recovery does not bridge a
  driver reset; a different UUID is detected as `identity_changed`.
- Timestamp accounting maintains a monotonic high-water mark. Backward
  observations are rejected without rewinding the accounting clock; repeated
  timestamps update anchors without creating an interval, and missing endpoints
  never bridge a gap. A 100 W series at 0, 2, 1, 2 s remains bounded at 200 J.
- Initial device acquisition failures remain in a bounded, interruptible
  retry loop instead of terminating the sampler. Samples distinguish
  `temporarily_unavailable`, `device_lost`, `unsupported_device`,
  `runtime_unavailable` and `runtime_unsupported`; reacquisition and identity
  changes invalidate accounting anchors before the next sample.
- `nvmlDeviceGetTotalEnergyConsumption` and `NVML_FI_DEV_ENERGY` carry separate
  provenance. On a source transition the counter is re-anchored, no subtraction
  occurs across domains, and the interval is covered only by fresh independent
  power fallback or explicit unknown. Power source transitions likewise avoid
  bridging incompatible power semantics.
- Session energy, active-mining energy and inactive energy are tracked
  separately; idle energy is included in actual board energy/electricity cost
  and is never subtracted, while active-mining efficiency uses matched active
  windows. Complete-session efficiency is reported only for complete coverage.
- The actual Observatory `Feed` rolling efficiency requires a complete,
  matched active graph/energy window: no unknown intervals, stale/cached
  observations, identity changes, counter discontinuities, ambiguous activity
  transitions or mismatched measurement boundaries. Its boundary tolerance is
  250 ms (not the historical 1.5 s), and incomplete windows serialize null
  efficiency rather than a partial value.
- Thermal fields preserve `thermal_margin_c`/`thermal_margin_delta_c` as
  a signed relative delta (°C distance), distinct from absolute shutdown,
  slowdown, GPU max and memory max thresholds. Memory telemetry is exposed as
  generic `memory_temperature_c`; no junction-specific claim is made without
  physical evidence. New thermal sensors remain display-only.

Units are explicit: NVML power is mW converted to W, energy counters are mJ
converted to J, and electricity cost uses kWh = J / 3,600,000. Session energy
is GPU board energy only. Integrated power is labelled estimated. Idle/paused
energy is never silently treated as active-mining energy and idle power is not
subtracted from electricity cost. Session efficiency is exposed only when
energy coverage is complete; rolling efficiency uses matched active graph/energy
windows and rejects zero denominators and mismatched windows.

API compatibility: energy JSON keys are unique per object, including active
and inactive energy keys. Unavailable energy values serialize as null, not
fabricated zero; active plus inactive energy partitions covered board energy;
per-device and aggregate coverage labels are explicit (`complete`, `partial`,
`unavailable`); energy remains board-only. Existing fields and units remain
present. Shipping recipes (Windows and Linux) stage and build
`energy_accounting.cpp`, `energy_accounting.hpp` and `nvml_abi.hpp`; the
corresponding-source verifier requires them for distributed pool executables.

## Guardian and deferred work

No new thermal protection policy is activated. Hotspot and VRAM telemetry stay
display-only pending physical qualification; existing operator-configured
Guardian limits and the existing core-temperature safety gate are unchanged.
No clock, fan, voltage, or power-limit change is performed. Raw registers, NVAPI
thermal deployment, per-VRM/VRAM-chip sensors, connector power, digital PSU and
whole-system AC estimates remain deferred.

## Tests

The CPU suite includes independent ABI static assertions, `tst-telemetry-tests`
with an independent fake NVML shared library (versioned structures, thermal
settings layout, field-value layout and IDs, clock bitmasks, missing symbols,
old-driver fallback, version rejection, per-field failures, invalid units,
device loss and energy discontinuities), plus the existing Guardian, Guardian
configuration, Observatory API/history, Mocha console and distribution suites.
`tests/check_nvml_runtime.py` covers missing runtime and missing required
symbol behavior.

## OBS-005 native fan telemetry extension

`BoardMonitor` additionally collects optional read-only NVML fan telemetry
through the same dynamic loader and shared `BoardSample` model; no second
hardware-monitoring subsystem or mandatory NVML dependency was added. Optional
symbols are `nvmlDeviceGetFanSpeed`, `nvmlDeviceGetNumFans`,
`nvmlDeviceGetFanSpeed_v2`, `nvmlDeviceGetFanSpeedRPM`,
`nvmlDeviceGetTargetFanSpeed` and `nvmlDeviceGetFanControlPolicy_v2`. Missing
symbols never prevent initialization, mining, Guardian, Observatory or Aurel
operation.

Fan values are vendor-reported intended speeds in percent/RPM and retain
NVML's documented semantics; they are not measured tachometer calibration and
are display-only. Genuine zero readings and percentages above 100% are
preserved; unsupported/failed readings stay null with explicit validity and
individual fan readings are never filled from board-level speed. Fan collection
uses a 2 s cadence with cached freshness between polls and bounded single-shot
queries; device loss, reacquisition and identity change clear cached fan state.
See [OBS-005-ZEPHYR.md](OBS-005-ZEPHYR.md) and the additive API fields in
[OBSERVATORY-API.md](OBSERVATORY-API.md).
