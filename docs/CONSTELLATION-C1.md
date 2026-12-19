<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Constellation C1 — CPU-only supervisor and ownership harness

**Status: CPU-only implementation. No CUDA kernel, solver binary, pool connection, GPU device or hardware was used.** This is the first implementation gate of the TST research CGM-001 architecture: a backend-neutral supervisor and deterministic ownership harness with simulated device workers.

## Scope and non-goals

In scope:

- N-device registration from `N = 1` upward; no two-GPU special case.
- Stable identity and per-device layout admission.
- Immutable nonce-class ownership within an ownership epoch.
- Device add/remove/pause/resume/restart/attempt accounting.
- Supervisor snapshot, crash/restart restoration and surviving-worker adoption.
- Orphan detection and stale candidate rejection.
- Aggregate per-device telemetry.
- Checked arithmetic, nonce exhaustion and no 21-class cap.
- Adversarial ownership tests.

Out of scope for C1:

- Starting real miner processes or GPU workers.
- Pool communication or live mining.
- CUDA context creation or kernel changes.
- Performance, energy or scaling measurement.
- Autotuning, Guardian or Observatory runtime wiring.
- The C2/C3 qualification gates.

## Files

| File | Purpose |
| --- | --- |
| `include/tst/constellation.hpp` | Public C1 types, `NonceClass`, `Supervisor` |
| `src/constellation/supervisor.cpp` | Ownership ledger, state machine, snapshot/restore, telemetry |
| `tests/constellation_tests.cpp` | CPU-only adversarial ownership and lifecycle tests |
| `CMakeLists.txt` | `tst_constellation` library and `constellation-ownership` test |
| `docs/receipts/2026-12-14-constellation-c1/` | Test summary and SHA-256 manifest; raw logs private |

The library is host-only and links no CUDA target. It does not modify the ship solver, `research/x10.17-relay`, the launcher, the pool client or any qualified binary.

## Ownership model

### Ownership epoch

An ownership epoch is bound to one effective pool header:

```text
epoch(header, nonce_bits, class_capacity, max_attempts)
```

`header` is the effective `pre_pow` identity (in production, a SHA-256 of the exact header bytes). The epoch fixes:

- the nonce domain `[1, 2^nonce_bits)`;
- the class stride/residue capacity;
- the maximum attempts per device;
- immutable assignments `(device_id, attempt) -> residue`.

`class_capacity` is the residue space. With default `4096` and a 32-bit domain, each class has roughly one million nonces. There is **no 21-class limit**. The capacity is explicit and checked; if it cannot support the requested devices/attempts, allocation fails closed.

### Class assignment

For a class with residue `r` in `1..class_capacity`:

```text
first  = r
stride = class_capacity
nonce(k) = first + k * stride
limit  = 2^nonce_bits
```

`NonceClass` enforces:

- `stride > 0`, `first in [1, limit)`, `next in [first, limit]`;
- checked progression, no wrap;
- `take()` returns no value at exhaustion;
- `contains(nonce)` for attribution;
- `remaining()` and explicit exhaustion;
- conservative overlap detection: same-stride classes are compared exactly; different strides are reported as overlapping because C1 cannot prove disjointness.

Within one epoch, an existing `(device, attempt)` assignment is returned unchanged. Classes are never renumbered. A device added mid-epoch consumes a new unused residue; a restart consumes a new residue; a retired residue is not reused. If residues run out, the supervisor returns capacity exhaustion; it does not clamp or overlap.

### Device lifecycle

| Event | Ownership behavior |
| --- | --- |
| Add before header | Device admitted; class assigned at `begin_header` |
| Add during header | New residue allocated; existing assignments unchanged |
| Remove | Assignment retired; counters retained in telemetry; class not reused |
| Re-add removed device | Device record updated; new residue allocated; old class remains retired |
| Pause | Assignment and cursor retained; no new graphs/candidates; resume continues the same class |
| Restart/attempt | Old assignment retired; new attempt gets a new residue; only the supervisor allocates |
| Max attempts exhausted | Device quarantined; no further class allocation |
| Capacity exhausted | Add/restart fails closed or quarantines; no clamping |

### Header retirement and reappearance

`end_header()` retires the active epoch and records a durable tombstone for that header. `begin_header()`:

- returns `existing` for the current header (idempotent);
- returns `reappeared_retired` for a header in the durable retired set;
- starts a new epoch only for a new header.

The recent-header deque is a bounded convenience cache; retirement tombstones are durable in the ledger. A header that reappears after recent-cache eviction is therefore still refused. `replay_allowed(header)` is false for an active or retired header.

The C1 policy is **fail closed** on a reappearing retired header. It does not silently reset the nonce cursor or reuse the old classes. A future production policy may expose an explicit operator acknowledgment, but only with a new ownership decision.

## Supervisor recovery and process isolation

### Snapshot/restore

`Supervisor::snapshot()` serializes:

- config, current epoch/header, next epoch/residue;
- per-device identity/layout/state and attempt;
- assignment residue/class cursor;
- restart-pending state;
- counters and energy samples;
- retired-header tombstones;
- seen nonce/proof ledgers.

`Supervisor::restore()` reconstructs the exact state. Before accepting a snapshot it validates cross-device ownership: device IDs, UUIDs and PCI identities must be unique; assignment residues must be unique and non-overlapping; each assignment class must match its residue; and the next-residue counter must follow the allocated residues and stay inside the class capacity. A restored worker keeps its nonce cursor and can continue; the duplicate proof ledger survives, so a proof seen before the crash is still a duplicate.

### Surviving-worker adoption and orphaning

`reconcile_survivors(live_device_ids)` models supervisor recovery:

- a configured worker present in the live set is adopted and remains mining;
- a configured worker missing from the live set is marked `orphaned`, its assignment retired, and submissions from it are rejected;
- a live identity that was never configured is not adopted;
- removed/quarantined workers are not resurrected.

This is simulated process isolation: each worker owns independent state, and a pause/restart/orphan/removal on one device does not change another device's class or counters. C1 does not spawn OS processes; that is C2.

### Restart authority

`request_restart(device, Authority, reason)` is the only restart entry point. Guardian, watchdog and operator requests are requests; the Supervisor allocates the new attempt/residue. Two requests while a restart is pending coalesce into one attempt (`coalesced`), so competing authorities cannot consume two classes. `complete_restart` transitions the worker back to mining. Exhausted budgets quarantine the device.

## Candidate attribution and duplicate prevention

A `Candidate` carries:

```text
device_id, header_hash, epoch, attempt, nonce, job_generation, proof_hash
```

`Supervisor::submit` rejects:

- a different/stale header, epoch or job generation;
- an unknown device;
- a paused, removed/quarantined or orphaned device;
- a non-mining or restart-pending worker;
- a wrong attempt;
- a nonce outside the assigned class;
- a proof hash already seen for the header.

A graph nonce can legitimately carry more than one distinct proof. The golden nonce `217` has two. `submit` therefore keys duplicate detection on `(header_hash, proof_hash)`, not on the nonce; distinct proofs for the same nonce are accepted independently, while a repeated proof hash is rejected.

An accepted candidate is attributed to exactly one device/attempt/class. The ledger does not submit, pool, verify consensus or serialize proofs; those remain production responsibilities.

## Telemetry

`Supervisor::telemetry()` provides:

- per-device state, attempt, residue, cursor, remaining nonces, graphs, candidates, shares, energy;
- aggregate graphs/candidates/shares;
- aggregate energy only from active devices with valid measurements;
- `energy_complete` only when every mining device has a valid measurement;
- active/paused/quarantined/removed/orphaned counts.

It does not apportion a global counter across devices. It does not fabricate a total from incomplete energy.

## Invariants and test mapping

| Invariant | Test |
| --- | --- |
| No nonce-class overlap | `n_device_ownership`, `nonce_and_arithmetic` |
| Same-stride overlap is detectable | `nonce_and_arithmetic` |
| Immutable assignment within an epoch | `epoch_immutability_and_reappearance` |
| Add/remove/re-add does not renumber or reuse | `device_lifecycle_and_class_reuse` |
| Pause/resume preserves the class | `device_lifecycle_and_class_reuse` |
| Restart attempts get new classes | `device_lifecycle_and_class_reuse`, `restart_budget_and_capacity` |
| Competing restart authorities coalesce | `device_lifecycle_and_class_reuse` |
| Exhausted restart budget quarantines | `restart_budget_and_capacity` |
| Capacity exhaustion fails closed | `restart_budget_and_capacity` |
| Retired header reappearance fails closed | `epoch_immutability_and_reappearance` |
| Snapshot/restore preserves cursor, counters and duplicate proof ledger | `crash_restart_and_orphans`, `restart_pending_survives_snapshot` |
| Multiple distinct proofs for one nonce; duplicate proof rejected | `multiple_proofs_same_nonce`, `candidate_attribution` |
| Restore rejects overlapping residues, invalid next-residue counters and duplicate device identities | `restore_rejects_corrupt_ownership` |
| Orphaned workers cannot submit | `crash_restart_and_orphans` |
| One device's pause/restart/removal does not stop another | `process_isolation` |
| Stale/wrong-device/out-of-class candidates rejected | `candidate_attribution` |
| Aggregate telemetry does not apportion or fabricate complete energy | `telemetry_aggregation` |
| Mixed 8G/12G layout and duplicate identity rejection | `mixed_layout_and_identity` |
| N devices from 1 to 8 | `n_device_ownership` |
| Nonce exhaustion never wraps | `class_exhaustion_does_not_wrap` |
| Checked arithmetic and config bounds | `nonce_and_arithmetic`, `config_validation` |

The test executable reports **645 assertions**.

## Test receipt

CPU-only CMake/CTest run on 2026-12-14:

- configure: `cmake -S . -B <build> -DCMAKE_BUILD_TYPE=Release -DTST_ENABLE_CUDA=OFF -DBUILD_TESTING=ON`
- build: `cmake --build <build> --parallel 1`
- test: `ctest --output-on-failure`
- result: **24/24 tests passed** in 26.00 s, including `constellation-ownership`
- `tst-constellation-tests`: **645 ownership assertions passed**

The 24-test count is production handoff `main` at `c40f25b54d4cd723053500017359c31462cb193d` (23 tests) plus `constellation-ownership`. Raw logs are retained in the private evidence store; the committed receipt contains the summary and SHA-256 manifest.

## Remaining blockers / next gate

C1 deliberately does not:

- spawn real worker processes or isolate OS process groups;
- implement IPC job/nonce/candidate messages;
- connect to a pool or run a real scheduler;
- modify or qualify the CUDA solver;
- measure performance, energy or scaling.

C2 is the single-GPU no-regression wrapper: run the existing qualified miner under the supervisor with one UUID and prove pass-through behavior before any N>1 hardware run.

C1 also does not settle the production persistence format, real supervisor-adoption protocol, or host-side candidate verification path. Those must be reviewed before C2/C3.
