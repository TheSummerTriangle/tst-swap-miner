<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# SNT-001 — Project Sentinel: production QA and failure resilience

Status: **scoped implementation complete; release readiness NOT established.**
Canonical coordination: tst-miner #37/#38, tst-research #191, integration PR #36.
Base integration head: `5f3ec25165cca2cf3bb46695d53f0f1b2976daab`
(`release/mocha-2.1-integration`, Mocha 2.3). Sentinel work branch:
`qa/sentinel-2.3`. No CUDA kernel, qualified solver, package, relay, node,
wallet, the reference host session or external pool was touched.

This document is an independent QA record, not a release authorization. Every
number below was reproduced in this workspace with `TST_ENABLE_CUDA=OFF`.

## 1. Result summary

| Gate | Result | Evidence |
|---|---|---|
| Original CPU regression suite at base | **42/42 PASS**, 102.86 s | `/tmp/sentinel-ctest-baseline.log` (not committed) |
| Sentinel CPU release suite | **46/46 PASS**, 0 failed, 0 skipped | `release-results.json` in the receipt |
| ASan + UBSan Linux subset | **23/23 PASS**, 0 failed | `sanitizer-results.json` in the receipt |
| Native Windows CPU CI | **NOT RUN / BLOCKED** | workflow added; no Windows host or paid-run authorization |
| CUDA / physical GPU execution | **NOT RUN / BLOCKED** | CPU-only campaign by design |
| Final Mocha 2.3 release package | **BLOCKED** | no 2.3 archive exists; harness uses a labelled CPU stand-in |
| Public/controlled pool qualification | **BLOCKED / separate REL-001 gate** | loopback mock only |

The four new tests are `sentinel-fuzz`, `sentinel-package-integrity`,
`sentinel-privacy` and `sentinel-lifecycle`. Existing tests were preserved and
three were extended (`launcher-dispatch-smoke`, `stratum-protocol`,
`stratum-offline-lifecycle`, `guardian-protection`, plus the mock pool).

## 2. Test inventory at the pinned base

| Group | Tests | What they establish |
|---|---|---|
| Consensus / arithmetic | `consensus-differential`, `authoritative-positive-fixtures`, `independent-arithmetic-and-cli`, `solver-reference`, `solver-offline-cli`, `synthetic-positive-regression` | Cuckaroo29s parity, mainnet fixtures, reduced graph oracle, CPU solver lifecycle |
| CUDA host interfaces | `cuda-ptx-embedding`, `cuda-solver-host`, `cuda-backend-interface`, `cuda-info-help`, `cuda-disabled-cli`, `cuda-solver-cli` | PTX/embedding, fake-driver host paths, disabled-build failures; no physical GPU |
| Protocol / transport | `stratum-protocol`, `stratum-offline-lifecycle`, `constellation-ownership`, `constellation-c2` | login/job/submit dialect, bounded queues, reconnect, stale/duplicate accounting, failover, IPC |
| Console / Observatory | `pool-display-cli`, `observatory-api`, `campaign-cli`, `keyboard-pty`, `observatory-model`, `observatory-web`, `observatory-node`, `observatory-history-cli`, `keyboard-controls`, `console-display` | panels, toggles, PTY controls, loopback API, history, node monitor, console state |
| Resilience / state | `cpu-worker-options`, `watchdog-supervisor`, `guardian-protection`, `configuration-schema`, `persistent-statistics`, `observatory-history`, `observatory-coordinator` | restart caps, missing sensors, config migration, corruption recovery, bounded history |
| Standalone / release | `selftest-fixtures`, `ship-build-receipt`, `standalone-smoke`, `launcher-dispatch-smoke`, `setup-wizard-model`, `diagnostics-redaction`, `setup-wizard-pty`, `diagnostics-cli` | driverless launcher, wizard, redaction, manifest identity |

Coverage gaps found before this change: no checked-in CI, no sanitizer gate, no
mutational parser fuzz, launcher VRAM/layout selection untested, `--list-devices`
only exercised on Linux, package verification limited to source-level checks, no
privacy canary across session/log/statistics/export surfaces, no lifecycle test
for SIGTERM/temp cleanup/unwritable state, and Guardian checkpoint failure
cleanup unverified.

## 3. What Sentinel adds

### Phase 2 — automated QA

- `.github/workflows/sentinel-cpu.yml`: Linux Release, Linux ASan+UBSan and
  Windows CPU jobs; read-only permissions, bounded timeouts, no secrets, no
  self-hosted or GPU runners, loopback tests only. It is **manual-only**
  (`workflow_dispatch`) until paid-run execution is authorized. Test labels
  `portable`, `sentinel`, `sentinel-sanitizer` keep the subsets explicit.
- `tests/sentinel_fuzz_tests.cpp`: deterministic 2,200-input protocol/config
  mutation smoke. Checks frame/queue bounds, no uncaught non-config exceptions,
  difficulty/job-generation replacement, and credential-free config summaries.
- `tests/check_launcher.py` now builds a synthetic `libcuda` through the existing
  `TST_CUDA_DRIVER_LIB` hook and verifies dispatch, `--list-devices`, auto/explicit
  8G/12G selection, `TST_VRAM_CAP_MIB`, insufficient VRAM, malformed driver data,
  argument forwarding and SIGTERM forwarding to the child.
- `tests/check_sentinel_package.py`: stages a clearly labelled CPU stand-in
  archive, writes `MANIFEST.json`/`SHA256SUMS`, extracts it, runs driverless
  commands, and rejects tampered, missing, extra, traversal and truncated input.
- `tests/check_sentinel_lifecycle.py`: SIGTERM cancellation, no offline child,
  repeated sessions, corrupt/interrupted/unwritable statistics, and SIGKILL
  cleanup.
- `tests/run_sentinel.py`: runs CTest with JUnit output and emits a sanitized
  machine-readable result record (source SHA, environment, command, per-test
  status).

### Phase 3 — pool failure simulation

`tools/mock_pool.py` remains literal-loopback and bounded. Added `delay`
(350 ms response), `flood` (1 valid job + 40 duplicate frames) and `canary`
(credential-free synthetic login for privacy tests). Existing scenarios already
cover disconnect/reconnect, fragmented/coalesced/malformed/oversized frames,
auth rejection, timeouts, job-on-login, pushed jobs, job replacement, wide IDs,
stale/reject outcomes, lost acknowledgements and mainnet-guard refusal.
`tests/check_stratum.py` now asserts delayed-response timeout, accepted delayed
response, bounded duplicate flood, zero invalid submissions and reconnect
request-ID uniqueness. `stratum-protocol` now asserts an exact difficulty-change
replacement and duplicate classification.

### Phase 4 — unattended resilience

Existing Guardian/watchdog tests cover missing sensors, cooldown hysteresis,
device-lost, restart caps, configuration-error non-retry, pause/resume, journal
rotation and cumulative graph limits. Sentinel adds checkpoint fault injection:
a leftover `.tmp`, a directory in place of the checkpoint, and a missing parent
must fail closed without leaking a temporary file. This exposed and fixed a
small cleanup defect (finding F-05).

### Phase 5 — privacy and transparency

`tests/check_sentinel_privacy.py` uses synthetic canaries for wallet/login,
worker password, environment, private directory, home path, username and
hostname. It checks session stdout/stderr/JSON, persistent statistics,
`--validate-config`, diagnostics rendering and exported JSON. It also asserts
zero developer fee (report and source), explicit `--run` consent, non-mining
defaults (telemetry, monitor, node, persistence off), and scans `src`, `include`,
`tools`, `apps` for unexpected network destinations or telemetry/upload markers.

## 4. Reproduce

Linux release (all tests):

```sh
cmake -S . -B build-sentinel -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DTST_ENABLE_CUDA=OFF -DBUILD_TESTING=ON
cmake --build build-sentinel --parallel 4
ctest --test-dir build-sentinel --output-on-failure --timeout 300
python3 tests/run_sentinel.py --source . --build build-sentinel \
  --name linux-cpu-release --json /tmp/release-results.json
```

Linux ASan+UBSan subset (the `stratum-protocol` accounting test takes about
134 s under sanitizers; timeout is 300 s):

```sh
cmake -S . -B build-sentinel-sanitize -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DTST_ENABLE_CUDA=OFF -DBUILD_TESTING=ON \
  -DCMAKE_C_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
cmake --build build-sentinel-sanitize --parallel 4
ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 \
UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
ctest --test-dir build-sentinel-sanitize --output-on-failure --timeout 300 \
  -L sentinel-sanitizer
```

Windows CPU, when authorized on a native host:

```powershell
cmake -S . -B build -A x64 -DTST_ENABLE_CUDA=OFF -DBUILD_TESTING=ON
cmake --build build --config Release --parallel 2
ctest --test-dir build -C Release -L portable --output-on-failure --timeout 300
```

No test contacts an external endpoint. The mock pool binds literal `127.0.0.1`
and refuses standard Swap node ports. No test starts mining, allocates GPU
memory, loads a real driver or changes hardware.

## 5. Severity-ranked findings

| ID | Severity | Finding | Evidence / disposition |
|---|---|---|---|
| F-01 | **Blocker** | Native Windows build, terminal, socket, process and launcher behavior remain unqualified for Mocha 2.3. | No Windows host/wine/mingw in this run. Workflow and portable labels added; execution BLOCKED. Gates G2/G4. |
| F-02 | **Blocker** | There is no final Mocha 2.3 release package, corresponding-source manifest or reproducibility receipt. | Package harness explicitly labels its input `cpu_standin`, `release_qualified=false`. Gate G9. |
| F-03 | **Blocker** | G1/G3/G5/G6/G7 evidence (10k parity, physical 30/40/50 series on both OSes, public pool, endurance, paired performance/energy) is absent by design. | CPU-only QA cannot substitute. RTX 30/40/50 gates unchanged. |
| F-04 | High | Sanitizer coverage is Linux-only and a bounded subset; Windows sanitizers and TSan/MSan are not available. | Original local 23/23 pass; follow-up subset 24/24 after adding shared host-admission coverage. Full `stratum-protocol` takes ~130 s under sanitizers, so it remains a bounded CI gate. |
| F-05 | Medium (fixed) | Failed Guardian checkpoint replace could leave `snapshot.tmp` behind. | Fixed in `src/cli/guardian.cpp:189`; regression in `tests/guardian_tests.cpp` (`checkpoint_faults`). |
| F-06 | Medium (source fixed in follow-up; synthetic evidence) | 8G/12G auto-selection uses 9 GiB *usable* VRAM (`min_12g=9216 MiB`) while the setup recommendation uses 11 GiB *total* (`src/cli/hardware.cpp:186`). Target 8 GB and 12 GB classes agree, but a 10 GB card can receive different answers. | Original finding preserved. Follow-up: one shared admission policy now uses reserve 512 MiB and usable thresholds 9216/7168 MiB across both launchers, wizard, diagnostics, hardware discovery and autotuner; total/free/reserved/usable and unknown free are distinguished; synthetic 6-32 GB classes tested. Synthetic 10 GB eligibility is not physical qualification. See §9 and `docs/HARDWARE-ADMISSION.md`. |
| F-07 | Medium (source fixed in follow-up; native Windows execution NOT RUN) | Windows `--list-devices` is routed through `tst-cli.exe`, while Linux probes the driver directly. CPU-only Windows packaging therefore reports `cuda status=not-built` instead of a driver error. | Original finding preserved. Follow-up: both launchers handle `--list-devices` through one shared lazy probe reporting measured driver API version, GPU index/name/compute capability, 64-bit total/free/usable VRAM, engine compatibility and layout eligibility; Windows uses `LOAD_LIBRARY_SEARCH_SYSTEM32`, requires v2 memory symbols and no longer links `cuda.lib`. Native Windows execution remains NOT RUN. See §9. |
| F-08 | Medium | The pool simulator uses reduced 10-bit synthetic jobs. It cannot establish 29-bit mainnet solving, real pool dialect evolution or public-pool acceptance. | `tests/fixtures/reduced-10-v1.txt`; mainnet jobs are refused without CUDA. Separate G5. |
| F-09 | Medium | Parser fuzzing is deterministic mutation smoke, not coverage-guided libFuzzer/AFL, and has no persistent corpus or Windows run. | 2,200 inputs per run, bounded time. |
| F-10 | Low | PTY setup/keyboard tests and POSIX lifecycle checks are skipped on Windows; Windows terminal fallback remains unproven. | CMake guards; documented in the Windows job. |
| F-11 | Low | Statistics writes flush and rename but do not `fsync`; a power loss can lose the newest sample. Corruption recovery is tested; bounded loss is not a safety issue. | `src/cli/stats_store.cpp:157-171`; `persistent-statistics`/lifecycle tests. |
| F-12 | Low | Package harness uses `tar.gz`, not the release `.tar.zst`, and contains no CUDA solver binaries. | Archive-format and binary identity remain part of G9. |

Accepted boundaries, not defects: `TST_VRAM_CAP_MIB` is a documented test hook;
`--diagnostics-export PATH` echoes the user-supplied destination path but redacts
the report contents; `--validate-config PATH` names the file being validated but
redacts credentials.

## 6. Release readiness by gate (REL-001)

| Gate | Sentinel assessment |
|---|---|
| G0 integration | Audit reproduced `46/46`; source remains a dirty candidate patch on `5f3ec25`. Needs review/freeze. |
| G1 correctness | Existing CPU parity passes; 10k-graph/346-proof GPU parity is **NOT RUN**. |
| G2 standalone | Linux driverless launcher/wizard/diagnostics pass; Windows runtime **BLOCKED**. |
| G3 hardware | **NOT RUN** (no physical 30/40/50 series rows). |
| G4 OS parity | Linux pass; native Windows **BLOCKED**. |
| G5 network | Loopback failure simulation pass; public/controlled pool **BLOCKED**. |
| G6 endurance | No 10 min/1 h/24 h native run. **NOT RUN**. |
| G7 performance | No paired baseline/RC or energy measurement; out of CPU QA scope. |
| G8 security/privacy | Zero-fee, consent, redaction, no default telemetry and loopback-only monitoring verified on CPU surfaces; final review remains open. |
| G9 distribution | **BLOCKED**: no final packages, CUDA identities, two clean builds or corresponding source. |

**Conclusion:** Sentinel improves production confidence for the CPU, protocol,
configuration, privacy and lifecycle surfaces. It does **not** make Mocha 2.3
release-ready. RTX 30/40/50 qualification gates remain mandatory.

## 7. Remaining qualification requirements

1. Run the Windows workflow on an authorized native Windows runner; fix and
   record any build/terminal/socket/layout differences (F-01/F-07/F-10).
2. Build final Linux and Windows 2.3 packages, publish SHA-256 manifests and
   corresponding source, and rerun the package harness against the real
   archives plus a CPU-only extraction host (F-02/F-12).
3. Execute the full GPU gates: 10k/346 parity, six core model/OS rows, public
   pool, failover/recovery, 10 min + 1 h + 24 h endurance, paired performance
   and energy (F-03/F-08).
4. Add sanitizer execution for the final candidate on every supported toolchain;
   decide whether to include the full protocol accounting test or split it into a
   fast unit and a slow endurance variant (F-04).
5. 8G/12G admission thresholds are defined and documented in
   `docs/HARDWARE-ADMISSION.md` (F-06 source fixed). Any physical 10 GB model
   remains unqualified; synthetic eligibility is not physical qualification.
6. Promote the mutation smoke to a coverage-guided fuzz job with a retained
   corpus if the supervisor wants stronger parser assurance (F-09).

## 8. Evidence and provenance

Receipt: `docs/receipts/2026-12-14-sentinel/` contains sanitized
`release-results.json`, `sanitizer-results.json`, `SHA256SUMS` and a short
README. Raw logs remain in the local evidence store. Source files carry
`SPDX-License-Identifier: GPL-3.0-or-later`; no third-party copyleft source was
copied. No private logs, credentials, endpoints, UUIDs or wallet data are
published.

Campaign owner: `opencode/sentinel`. Independent review is still required before
merge; this branch must not be self-merged.

## 9. SNT-001B follow-up — F-06/F-07 and config-driven dispatch (2026-12-15)

This follow-up is appended to the preserved SNT-001 work at `a471f72`. The
original Sentinel receipt in `docs/receipts/2026-12-14-sentinel/` is not
modified. New evidence is in
`docs/receipts/2026-12-15-sentinel-f06-f07/`.

### Baseline reproduction

Before implementation, the clean `a471f72` tree was rebuilt and rerun:
Linux CPU Release **46/46 PASS**, ASan+UBSan subset **23/23 PASS**. The
machine-readable baseline records are included in the follow-up receipt.

### F-06 — unified VRAM admission (source fixed)

- Added `include/tst/memory_admission.hpp` as the single host policy using the
  unchanged coin-registry values: reserve 512 MiB, 12G minimum 9216 MiB usable,
  8G minimum 7168 MiB usable. Usable VRAM is
  `min(effective_free, total > reserve ? total - reserve : 0)` with optional
  `TST_VRAM_CAP_MIB` operator cap.
- Total, measured free, reserved, capped/effective free and usable VRAM are
  distinct; unknown free/total values remain unknown and are never presented as
  measured zero or estimated from capacity. Wizard/diagnostics recommendations
  prefer `auto` when live free memory is unknown.
- Shared by Linux launcher, Windows launcher, setup wizard, hardware discovery,
  diagnostics and the host autotuner consumer; no independent threshold copy
  remains in the launcher or recommendation path.
- Synthetic tests cover 6/8/10/12/16/24/32 GB classes, exact 512 MiB reserve,
  display-reserved free-memory loss, exact 7168/9216 MiB boundaries, explicit
  comparisons, cap boundaries, unknown values and malformed driver data.
  These are policy tests only; physical 10 GB admission is not qualified.

### Config-driven mining dispatch (source fixed)

- Both launchers now use the shared CLI option contract
  (`include/tst/cli_contract.hpp`) and shared configuration loader
  (`tst::config::load`) before probing VRAM or selecting a solver. The literal
  `--pool` token no longer controls admission, and the duplicate launcher
  option-arity list is removed.
- Effective precedence is built-in defaults < config defaults < selected
  profile (including preferences-selected profile) < preferences < CLI
  overrides (`--config`, `--profile`, `--mem-mode`). Wizard-generated
  `--run --config PATH --profile NAME`, reordered `--config ... --run`, legacy
  `--run --pool ...`, `--selftest` and direct positional invocation are covered.
- Invalid configs, missing profiles, unknown options, invalid layouts and
  insufficient/unknown VRAM fail with exit code 2 before any solver or network
  startup. Paths with spaces and quotes are forwarded intact. Control commands
  remain driverless; `--list-devices` is handled directly by both launchers.
- Schema validation accepts `auto|12g|8g`; the 12G/standard runtime accepts
  `auto`/`12g` and rejects `8g` before pool connection, while the compact
  `X10_MEM8` build handles 8G selection.

### F-07 — hardware-discovery parity and Windows loading audit

- One shared lazy probe (`src/cli/hardware.cpp`,
  `include/tst/hardware_discovery.hpp`) reports driver API version measured
  via `cuDriverGetVersion`, GPU index/name, architecture/compute capability,
  64-bit total and measured free VRAM, engine compatibility and layout
  eligibility, with explicit partial/error states.
- Detected capabilities and compiled images are explicitly separated from
  physical qualification (sm_86 detection is not qualification; sm_89/sm_120
  qualification pending); no support claim is derived from compute capability.
- Windows driver loading uses
  `LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)`;
  diagnostics uses the same trusted-system32 policy for `nvml.dll`. The
  launcher no longer links `cuda.lib`.
- `cuMemGetInfo_v2` and `cuDeviceTotalMem_v2` are required with typed
  `size_t*` signatures; unsafe legacy ABI casts are removed. Missing symbols,
  failed init/query/release and inconsistent driver values produce actionable
  errors or explicit unknown fields.
- Diagnostic redaction and driverless operation are preserved.

### Follow-up results and disposition

| Gate | Result |
|---|---|
| Clean `a471f72` baseline CPU Release | **46/46 PASS** |
| Clean `a471f72` baseline ASan+UBSan subset | **23/23 PASS** |
| Follow-up Linux CPU Release | **48/48 PASS**, 0 failed, 0 skipped |
| Follow-up Linux ASan+UBSan subset | **24/24 PASS**, 0 failed |
| Native Windows build/runtime/device-list | **NOT RUN / BLOCKED** (static security contract only) |
| CUDA / physical GPU / final package / public pool | **NOT RUN / BLOCKED** (unchanged REL-001 gates) |

F-06 is fixed in source with synthetic policy evidence; physical 10 GB and
30/40/50 qualification remain open. F-07 is fixed in source with Linux
synthetic-driver coverage and a static Windows security contract; native
Windows execution remains NOT RUN. All other findings and RTX 30/40/50 release
gates are unchanged. No CUDA source, kernel, solver binary, package or
qualified artifact identity was modified.

## 10. SNT-001C closure — supervisor review corrections (2026-12-15)

Supervisor review of `133b339` accepted the shared admission architecture and
retained the 46/46+23/23 baseline and 48/48+24/24 evidence, then held
integration for these narrow source findings. The original 2026-12-14 and
2026-12-15 receipts are preserved unchanged; new evidence is recorded in
`docs/receipts/2026-12-15-sentinel-001c/`.

### Corrections

1. **Memory-layout forwarding (fixed):** mining sessions now always receive
   the explicitly selected layout, including `--mem-mode 12g` and
   `--mem-mode 8g`, after launcher-owned argument normalization. Legacy
   `--selftest` and direct positional invocations retain their prior contract
   (no unsupported `--mem-mode 12g` on non-`X10_MEM8` executables; 8G
   selection still forwards `--mem-mode 8g` to the 8G build). Child-side tests
   run the real non-mem8 and `X10_MEM8` session binaries and verify both
   override directions, automatic selection, preferences, named profiles and
   the child's effective configuration, not only fake solver selection.
2. **Device identity and compatibility (fixed):** admission and recommendations
   bind to solver ordinal 0 via `primary_gpu`; a failed GPU 0 discovery/field
   query fails closed even if GPU 1 is enumerable. Synthetic multi-device and
   partial-discovery tests cover GPU 0/1 selection and failure paths. Launcher
   admission uses the capability-based D1-R2 policy (R580+/CUDA 13.x API 13000+
   for native compiled SASS; API 13050+ for PTX fallback) and compute capability >= 8.6, distinguishes native compiled SASS targets
   (`sm_86`/`sm_89`/`sm_120`), PTX fallback (`>= 8.6` non-native, warned and
   unqualified), unsupported (< 8.6 or unmeasured), detected hardware and
   physical qualification; no support claim is broadened. Probe context
   retain/release is balanced with no allocation or extra context creation;
   control/help/config paths do not initialize the driver.
3. **Package manifest and ship recipe audit (fixed/documentation):** Windows
   `ship_package.py` now adds launcher, `tst-cli.exe`, licenses and README and
   verifies coverage of every distributed executable before serializing
   `manifest.json`; a CPU fixture test asserts archive manifest coverage.
   Windows and Linux solver recipes now share complete current Mocha/Sentinel
   pool source/header/target-source lists (`POOL_REPO_INPUTS`,
   `POOL_TARGET_SOURCES`), including setup/diagnostics/hardware/sha256/config
   and required headers. Remaining private package inputs (external rp-047/
   tari/ws trees, previous ZIP, CUDA/MSVC toolchains, container image, CPU
   `tst-cli.exe` input) are documented in `docs/BUILD-INPUTS.md`. No packages
   were built; package execution remains NOT RUN.
4. **Memory budget/error review (fixed):** shared helper rejects free > total,
   zero total and zero cap as malformed; measured zero free is preserved as
   `0 MiB` and rejected as insufficient rather than shown as unknown. Launcher
   errors do not echo credential canaries; legacy credential forwarding is
   preserved. Admission values remain 512/7168/9216 MiB.

### Verification and disposition

| Gate | Result |
|---|---|
| Linux CPU Release at clean SNT-001C implementation head | **48/48 PASS**, 0 failed, 0 skipped |
| Linux ASan+UBSan subset at clean SNT-001C implementation head | **24/24 PASS**, 0 failed |
| Native Windows build/runtime/device-list | **NOT RUN / BLOCKED** (source/static and CPU fixture checks only) |
| CUDA / physical GPU / RTX 30/40/50 | **NOT RUN / BLOCKED** (unchanged REL-001 gates) |
| Final packages / corresponding source / public pool / endurance | **NOT RUN / BLOCKED** (DIST-001 and REL-001) |

Prior findings F-06/F-07 remain fixed in source with the above strengthened
coverage; F-01/F-02/F-03/F-12 and all physical RTX 30/40/50 gates remain open.
No CUDA source, kernel, solver binary, qualified artifact identity, package or
the reference host session was modified. Draft PR #39 remains unmerged for final
independent integration review and transition to Project Distribution.
