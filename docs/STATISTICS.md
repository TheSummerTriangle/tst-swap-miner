<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Persistent mining statistics

Persistent statistics are optional and disabled by default. Enable them with
`statistics.persist: true` in configuration or `--persist-stats` on the command
line, optionally with `--stats-path PATH` / `statistics.path`. The default path
is the user state directory:

- POSIX: `$XDG_STATE_HOME/tst-swap-miner/statistics.json` or
  `$HOME/.local/state/tst-swap-miner/statistics.json`.
- Windows: `%LOCALAPPDATA%\tst-swap-miner\statistics.json`.

The file is written by the supervising session process (or the direct session
when no watchdog is active), never by the mining worker's graph hot path.
Writes happen at session start, at completed worker-attempt checkpoints, and at
session finalization. Failures are reported as warnings and disable further
statistics writes for that session rather than interrupting mining.

## Record schema (`schema_version: 1`)

```json
{
  "schema_version": 1,
  "lifetime": {
    "sessions": 2,
    "graphs_completed": 123,
    "solver_completed": 124,
    "accepted": 4,
    "rejected": 0,
    "stale": 1,
    "lost": 0,
    "submissions": 5,
    "mining_uptime_ms": 120000,
    "energy_joules": null,
    "energy_complete": false
  },
  "open_session": null,
  "worker_attempt": null,
  "sessions": [
    {
      "id": "session-...",
      "started_unix_ms": 0,
      "ended_unix_ms": 0,
      "reason": "duration_limit",
      "attempts": 1,
      "graphs_completed": 0,
      "solver_completed": 0,
      "accepted": 0,
      "rejected": 0,
      "stale": 0,
      "lost": 0,
      "submissions": 0,
      "mining_uptime_ms": 0,
      "energy_joules": null
    }
  ]
}
```

- **Lifetime** totals are committed exactly once when a session finishes (or
  once when a crashed open session is recovered on the next load). They span
  sessions and worker restarts.
- **Session** records describe one invocation and its bounded history. The
  current unfinished session is stored under `open_session` with `attempts`
  count and all aggregate counters; completed sessions move to `sessions`.
- **Current worker-attempt** statistics are stored under `worker_attempt` while
  an attempt/service is active (serial, graph/share counts, elapsed worker
  uptime, optional energy). The Observatory worker snapshot/HTTP API remains the
  live per-attempt source; `worker_attempt` is the persisted copy. It is cleared
  on session finalization. After a watchdog restart a new attempt is recorded
  with the next serial and its own fresh counters.

`graphs_completed` is useful completed graphs; `solver_completed` includes
superseded/job-switch completions. `submissions` is queued shares. Missing energy
is never zero.

Energy accounting is additive and conservative:

- `energy_joules` keeps the original all-or-nothing meaning: it is present only
  when every contributing attempt or session has a complete valid reading.
- `energy_covered_joules` sums the valid readings that do exist, even when
  coverage is incomplete. It is paired with `energy_measured_joules` and
  `energy_estimated_joules` (hardware counter versus integrated board power) and
  `energy_source` (`measured`, `estimated`, `mixed`, `unknown` or
  `unavailable`).
- `energy_coverage` is `complete`, `partial` or `unavailable`.
  `energy_missing_attempts` / `energy_missing_sessions` record the uncovered
  contribution count.
- Lifetime `energy_covered_joules` accumulates valid covered energy across
  sessions independently of the conservative all-or-nothing `energy_joules`.
  A session with incomplete history therefore cannot erase a valid current
  session's energy.
- Current-session values come from the Observatory supervisor aggregate. Each
  worker attempt is consumed exactly once, so restarts do not double count
  energy. Retention trimming and downsampling only remove/merge samples inside
  the retained historical window and are reflected by coverage counts.

Board energy is GPU board energy. It is not total system electricity
consumption; the simulator/console labels integrated-power readings as
estimates and never adds an unmeasured whole-system quantity.

## Bounds, atomicity and recovery

- Session history is bounded to the most recent 32 sessions (configurable in
  the store for tests); lifetime totals continue to accumulate independently.
- Reads are bounded to 4 MiB (the original v1 record remained under 512 KiB; the
  cap was raised for bounded history). The record contains counters and timestamps only:
  no credentials, pool addresses, proofs, raw traffic or per-graph logs.
- Every write goes to `statistics.json.tmp`, is flushed/closed, then atomically
  replaced (`rename` on POSIX, `MoveFileExW(MOVEFILE_REPLACE_EXISTING)` on
  Windows). At most one temporary file is used.
- If the loaded file is malformed, truncated, unreadable, oversized or has a
  newer `schema_version`, it is renamed to `statistics.json.corrupt` (previous
  backup replaced), a startup warning is emitted, and a fresh v1 record is
  used. The session continues safely rather than crashing.
- If a previous process died with `open_session` present, the next load rolls
  that open session into history and lifetime exactly once with reason
  `recovered_incomplete`, clears the open record atomically, and does not count
  it again on subsequent loads.
- Attempt serials are deduplicated per session; the Observatory store consumes a
  finished worker attempt once; the session persistent wrapper records each
  supervisor attempt once. The CPU regression includes a synthetic fault/restart
  session whose two attempts produce lifetime `accepted == 2`, `attempts == 2`
  (not double counted), and corrupt-file recovery.

## Historical telemetry extension (Observatory 2.0)

The same version-1 statistics record now carries an optional `history` object
with its own `schema_version: 1`. Historical sampling is disabled by default
and requires `statistics.persist: true` and `statistics.history_enabled: true`.

Configuration (all optional):

| Field | Default | Range |
| --- | --- | --- |
| `statistics.history_enabled` | `false` | boolean; requires `statistics.persist` |
| `statistics.history_interval_ms` | `10000` | 1000–600000 |
| `statistics.history_retention_ms` | `86400000` | 60000–2592000000 (30 days) |
| `statistics.history_max_samples` | `512` | 16–4096 |
| `statistics.electricity_rate_per_kwh` | `null` | number 0–1000000 or null |
| `statistics.currency` | `"USD"` | 1–8 letters/digits/`.`/`_`/`-` |

The sampler runs on a separate session thread and reads the authoritative
Observatory snapshot response; it never runs on the solver/transport hot path.
Samples are bounded by retention and sample count. When the count exceeds the
bound, adjacent samples from the same session are downsampled: rates, power,
temperatures and efficiency are averaged; cumulative counters keep the latest
value; energy deltas are summed; `downsampled: true` is recorded. The
statistics read cap is 4 MiB for bounded history; malformed/truncated files,
newer top-level or history schema versions are backed up to `.corrupt` and
recovered fresh exactly like the v1 record.

`history` contains `schema_version`, `enabled`, `sample_interval_ms`,
`retention_ms`, `max_samples`, `downsampled`, `coverage`, `electricity` and
`samples[]`. Each sample records timestamp, session id, sample count, uptime,
rolling rates, cumulative session share counters, power, core/hotspot/memory
temperatures, efficiency, share latency, cumulative and per-interval energy,
energy completeness, pool state, worker activity/freshness and compact
per-device entries. Missing measurements are `null`.

`coverage` reports sample count, first/last timestamp, downsampling, missing
energy/power/temperature/efficiency/rate samples, incomplete-energy sample
count, gap count and contributing session IDs. Historical electricity
distinguishes the same four states:

- `energy_complete` is true only when every retained sample has a valid reading.
- `energy_coverage` is `complete`, `partial` or `unavailable`;
  `covered_samples` and `total_samples` make the coverage explicit.
- `board_energy_joules` / `board_energy_kwh` sum only valid covered deltas and
  remain useful when coverage is partial. `energy_measured_joules` and
  `energy_estimated_joules` split the covered total by source;
  `energy_unattributed_joules` covers legacy/unknown-source samples.
- `energy_joules` / `energy_kwh` retain their original all-or-nothing contract
  and stay `null` when coverage is incomplete.
- `estimated_cost` is the rate applied to covered board energy, and is labelled
  by `cost_coverage` (`complete` or `partial`) and `cost_is_estimate: true`.
  A missing measurement is never invented; `system_energy_joules` stays `null`
  because total system electricity is not measured.

Cumulative counters come from Observatory's supervisor-wide aggregate, which
consumes each completed worker attempt once, so watchdog restarts do not
double-count history counters. Session boundaries reset the cumulative energy
baseline while history retains previous sessions within retention. Incremental
energy deltas are computed only within one session; retention trimming and
downsampling are reflected in coverage, never re-summed as new energy.

## Relationship to other outputs

The legacy stdout JSON report, stderr event stream, Observatory loopback API,
Guardian diagnostics journal and console remain unchanged. Guardian's journal
is per-session and bounded separately; persistent statistics are the optional
cross-session record. Observatory 2.0 reads this same record for
`/v1/history`, `/v1/statistics`, `/v1/export.csv` and `/v1/export.json`; it does
not introduce a competing statistics store. Session/worker counters are accumulated from the existing
Observatory worker snapshots, so no new GPU queries or hot-path writes are
introduced. Retrieval/versioning is operator-managed; there is no automatic
upload, telemetry service or account requirement.
