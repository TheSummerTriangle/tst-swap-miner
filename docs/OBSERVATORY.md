<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Observatory v1

Observatory is the local telemetry model for the terminal display, explicit
telemetry JSON, and the monitoring API. The existing research events on
stderr and final CLI JSON report on stdout keep their existing schemas,
including `--profile-pool`.

## Enabling and reading telemetry

Add `--monitor-port 9410` to an explicitly started session. No listener opens
when that option is omitted. The only bind address is IPv4 `127.0.0.1`. The
option takes a port between 1024 and 65535. The session fails before mining if
that port is already occupied. In supervised mining the listener belongs to
the watchdog parent and remains available while workers restart or pause. Worker
board readings are historical during a pause. It
closes when the parent exits.

```sh
curl -fsS http://127.0.0.1:9410/v1/telemetry
```

`GET /v1/telemetry` returns UTF-8 JSON with `Cache-Control: no-store`.
`HEAD` returns the corresponding headers. Use HTTP/1.1 with
`Host: 127.0.0.1:PORT` or `Host: localhost:PORT`. Other resources return
404 and mutation methods return 405. Requests with an origin, non-loopback
host, or nonempty body are refused. There is no CORS support. The endpoint
uses process-local host trust. Do not proxy it off-host. Responses exclude
pool addresses, logins, credentials, proofs, and raw protocol frames.

Poll at one second or slower. The listener serves one request at a time,
with an eight-connection listen backlog, a 4096-byte request-header budget,
and a 750 ms I/O deadline. It closes overlong or incomplete requests.
It does not hold streaming subscriptions or retain client state.

`--telemetry-json` emits the same versioned worker payload as
`{"event":"telemetry","schema_version":1,"worker":{...}}` on stderr at the
selected `--report-interval-ms` and on graceful exit. Use `--output json`
to request the legacy machine stream and this optional additional event
together. The HTTP envelope supplies parent watchdog and Guardian state.
Those lifecycle events also remain on the machine stream.

## Response contract

Field names identify units. Counters are unsigned JSON integers. Rates,
temperatures, energy and elapsed time are numbers or `null`. A missing
measurement is represented as `null`. A zero counter is an observation.
JSON clients should tolerate new keys and unknown state strings in v1.
Semantic or unit changes require a new API version. Clients that require
lossless integers beyond 2⁵³ should use a JSON parser with exact integers.

| Location | Contract |
| --- | --- |
| `schema_version` | Integer `1` |
| `session` | Wall-clock session uptime in seconds, state, exit reason, worker activity and freshness flags |
| `session.aggregate` | Session-wide graph and share counters across observed worker attempts, and solver/useful session rates using supervisor uptime |
| `watchdog` | Whether a supervisor is enabled, restart count, and detected hangs |
| `guardian` | Protection state, most recent transition reason, and performance-degradation flag |
| `worker` | Latest sample from the current or most recently stopped worker, or `null` before the first publication |
| `worker.throughput` | Graph starts, solver and useful completions, rolling and cumulative rates |
| `worker.job_switch` | Job replacements, graphs dropped and completed after replacement, and time spent in superseded trim/search/recovery where measured |
| `worker.shares` | Submitted, accepted, rejected, pool-stale, locally stale, lost, verified solution and queue-overflow counters |
| `worker.pool` | Connection phase, endpoint index, reconnects, failovers, failures, timeouts, protocol and authentication failures, pending submissions, and most recent share round trip in milliseconds |
| `worker.boards` | Aggregate board watts, board joules, and rolling useful graphs per joule and per kWh where attributable |
| `worker.devices[]` | PCI or backend-local identity (`id`), backend, display name, architecture, engine, layout, sample timestamp, runtime state, Guardian state/reason, throughput where attributable (rolling/session), temperatures, power, utilization, clocks, VRAM, energy, efficiency, and optional per-device share counters |

Solver throughput includes graphs that reached publication after their job
was replaced. Useful throughput counts completions on the current job.
Dropped graphs and superseded completions are separate loss counters. The
relay supplies superseded stage timings. Generic and offline solvers display
those measurements as unavailable. A share round trip measures send-to-result
time for a share on the current connection. It is not a synthetic ping.
It resets on reconnect. The endpoint index is zero-based and unavailable for
offline sessions.

Worker rates use a rolling window of about 10 seconds once enough samples
exist, and cumulative rates use worker uptime. The actual rolling span is
included. The supervisor-wide denominator includes restart backoff and pauses.
The worker sequence resets per attempt and `sampled_unix_ms` records the
publication time. During pauses and backoff, the API can show the last worker
snapshot with `worker_active` false. Clients should also check `worker_fresh`
before presenting a reading as current. A forced termination can lose progress
since the last publication. The final API snapshot is ephemeral. Use existing
CLI output and Guardian diagnostics for durable results.

Board power is in watts, temperatures in °C, utilization in percent, clocks
in MHz, and memory in GiB. Energy is in joules for the sampled worker interval.
`energy_source` is `hardware_counter`, `integrated_power`, or `null`.
The session aggregate also carries additive `board_energy_joules`,
`energy_measured_joules`, `energy_estimated_joules`, `energy_source`,
`energy_coverage`, `energy_attempts` and `missing_energy_attempts`; the
original `energy_joules`/`energy_complete` fields retain their all-or-nothing
meaning. Board energy is not total system electricity.
Efficiency aligns the useful graph delta with the board energy delta over
successive samples within 1.5 seconds of the reported graph interval and is unavailable when those intervals cannot be aligned.
Graphs per kWh is graphs per joule multiplied by 3,600,000. Device metrics
currently cover a single CUDA board or an offline CPU reference with no board
sensors. Supervisor session counters span workers. Board-energy readings do
not accumulate across device resets or replacement workers.

## Observatory 2.0 additions

Observatory 2.0 (stacked on the Mocha Console 2.0 branch) adds an embedded
local dashboard at `/` plus `/v1/history`, `/v1/statistics`,
`/v1/export.csv`, `/v1/export.json` and `/v1/coordinator` on the same loopback
listener. The dashboard is self-contained (no CDN, external assets or internet
requirement) and remains read-only. Observatory stays disabled unless
`--monitor-port`/`observatory.monitor_port` is set, binds only to `127.0.0.1`,
and never exposes pause/resume, configuration mutation, shell commands or
hardware controls. Remote access is through SSH tunneling only.

Additive v1 fields: `miner` (profile/engine/layout/mode/history flag),
`session.aggregate.submissions`, `session.aggregate.energy_joules` /
`energy_complete`, `worker.pool.connected`, device `pci`/`uuid`,
`integrations.pool` / `integrations.block_semantics`, and `node` (optional
read-only Swap node status). Existing v1 semantics are preserved.

See [OBSERVATORY-2.md](OBSERVATORY-2.md), [OBSERVATORY-API.md](OBSERVATORY-API.md),
[MICROPOOL-NODE.md](MICROPOOL-NODE.md) and
[COORDINATOR-CONTRACT.md](COORDINATOR-CONTRACT.md). CPU-only regressions:
`observatory-history`, `observatory-coordinator`, `observatory-web`,
`observatory-node`, `observatory-history-cli`.

## Development handoff

1. The transport emits `stratum::TelemetrySample` from the same counters as
   its legacy reports, approximately once a second and at shutdown.
   The relay fills solver/current-job and job-switch counters without adding
   GPU work. `Protocol` measures share round-trip time at response matching.
2. `observatory::Feed` owns a latest-value mailbox and a bounded rolling
   history. The existing asynchronous board sampler supplies measurements.
   Feed derives rates and efficiency off the transport and solver threads,
   then publishes to the console, JSON sink, or both. The console still uses
   the existing event stream for contextual events such as job notices.
3. A supervised worker writes one atomically replaced snapshot at a time in a
   private local directory. `observatory::Store` adds supervisor lifecycle
   information and accumulates observed completed attempts. `MonitorApi`
   only serializes a view of this store. It has no mining-control authority.
4. For a second GPU backend or CPU mining, publish explicit backend identity,
   per-device counters, and optional samples through the feed. Add attribution
   before producing multi-device rates or aggregate efficiency. Do not
   apportion global counters across boards. A desktop client should use the
   HTTP contract. A MicroPool or coordinator extension should supply a distinct
   source with declared units and sampling boundaries. Preserve v1 field
   semantics and add new optional fields or a separate version as needed.

Multi-device clients may receive additive device fields (`engine`, `state`,
`guardian_state`, `guardian_reason`, `sampled_unix_ms`, per-device
`throughput`, optional `shares`) and an aggregate multi-device efficiency when
every required rate/power measurement is present. Missing fields remain `null`.
The Mocha console tests simulated 1/2/4/8-device snapshots; the production
runtime still has one solver device, so multi-GPU aggregation is not live
evidence. Optional display-only native thermal telemetry (`--advanced-thermal`)
is additive to the same snapshot and never changes Guardian inputs; see
[OBS-003D-THERMAL.md](OBS-003D-THERMAL.md). See [CONSOLE.md](CONSOLE.md) and
[STATISTICS.md](STATISTICS.md).

Run `observatory-model` for rate, loss, efficiency-unit, null, and aggregate counter checks.
Run the `observatory-api` regression with the CPU stand-in to verify loopback,
HTTP methods and origin checks, slow-client bounds, null sensors, restart
continuity, aggregate counters, and compatibility with the legacy JSON stream.
Then verify both packaged CUDA layouts against the qualified image hashes.
Native Windows terminals and sockets, physical GPU sensor coverage, and live
overhead require operator-approved qualification on their target systems.
