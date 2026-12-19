<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Constellation C3 — Linux production integration

**Status:** Linux N-device orchestration is integrated in source and verified with
real OS worker-process IPC, adversarial ownership/duplicate tests, synthetic
CUDA discovery and loopback pool fixtures. **Physical multi-GPU qualification
and native Windows C2 process/IPC qualification have not been executed.**
Physical support is not claimed from CPU tests, mock workers or synthetic
drivers.

## C4 update (native Windows)

Native Windows C2 process management, Job Object containment, bounded overlapped
named-pipe IPC, the worker adapter, launcher dispatch and production session
integration are implemented and verified in [CONSTELLATION-C4.md](CONSTELLATION-C4.md).
The Linux C3 implementation is preserved; physical multi-GPU qualification
remains pending on both platforms.

## Audit of the RC-001 shipping architecture

Before C3 the production package contained:

- C1 (`Supervisor`, nonce classes, snapshot/restore) and C2 (`RuntimeSupervisor`,
  POSIX process groups, bounded JSON IPC, UUID admission, CPU proof verification,
  canonical duplicate protection, crash/heartbeat restart, recovery/orphan
  reconciliation) as tested libraries.
- Production configuration rejected `multi_gpu.enabled`, `multi_gpu.devices`,
  non-zero `device.index` and `device.uuid`.
- `tst-session`/shipping binary only ran one GPU at ordinal 0; no live solver
  IPC worker adapter, no single-pool multi-device orchestration, no per-device
  Guardian wiring or live multi-device Observatory/Mocha path.
- Windows C2 process execution was disabled pending native
  `CreateProcessW`/Job Object + bounded-pipe qualification.

## Implemented production path (Linux)

1. **Configuration and stable selection** (`src/config/config.cpp`,
   `include/tst/device_selection.hpp`):
   - accepts `device.index`, `device.uuid`, `multi_gpu.enabled` and
     `multi_gpu.devices` containing stable GPU UUIDs or decimal ordinals;
   - resolves every selection to a stable backend-qualified ID
     (`cuda:<UUID>`), rejects missing/ambiguous/duplicate identities and
     overlapping nonce ownership, applies the shared VRAM admission policy per
     device, and supports mixed 8G/12G layouts through the compact solver
     package;
   - fails closed on Windows for multi-GPU/explicit-device selection until
     native C2 process and bounded IPC qualification is complete.
2. **Launcher dispatch** (`research/x10.17-relay/cuda/ship_launcher*.cpp`,
   `include/tst/launcher_dispatch.hpp`): plans all selected devices before
   selecting `tst-miner-12g` or `tst-miner-8g`, preserves `auto` layout per
   device, forwards explicit layout overrides, and never starts a solver for an
   invalid/insufficient selection. Default single-GPU behavior is unchanged.
3. **Single pool ownership supervisor**
   (`src/cli/constellation_session.cpp`):
   - one pool connection drives all devices; epoch/job transitions call C1
     `begin_header`/`end_header` with the pool header hash, pre-pow and
     difficulty;
   - every accepted C2 proof is independently CPU-verified in
     `RuntimeSupervisor`, bound to the owning device class, checked against the
     canonical proof table, then submitted to the pool with active-job
     identity checks (stale-job submissions are dropped);
   - deterministic disjoint nonce classes come only from C1; a proof attributed
     to one device can never be submitted as another device;
   - pool disconnect pauses ownership without retiring the active header so a
     reconnect can resume safely; replacement headers retire the old epoch;
   - shutdown stops worker process groups and persists the ownership ledger;
     restart recovers/terminates survivors, retires old assignments, re-admits
     devices, preserves the canonical proof table and rejects replayed proofs;
   - bounded worker heartbeat/restart remains in C2 with durable state.
4. **Real solver worker adapter**
   (`src/constellation/constellation_worker.cpp`): same executable worker mode
   (``--constellation-worker``) speaks framed JSON IPC, binds device
   identity/token/attempt/epoch, allocates nonces only from the assigned C1
   class, sends heartbeats after each graph, emits candidates for supervisor
   verification, honours pause/resume/stop, and redirects solver stdout away
   from the IPC channel. Build-specific CMake CUDA and release-ship solver
   pipelines plug into the shared adapter.
5. **Independent per-GPU Guardian**
   (`src/cli/constellation_session.cpp`): each device has its own thermal-only
   NVML `BoardMonitor` + `ThermalGate`; pause/stop/quarantine applies only to
   the affected device, with optional per-device graph-rate floor evaluation and
   a JSONL diagnostics journal. Guardian remains NVML-only and is not changed
   by Aurel.
6. **Observatory and Mocha**
   (`src/cli/observatory.cpp`, `observatory.hpp`,
   `src/cli/constellation_session.cpp`): `Feed` now accepts per-device progress
   and live device metadata updates without resetting monitors; the supervisor
   publishes per-device states, graph counters/rates, guardian state and
   per-PCI board-energy samples plus aggregate pool/throughput telemetry to the
   read-only loopback Observatory API. Mocha renders per-device rows and the
   aggregate presentation; `P/R/Q` map to safe all-device pause/resume/graceful
   stop without overriding per-device thermal pauses.
7. **Autotune reconciliation** (`src/config/config.cpp`,
   `docs/AUTOTUNE.md`): the CPU-only tuner library remains unintegrated (no
   qualified production provider, benchmark entry point or activation gate).
   Configuration continues to reject `automatic`/`retune`; only `off` is
   accepted, with an explicit reason instead of silently enabling unqualified
   tuning.

## Verification performed (CPU-only)

- Multi-device end-to-end module test: two synthetic GPUs, real OS mock worker
  processes, real C2 IPC/persistence/proof verification, loopback pool,
  deterministic nonce classes, exactly one accepted proof attributed to the
  owning class, duplicate replay rejection, durable restart recovery with zero
  replayed submissions, explicit UUID and non-default ordinal selection.
- Real-process worker-adapter test: hello/assign/heartbeat/cursor progression,
  pause quiescence, resume and clean stop through framed IPC.
- Existing C1/C2 ownership, adversarial IPC, recovery, crash/duplicate tests
  remain passing; launcher and configuration selection tests cover all-device,
  mixed-VRAM, explicit index/UUID and fail-closed cases.

## Remaining blockers / mandatory physical qualification

- **Physical Linux multi-GPU qualification** remains mandatory: real CUDA
  worker integration on ≥2 GPUs, evidence of disjoint nonces under sustained
  pool load, independent proof verification, duplicate protection, crash/hang
  recovery, per-device Guardian pause/resume, Observatory/Mocha consistency,
  board-energy attribution and zero cross-device proof attribution.
- **Windows C2 execution** remains disabled until native `CreateProcessW`/Job
  Object containment and bounded cancellable IPC are implemented and
  qualified; Windows multi-GPU configuration is rejected explicitly.
- Solver output has only been compiled/checked structurally on CPU; the release
  ship recipe now stages the C3 sources and headers, but a fresh RC-002
  package build and physical qualification are required before advertising
  multi-GPU support.
- Default single-GPU path remains preserved; this work does not alter qualified
  solver kernels, SASS/PTX identities or single-GPU admission behavior.

## C3-R2 — Production integration audit and correction

Starting identity: Sentinel head `d178b511f173c175436d7ad4af54763eb8697eea`.
The C3-R2 correction branch preserves RC-001, AUREL-002-R2, D1-R2 and OBS-005
Zephyr and does not alter CUDA kernels, solver algorithms, drivers, tuning or
Windows multi-GPU execution.

### Material findings corrected

1. **Shipping solver worker dispatch (I2):** the shipping `swap_sm86.relay.cu`
   entry point only routed `--run`, `--pool` and `--selftest` to
   `tst_pool_main()`. A worker launched with `--constellation-worker` therefore
   never reached the real worker adapter. The entry point now routes the
   worker flag before option parsing; the Linux pool source pin and inventory
   were updated.
2. **Worker physical identity and CUDA visibility (I1/I2):** the worker adapter
   previously trusted its identity arguments. It now verifies through the shared
   hardware probe that CUDA visibility exposes exactly one process-local GPU and
   that process-local ordinal 0 matches the assigned stable UUID and PCI
   identity. Failures emit `device_identity_mismatch` and stop before hello.
   `RuntimeSupervisor` passes `--device-pci`, requires stable UUID/PCI before
   spawning, sets `CUDA_VISIBLE_DEVICES` from the stable UUID, and rejects
   missing/duplicate/conflicting identities. The synthetic CUDA fixture now
   models `CUDA_VISIBLE_DEVICES` so isolation and wrong-device cases are tested
   on CPU.
3. **Launcher-to-session resolved identity and layout (I1/I6):** a launcher
   resolving an ordinal or auto layout could previously be re-resolved by the
   session after enumeration-order or free-VRAM changes. The Linux launcher now
   forwards resolved `UUID:8g|12g` entries in `TST_CONSTELLATION_DEVICES`; the
   session validates and uses those stable identities/layouts, failing closed on
   count, duplicate, identity or VRAM conflicts. Configuration validation now
   rejects out-of-range ordinals, equivalent duplicate ordinals and numeric
   single-device UUIDs.
4. **Same-header reconnect and durable difficulty (I3):** disconnect cleared
   `active_job`, bypassing the same-header difficulty guard, and recovery did not
   restore `pre_pow`/difficulty. C2 state v2 persists `pre_pow` and difficulty
   words; `start_epoch(existing)` validates exact pre-pow and difficulty
   matches; session reconnect routes same-header jobs through that validation and
   fails closed on changed difficulty or pre-pow without submission. Legacy v1
   states remain loadable but cannot silently resume verified same-header work.
5. **Startup failure isolation (I2):** a failed spawn during epoch start was
   ignored, leaving an active device record with no worker. Failed spawns now
   quarantine only that device and persist the transition while healthy siblings
   remain active. Worker assignment messages validate worker token/device/epoch
   and stale epoch/attempt transitions; candidate identity is checked against
   the solver job; exhausted frames now carry the worker token.
6. **Graph accounting and recovery (I4):** C1 now accumulates per-assignment
   graph deltas into lifetime, current-job useful and discarded counters across
   worker restarts and epoch changes, with snapshot metric rows and regression
   checks. The worker resets per-assignment counters, reports discarded graphs
   and validates exhaustion. Session and Observatory expose completed, useful
   current-job, stale-completed and discarded graph counts separately without
   double-counting or unsigned underflow.
7. **Independent share attribution (I4/I5):** the Protocol now retains an opaque
   origin tag per submitted share and emits lifecycle outcomes (accepted,
   rejected, stale, lost, discarded-unsent). Constellation tracks per-device
   submitted/pending/outcome counters and publishes them with candidate and
   verified-solution counts; unattributed devices remain zero rather than
   inheriting or proportionally receiving another device's shares.
8. **Guardian pause versus performance floor (I4):** graph-rate floor
   evaluation now runs only while a device is actually mining and execution is
   permitted; intentional operator/pool/thermal/epoch/watchdog pauses reset the
   window and baseline instead of being classified as performance faults.
9. **Observatory aggregate honesty (I5):** partial energy availability now
   marks coverage partial and never presents partial active/inactive energy as
   a complete aggregate; aggregate efficiency remains matched sum-rate/sum-watts,
   not an average of device efficiencies. Device telemetry adds effective
   `execution_state`, worker `attempt`/`worker_attempt` identity and per-device
   graph/share counters while preserving additive fan/thermal fields.
10. **Shipping inventory and tests (I6/I7):** corresponding-source coverage and
    required dependency lists now include C3 constellation sources and headers;
    `docs/build-input-inventory.json` and the Linux swap source pin were
    refreshed. The Observatory node startup Python race was stabilized with the
    same worker-availability wait as Zephyr OBS-005; it is no longer an
    integration blocker and passes under standalone ASan.

### C3-R2 CPU verification (TST_ENABLE_CUDA=OFF)

| Suite | Result |
|---|---|
| GCC 15.2 Release full CTest | 56/56 passed, exit 0 |
| GCC 15.2 Debug full CTest | 56/56 passed, exit 0 |
| Clang 21.1 Release full CTest | 56/56 passed, exit 0 |
| ASan+UBSan Sentinel label + C3 session/worker | 25/25 + 2/2 passed, exit 0 |
| Targeted TSan (ownership, C2, observatory model/history, watchdog, guardian, session, worker IPC) | 8/8 passed, exit 0 |
| C1 ownership assertions (Release/Debug/Clang/ASan) | 4458 each, exit 0 |
| C2 assertions (Release/Debug/Clang/ASan) | 626 each, exit 0 |
| Constellation session integration assertions | 135, exit 0 |
| Worker IPC adapter assertions | 20, exit 0 |
| Standalone ASan `observatory-node` | 1/1 passed after startup sync fix |

No CUDA build, package construction, SASS/PTX preservation claim or physical GPU
run was performed. Physical Linux multi-GPU qualification and native Windows C2
qualification remain required.
