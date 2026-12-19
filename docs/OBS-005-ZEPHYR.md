<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# OBS-005 — ZEPHYR native NVIDIA fan telemetry

Status: software implementation complete on `obs-005/native-fan-telemetry`;
pending supervisor final audit and physical qualification (RC-002).
Scope: read-only fan telemetry for Observatory, Mocha console/panels and
diagnostics on top of the existing dynamic NVML `BoardMonitor`. No fan control,
fan curves, clock/voltage/power-limit changes, Guardian policy changes, Aurel
installer changes, D1 changes or Constellation lifecycle changes were made.

## Native NVML interface

`src/cli/nvml_abi.hpp` independently declares the CUDA 13.5 NVML ABI facts
(header SHA-256
`511c746edab90132529904e1674eaaa399094c34941b32886e0712bb018b6e98`) with
compile-time size/offset/version assertions:

- `nvmlFanSpeedInfo_v1_t` = `{version, fan, speed}` (12 bytes, version
  `0x0100000CU`, `NVML_STRUCT_VERSION(FanSpeedInfo, 1)`).
- `nvmlFanControlPolicy_t` (`unsigned int`): `0` temperature-controlled
  continuous software (`NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW`), `1` manual
  (`NVML_FAN_POLICY_MANUAL`).

`src/cli/pool_telemetry.cpp` dynamically resolves, only if present:

- `nvmlDeviceGetFanSpeed` — board-level reported percentage.
- `nvmlDeviceGetNumFans` — fan count.
- `nvmlDeviceGetFanSpeed_v2` — individual reported percentage.
- `nvmlDeviceGetFanSpeedRPM` — versioned individual intended RPM.
- `nvmlDeviceGetTargetFanSpeed` — individual target percentage.
- `nvmlDeviceGetFanControlPolicy_v2` — automatic/manual policy.

All six symbols are optional and never contribute to required initialization.
The existing trusted Linux (`dlopen` after owned non-world-writable override
checks) and Windows (`LoadLibraryExW` system32) loading paths are reused. No
setter/control symbol is resolved or called.

## Model and semantics

`BoardSample` carries `fan_speed_percent`, `fan_count`, `fans[]`,
`fan_sampled_unix_ms`, `fan_speed_semantics = "intended"`, and board-level
`fan_speed_sensor`/`fan_count_sensor`. Each `FanSample` has a zero-based
`index`, `speed_percent`, `speed_rpm`, `target_percent`, `control_policy`, and
per-reading `SensorInfo` provenance (`source`, `validity`, `freshness`,
`display_only`, sample age and timestamps). Existing sensor conventions are
reused; fan sensors are `display_only = true` with qualification
`vendor_reported`.

Semantics:

- NVML reports intended operating speed; values never claim measured
  tachometer provenance or prove physical fan rotation.
- Zero percent/RPM/target are valid readings; percentages above 100% are
  preserved; failed/unsupported values are null, never fabricated zeros.
- Board-level speed is not copied into individual fans; target stays distinct
  from reported speed; RPM is never estimated from percentage.
- Missing fan count suppresses individual fan enumeration (no invented
  identities). Malformed counts above 32 are rejected as invalid; fan
  enumeration is bounded to 32.
- Board-level-only GPUs retain their percentage without requiring per-fan
  support. Fanless/passive/zero-RPM states use normal unsupported/zero
  semantics.

## Sampling and failure isolation

Fan collection is integrated in `DeviceReader` inside the existing
`BoardMonitor` lifecycle (not a second worker). `thermal_only` Guardian
monitors do not poll fans. Observability monitors collect fans at a bounded
2 s cadence, cache between polls with `freshness: "cached"` /
`repeated_cached: true` (stale beyond 5 s clears values), and issue at most one
query per sensor per cadence with no retry loop. Capability failures
(`unsupported`, `missing_symbol`, `version_mismatch`, invalid index) become
terminal for that device acquisition; transient errors (`timeout`, `not_ready`,
permission, device loss) remain explicit and retry on the next bounded cadence.
Device loss, reacquisition and changed UUID clear fan state and symbols; old
fan readings are never carried across identities.

Fan telemetry is display-only and does not alter Guardian safety or mining
admission. Guardian's `ThermalGate` still considers only existing
temperature/device-loss inputs.

## Observatory, Mocha and diagnostics

- `observatory::json()` adds additive fields to each device (`fan_speed_percent`,
  `fan_speed_semantics`, `fan_count`, `fans[]`, `fan_sampled_unix_ms`, device
  `sensor_status.fan_speed`/`fan_count`) and to `boards` for single-device
  snapshots only; multi-GPU board fan values are null and no RPM is aggregated.
  Per-fan objects include `fan_index`, `speed_percent`, `speed_rpm`,
  `target_percent`, `control_policy`, `validity`, `provenance` and nested
  `sensor_status`. Existing v1 fields and null semantics are preserved and
  keys remain unique. The C3 per-device lifecycle is untouched; the coordinator
  snapshot parser input bound was raised from 64 KiB to 256 KiB so the additive
  per-device fields remain visible for 8-GPU snapshots through `/v1/coordinator`.
- Normal Mocha console shows compact `Fan 75%` reporting where width permits
  (board-level percentage, or the sole individual percentage for a single-fan
  device; multi-fan devices are not averaged). The hardware `G` panel shows
  per-fan percentage/RPM, target when distinct, and uniform/mixed policy using
  existing Catppuccin Mocha style and honest `N/A`/partial representation.
  Widths, ASCII fallback, multi-GPU ordering and noninteractive output are
  covered by rendering tests.
- Diagnostics adds per-GPU fan telemetry status (supported, board percentage
  only, unsupported, missing symbols, temporarily unavailable, permission,
  version mismatch, invalid) and explicit capability coverage (board percentage,
  fan count, individual percentage, RPM, target, policy). Driverless
  diagnostics remain usable and report `Fan telemetry Unavailable (NVML not
  available)` without exposing paths or credentials.

## Verification

All commands were CPU-only (`TST_ENABLE_CUDA=OFF`, `BUILD_TESTING=ON`) on the
implementation branch; every recorded command exited 0:

| Configuration / suite | Result |
| --- | --- |
| GCC 15.2 Release, full CTest | 59/59 passed, exit 0 |
| GCC 15.2 Debug, full CTest | 59/59 passed, exit 0 |
| Clang Release, full CTest | 59/59 passed, exit 0 |
| GCC Debug ASan+UBSan (`detect_leaks=1:abort_on_error=1:strict_string_checks=1`, UBSan halt), full CTest | 59/59 passed, exit 0 |
| GCC Debug TSan targeted regression subset | 8/8 passed, exit 0 |
| Release targeted fan/API/console/guardian/shipping contracts | included in full run and rechecked: `telemetry-native-abi`, `telemetry-missing-runtime`, `telemetry-nvml-runtime`, `diagnostics-fan`, `observatory-model`, `observatory-api`, `observatory-web`, `console-display`, `guardian-protection`, `ship-build-receipt`, `distribution-contracts`, `distribution-adversarial` all passed |

The targeted TSan subset covered `telemetry-native-abi`,
`telemetry-missing-runtime`, `telemetry-nvml-runtime`, `observatory-model`,
`guardian-protection`, `console-display`, `diagnostics-redaction` and
`diagnostics-fan`. Native telemetry ABI assertions and fake-NVML runtime tests
cover legacy board percentage only, one/two/multiple fans, zero values,
percentages above 100%, independent percentage/RPM, distinct target speed,
automatic/manual policy, unsupported functions, missing fan symbols in a
separate library, unsupported RPM structure version, malformed/excessive fan
count, fanless device, invalid fan index, permission denial, partial
availability, transient failure/recovery with bounded polling, device identity
change, device loss/reacquisition, JSON null/unique-key/multi-GPU attribution
and console/panel rendering. A test-only robustness change makes
`observatory-node` wait explicitly for the worker snapshot, removing a
pre-existing sanitizer startup race exposed by the larger additive envelope.

CPU mocks do not establish physical fan accuracy or runtime overhead
qualification and are not claimed as such.

## Deferred physical qualification checklist (RC-002)

Required before any physical accuracy or overhead claim (do not change fan
speed to exercise these tests without separate owner authorization):

- [ ] the reference host native Linux: idle, sustained workload, zero-RPM idle, recovery.
- [ ] the reference host native Windows: same read-only checks through system32 NVML loading.
- [ ] External Ampere, Ada and Blackwell devices (including fanless/passive and
      partial per-fan support).
- [ ] Multi-GPU device attribution by UUID/PCI identity.
- [ ] Compare reported percentage/RPM/policy against official NVIDIA queries
      (same-provider agreement is not independent tachometer calibration).
- [ ] Verify missing sensor support, permission-restricted reads and sampling
      overhead against the production telemetry budget.

## RC-002 integration handoff

- Base development branch: `obs-005/native-fan-telemetry` from
  `integration/rc-002-preparation` (`ab7a064`), preserving RC-001
  (`9599fbd`), open PR #53 (Aurel-002-R2 `59230d9`), PR #54 (D1-R2 `3c31ef3`)
  and PR #52 (C3 `cfa90ac`); no unrelated workstream was merged.
- Changed files are limited to existing telemetry/API/console/diagnostics/docs
  and test/CMake surfaces plus this document. No new runtime dependency, source
  file, miner solver/kernel or packaging recipe change is required.
- Suggested integration order for supervisor: review/merge this draft PR
  alongside the preserved workstreams after physical qualification planning;
  keep `thermal_only` Guardian behavior and existing Observatory schema
  compatibility intact. Do not self-merge or publish a release from this branch.
