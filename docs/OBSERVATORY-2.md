<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Observatory 2.0 — Mining Intelligence

**Campaign branch base:** `production/mocha-console-2` at
`3677c8da4dd7f50199a882b21afba2535a8f9db8` (open PR #32, Mocha Console 2.0,
mining profiles and persistent statistics). The campaign is stacked on that
branch so it neither duplicates nor overwrites PR #32. PR #32 must merge first;
this branch can then be retargeted to `main`. The merged Constellation C2 work
in PR #31 and the current `main` were inspected but not modified.

This campaign adds a local monitoring dashboard, historical telemetry,
optional read-only Swap node integration, and a miner-side read-only contract
for the existing TST GPU Control Center (`tst-gpu` on the reference host). No CUDA kernel,
solver binary, launcher, release package or qualified baseline changed. No GPU
execution, live pool/node/coordinator session, hardware change, production
deployment or self-merge was performed.

## 1. Embedded local web dashboard

The dashboard is served by Observatory's existing loopback HTTP listener. It is
not a separate service, adds no external dependency or CDN asset, and requires
no internet access.

Enable Observatory explicitly with `observatory.monitor_port` or
`--monitor-port PORT` (1024–65535). **Observatory remains disabled by default.**
The listener binds only to IPv4 `127.0.0.1`.

| Resource | Purpose |
| --- | --- |
| `GET /` | Self-contained Catppuccin Mocha dashboard (HTML/CSS/JS/SVG embedded in the binary). |
| `GET /app.css`, `/app.js`, `/favicon.svg` | Static assets. No external URLs, fonts, scripts or images. |
| `GET /v1/telemetry` | Authoritative Observatory snapshot envelope (v1, additive fields). |
| `GET /v1/history` | Bounded historical samples, coverage, electricity metadata. |
| `GET /v1/statistics` | Existing persistent statistics record (lifetime/sessions/history). |
| `GET /v1/export.csv` | Historical samples CSV download. |
| `GET /v1/export.json` | Read-only JSON export containing telemetry, history and statistics. |
| `GET /v1/coordinator` | Versioned miner-side contract for the TST GPU Control Center. |

`HEAD` is supported for every resource. Only `GET` and `HEAD` are accepted;
mutation methods return `405`. Requests with an `Origin`, non-loopback `Host`,
request body or transfer encoding are refused. There is no CORS support.

### Dashboard coverage

- Live per-device and aggregate graph rate, power, efficiency, energy and share
  statistics (accepted, rejected, stale, lost, submitted).
- Per-device identity (stable id/UUID/PCI), name, architecture, engine, memory
  layout, state, Guardian state/reason, temperatures (core/hotspot/memory),
  utilization, clocks, VRAM and optional per-device shares.
- Aggregate and per-device profile/engine/layout metadata from the miner.
- Guardian protection and watchdog state, restart/hang counters.
- Pool connectivity, reconnects/failovers, failure/timeout/protocol/auth
  counters and measured share round-trip latency.
- Optional Swap node identity, synchronization, height/target, difficulty,
  peers, observed chain blocks and confirmations.
- Historical charts for graph rate, power, temperature and efficiency drawn by
  vanilla JavaScript canvas code; missing samples break the line instead of
  being plotted as zero.
- Mining uptime, completed session history, lifetime totals, historical energy
  and optional electricity cost estimates from a user-configured rate.
- CSV/JSON export and responsive desktop/mobile layouts with a Catppuccin
  Mocha palette.
- Explicit `unavailable` / `stale` / `missing` presentation. The dashboard
  keeps the last sample visible during an API outage and marks it stale rather
  than fabricating zero values.

The dashboard reuses the authoritative Observatory snapshot model. The Mocha
Console 2.0 additions from PR #32 remain intact; this campaign adds the web
surface, history, node view and coordinator contract around them.

## 2. Historical telemetry

Historical collection extends the existing `stats::Store` (persistent
statistics) rather than creating a competing statistics system. It is optional
and requires `statistics.persist: true` plus `statistics.history_enabled: true`.

- Asynchronous sampler thread in the supervising session (or direct session),
  off the solver/transport hot path, using the authoritative Observatory
  snapshot response.
- Bounded by `statistics.history_max_samples` (16–4096, default 512) and
  `statistics.history_retention_ms` (60 s–30 days, default 24 h).
- Configurable sampling interval `statistics.history_interval_ms`
  (1 s–10 min, default 10 s).
- Old samples beyond retention are removed; when the sample count still exceeds
  the bound, adjacent samples from the same session are downsampled
  (rates/power/temperature/efficiency averaged; cumulative counters latest;
  energy deltas summed; `downsampled: true`).
- History carries its own `schema_version: 1` inside the existing version-1
  statistics record. A malformed or newer history object is backed up as
  `.corrupt` and recovered fresh, matching the existing statistics policy.
- Explicit coverage records sample count, first/last time, downsampling,
  missing energy/power/temperature/efficiency/rate samples, incomplete-energy
  sample count, gap count and contributing session IDs.
- Energy coverage is explicit rather than all-or-nothing. `energy_complete`
  still means every retained sample has a valid board-energy reading, while
  `energy_coverage`, `covered_samples` and `total_samples` describe partial
  coverage. `board_energy_joules` / `board_energy_kwh` sum only valid covered
  deltas and remain useful when coverage is partial; `energy_joules` /
  `energy_kwh` preserve the original null-on-incomplete contract.
  `energy_measured_joules` and `energy_estimated_joules` distinguish hardware
  counters from integrated board power. Estimated cost is
  `covered_board_kwh * electricity_rate_per_kwh`, labelled by `cost_coverage`
  and `cost_is_estimate`; no missing measurement or system-wide electricity is
  fabricated.
- Cumulative counters come from Observatory's supervisor-wide session
  aggregate, which consumes each completed worker attempt exactly once. A
  watchdog restart therefore does not double-count accepted shares, graphs,
  uptime or energy.
- Session boundaries are preserved: a new session starts a fresh cumulative
  energy baseline; history retains previous sessions within retention.

## 3. MicroPool and Swap node integration

The actual interfaces were inspected before designing anything; see
[MICROPOOL-NODE.md](MICROPOOL-NODE.md) for details and source references.

- **MicroPool:** exposes a newline-delimited mining TCP protocol
  (`login`/`getjobtemplate`/`submit`) and a loopback control trigger port that
  only causes a template refresh. It has no read-only status, connected-worker
  or pool-wide performance API. Therefore the miner exposes only its own
  observed pool connectivity/latency/reconnect telemetry and marks pool
  identity, connected-worker statistics, pool-wide performance and block
  candidate status explicitly `unavailable`.
- **Swap node:** optional read-only HTTP JSON-RPC `/json_rpc` monitor calls only
  `get_info` and `get_last_block_header` (read-only). It records node
  synchronization, blockchain height/target, network difficulty, peers,
  network/version identity, observed non-orphan chain blocks and confirmations.
  It never calls `submitblock`, wallet RPC or any mutating method.
- Endpoint scope is narrow: `http://localhost:PORT` or loopback IPv4 by default;
  RFC1918 private IPv4 literals only with `node.allow_lan: true`; no DNS names,
  HTTPS, credentials, query strings or arbitrary paths. Monitoring is disabled
  by default and never auto-discovered.
- Block semantics are separated and labelled: locally discovered proofs
  (`worker.shares.verified_solutions`), pool-accepted shares
  (`worker.shares.accepted`), block candidates (explicitly unavailable), node
  observed chain blocks (`node.blocks.observed`, attribution unavailable) and
  confirmations (`node height - block height`, threshold-configurable). An
  ordinary accepted share is never promoted to a candidate or confirmed block.
- Node disconnect marks data stale with a sanitized error category and
  `consecutive_failures`; recovery clears the error, increments `recoveries`
  and resumes confirmations. Mining is unaffected; MicroPool is not required
  for normal mining and the mining protocol was not modified.

## 4. TST GPU Control Center compatibility

The existing coordinator on the reference host was inspected: it binds loopback
`127.0.0.1:8420`, authenticates bearer tokens, exposes `/v1/health`,
`/v1/status`, `/v1/overview`, `/v1/machines`, `/v1/telemetry` and a sampler
stdin/stdout JSON protocol, and supports a loopback `fetch_url` for machine
samplers. No live coordinator was modified or deployed.

Miner-side integration is a read-only `GET /v1/coordinator` document on the
same loopback Observatory listener. See
[COORDINATOR-CONTRACT.md](COORDINATOR-CONTRACT.md) for the full contract. It
provides stable host/device identities, versioned telemetry and capabilities,
health/freshness, per-device and aggregate performance, engine identity and
qualification, Guardian/watchdog state, and honest mining/research ownership
visibility (`mining_active` local; research/coordinator lease explicitly
`unavailable`). Mock integration tests exercise the contract for simulated
1/2/4/8-device snapshots and stale/missing data.

## 5. Security and resource boundaries

- Observatory and node monitoring are disabled by default; bind is loopback
  only; no firewall or network exposure changes are made.
- Dashboard and API are strictly read-only. There is no remote pause/resume,
  shell command, configuration mutation or hardware control endpoint.
- Remote access is documented through SSH tunneling only:
  `ssh -N -L 9410:127.0.0.1:9410 host` and then browse
  `http://127.0.0.1:9410/`. Do not proxy or bind off-host.
- Pool credentials, pool endpoints, private configuration paths, node endpoints
  and raw evidence/logs are not emitted by the API or dashboard. The host
  identity in the coordinator contract is a non-reversible hash unless
  explicitly overridden with `coordinator.host_id`.
- Request header budget remains 4096 bytes (now also max 64 headers and max 256
  target bytes), response timeout 750 ms, listen backlog 8, one request at a
  time. History storage is bounded by samples, retention and the 4 MiB
  statistics read cap; dashboard polling is minimum 1000 ms
  (`X-Min-Poll-Interval-Ms: 1000`).
- Historical sampling, node polling and API serving run on separate threads
  with bounded timeouts; the mining/solver hot path is untouched.

## 6. Validation and remaining gates

CPU-only tests and simulated integration tests cover dashboard/API responses,
missing/stale telemetry, simulated 1/2/4/8-device snapshots, history retention
and restart continuity, energy/electricity calculations, node
disconnection/recovery, block semantics, coordinator compatibility, access
controls/malformed requests, resource limits and offline assets. The retained
receipt is in
`docs/receipts/2026-12-14-observatory-2/`.

Not established by this campaign (requires separate authorization/target
qualification):

1. Live GPU mining with the dashboard enabled and measured overhead.
2. Live MicroPool/Swap node integration on an authorized host, including real
   node RPC responses and long-duration confirmation/reorg behavior.
3. Live TST GPU coordinator consumption/adaptation and deployment; no live
   coordinator change was made.
4. Native Windows socket/process/console behavior for the new node monitor and
   dashboard.
5. Actual multi-GPU mining orchestration (simulated display only; still
   rejected by configuration).
6. Block-candidate detection from proofs; currently explicitly unavailable
   because MicroPool exposes no candidate status and the mining protocol was
   not changed.
7. Performance/energy claims or production deployment.

## 7. Deferred items

- Per-share block-candidate attribution requires a protocol or pool-side
  candidate signal; deferred rather than inferred from accepted shares.
- MicroPool connected-worker/pool-wide metrics require a new read-only
  MicroPool API; unavailable today.
- Direct HTTPS/TLS or remote node RPC is intentionally not implemented.
- Live coordinator adapter changes are deferred to a separately authorized
  coordinator deployment.
