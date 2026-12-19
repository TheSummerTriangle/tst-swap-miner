<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# TST GPU Control Center coordinator integration contract

## Existing coordinator interfaces inspected

The existing `tst-gpu` coordinator on the reference host (v0.4.1 checkout inspected
read-only; not modified or deployed) provides:

- Loopback-only HTTP API (`127.0.0.1:8420`) with bearer-token authentication,
  `/v1/health`, `/v1/status`, `/v1/list`, `/v1/queue`, `/v1/events`,
  `/v1/overview`, `/v1/sessions`, `/v1/leases`, `/v1/machines` and
  `/v1/telemetry` (machine telemetry history).
- Independent machine samplers over stdin/stdout JSON lines (`hello`,
  `sample`, `error`) with a coordinator-side `Fetcher` that can read a
  loopback JSON URL (`fetch_url`, `http://127.0.0.1:...` or
  `http://localhost:...`) and attach the result to a sample as `fetch`.
- Cooperative reservation/lease state in SQLite; the coordinator does not
  consume a miner API today and exposes no miner-side control interface.
- Remote clients use SSH tunnels to the loopback coordinator; no LAN HTTP
  listener.

Because the coordinator already supports a loopback read-only JSON fetch and
must not be modified or deployed by this campaign, TST Swap Miner exposes a
separate read-only document on its own loopback Observatory listener:

```text
GET http://127.0.0.1:<observatory-port>/v1/coordinator
```

An operator can point a future/authorized coordinator adapter or existing
loopback `Fetcher` configuration at this URL. This campaign does not modify
the live coordinator or claim that the current coordinator UI already renders
these fields.

## Contract: `tst-miner-coordinator-v1`

- `schema_version`: integer `1`.
- `contract`: `"tst-miner-coordinator-v1"`.
- `read_only`: `true`. No lease acquire/release, heartbeat, pause/resume,
  configuration, shell or hardware operation is exposed.
- `generated_unix_ms`: export time.
- `source`: `{miner:"tst-miner", observatory:"observatory-v1",
  observatory_schema_version:1}`.
- `host`: `{id, platform, role}`. `id` is a stable non-reversible hash
  (`host-<fnv1a64>`) derived from local host facts unless
  `coordinator.host_id` overrides it. The raw hostname is never included.
  `role` is the operator-declared `mining`, `research` or `mixed` label.
- `capabilities`: booleans for `stable_host_identity`,
  `stable_device_identity`, `telemetry`, `device_telemetry`,
  `aggregate_performance`, `engine_identity`, `engine_qualification`,
  `guardian`, `watchdog`, `energy`, `history`, `node_integration`; plus
  `ownership: {mining:true, research:"unavailable",
  coordinator_lease:"unavailable"}`.
- `unavailable`: explicit list of unavailable capabilities
  (`research_ownership`, `coordinator_lease_visibility`,
  `telemetry_worker_snapshot` when no worker snapshot,
  `node_integration`/`history` when disabled).
- `health`: `{state, worker_active, worker_fresh, fresh, stale, age_ms,
  session_uptime_seconds, exit_reason}`.
- `freshness`: `{sampled_unix_ms, age_ms, threshold_ms:3000, fresh, stale,
  worker_active}`.
- `engine`: `{id, name, status, profile, memory_layout, implemented,
  qualification}`. SCH1 reports
  `implemented-qualified-single-GPU`; unavailable engines remain rejected by
  configuration.
- `aggregate`: `{useful_graphs_per_second, solver_graphs_per_second,
  useful_completed_graphs, solver_completed_graphs, accepted, rejected, stale,
  lost, submissions, energy_joules, energy_complete, power_watts,
  efficiency_g_per_joule, device_count}`. Missing measurements are `null`.
- `devices[]`: `{stable_id, id, uuid, pci, name, backend, architecture,
  engine, layout, state, guardian_state, guardian_reason, sampled_unix_ms,
  fresh, stale, throughput {useful_rolling_graphs_per_second,
  useful_cumulative_graphs_per_second, solver_rolling_graphs_per_second,
  solver_cumulative_graphs_per_second}, power_watts, core_temperature_c,
  hotspot_temperature_c, memory_temperature_c, utilization_percent,
  core_clock_mhz, memory_clock_mhz, memory_used_gib, memory_total_gib,
  efficiency_g_per_joule, shares}`. Stable identity prefers device `id`, then
  PCI, then name; UUID/PCI are included when available.
- `guardian`: `{enabled, state, reason, performance_degraded}`.
- `watchdog`: `{enabled, restarts, hangs}`.
- `ownership`: `{mode, mining_active, research_active:null,
  coordinator_lease:null, visibility:"miner-local", note}`. The miner does not
  claim to know coordinator leases or research ownership; both are explicitly
  null/unavailable until a separately authorized coordinator interface exists.
- `node`: copied read-only node status document or `null`.

## Versioning and compatibility

- Additive fields may be added within `schema_version: 1`; consumers must
  ignore unknown keys and tolerate unknown state strings.
- Semantic or unit changes require a new `schema_version`/contract name.
- Missing worker, stale samples, unavailable sensors and unsupported
  capabilities remain `null`/`false`/listed in `unavailable`, never invented.
- Loopback host trust and read-only method restrictions match the Observatory
  API. Remote coordinator access must use SSH tunneling or a separately
  authorized integration; no LAN bind or firewall change is performed.

## Mock integration test

`tests/coordinator_tests.cpp` and `tests/check_observatory_web.py` exercise
simulated 1/2/4/8-device snapshots, stable identities, fresh/stale/missing
telemetry, engine qualification, Guardian/watchdog state, ownership
visibility and unavailable capability reporting. No live coordinator was
contacted or modified.
