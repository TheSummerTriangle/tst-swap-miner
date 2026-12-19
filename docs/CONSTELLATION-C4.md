<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Constellation C4 — Native Windows implementation

**Status:** Native Windows C2 process management, Job Object containment,
bounded overlapped named-pipe IPC, worker adapter, production session
integration, durable persistence, launcher dispatch and the shipping solver
`--constellation-worker` path are implemented and verified on the reference host native
Windows 11 with MSVC Release and Debug builds, native CTest inventories,
bounded CUDA development builds, and focused physical RTX 3080 single-GPU
validation.

**Desired verdict:** `C4 NATIVE WINDOWS IMPLEMENTATION COMPLETE — READY FOR
FINAL INDEPENDENT AUDIT AND REMAINING PHYSICAL QUALIFICATION.`

**Not claimed:** physical Windows multi-GPU qualification (the reference host has one
NVIDIA GPU); physical 8 GB hardware qualification; genuine driver-absent
Windows qualification; Windows sanitizer coverage; RC-002 designation or a
public release package.

## Identity and scope

- Production repository: `TheSummerTriangle/tst-swap-miner`
- Stacked branch: `feat/c4-windows-constellation`
- Starting identity (C3-R2 production integration, PR #57 head):
  `a504154da6d08c2ac08bcb9d02a3ac8d91de3c41`
- Preserved workstreams: RC-001 immutable artifacts, C3 PR #52, AUREL-002-R2
  PR #53 (`59230d9`), D1-R2 PR #54 (`3c31ef3`), OBS-005 Zephyr PR #55
  (`e9b4d54`), C3-R1 Sentinel PR #56 (`d178b51`), C3-R2 PR #57 (`a504154`).
- Implementation commit:
  `7199b747dc3429703cf7f993c75b98d591ef8333`
- Final PR head (metadata-only documentation update): recorded in the PR body;
  no self-merge or RC-002 designation.

The implementation reuses the existing C1 ownership/lifecycle model, C2
`RuntimeSupervisor` proof/accounting/recovery path, C3 single-pool session and
per-device Guardian/Observatory integration. No separate Windows mining
architecture was introduced, and no CUDA kernel, solver algorithm, driver,
clock, fan, voltage or power-limit change was made.

## Native Windows architecture

### W1/W2 — Process management and Job Object containment

`WorkerProcess` (`src/constellation/c2_process.cpp`) now implements native
Windows process management:

- `CreateProcessW` with explicit full-path executable resolution, UTF-8 to
  UTF-16 conversion, secure MSVC-compatible wide argument quoting, and a
  Unicode environment block built from the inherited environment plus explicit
  case-insensitive overrides.
- Explicit handle inheritance through `STARTUPINFOEXW` and
  `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`; only the two worker IPC client handles
  and NUL stdio handles are inherited. Protocol handles are dedicated named
  pipes, not stdout/stdin, so solver diagnostics cannot corrupt IPC framing.
- `CREATE_SUSPENDED` start, assignment to a Job Object configured with
  `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION`,
  `IsProcessInJob` verification, and only then `ResumeThread`. Failure to
  create or assign the Job Object fails closed and cleans up the suspended
  process, pipes and handles before returning.
- `SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX)` around
  `CreateProcessW` so a corrupt/missing worker image cannot block a headless
  supervisor on a system error dialog.
- Graceful termination cancels pending I/O, closes the supervisor write side,
  waits within the configured grace budget, then uses bounded
  `TerminateJobObject` and confirmed process exit. Repeated cleanup is safe;
  `poll_exit` reaps the process and closes the Job Object so descendants
  cannot survive. `process_identity` uses process creation FILETIME ticks and
  `terminate_verified` opens one handle with query/terminate/synchronize
  rights, verifies the creation ticks on that handle, and terminates only the
  verified process.

### W3 — Bounded, cancellable Windows IPC

Each worker gets two random-name byte-mode named pipes with
`PIPE_REJECT_REMOTE_CLIENTS`, 32 KiB bounded pipe buffers and
`FILE_FLAG_OVERLAPPED` on both server and inherited client handles. Client
handle values are passed through `TST_CONSTELLATION_IPC_IN` /
`TST_CONSTELLATION_IPC_OUT`; the worker validates and clears the inheritance
flag, then removes those variables from its environment.

- Reads and writes use overlapped `ReadFile` / `WriteFile` with bounded
  deadlines, partial-transfer loops, cancellation events, and `CancelIoEx`
  with bounded completion reaping.
- Frames remain newline-delimited JSON with the existing 16 KiB maximum.
  Partial frames are reassembled, multiple frames in one read are separated,
  malformed frames are rejected by the existing strict decoder, and oversized
  frames fail at a bounded buffer limit.
- Backpressure is bounded by pipe capacity plus write deadlines. Broken pipes,
  process exit and `ERROR_PIPE_NOT_CONNECTED`/`ERROR_NO_DATA` are detected and
  reported as bounded EOF/error conditions.
- The worker uses a fixed reader thread and the existing fixed liveness thread;
  there is no unbounded thread creation and no busy polling (waits use events
  and bounded slices only when a caller cancellation callback is supplied).
- The supervisor write/read paths are nonblocking in the polling loop, and
  cancellation during a blocked write is covered by a native test.

### W4 — Sentinel invariants preserved

The C1/C2 authority model is unchanged. Windows workers bind to the existing
`(device_id, uuid, attempt, worker_token)` identity and enforce assignment
epoch/attempt/token checks, pause/resume/stop, independent liveness and active
solver progress monitoring. Operator pause, Guardian thermal pause, pool
disconnect, epoch transition, watchdog recovery, quarantine and shutdown remain
independent and composable; each authority releases only its own restriction.
C1/C2 tests for overlapping authorities, healthy prolonged pause, healthy job
wait, liveness loss, progress stall, restart coalescing, durable restriction
recovery, quarantine isolation and bounded shutdown now execute with real
native Windows worker processes.

### W5 — Stable GPU identity and dispatch

- The Windows config gate rejecting `multi_gpu`, `device.uuid` and non-zero
  `device.index` was removed after native process/IPC qualification; validation
  still rejects ambiguous, duplicate, missing or insufficient-VRAM selections.
- The Windows launcher resolves the complete device plan before selecting
  `tst-miner-12g.exe` or `tst-miner-8g.exe`, forwards explicit layout overrides,
  and passes the stable `UUID:8g|12g` list in `TST_CONSTELLATION_DEVICES` to
  the solver process (restoring the launcher environment after the child exits).
- `RuntimeSupervisor` spawns each worker with `CUDA_VISIBLE_DEVICES` set to the
  assigned stable GPU UUID. The real worker verifies through the shared
  hardware probe that CUDA exposes exactly one process-local GPU whose UUID and
  PCI identity match its assignment before emitting `hello`.
- Shipping `tst_x10_swap.exe` dispatch for `--constellation-worker` was
  verified on both the 12G pool and 8G pool Windows development builds: the
  worker flag reaches the shared worker adapter (exit 4 for missing inherited
  IPC instead of the raw X10 option parser error).

### W6 — Windows production session integration

The existing single-pool Constellation session runs natively on Windows with:

- Winsock initialization for the pool session (previously only the Observatory
  API initialized Winsock) and normalized `select` timeouts for Windows.
- Shared pool session, C1/C2 ownership, disjoint nonce classes, durable
  pre-pow/difficulty epoch binding, same-header reconnect validation, canonical
  duplicate-proof ledger, independent CPU proof verification, per-device share
  attribution, per-device Guardian and Observatory/Mocha telemetry.
- Fixed C1 layout admission for an explicitly selected compact 8G layout on a
  12 GB card, and case-insensitive canonical PCI matching for Guardian.
- Fixed the shipping 8G pool pipeline's dangling `std::string_view mem_mode`
  capture by owning the string for the pipeline lifetime (also corrected in
  the Linux shipping source pin).

### W7 — Windows persistence and recovery

`save_state_atomic` on Windows now uses the native wide path, a unique
same-directory temporary file opened with `CREATE_NEW` and
`FILE_FLAG_WRITE_THROUGH`, partial-write loops, `FlushFileBuffers`, and
`MoveFileExW(..., MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)`. Locked
or invalid destinations fail closed and remove the temporary file; the previous
verified state remains readable. Windows does not expose a POSIX directory
`fsync`; C4 does not claim POSIX-equivalent directory-entry durability, and
documents the actual guarantee as atomic same-volume replacement with
write-through file/metadata flush. Version 1 legacy snapshots remain loadable
with safe default epoch identity; corrupt/tampered state is rejected.

## Material findings and corrections

1. **Windows C2 was a disabled stub.** `kWindowsC2ExecutionEnabled=false`,
   `WorkerProcess::spawn` returned disabled, `run_solver_worker` returned 4 and
   the Windows process path used synchronous `PeekNamedPipe`/`WriteFile` with
   no Job Object. Replaced by the native implementation above; the compile-time
   gate is now enabled.
2. **Windows session socket assumptions.** Constellation pool sockets did not
   call `WSAStartup`/`WSACleanup`, and `select` timeouts passed milliseconds as
   microseconds (`tv_usec` overflow for timeouts ≥ 1 s). Both were corrected in
   `src/cli/constellation_session.cpp`; the shared stratum client timeout was
   normalized too.
3. **Bad-image error dialog under CTest.** A corrupt worker image could block
   `CreateProcessW` on a Windows error dialog under the CTest harness. Added
   thread error-mode suppression around `CreateProcessW` and a native partial
   startup cleanup test.
4. **Explicit 8G layout on a 12 GB card was rejected by C1 admission.** C1
   compared the requested layout with the auto threshold layout, so a
   12 GB GPU explicitly running the 8G solver failed admission. C1 now accepts
   compact layout when the compact VRAM minimum is met while still requiring
   the standard minimum for standard layout; regression added.
5. **Guardian PCI comparison was case-sensitive.** `canonical_pci` lowercases
   hex letters while CUDA returns uppercase PCI (`0000:0A:00.0`); the
   Constellation Guardian selection check now canonicalizes both sides.
6. **8G shipping worker lifetime defect.** `ship_pool_pipeline` captured a
   `std::string_view mem_mode` referring to a temporary returned by the worker
   adapter. Physical 8G validation exposed the resulting
   `--mem-mode must be auto, 12g or 8g` fault; the pipeline now owns the string
   and the worker keeps the argument alive across factory invocation. The Linux
   pool source pin was updated.
7. **Windows test host-state isolation.** Node/history integration scripts now
   isolate `APPDATA`/`LOCALAPPDATA` alongside `HOME`/XDG, avoiding dependence
   on a host user preferences file. The synthetic CUDA driver was adapted for
   Windows DLL export and explicit C types (MSVC C treats `auto` as a storage
   class, not type inference).

## Native Windows verification evidence

All Windows tests ran natively on the reference host (Windows 11 Pro N 10.0.26200 x64,
AMD Ryzen 9 3950X 16C/32T, 63.91 GiB RAM, MSVC 19.52.37029 / toolset
14.52.37025, Windows SDK 10.0.26100, CMake 4.5.1, CUDA 13.5.37, Python
3.14.10, Git 2.55.0.windows.4, zstd 1.5.7). Native Windows CTest was run with
`TST_MINER_PREFERENCES` pointing to a non-existent path to isolate host user
preferences, matching the PKG-001B procedure.

### MSVC Release CPU (`TST_ENABLE_CUDA=OFF`)

- **47/47 tests passed, 0 failed, 0 skipped, exit 0**, JUnit emitted (`ctest-windows.xml`, SHA-256
  `e0fa57e9c91f08ce2cbfaa23dc20a083179c0a347a1d0fff5dbbe46f1422cde6`), total wall
time ~183 s.
- C1 ownership: **4459 assertions**.
- C2 OS-process/session suite: **694 assertions** (all previously Linux-only
  real-worker cases now execute natively on Windows, plus Windows process,
  Job Object, IPC framing, persistence and cancellation cases).
- C3 session integration: **156 assertions** (synthetic multi-device, mixed
  8G/12G, UUID/index selection, recovery, attribution, Guardian, Observatory).
- Worker IPC adapter: **38–40 assertions** (the assertion count varies with
timing because each paused liveness frame is checked; Release ctest observed
38 and 40).
- Native Windows launcher dispatch: **12 assertions** (synthetic driver,
  all-device, mixed 8G/12G, mixed architectures, explicit UUID/index,
  insufficient VRAM and duplicate rejection).
- Distribution contracts: **995 assertions**, adversarial suite passed.

### MSVC Debug CPU (`TST_ENABLE_CUDA=OFF`)

- **47/47 tests passed, 0 failed, 0 skipped, exit 0**, JUnit emitted (`ctest-windows-debug.xml`, SHA-256
  `ea9cb1eaa44ebb53f0935a5743e65286fbd380792da8c0918de4f1128d6381ad`), total wall
time ~235 s.

### Native Windows test inventory coverage

The 47-test native Windows inventory includes C1 ownership, C2 OS-process
tests, C3 session, worker IPC, launcher dispatch, configuration, Guardian,
Observatory, diagnostics, persistent statistics and distribution contracts.
The 9-test difference from the 56-test Linux inventory is the POSIX-only
terminal/sentinel/fake-NVML runtime tests; Windows adds
`launcher-dispatch-windows`. Sanitizers remain a Linux-only bounded subset;
Windows sanitizer PASS is not claimed.

### Windows adversarial scenarios executed natively

- **Process containment:** normal startup; missing executable; directory as
  executable; invalid PE (partial startup cleanup); Unicode executable path,
  argument and state path; child and grandchild creation; breakaway denial;
  supervisor crash helper (abrupt termination leaves no worker/descendant);
  worker crash; worker hang; nested Job Object environment; restrictive outer
  active-process Job Object fail-closed; verified process identity/PID-reuse
  rejection; repeated shutdown.
- **IPC:** partial frames, multiple frames in one read, malformed frames,
  oversized worker frame rejection, oversized write rejection, broken pipe,
  blocked reader, blocked writer/backpressure, cancellation during active
  blocked I/O, shutdown during blocked communication, stale worker-token
  rejection, identity-mismatch and assignment-mismatch faults.
- **Lifecycle:** healthy prolonged pause, healthy job wait, genuine liveness
  loss, active progress stall, overlapping pause authorities, restart during
  Guardian pause, disconnect/reconnect while paused, durable restricted-state
  recovery, independent device quarantine, graceful aggregate shutdown, graph
  counters across restart, canonical proof ledger and duplicate rejection.
- **Production integration:** synthetic two-GPU discovery, explicit UUID and
  ordinal selection, mixed 8G/12G layouts, stable worker identity, independent
  proof attribution, duplicate/stale rejection, Observatory per-device
  accounting, Guardian per-device pause/reconnect, single-device selection.

### Linux regression (the reference host)

- Shared-source Linux Release CTest (`TST_ENABLE_CUDA=OFF`): **56/56 passed,
  0 failed, exit 0**, ~184 s, including C1/C2/C3 session/worker and distribution
  suites.

### Bounded Windows CUDA development builds

Confirmed toolchain: `nvcc` 13.5.37, MSVC 19.52.37029, CMake 4.5.1. Bounded
development builds from the C4 source tree:

- `ship_build.py --pool` (12G pool solver): **PASS**, configure/build exit 0,
  executable built (development identity only; not RC-002).
- `ship_build.py --mem8-pool` (8G pool solver): **PASS**, configure/build exit
  0, executable built.
- Shipping `--constellation-worker` dispatch verified on both built solver
  executables; the 8G worker no longer fails on the pipeline argument lifetime.
- Shipping recipe inputs include all Constellation sources and headers
  (`supervisor.cpp`, `c2_ipc.cpp`, `c2_process.cpp`, `c2_runtime.cpp`,
  `constellation_worker.cpp`, `constellation_session.cpp`, headers) and the
  pool target compiles `session.cpp` with the worker dispatch path.
- Production Windows launcher compiled without test hooks and verified with
  `--list-devices` on the physical host.
- No RC-002 package, release designation or public artifact was produced.

## Physical reference RTX 3080 single-GPU validation

Owner authorization was confirmed before physical GPU workloads. Preflight
confirmed an idle GPU (0% utilization, ~242 MiB desktop use, no TST/miner
processes, no compute mining workloads) and no driver, clock, fan, voltage or
power-limit changes. GPU identity: NVIDIA GeForce RTX 3080 12 GB, driver 621.01,
CUDA 13.5 API 13050, PCI `0000:0A:00.0`, UUID verified and redacted as
`GPU-…-a93a`. Local loopback protocol fixture only; no MicroPool, remote pool
or tunnel.

Four bounded sessions were executed with the production launcher, production
session path, real shipping 12G/8G solvers and real CUDA worker processes:

| Scenario | Solver | Duration | Graphs | Proofs verified/submitted/accepted | Observable result |
| --- | --- | --- | ---: | ---: | --- |
| 12G Observatory | 12G | 10 s | 147 | 5 / 5 / 5 | exit 0, `duration_limit`, layout 12G, state active, availability available, 5 canonical proof rows, Observatory per-device graphs/shares |
| 8G Observatory | 8G | 8 s | 116 | 5 / 5 / 5 | exit 0, `duration_limit`, layout 8G, state active, 5 proof rows, per-device Observatory graphs/shares |
| Guardian armed | 12G | 8 s | 114 | 4 / 4 / 4 | exit 0, `duration_limit`, guardian armed, state active, availability available, Guardian diagnostics journal |
| Guardian thermal pause | 12G | 5 s | 0 | 0 / 0 / 0 | exit 3 (`duration_limit`, no graphs), state paused, guardian paused (`core_hot` at safe 30 °C test threshold below idle ~38 °C), no overheat, graceful stop |

For all scenarios: launcher selected the expected binary; worker independently
verified the process-local GPU UUID/PCI under `CUDA_VISIBLE_DEVICES`; no
lingering solver process remained; durable state files contained the C2 magic,
one worker row and the expected canonical proof rows; GPU temperature moved
from ~37.9 °C to ~40.3 °C across the bounded workload (no intentional
overheating). Raw local logs/summary are retained in the private evidence
store; only the sanitized summary is recorded here.

## Remaining qualification requirements

1. **Physical Windows multi-GPU qualification** remains mandatory and cannot
   be established on the reference host (one NVIDIA GPU): ≥2 physical NVIDIA GPUs on native
   Windows, real CUDA worker per device, per-device UUID/PCI verification and
   `CUDA_VISIBLE_DEVICES` isolation, mixed supported architectures/layouts,
   disjoint nonces under sustained pool load, independent proof verification,
   duplicate protection, crash/hang/recovery, per-device Guardian pause/resume,
   Observatory/Mocha consistency, board-energy attribution and zero
   cross-device proof attribution. Until executed, Windows multi-GPU execution
   is implementation-qualified but **not physically qualified** and must not be
   advertised as complete multi-GPU support.
2. Physical 8 GB hardware qualification remains separate from the 8G layout on
   a 12 GB card.
3. Genuine driver-absent native Windows qualification remains outstanding from
   PKG-001B; the driver was not modified or removed.
4. Linux physical multi-GPU qualification remains outstanding.
5. Windows sanitizers are not available in this toolchain; Linux sanitizer
   subset remains the sanitizer evidence.
6. A fresh RC-002 package build and independent audit are required before any
   release designation; C4 produced no RC-002 package.

## RC-002 integration handoff

- Merge C4 only after independent audit; no self-merge.
- Preserve RC-001 artifacts, C3 PR #52, AUREL-002-R2, D1-R2, OBS-005 Zephyr,
  C3-R1 Sentinel and C3-R2 PR #57.
- The Windows implementation reuses the shared C1/C2/C3 sources; keep the
  Linux source pin for `swap_sm86.relay.cu` synchronized with the repository
  hash and refresh `docs/build-input-inventory.json` whenever shared files
  change.
- When building the next Windows package, verify the shipping recipes include
  all Constellation sources/headers and run the native CTest inventory plus the
  shipping `--constellation-worker` dispatch check on both 8G and 12G
  executables.
- Keep Windows multi-GPU classified as unqualified pending physical ≥2-GPU
  qualification; preserve the single-GPU path and all existing restrictions.
- Do not use C4 as authorization to change drivers, clocks, fans, voltage,
  power limits, kernels or solver algorithms.

## NOT RUN / BLOCKED gates

| Gate | Status | Reason |
| --- | --- | --- |
| Physical Windows multi-GPU qualification | **BLOCKED** | The reference host has one NVIDIA GPU; requires suitable ≥2-GPU Windows hardware |
| Physical 8 GB hardware qualification | **BLOCKED** | No physical 8 GB NVIDIA Windows host in this cycle |
| Genuine driver-absent Windows qualification | **OUTSTANDING** | Driver remained installed; separate host/procedure required |
| Windows sanitizer builds | **NOT SUPPORTED / NOT RUN** | Native Windows sanitizer toolchain not available; Linux subset only |
| RC-002 package designation/reproducibility | **NOT RUN BY POLICY** | C4 explicitly prohibits RC-002 designation/public release |
| Linux physical multi-GPU qualification | **OUTSTANDING** | Separate hardware qualification outside C4 |
