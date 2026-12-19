<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Constellation C2 — OS Worker Supervision, UUID Selection, IPC, and Recovery

**Status: CPU-only integration and mock-worker tested. No GPU workloads were executed.**

> **C4 update (native Windows):** the Windows C2 process/IPC path described below as disabled has been implemented and qualified in [CONSTELLATION-C4.md](CONSTELLATION-C4.md); this document preserves the C2 record. Existing qualified CUDA kernels (`src/cuda/kernels.cu`, `src/cuda/v2_kernels.cuh`) and direct-launch `tst-session` behavior are preserved unchanged. C2 does **not** yet wire a live CUDA solver IPC adapter or live Observatory HTTP server endpoint into `tst-session`. **Windows C2 process execution is explicitly disabled** (`kWindowsC2ExecutionEnabled = false`) pending native `CreateProcessW`/Job Object and bounded-pipe qualification; only the Windows env/quoting helpers are unit-tested on the CPU suite.

## Independent review of C1 persistence and proof ownership

Before relying on C1 (`tst::constellation::Supervisor`) in the C2 runtime, we audited `src/constellation/supervisor.cpp` and addressed the following gaps:

1. **Snapshot enum and integer validation (`Supervisor::restore`)**:
   - C1 parsed `attempt` and `residue` into signed `int` and cast `backend`, `layout`, `state`, and `attempt_state` without range checks.
   - **Fix**: `restore()` now parses `attempt` and `residue` as `std::uint32_t` and validates all enum integer ranges before constructing `Worker` or `Assignment` records.
2. **Durable atomic on-disk persistence and PID-reuse-safe recovery**:
   - C1 only provided in-memory `snapshot()` / `restore()`.
   - **C2 addition**: `save_state_atomic()` writes `PersistedState` (C1 snapshot + active OS worker PIDs, `start_time_ticks`, `attempt`, `worker_token`, and executable) with a BLAKE2b-256 integrity digest to a temporary file, calls `fsync()` on the file and parent directory (or `FlushFileBuffers` on Windows), and atomically renames it into place. `load_state_verified()` rejects truncated or tampered files before calling `Supervisor::restore()`.
   - **Recovery**: Pipe-based C2 does not reattach anonymous pipes after supervisor restart. `RuntimeSupervisor::recover()` verifies process identity (`pid` + `start_time_ticks`) to avoid PID-reuse hazards; it fails closed on unknown identity, a spawn-intent row (`pid = 0`), a failed terminator, or unconfirmed death; it terminates and reaps confirmed survivors so no duplicate GPU workers can run; it retires/orphans prior attempts in C1; and it durably persists the reconciled ownership state before returning a usable supervisor. A failed recovery never overwrites the persisted receipt.
3. **IPC channel identity binding, strict validation, and canonical proof verification**:
   - C1 `Supervisor::submit()` trusts `Candidate::device_id` and `Candidate::proof_hash` and does not verify the Cuckaroo29s 32-edge cycle.
   - **C2 enforcement**: `decode_ipc()` validates `uint32_t` bounds (`attempt <= UINT32_MAX`, `edges.size() == 32` with each edge `<= 2^29 - 1`) and required fields per message kind. `RuntimeSupervisor` binds each OS pipe channel to `(device_id, uuid, attempt, worker_token)`, rejects spoofed `device_id` claims, verifies 32-edge proofs on CPU via `tst::c29s::verify()`, and keys canonical duplicate detection on `(header_hash, nonce, blake2b256(LE64(nonce) || encode_proof(edges)))` before calling `Supervisor::submit()`.
4. **Authoritative cursor sync, restart coalescing, and device-local Guardian isolation**:
   - Heartbeats synchronize `NonceClass::next_` and `graphs` into C1 via `Supervisor::sync_progress()`, rejecting stale, regressing, or out-of-class heartbeats.
   - `request_restart()` checks C1 `RestartStatus::coalesced` before stopping any running replacement worker.
   - `apply_guardian_gate(device_id, Action::stop)` quarantines and stops only `device_id`, leaving other active devices running.

## Implemented C2 components

| File | Purpose |
| --- | --- |
| `include/tst/cuda.hpp`, `src/cuda/native.cpp`, `src/cuda/backend.cpp` | `DeviceInfo::uuid` via `cuDeviceGetUuid` and `select_by_uuid()` |
| `include/tst/constellation_c2.hpp` | C2 IPC, atomic persistence, `WorkerProcess`, `RuntimeSupervisor`, `SingleGpuPassthrough` |
| `src/constellation/c2_ipc.cpp` | Versioned (`schema_version = 1`) JSON IPC codec, canonical nonce-bound proof digest/ID, atomic state persistence |
| `src/constellation/c2_process.cpp` | POSIX `fork`/`execvp`/process groups, bounded non-blocking pipe I/O, graceful stop + force kill, `process_alive()`. Windows spawn is disabled behind `kWindowsC2ExecutionEnabled = false`; env/quoting helpers remain CPU-tested |
| `src/constellation/c2_runtime.cpp` | `RuntimeSupervisor` lifecycle, UUID admission, IPC enforcement, CPU proof verification, crash/heartbeat restart, recovery & orphan reconciliation, Guardian gate adapter, `SingleGpuPassthrough` |
| `src/constellation/c2_mock_worker.cpp` | Test-only real OS mock worker supporting normal, fixture-proof, spoof-device, out-of-class, duplicate, crash, hang, and closed-stdin-after-assign modes |
| `tests/constellation_c2_tests.cpp` | CPU-only + real OS mock worker integration and adversarial test suite (`constellation-c2`) |

## IPC protocol (`schema_version: 1`)

Newline-delimited JSON over dedicated supervisor-to-worker `stdin` and worker-to-supervisor `stdout` pipes (`kMaxIpcFrameBytes = 16384`):

- **Worker -> Supervisor**: `hello` (`device_id`, `uuid`, `worker_token`, `attempt`, `pid`), `heartbeat` (`epoch`, `attempt`, `next_nonce`, `graphs_completed`, `board_joules`, `energy_valid`), `candidate` (`header_hash`, `epoch`, `job_generation`, `attempt`, `nonce`, `edges`), `exhausted`, `fault`.
- **Supervisor -> Worker**: `assign` (`header_hash`, `pre_pow_hex`, `epoch`, `job_generation`, `attempt`, `first`, `stride`, `limit`, `next_nonce`), `pause`, `resume`, `stop`.

## Guardian and Observatory compatibility

- **Guardian**: `RuntimeSupervisor::apply_guardian_gate()` maps `tst::supervisor::Action::pause` / `run` / `stop` to Constellation device pause, resume, and graceful shutdown. Restarts requested by Guardian/watchdog allocate a fresh attempt and nonce class through C1 `Supervisor::request_restart()`.
- **Observatory**: Constellation `Telemetry` maps cleanly to `tst::observatory::Snapshot` and `tst::observatory::Store` (`schema_version: 1`) without altering the existing Observatory HTTP API schema.

## Follow-up review hardening (PR #31, follow-ups at `3b88923` and `68281a1`)

The targeted follow-up review asked for narrow correctness boundaries rather than a redesign:

1. **Recovery must prove terminal cleanup before reuse**: `recover()` fails closed on unverifiable identity, unsuccessful termination, or termination that cannot be confirmed by re-probing. Successful recovery durably records the orphan/reconciliation result. Launch intent is persisted before spawn (`pid = 0`); recovery refuses reuse if it finds such a row, closing the spawn-before-record crash gap.
2. **Ownership transitions fail closed on persistence failure**: admission, spawn, restart, hello completion, candidate acceptance, pause, resume, quarantine, removal, and epoch start/end no longer treat persistence as best effort. A failed durable write stops/quarantines the affected worker, suppresses `on_accepted`, and leaves the previous receipt intact. Accepted candidates insert the canonical proof before the same durable write that records C1 acceptance.
3. **Windows IPC bounded or execution off**: Windows C2 execution is explicitly disabled pending native qualification instead of running synchronous/unbounded `WriteFile` paths.
4. **Canonical identity is authoritative**: C2 keys `(header_hash, nonce, blake2b256(LE64(nonce) || encode_proof(edges)))` on the full digest and persists that table in the verified state file. C1 keys duplicate detection on a **64-bit nonce-bound derived proof ID**, not a full digest, but it now distinguishes the same edges at different nonces and retains multiple proofs at one nonce. The canonical table is restored on recovery.
5. **Verified mode binds the header to pre-pow and keeps bypass mock-only**: `start_epoch()` requires `header_hash == blake2b256(pre_pow)` when verification is enabled. Proof-verification bypass requires both `verify_proofs = false` and the explicit test-only `allow_unverified_mock = true`; production call sites never set it.
6. **Pause/epoch quiescence**: failed pause writes terminate the worker; a new epoch resumes workers paused only by the prior `end_epoch()` while operator-paused devices stay paused; failed start/end epoch persistence quiesces every worker, including workers left running from the prior active epoch.
7. **Durable-path and directory-sync integrity**: verified execution refuses `start_epoch()` and refuses to spawn when `state_path` is empty. `save_state_atomic()` resolves a relative leaf path to parent `.` and fails if the parent directory cannot be opened or fsynced after the rename. In that late-failure case the previous state file may already have been replaced and must not be promised as intact.

## Live qualification requirements (separate from this CPU-only PR)

This PR does **not** claim live GPU qualification. Before qualifying C2 on physical hardware:

1. **CUDA build & UUID probe**: Build with `-DTST_ENABLE_CUDA=ON` and verify `cuDeviceGetUuid` in `tst::cuda::native_driver()` matches `nvidia-smi -L` on target GPUs.
2. **Single-GPU pass-through live run (`N = 1`)**: Run one qualified GPU under `SingleGpuPassthrough` against a live Swap pool and verify zero regression in `G/s`, share acceptance, and CPU overhead compared to direct-launch `tst-session`.
3. **Guardian & Observatory live verification**: Verify physical thermal pause/resume, `diagnostics.jsonl`, and `/v1/telemetry` under live load.
4. **Live crash/hang recovery**: Inject a real worker fault/hang under GPU load and verify process-group cleanup, CUDA context release, and non-overlapping nonce-class continuation.
5. **Multi-GPU (`N > 1`)**: Deferred to C3 qualification after single-GPU C2 live qualification passes.
6. **Process-tree recovery / containment**: `recover()` verifies and signals the recorded leader PID; it does not yet prove containment or cleanup of the entire descendant process tree. Pre-live gate: adopt verified process-group/Job-Object containment and run real crash tests proving no descendant survives before any GPU reuse.
7. **PID identity check-to-signal race**: probing `(pid, start_time_ticks)` and then signalling is not atomic; a PID could be reused between the check and the signal. Pre-live gate: use an atomic identity handle (for example `pidfd`) or equivalent verified-group containment before any GPU reuse.
8. **Windows C2 runtime**: disabled until native `CreateProcessW`/Job Object plus bounded, cancellable IPC qualification.
