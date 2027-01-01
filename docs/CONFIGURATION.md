<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Configuration and named mining profiles

TST Swap Miner uses a versioned JSON configuration schema (`schema_version: 1`) with
shared defaults, named profiles and persistent user preferences. Configuration
is read only during startup and is never used to start mining implicitly:
`--run` (or a product surface that explicitly starts a session) is still
required. Validation, generation and discovery commands never open a pool
socket, initialize a solver context, allocate GPU memory or retain hardware.

## Everyday use

Most people never edit this file. Setup writes it for you.

| To | Do this |
|---|---|
| Find your settings | Linux: `~/.config/tst-swap-miner/config.json`. Windows: `%APPDATA%\tst-swap-miner\config.json` |
| Earlier release | A legacy `tst-miner` folder is safely copied once to `tst-swap-miner`; an existing canonical folder is never overwritten. See [Naming transition](NAMING-TRANSITION.md) |
| Change them | Run `./tst-swap-miner --setup` again |
| Check a file without mining | `./tst-swap-miner --validate-config PATH` prints the effective profile with credentials redacted |
| Start a saved profile | `./tst-swap-miner --run --config PATH --profile NAME` |
| See your profiles | `./tst-swap-miner --list-profiles` |

The rest of this page is reference.

## Commands

| Command | Effect |
| --- | --- |
| `--config PATH` | Use an explicit configuration file. A missing explicit file is an error. |
| `--profile NAME` | Select a named profile after file defaults and before preferences/CLI overrides. |
| `--generate-config PATH [--force]` | Write a complete schema-v1 template, optionally making `--profile NAME` the default profile. Refuses to overwrite without `--force`; writes atomically. |
| `--validate-config PATH` | Parse, validate and print the effective profile summary with credentials redacted. Does not start mining. |
| `--list-profiles [--config PATH]` | List built-in and file-defined profile names. |
| `--list-devices` | Read-only device discovery through the shared driver probe. Reports driver status/API version, driver API compatibility and physical qualification separately, GPU index/name/architecture/kernel/compatibility, total/free/reserved/usable VRAM, engine compatibility and layout eligibility. No retained context, allocations, kernels or mining. |
| `--save-preferences` | Persist selected profile and console preferences to the discovered preferences path after a successful configuration parse. |
| `--persist-stats` / `--stats-path PATH` | Enable optional persistent statistics; see [STATISTICS.md](STATISTICS.md). |
| `--setup` | Interactive first-run wizard in two screens: pool and public wallet/login, then a hardware and Guardian summary with **Save and start mining**, **Save and exit**, **Customize settings** and **Back**. Starting mining is always an explicit choice and hands off to the foreground miner in the same terminal; save-only never starts it. Requires a terminal. See [Quick start](QUICK-START.md) and [the two-screen wizard](MOCHA-006-WIZARD.md). |
| `--diagnostics [--diagnostics-export PATH]` | Local diagnostic summary; optionally writes a redacted JSON file. No driver, mining, solver or hardware change required. |
| `--advanced-thermal` | Enable the optional native Aurel thermal display telemetry for this session (disabled by default); Guardian may separately read reliable VRAM junction telemetry for automatic protection. See [OBS-003D-THERMAL.md](OBS-003D-THERMAL.md). |
| `--check-advanced-thermal` | Read-only detection/status of system NVAPI, verified private installation, authenticated lightweight package availability/metadata, and genuine thermal capabilities; works without a driver (driverless checks stay local). |
| `--install-advanced-thermal [--advanced-thermal-package PATH --advanced-thermal-sha256 HEX] [--advanced-thermal-run-fallback]` | Explicit noninteractive Linux private installation from the authenticated official NVIDIA lightweight standalone package (or an explicitly verified offline `.deb`/`.run` package). `--advanced-thermal-run-fallback` is separate explicit consent for the larger official `.run` archive; without it no large `.run` download occurs. No sudo, driver, kernel or system-library change; Windows uses System32 only. See [AUREL-INSTALLER.md](AUREL-INSTALLER.md). |
| `--remove-advanced-thermal` | Remove the private application-owned thermal library/manifest installation; idempotent, preserves the authenticated acquisition cache and rollback state, no system changes. |

Examples (configuration-only mining resolves effective config/profile/preferences/CLI before selecting the 8G/12G solver; see [HARDWARE-ADMISSION.md](HARDWARE-ADMISSION.md)):

```sh
./tst-swap-miner --generate-config ~/.config/tst-swap-miner/config.json
./tst-swap-miner --validate-config ~/.config/tst-swap-miner/config.json --profile lan-guardian
./tst-swap-miner --config ~/.config/tst-swap-miner/config.json --profile mainnet --run
./tst-swap-miner --list-profiles --config examples/config/mocha.json
./tst-swap-miner --list-devices
./tst-swap-miner --setup
./tst-swap-miner --diagnostics --diagnostics-export diagnostics.json
./tst-swap-miner --check-advanced-thermal
./tst-swap-miner --install-advanced-thermal
./tst-swap-miner --install-advanced-thermal --advanced-thermal-run-fallback
./tst-swap-miner --install-advanced-thermal --advanced-thermal-package ./libnvidia-api1_620.70.10-1_amd64.deb --advanced-thermal-sha256 <authenticated-sha256>
./tst-swap-miner --remove-advanced-thermal
```

## Interactive setup

`--setup` writes one named profile atomically using the schema-v1 JSON format.
It starts from the selected existing profile when a configuration is discovered,
then asks for the pool and a public wallet/login on screen 1. Screen 2 summarizes
the detected hardware and Guardian protection and offers **Save and start mining**
(focused when the hardware is supported), **Save and exit**, **Customize settings**
and **Back**. Customize settings holds the backup pool, optional worker credential,
memory layout, Guardian, optional advanced thermal telemetry (including the
consent-gated private installer), Observatory, statistics, electricity rate,
console preferences, profile name and file path. Choosing **Save and start mining**
validates and saves, then starts the foreground miner immediately with
`--run --config <file> --profile <name>`; there is no second confirmation.

- `Tab`/`Shift+Tab` and the arrow keys move, `Enter` selects and `Esc` offers
  cancellation.
- Validation errors are shown inline; the field is retained for correction.
- Existing configuration files are never replaced silently. A profile-name
  collision asks for replace/new-name/path/cancel, and adding a profile
  re-serializes other profiles so their effective behavior is preserved.
- Cancellation and `Ctrl+C` leave existing files untouched.
- The welcome/review screens distinguish driver-unavailable and driver-unsupported
  states from a compatible driver API whose GPU/driver pairing is not physically
  qualified. They disclose that `SCH1-64K` is the only implemented engine and
  that automatic tuning is unavailable.
- Optional Aurel advanced thermal display telemetry is off unless enabled, while
  reliable qualified VRAM junction telemetry may arm automatic Guardian VRAM
  protection. A fresh profile enables display telemetry only when a trusted local
  library is already installed; the wizard installs one only after explicit consent.
- Windows multi-GPU is identified as experimental and physically unqualified;
  the wizard configures one GPU. Setup and diagnostics fields stack at narrow
  terminal widths and contain no credentials.

## Diagnostics and privacy

`--diagnostics` reports version/build/platform, driver and GPU details, explicit
driver API compatibility/qualification separation, engines and layouts,
configuration validity, runtime dependencies, Guardian/NVML sensor availability,
optional advanced thermal telemetry state, Observatory/statistics status, and
package manifest integrity.
It works without an NVIDIA driver and never starts mining or modifies hardware.

`--diagnostics-export PATH` writes a structured JSON document after printing a
preview. Wallet/login, worker credentials, pool endpoints, GPU UUIDs, personal
paths, hostname, username and environment values are excluded or redacted. The
tool performs no upload, requires no account and uses no external telemetry.

Observatory's embedded dashboard and extra read-only endpoints (`/`, `/v1/history`,
`/v1/statistics`, `/v1/export.csv`, `/v1/export.json`, `/v1/coordinator`) are
served on the same loopback listener whenever `observatory.monitor_port` or
`--monitor-port` is enabled. Observatory and node monitoring remain disabled by
default. See [OBSERVATORY-2.md](OBSERVATORY-2.md) and
[OBSERVATORY-API.md](OBSERVATORY-API.md).

The validation command reports schema errors with JSON paths such as
`$.defaults.guardian.pci` and syntax errors with line and column. Unknown
fields are rejected in the top level, defaults, every section and every profile.
Malformed, unreadable or newer-schema configuration files fail closed with exit
code 2; a corrupted configuration is never silently ignored.

## Precedence

Lowest to highest priority:

1. Built-in defaults.
2. `defaults` from the configuration file.
3. Selected named profile (merged field-by-field over the file defaults).
4. Persistent user preferences (profile selection and console preferences).
5. Command-line overrides, including `--mem-mode auto|12g|8g` for memory layout.

The launcher applies this precedence before selecting the solver executable.
Profile selection order: explicit `--profile` / `TST_MINER_PROFILE` >
preferences `profile` > configuration `default_profile` > `"default"`. A stale
preferred profile that no longer exists is ignored with a warning and the file
default is used; explicitly requesting a missing profile is an error.

The file-directory merge is recursive for objects and replaces arrays/scalars.
`null` clears optional fields (`session.duration_ms`, `max_graphs`, `shares`,
`observatory.monitor_port`, `guardian.directory`, `guardian.pci`, `device.uuid`,
`statistics.path`). Profiles inherit shared defaults and do not mutate them.

## Discovery and explicit paths

Configuration file discovery, in order:

1. `--config PATH` (explicit; missing is an error).
2. `TST_MINER_CONFIG` (absolute path; missing is an error).
3. Linux/POSIX: `$XDG_CONFIG_HOME/tst-swap-miner/config.json`, otherwise
   `$HOME/.config/tst-swap-miner/config.json`.
4. Windows: `%APPDATA%\tst-swap-miner\config.json`, otherwise
   `%LOCALAPPDATA%\tst-swap-miner\config.json`.

If no discovered file exists, built-in defaults are used. Non-absolute
`XDG_CONFIG_HOME` values are ignored.

Persistent preferences live beside the discovered configuration at
`<config-dir>/preferences.json` (override with `TST_MINER_PREFERENCES`).
Allowed preference keys are `schema_version`, `profile`, `output`, `color`,
`unicode`, `verbosity`, `event_verbosity`, `compact`, `accepted_notifications`
and `job_notifications`. A corrupted preferences
file is renamed to `preferences.json.corrupt` and ignored with a startup warning.

Default persistent statistics path is `<state-dir>/statistics.json`:
`$XDG_STATE_HOME/tst-swap-miner/statistics.json` or
`$HOME/.local/state/tst-swap-miner/statistics.json` on POSIX, and
`%LOCALAPPDATA%\tst-swap-miner\statistics.json` on Windows. A relative
`statistics.path` is resolved against the process working directory.

## Schema reference

The generated template is authoritative for field names. All sections and
fields are optional and inherit built-in defaults. Built-in defaults match the
implemented production capabilities:

| Section | Fields and defaults |
| --- | --- |
| `pool` | `endpoints` (`[]`), `login` (`""`, max 128), `password` (`""`, max 128; pool worker name/credential), `agent` (`"TST-Swap-Miner/Swap"`), `failover_after` (3, 1–10). At most eight ordered endpoints; each is `HOST:PORT` using a non-node port (1024–65535, excluding 19949–19951). Pooling requires a non-empty login. |
| `session` | `coin` (`"xwp"`), `duration_ms` (`null` = unlimited), `max_graphs` (`null`), `shares` (`null`), `max_reconnects` (`null` = unlimited in live mode; 0–10 retries per pool), `connect_timeout_ms` (3000, 10–5000), `response_timeout_ms` (2000, 10–60000). Positive session limits only. |
| `worker` | `cpu_workers` (3, 1–3). Used by the release ship CPU workers; `--cpu-workers` remains available there and the deprecated `--workers` alias is preserved. |
| `watchdog` | `enabled` (`true`), `timeout_ms` (30000, 0–600000), `max_restarts` (5, 0–20). Disabling this is equivalent to `--no-watchdog`. |
| `guardian` | `directory` (`null`), `pci` (`null`), `core_c` / `hotspot_c` / `memory_c` (0 = disabled), `memory_junction_c` (`0` = automatic 95 °C only for authoritative qualified VRAM junction telemetry on the exact qualified device/driver pairing; 30–120 °C explicit), `hysteresis` (5, 1–20), `minimum_gps` (0–100000). Limits are 30–120 °C and must exceed hysteresis. Single-GPU thermal limits require a canonical PCI address; multi-GPU Guardian applies the configured limits independently to every selected GPU with its own PCI binding (an explicitly configured PCI must match a selected device). Requires a live pool session and watchdog supervision. |
| `observatory` | `monitor_port` (`null` = disabled, 1024–65535 loopback API), `telemetry_json` (`false`), `advanced_thermal` (`false`; optional display-only native thermal telemetry; see [OBS-003D-THERMAL.md](OBS-003D-THERMAL.md)). |
| `console` | `output` (`auto|human|json`), `color` (`auto|always|never`), `unicode` (`auto|always|never`), `verbosity` (`quiet|normal|verbose`), `compact` (`true`; detailed console when false), `accepted_notifications` (`false`), `job_notifications` (`false`), `report_interval_ms` (10000, 1000–3600000), `summary_interval_ms` (180000, 1000–3600000). CLI `--accepted-notifications on|off` and `--job-notifications on|off` override the file; interactive `A`/`J`/`V`/`C` persist through preferences. |
| `logging` | `event_verbosity` (`quiet|normal|verbose`). Controls scrolling event detail independently of console statistics verbosity. CLI `--verbosity` remains a legacy override applying to both; `--event-verbosity` overrides events alone. |
| `statistics` | `persist` (`false`), `path` (`null` = default state path), `history_enabled` (`false`; requires `persist`), `history_interval_ms` (10000, 1000–600000), `history_retention_ms` (86400000, 60000–2592000000), `history_max_samples` (512, 16–4096), `electricity_rate_per_kwh` (`null` or 0–1000000), `currency` (`"USD"`, 1–8 letters/digits/`._-`). See [STATISTICS.md](STATISTICS.md). |
| `node` | Optional read-only Swap node JSON-RPC monitor: `enabled` (`false`), `endpoint` (`null`; `http://localhost:PORT` or loopback/RFC1918 IPv4 with `allow_lan`), `poll_interval_ms` (10000, 1000–300000), `allow_lan` (`false`), `confirmation_threshold` (6, 1–100). Disabled by default; no discovery. See [MICROPOOL-NODE.md](MICROPOOL-NODE.md). |
| `coordinator` | Miner-side read-only contract metadata: `host_id` (`null` = stable derived hash, or 1–128 letters/digits/`._-`), `role` (`mining`; `mining|research|mixed`). See [COORDINATOR-CONTRACT.md](COORDINATOR-CONTRACT.md). |
| `device` | `index` (0), `uuid` (`null`), `memory_layout` (`auto|12g|8g`). On Linux, `device.uuid` selects a stable GPU identity and non-zero `device.index` selects an explicit ordinal (resolved to a stable UUID); they cannot both select, and they cannot be combined with `multi_gpu` selection. On Windows explicit selection is supported by the native C4 process/IPC path; physical multi-GPU qualification remains pending. Schema validation accepts all three layout values on every build; the launcher plans all selected devices and selects the matching solver package. Auto uses the shared 512 MiB reserve and 9216 MiB (12G) / 7168 MiB (8G) usable-VRAM thresholds per device. |
| `engine` | `id` (`sch1`; `auto` normalizes to `sch1`), `fallback` (`false`). Only SCH1-64K is implemented and qualified in this build. |
| `multi_gpu` | `enabled` (`false`), `devices` (`[]`; stable GPU UUIDs or decimal ordinals, empty = all detected devices). Linux production integration uses one pool connection, C1/C2 ownership supervision, one real solver worker per GPU, independent per-GPU Guardian and per-device Observatory/Mocha telemetry. `devices` requires `enabled: true`. Windows multi-GPU orchestration is implemented and process-qualified in C4, but physical multi-GPU qualification remains pending and is not claimed as complete support; see [CONSTELLATION-C4.md](CONSTELLATION-C4.md). |
| `autotune` | `mode` (`off`). `automatic` and `retune` are recognized future values but are rejected because the CPU-only tuner library has no qualified production provider, benchmark entry point or activation gate. Only `off` is accepted; no clock, voltage, fan or power-limit change is performed. |

Top-level keys: `schema_version`, `default_profile`, `defaults`, `profiles`.
`default_profile` defaults to `"default"`; if set to a non-default name that
profile must exist.

## Selection, Engine Registry and unavailable capabilities

Fields for the TST Engine Registry, device selection, multi-GPU orchestration
and autotuning are known to the schema, so typos are still distinguished from
unavailable or unqualified features. They are never silently enabled:

- `engine.id` recognizes `auto`, `sch1`, `supernova`, `g1b`, `amd-native` and
  `cpu-native`. Only `sch1`/`auto` are available; the others fail with
  `recognized but not implemented or qualified in this build`.
- `engine.fallback: true` fails: automatic fallback to an incompatible engine is
  not supported.
- `multi_gpu.devices` without `multi_gpu.enabled: true`, duplicate device
  entries, or combining multi-GPU with single-device `device.uuid`/non-zero
  `device.index` fails. Valid multi-GPU selection is admitted into the
  Constellation C3 Linux / C4 Windows production path (physical multi-GPU
  qualification pending on both platforms).
- `autotune.mode` other than `off` fails: the CPU-only tuner library has no
  qualified production integration/entry point. No clock, voltage, fan or
  power-limit change is performed.
- `statistics.history_enabled: true` without `statistics.persist: true` fails.
- `node.enabled: true` without an endpoint fails; public IPv4, HTTPS, DNS names,
  credentials, query strings and private IPv4 without `node.allow_lan: true`
  are rejected. Disabled by default with no discovery.
- On Windows and Linux `device.index > 0` and `device.uuid` select one GPU
  through the same Constellation path (stable UUID identity, non-overlapping
  ownership, per-device telemetry). Physical model/OS/driver and multi-GPU
  qualification is still required before claiming support.

The Engine Registry extension points are exposed in the console `T` panel and
in `tst::config::known_engines()`. Production SCH1 remains the only selected
engine; no unqualified backend is activated.

## Backward-compatible schema evolution

- A missing `schema_version` or `schema_version: 0` is treated as the legacy
  v1 shape and normalized to version 1.
- Fields missing from a section keep built-in defaults; explicitly present
  fields are strictly typed and range-checked.
- A newer `schema_version` is rejected instead of guessed.
- Unknown fields at any depth are rejected.
- Persistent statistics records follow the same version/recovery policy; see
  [STATISTICS.md](STATISTICS.md).

## Credential redaction and safe handling

- Startup/validation summaries and console banners print `login=<redacted>` and
  `password=<redacted>` whenever a value is set.
- Password values are never included in validation errors, telemetry, HTTP API
  snapshots, JSON reports or diagnostics journals.
- The generated template contains empty credential placeholders.
- `--validate-config` and `--generate-config` never print or transmit the file's
  secret values, and never start mining.
- Configuration files and persistent statistics use atomic temporary-file
  replacement. On POSIX, the Observatory worker state directory is private to
  the owner.

See [CONSOLE.md](CONSOLE.md) for interactive controls and display behavior,
[STATISTICS.md](STATISTICS.md) for persistence details, and
[OBSERVATORY-2.md](OBSERVATORY-2.md) for the dashboard, history, node and
coordinator configuration surface.
