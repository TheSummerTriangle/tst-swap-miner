<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Optional advanced thermal telemetry (Aurel provider)

TST Swap Miner can optionally supplement primary NVML telemetry with native
user-mode NVIDIA NVAPI thermal readings. The provider is integrated into the
existing `BoardMonitor` polling loop and Observatory telemetry path; it does not
start a second monitoring subsystem, daemon, service, kernel module or compute
context, and it never changes clocks, voltage, fans or power limits.

**Status:** optional and disabled by default for standalone display. Only
physically qualified memory-junction telemetry from an established
device/driver pairing (exact qualification, authoritative display semantics)
may arm Guardian's automatic VRAM protection; hotspot, display-only,
unavailable and unqualified-driver readings never become safety-authoritative.

## Enabling and disabling

Enable it for a session with either:

- CLI flag: `--advanced-thermal`
- Configuration: `"observatory": {"advanced_thermal": true}`

```sh
./tst-miner --run --config ~/.config/tst-miner/config.json --advanced-thermal
```

It is disabled by default in generated configurations and in the setup wizard.
To disable it, remove `--advanced-thermal` and/or set
`observatory.advanced_thermal` to `false`. A missing optional NVIDIA thermal
library, unsupported GPU or failed query never prevents NVML telemetry or
mining from operating.

## Platform libraries and secure loading

No NVIDIA driver library is bundled or redistributed. An optional explicit
Advanced Telemetry Installer helper can authenticate NVIDIA repository metadata,
obtain the official lightweight `libnvidia-api1` Debian package (or an
explicitly consented `.run` fallback/verified offline package) and install a
verified private copy; see [AUREL-INSTALLER.md](AUREL-INSTALLER.md).

- **Windows:** `nvapi64.dll` is loaded through secure system-library resolution
  (`LoadLibraryExW` with `LOAD_LIBRARY_SEARCH_SYSTEM32`), never from an
  arbitrary working directory. Optional interface functions are resolved
  dynamically. The installer never downloads an arbitrary Windows DLL.
- **Linux:** the official `libnvidia-api.so.1` is resolved from a verified
  private per-user installation (`$XDG_DATA_HOME/tst-miner/aurel`, architecture
  and driver versioned) or from trusted absolute system locations (`/usr/lib*`,
  `/lib*`, architecture-specific system directories), validated as a
  root/owner-controlled, non-group/non-world-writable regular library before
  loading. There is no search of the current directory or arbitrary
  `LD_LIBRARY_PATH` entries. `TST_NVAPI_LIBRARY` remains an explicit trusted
  absolute-path override.

For controlled qualification or troubleshooting on Linux, an explicit trusted
absolute path may be supplied with `TST_NVAPI_LIBRARY`:

```sh
TST_NVAPI_LIBRARY=/path/to/isolated/libnvidia-api.so.1 \
  ./tst-miner --run --config ~/.config/tst-miner/config.json --advanced-thermal
```

The explicit path is validated (absolute, regular file, owner root or current
user, not group/world writable, trusted parent directories) and does not leak
into diagnostics or the Observatory API. The isolated copy must be owned by the
running user or root (for example mode `0600` in a private `0700` directory).
The library is not installed system-wide and is loaded only for the running
process.

Driver/library classification states exposed to diagnostics and the API are:
`disabled`, `library_missing`, `library_load_failed`,
`query_interface_missing`, `initialization_failed`, `device_unmatched`,
`unsupported`, `driver_error` and `available`. `library_source` reports
`system`, `private`, `explicit` or `not_checked`. The installer reports genuine
supported/unsupported hotspot and memory-junction capabilities after probing;
a loaded library is not proof of sensor support. See
[AUREL-INSTALLER.md](AUREL-INSTALLER.md).

## Capability discovery, identity and qualification

- The NVAPI library is initialized once per provider/session; functions and
  device handles are cached. Capability-mask discovery is bounded and performed
  once per device/session (never on every poll). Normal polling uses one
  `NvAPI_GPU_GetThermalSensors` query per sample.
- Raw thermal values are signed 8.8 fixed-point (`raw / 256` °C). Zero,
  out-of-range, sentinel and implausible raw values are rejected as invalid;
  missing sensors remain `null` rather than zero.
- Returned masks are validated. Unknown channels remain unidentified and are
  never promoted to hotspot or memory junction.
- GPU attribution uses canonical PCI identity (bus/device/function and
  capability identity), never enumeration index, GPU name or CUDA ordinal.
  Ambiguous or unmatched devices do not receive readings.
- Qualified reference mapping: **RTX 3080 12 GB (GA102, device `0x220A`)**:
  hotspot raw channel 1, GDDR6X memory junction raw channel 9. Physically
  reference-correlated driver pairings: Windows NVIDIA `621.01` and Linux
  conventional NVIDIA `620.70.10`. Other driver pairings are labelled
  `reference_physically_correlated_unqualified_driver` and remain
  display-only; other devices, Ada and Blackwell have no production mapping.
- Linux community `nvidia_rs` / `nvdriver` does not expose genuine hotspot or
  memory junction through NVAPI; it is rejected as unsupported and emulated
  channels are never read as real sensors.
- **WSL2** is classified separately from native Linux (`driver_stack: "wsl2"`,
  `driver_compatibility: "unsupported_wsl2"`). WSL2 uses the Windows WDDM
  driver passthrough; native Linux NVAPI libraries and device nodes are not
  available to the Linux process, so advanced thermal telemetry reports
  `wsl2_wddm_not_native_linux` without probing or installing a Linux library.
  WSL2 remains a diagnostic platform and is not promoted to native Linux
  qualification.
- Transient query failures return explicit unavailable metadata and recover on
  a later sample. Persistent failures use bounded backoff; invalidated handles
  trigger a bounded re-enumeration by PCI identity.
- Hotspot, unavailable, invalid, stale and unqualified-driver readings carry
  `display_only: true`. A memory-junction reading is authoritative
  (`display_only: false`) only when the exact qualified mapping, exact
  qualified device/driver pairing and valid freshness are all present; it still
  carries explicit provenance (`nvapi:GetThermalSensors[chN]`).

## Provider precedence and measurement semantics

- **Official NVML remains primary.** Existing NVML core temperature, board
  power, power limits, clocks, thresholds, throttle reasons, cumulative energy
  and generic memory temperature are not replaced.
- Aurel only supplements a missing hotspot reading and provides a separate
  `memory_junction_temperature_c` field. Generic memory temperature
  (`memory_temperature_c`) and memory junction temperature are distinct
  measurements and are never conflated.
- For the already qualified reference RTX 3080 12 GB profile, physical
  evidence is reference correlation to the recovered Aurel/LibreHardwareMonitor
  implementation and Linux NVML correlation, not independent sensor
  calibration. Idle measurements do not establish loaded-mining overhead.

## Guardian VRAM protection

Only authoritative memory-junction telemetry from the exact qualified
device/driver pairing may arm Guardian's automatic VRAM protection
(conservative 95 °C default, configurable 30–120 °C) when Guardian is active.
Hotspot, unqualified-driver, display-only, unsupported and unavailable readings
never arm or alter Guardian limits. Missing, unsupported or stale junction
telemetry is reported explicitly; an explicit or previously armed junction
limit pauses and then stops safely if readings remain unavailable for five
seconds. VRAM protection status reports its actual state (`armed`, `cooling`,
`unsupported`, `unavailable`, `stale`, `fault` or `disabled`), never an
indefinite `checking` placeholder. Guardian limits, hysteresis, cooling and
thermal pause/stop precedence are shared with the existing NVML sensor path.

## Observatory API additions

`/v1/telemetry` remains schema version 1 and additive:

- Device fields: `memory_junction_temperature_c` (null when unavailable).
- Device `advanced_thermal`: `provider`, `enabled`, `state`, `reason`,
  `library` (`system`, `explicit`, or `not_checked`), `library_available`,
  `initialized`, `driver_stack`, `driver_version`, `driver_compatibility`,
  `qualification`, `capability_mask` (null until known), `mapping_source`,
  `query_latency_us`, `hotspot_source`, `memory_junction_source`,
  `hotspot_qualification` and `memory_junction_qualification`.
- `sensor_status.memory_junction_temperature`, plus additive `reason`,
  `return_code` and `display_only` fields on sensor status records.

Privacy is preserved: library paths, host identities, GPU UUIDs, credentials
and unrelated machine data are not exposed.

## Diagnostics and Mocha console

`--diagnostics` and `--diagnostics-export` include an **Advanced thermal
telemetry** group. Disabled mode reports that the option is off and mining is
unaffected. Enabled mode reports provider state, driver stack/version,
library availability, qualified sensor mappings or an actionable reason, and
never prints library paths.

The existing compact Mocha GPU panel (`G`) adds a distinct **VRAM Junction**
row, efficiency/energy rows where available, and a concise footer showing NVML
and Aurel provider state (for example `NVML active · Aurel active` or
`Aurel disabled`). Existing panels, widths, colors, keyboard shortcuts,
notification defaults and accepted-share visibility are preserved.

## Attribution and licensing

The provider ABI and security hardening derive from the TST-authored
OBS-003D / OBS-003D-L1 / OBS-003D-L2 / OBS-003D-L3 research qualification kit
(`GPL-3.0-or-later`). No NVIDIA source code, driver binary or third-party
copyleft implementation is vendored. See the research repository
`OBS-003D-R1/` receipts for the independent integration audit and qualification
matrix.
