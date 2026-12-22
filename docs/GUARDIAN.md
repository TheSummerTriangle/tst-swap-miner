<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Guardian operator and qualification handoff

Guardian uses the existing live-pool process watchdog. Enable it with
`--guardian-dir PATH`. Use the existing pool, worker and memory-layout
arguments. Guardian works with human and JSON output. Offline simulations
and explicitly unsupervised workers retain their existing behavior.

## Protection and controls

- Configure the live worker's PCI address with `--guardian-pci`. Set the
  available sensors individually with `--guardian-core-c`,
  `--guardian-hotspot-c`, and `--guardian-memory-c`. Zero disables an
  individual limit. The worker verifies the PCI address against the device it
  will use before it connects to the pool. Select thresholds appropriate to the
  board and sensor with the operator.
- Automatic VRAM protection arms only from authoritative memory-junction
  telemetry from the exact qualified device/driver pairing, with a conservative
  95 °C default (`memory_junction_c: 0`). Unqualified-driver, display-only,
  unsupported and unavailable telemetry never arms or becomes
  safety-authoritative. Configure a threshold with `--guardian-memory-junction-c
  N` or `guardian.memory_junction_c` (30–120 °C, above hysteresis). Unsupported,
  missing or stale telemetry is reported explicitly in the journal and console
  with its actual state (`armed`, `cooling`, `unsupported`, `unavailable`,
  `stale`, `fault` or `disabled`). Before a limit is armed, unavailable
  automatic telemetry does not block mining. An explicit limit or an armed
  automatic limit is fail-safe: missing or stale junction telemetry pauses
  mining and ends the session after five seconds. Cooling resumes only below
  the limit minus hysteresis for three seconds. Multi-GPU/Constellation status
  is attributed independently per device by PCI/UUID in the journal, console
  GPU panel and Observatory API.
- A configured sensor that reaches its limit stops the worker. Recovery
  requires every configured sensor to be at or below its limit minus
  `--guardian-hysteresis-c` (default 5 °C) for at least three seconds. A
  missing or stale configured reading blocks mining and ends the session if
  the readings stay unavailable for five seconds. A driver-reported lost GPU
  ends the session without attempting hardware recovery. On drivers that lack
  a sensor, omit that limit and record the coverage gap.
- Create an empty file named `pause` in the announced session directory to
  pause. Remove it to resume when temperatures permit. The interactive console
  `P`/`R` keys use the same marker in human interactive terminal sessions; the
  console never bypasses Guardian's thermal/sensor safety gate, so `R` cannot
  override a thermal, cooling, sensor-unavailable or stop protection. The
  supervisor stays alive while paused. Pausing closes the worker's pool
  connection and resumes with a fresh connection. Ctrl+C, SIGTERM or console
  `Q` ends the supervised session. The worker has five seconds to release its
  resources before force-stop.
- All replacement workers, including resumes, share
  `--watchdog-max-restarts` (default five). Solver faults, watchdog timeouts,
  and failed pool sessions use the existing bounded backoff. Pool and solver
  failures are recorded separately. A reported device loss, incompatible or
  unavailable device, or GPU memory allocation failure requires operator intervention. Configured duration is
  a wall-clock budget and continues to elapse while paused.
- `--guardian-min-gps N` warns after three consecutive eligible checkpoint
  windows below the configured floor. A window is eligible after 30 seconds of
  worker uptime, with active work at both ends and no increase in pool
  failures. This warning leaves restart decisions to the operator.
- Sustained abnormal graphrate or persistent solver retries (distinct from
  startup, ordinary job transitions, intentional pauses and network
  interruptions) request bounded automatic solver reinitialization: a fresh
  worker process and CUDA context with exponential cooldowns, two attempts by
  default. Cumulative statistics and diagnostics are preserved across attempts.
  If recovery fails, the session stops safely with `solver_recovery_failed`.
  Guardian thermal pauses and stops are always checked before a replacement
  worker starts.
- Device monitoring performs read-only driver queries. Guardian has no
  firmware, reset, reboot, clock, voltage, fan or power-control action.

## Logs and counters

Each launch records a private session directory under `--guardian-dir`. Use
the announced directory for pause control and `diagnostics.jsonl`. Guardian
rotates that journal near 256 KiB and retains two prior files per session. The
journal contains timestamps, classifications, transitions and counters.
Pool login, password, raw traffic and submitted proofs are excluded.
Retention across separate launches is managed by the operator.

Guardian emits concise `vram_protection` and `solver_recovery` events in the
Mocha console and journal, and exposes the effective VRAM guard state in the
GPU and network panels. The final Guardian event includes totals for completed
graphs, accepted, rejected and stale shares, pool failures, worker restarts,
solver recoveries, and watchdog hangs.
The supervisor accumulates counters from atomic worker checkpoints every five
seconds and on graceful exits. Forced termination can lose progress since the
last checkpoint. Explicit graph and share budgets are reduced using the
checkpointed counters before a replacement worker starts. Guardian assigns a
separate nonce class to every worker attempt, including after cooling or
manual pause, so a recently repeated pool template does not replay work from a
previous attempt in the same supervised run.

## Qualification

1. Run the CPU CTests, including the injected thermal, pause/resume, watchdog,
   log rotation, rate warning, and counter accumulation cases. Compare both
   package layouts with the qualified SASS, PTX and CUDA section hashes.
2. On each approved OS, confirm the configured PCI address and verify each
   driver's reported sensor, including the behavior for unavailable sensors.
   Confirm both explicit 8G and 12G selections with a controlled workload.
3. Under an exclusive GPU lease and operator-approved temperature thresholds,
   run a bounded A/B comparison with and without Guardian. Record useful
   graphs/s, board energy, graphs/J and CPU overhead. Use approved worker
   credentials and keep raw logs private.
4. Exercise thermal stop and cooldown with an injected or safely lowered
   software threshold. Verify no mining progress during the pause, reconnect
   on resume, that no old proofs are replayed, and that restart storms terminate
   with a reason in the journal. Exercise SIGINT and SIGTERM while paused and
   during worker recovery. Recheck accepted proofs independently.

The CPU cases use synthetic snapshots and an inert worker. They perform no
mining and make no claim about physical sensor coverage or runtime overhead.
