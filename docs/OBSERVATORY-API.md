<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Observatory 2.0 HTTP API contract

Observatory listens only on IPv4 `127.0.0.1` when explicitly enabled
(`--monitor-port PORT` or `observatory.monitor_port`). The listener is disabled
by default. The contract is read-only: `GET` and `HEAD` only.

## Common transport rules

- HTTP/1.1 with `Host: 127.0.0.1:PORT` or `Host: localhost:PORT`; other hosts
  return `403`.
- `Origin` headers are refused (`403`). There is no CORS support.
- Request body (`Content-Length != 0` or `Transfer-Encoding`) returns `400`.
- Maximum request header block: 4096 bytes, 64 header lines, 256-byte target.
- One request at a time, listen backlog 8, 750 ms I/O deadline.
- `Cache-Control: no-store`, `X-Content-Type-Options: nosniff`,
  `Referrer-Policy: no-referrer`, `X-Frame-Options: DENY`,
  `Cross-Origin-Resource-Policy: same-origin`,
  `X-Min-Poll-Interval-Ms: 1000` are sent on responses.
- Mutation methods return `405` with `Allow: GET, HEAD`.
- Unknown resources return `404`.
- Polling is intended at 1 second or slower; there are no streaming
  subscriptions or retained client state.

## Resources

| Path | Content type | Body |
| --- | --- | --- |
| `/` or `/index.html` | `text/html; charset=utf-8` | Embedded dashboard with strict CSP. |
| `/app.css` | `text/css; charset=utf-8` | Embedded stylesheet. |
| `/app.js` | `text/javascript; charset=utf-8` | Embedded dashboard client. |
| `/favicon.svg` | `image/svg+xml` | Embedded icon. |
| `/v1/telemetry` | `application/json` | Observatory v1 envelope (additive fields below). |
| `/v1/history` | `application/json` | Historical telemetry document (`schema_version: 1`). |
| `/v1/statistics` | `application/json` | Persistent statistics record (includes `history`). |
| `/v1/export.csv` | `text/csv; charset=utf-8` | History CSV with attachment disposition. |
| `/v1/export.json` | `application/json` | Export envelope with attachment disposition. |
| `/v1/coordinator` | `application/json` | `tst-miner-coordinator-v1` contract. |

The HTML response carries:

```text
Content-Security-Policy: default-src 'none'; style-src 'self'; script-src 'self';
  img-src 'self' data:; connect-src 'self'; base-uri 'none'; form-action 'none';
  frame-ancestors 'none'
```

## Additive `/v1/telemetry` fields

Existing v1 fields and units are preserved. New fields are optional/additive:

- `miner`: `{profile, engine, memory_layout, mode, history_enabled}`; no paths
  or credentials.
- `session.aggregate`: adds `submissions`, `energy_joules` (null when
  incomplete) and `energy_complete`.
- `worker.pool`: adds `connected` boolean; `worker.devices[]` adds `pci` and
  `uuid` (null when unavailable).
- `integrations.pool`:
  `{source: "miner_pool_connection", identity: "unavailable",
    connected_workers: "unavailable", pool_wide_performance: "unavailable",
    read_only_status_api: "unavailable", connected, note}`.
- `integrations.block_semantics`:
  `{locally_discovered_proofs, pool_accepted_shares, block_candidates:
    "unavailable", node_accepted_blocks, confirmations, note}`.
- `node`: `null` or the read-only node status document (below).

## `/v1/history` document

Top-level fields: `schema_version: 1`, `enabled`, `sample_interval_ms`,
`retention_ms`, `max_samples`, `downsampled`, `coverage`, `electricity`,
`samples[]`.

`coverage`: `samples`, `first_unix_ms`, `last_unix_ms`, `downsampled`,
`missing_energy_samples`, `missing_power_samples`,
`missing_temperature_samples`, `missing_efficiency_samples`,
`missing_rate_samples`, `gap_count`, `sessions[]`.

`electricity`: `rate_configured`, `rate_per_kwh`, `currency`,
`energy_joules`, `energy_kwh`, `estimated_cost`, `energy_complete`. Energy and
cost are `null` whenever coverage is incomplete; no partial value is invented.

Each sample: `t_unix_ms`, `session_id`, `sample_count`, `downsampled`,
`uptime_ms`, `useful_gps`, `solver_gps`, `rolling_seconds`, `accepted`,
`rejected`, `stale`, `lost`, `submissions`, `power_watts`,
`core_temperature_c`, `hotspot_temperature_c`, `memory_temperature_c`,
`efficiency_g_per_joule`, `share_latency_ms`, `energy_joules`,
`energy_delta_joules`, `energy_complete`, `pool_state`, `worker_active`,
`worker_fresh`, `devices[]`. Missing measurements are JSON `null`.

## Node status document (`node`)

When disabled: `{schema_version:1, enabled:false, source:"swap_node_json_rpc",
read_only:true, available:false, state:"disabled", last_error, blocks:{...},
pool_integration:{...}, unavailable:[...]}`.

When enabled: `enabled:true`, `available`, `reachable`, `fresh`, `stale`,
`state` (`synced|syncing|offline|unreachable`), `poll_interval_ms`,
`confirmation_threshold`, `sampled_unix_ms` (last success), `attempt_unix_ms`,
`last_success_unix_ms`, `last_error` (sanitized category or null),
`consecutive_failures`, `recoveries`, `network {nettype, version,
top_block_hash, offline}`, `height`, `target_height`, `synchronized`,
`difficulty` (exact string; prefers `wide_difficulty`), `difficulty_top64`,
`tx_count`, `tx_pool_size`, `alt_blocks_count`, `peers {outgoing, incoming}`,
`blocks`, `pool_integration`, `unavailable`.

`blocks.candidates`: `{status:"unavailable", count:null, reason}`.
`blocks.node_accepted`: `{status:"observed_chain_blocks",
source:"node_read_only", attribution:"unavailable", observed_total, reorgs}`.
`blocks.observed[]`: `{height, hash, timestamp, difficulty,
difficulty_top64, pow_hash, orphan_status, accepted_by_node, source,
attribution, confirmations, confirmed}`. `confirmations = node height - block
height` (`depth + 1` in Swap RPC terms). `confirmed` is true when non-orphan
and confirmations >= `node.confirmation_threshold`.

The configured endpoint is never included in the document.

## Exports

- `/v1/export.csv` columns: `t_unix_ms, session_id, sample_count, downsampled,
  uptime_ms, useful_gps, solver_gps, rolling_seconds, accepted, rejected, stale,
  lost, submissions, power_watts, core_temperature_c, hotspot_temperature_c,
  memory_temperature_c, efficiency_g_per_joule, share_latency_ms, energy_joules,
  energy_delta_joules, energy_complete, pool_state, worker_active, worker_fresh,
  device_count`. Missing numbers are empty cells; no credentials/paths.
- `/v1/export.json`: `{schema_version:1, exported_unix_ms, read_only:true,
  telemetry, history, statistics}`.
- When history or persistent statistics is disabled, `/v1/history` and
  `/v1/statistics` return an explicit `enabled:false`/`available:false`
  document with a reason instead of an error; CSV returns the header only.

## Coordinator endpoint

See [COORDINATOR-CONTRACT.md](COORDINATOR-CONTRACT.md).

## OBS-003B additive hardware telemetry fields

The existing v1 envelope and units are unchanged. `worker.devices[]` adds
optional hardware fields when available (null/omitted when unsupported):

- `power_usage_w` / `power_watts` with `power_usage_semantics`
  (`driver_averaged_1s`, `instantaneous`, `unknown`);
  `power_instantaneous_w` (NVML field 186), `power_driver_average_w` (NVML field
  185, 1 s average), `power_integration_w`/`power_integration_source`,
  `power_average_w` (legacy sampled average), `power_sample_average_w`,
  `power_session_average_w`/`power_session_average_source`,
  `power_counter_average_w`, `power_integrated_average_w`,
  `power_rolling_average_w`, `power_p95_w`, `power_peak_w`,
  `power_limit_w`, `enforced_power_limit_w`
- `hotspot_delta_c`, `shutdown_temperature_c`, `slowdown_temperature_c`,
  `gpu_max_temperature_c`, `memory_max_temperature_c`, `thermal_margin_c` and
  `thermal_margin_delta_c` (`thermal_margin_unit: relative_delta_c`; signed
  distance, not an absolute temperature). `memory_temperature_c` is generic
  memory temperature, not a junction-specific claim.
- `thermal_throttle`, `power_throttle`, `throttle_reason_bits`
- `energy_measured_joules` (driver counter), `energy_integrated_joules`
  (timestamped power), `energy_estimated_joules`, `energy_active_joules`,
  `energy_inactive_joules`, `energy_active_coverage_pct`,
  `energy_counter_source`, `energy_power_source`,
  `energy_coverage_pct`, `energy_unknown_intervals`,
  `energy_counter_discontinuities`, `energy_counter_source_transitions`,
  `energy_power_source_transitions`, `energy_continuity_breaks`,
  `energy_unavailable_observations`, `energy_power_samples`,
  `energy_non_monotonic_timestamps`, `collection_unix_ms`, `mining_active`,
  `identity_changed`
- `telemetry_stale` and `sensor_status` with `source`, `validity`,
  `qualification`, `freshness`, `driver_timestamp_us`, `latency_us`,
  `sample_age_ms`, `timestamp_known`, `repeated_cached`, additive `reason`,
  `return_code` and `display_only` per sensor (`core_temperature`,
  `hotspot_temperature`, `memory_temperature`, `memory_junction_temperature`,
  `power`, `power_usage`, `power_instantaneous`, `power_driver_average`,
  `power_integration`, `power_limit`, `energy`, `throttle_reasons`,
  `thermal_margin`).
- Optional advanced thermal supplement (disabled by default; see
  [OBS-003D-THERMAL.md](OBS-003D-THERMAL.md)): device
  `memory_junction_temperature_c` (nullable; distinct from generic
  `memory_temperature_c`) and device `advanced_thermal` containing `provider`,
  `enabled`, `state`, `reason`, `library`, `library_available`, `initialized`,
  `driver_stack`, `driver_version`, `driver_compatibility`, `qualification`,
  `capability_mask`, `mapping_source`, `query_latency_us`,
  `hotspot_source`, `memory_junction_source`, `hotspot_qualification` and
  `memory_junction_qualification`. Only authoritative qualified memory-junction
  readings (exact qualified device/driver pair) can arm Guardian's automatic
  VRAM protection; hotspot, display-only and unqualified-driver readings never
  become safety-authoritative. Existing fields and units are unchanged.
- Multi-GPU/Constellation devices add a per-device `vram_protection` object
  (`state`, `mode`, `limit_c`, `sensor`, `qualification`, `reason`);
  `guardian.vram_protection.devices` also lists those statuses keyed by
  `device_id`, `pci` and `uuid`. The aggregate `guardian.vram_protection`
  state is conservative across devices (fault/unavailable/stale/cooling/
  unsupported/disabled/armed, so active VRAM cooling on one GPU is never hidden
  behind an unsupported GPU) and never remains an indefinite `checking` state.

`worker.boards` adds matching aggregate power/energy breakdown fields.
`session.aggregate` adds `energy_integrated_joules`,
`energy_unknown_intervals`, `energy_active_joules`,
`energy_inactive_joules`, `energy_counter_source_transitions`,
`energy_power_source_transitions`, `energy_continuity_breaks`,
`energy_average_power_w`, `energy_average_power_source`,
`energy_daily_projection_kwh`, `session_graphs_per_joule`,
`session_joules_per_graph`, `session_graphs_per_kj`,
`session_graphs_per_kwh` and `session_efficiency_scope`. Session efficiency and projections are null unless
the required measurements have complete coverage and valid non-zero
denominators. GPU board energy is not total system or wall electricity.

## OBS-005 additive fan telemetry fields

The existing v1 envelope, units and null semantics are unchanged. Fan data is
read-only and display-only. Values are NVML-reported **intended operating
speeds**, never a claim of measured tachometer provenance or proof of physical
rotation. No fan-control API is resolved or called.

`worker.devices[]` adds:

- `fan_speed_percent` (nullable board-level reported fan percentage),
  `fan_speed_semantics: "intended"`, `fan_count` (nullable non-negative count;
  valid `0` is a fanless report, `null` means unsupported/unavailable) and
  `fan_sampled_unix_ms` (last fan poll collection time; `0` when never sampled).
- `fans`: `null` when `fan_count` is unavailable (no individual fan identities
  are invented), otherwise an array of zero-based fan objects:
  - `fan_index`, `speed_percent`, `speed_rpm`, `target_percent`,
    `control_policy` (`automatic`, `manual` or `null`), `speed_semantics:
    "intended"`, `validity` (`valid`, `partial`, or the shared unavailable
    status such as `unsupported`, `missing_symbol`, `version_mismatch`,
    `temporarily_unavailable`, `permission_denied`, `invalid`, `device_lost`)
  - `provenance`: per-reading source function names (`nvmlDeviceGetFanSpeed_v2`,
    `nvmlDeviceGetFanSpeedRPM`, `nvmlDeviceGetTargetFanSpeed`,
    `nvmlDeviceGetFanControlPolicy_v2`)
  - `sensor_status`: the existing sensor metadata schema per reading
    (`speed_percent`, `speed_rpm`, `target_percent`, `control_policy`) with
    `source`, `validity`, `qualification`, `freshness`, `sample_age_ms`,
    `timestamp_known`, `repeated_cached`, `display_only` and related fields.
- Existing device `sensor_status` adds `fan_speed` and `fan_count`.

`worker.boards` adds `fan_speed_percent`, `fan_count` and
`fan_speed_semantics: "intended"`. These board fields are populated only for a
single-device snapshot and are `null` for multiple GPUs; per-device fan data
remains attributed through each device's UUID/PCI identity and `fans[]`. Fan
RPM readings are never summed or averaged into an aggregate.

Semantics and null rules:

- Missing optional symbols, unsupported devices, failed queries, unsupported
  RPM structure versions and unsupported policy values remain `null`/explicit
  validity; failures are never fabricated as zero.
- Genuine `0` percent / `0` RPM / `0` target are valid readings. Percentages
  above 100% are preserved unchanged.
- Board-level speed is never copied into individual fan readings; target speed
  remains separate from reported speed; RPM is never estimated from percentage.
- A low-frequency fan poll (2 s cadence) caches the last reading between polls
  with `freshness: "cached"` and `repeated_cached: true`; a stale cache beyond
  5 s clears values. Device loss, reacquisition and identity changes clear fan
  state; readings are not carried across identities.
- Every fan reading carries `display_only: true`; Guardian decisions use the
  existing temperature/device-loss gates unchanged.
