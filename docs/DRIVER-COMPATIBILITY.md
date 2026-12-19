<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# NVIDIA driver compatibility contract (D1-R2)

**Status:** D1-R2 source and CPU-only synthetic-mock verified. Physical
qualification of older CUDA 13.x driver pairings and native Windows execution
remain outstanding. No release package was rebuilt in this workstream, so no
shipped SASS/PTX preservation claim is made.

D1-R2 audited and corrected the existing D1 change on reviewed starting head
`5af14f9dbfb079581624fccd38d2631ce656a449`, itself based on immutable RC-001
source `9599fbddc0e3a8318c3e62351ddadafa25649aec`. AUREL-002-R2 (`59230d9`) is
untouched.

## Admission rule

The release solvers embed native SASS cubins for `sm_86`, `sm_89` and `sm_120`
and PTX for `compute_86`/`compute_120`. Admission is capability-based:

1. A measured, well-formed CUDA driver API version is required. CUDA encodes
   `cuDriverGetVersion` as `major * 1000 + minor * 10`; query failures,
   non-positive values and malformed encodings are reported as unknown or
   inconsistent and fail closed.
2. The driver must expose the required CUDA Driver API symbols and initialize
   successfully. `cuCtxGetCurrent` is required because the V2/fallback solver
   uses it. Optional identity symbols (`cuDeviceGetPCIBusId`,
   `cuDeviceGetUuid`) are resolved dynamically and warned about without blocking
   safe single-GPU admission; missing required symbols fail closed.
3. **Native cubin targets** (`sm_86`, `sm_89`, `sm_120`) require the official
   NVIDIA R580+ / CUDA 13.x driver baseline: API **13000 or newer**. The
   installed driver does not have to match the CUDA 13.5 toolkit minor version.
   CUDA 13.x minor-version compatibility applies. Future API versions (for
   example 14.0 / API 14000) remain compatible by backward compatibility.
4. **PTX fallback targets** (other compute capability >= 8.6 with no native
   cubin) require driver API **13050 or newer**, because the release PTX image
   is produced by the CUDA 13.5 toolkit and NVIDIA documents that PTX JIT is
   not covered by minor-version compatibility on older drivers. Below 13050 the
   launcher refuses with an explicit PTX-JIT requirement instead of attempting a
   doomed module load.
5. Pre-R580 / CUDA 12.x and older drivers are rejected. No automatic driver
   installation or modification is performed, no unsafe driver-library
   substitution is used, and no hidden research flag bypasses these checks.
6. Real CUDA Driver API and CUDA Runtime API initialization, device query,
   module/kernel execution, proof verification and cleanup failures remain
   fail-closed. Shared numeric status classification maps driver/runtime codes
   including `cudaErrorInsufficientDriver` (35),
   `cudaErrorCallRequiresNewerDriver` (36), `cudaErrorNoKernelImageForDevice`
   (209), `cudaErrorInvalidPtx` (218),
   `cudaErrorUnsupportedPtxVersion` (222), `cudaErrorJitCompilationDisabled`
   (223), context loss (709) and launch failure (719) to explicit categories
   and actionable guidance.

## Compatibility versus physical qualification

Two independent things are reported:

- **Compatibility** (`Eligible` / `Blocked`, plus kernel image and reason): the
  installed driver/runtime can execute the packaged native cubin (or, with API
  13050+, the PTX fallback). This is a capability statement derived from the
  probe, observed API/fields and packaged image inventory.
- **Physical qualification** (`pending` / `not physically qualified` /
  `unknown` / `not applicable`): a specific GPU model, OS, driver release/API,
  package and workload combination has been physically tested and receipted.

API 13050 (CUDA 13.5) is the release API baseline, not an automatic physical
qualification claim. Runtime reporting never upgrades an API number to
"physically qualified". Known physical evidence is reported separately:

| Pairing | Evidence class | Qualification meaning |
| --- | --- | --- |
| RTX 3080 12 GB, Windows x64, driver 621.01 / API 13050 | Release qualification receipts (PKG-001D D0-D4/D7; D5 Guardian defect found on the frozen candidate and since resolved by `46dbcae`; see the matrix update) | Only the receipted package/OS/GPU/driver combination is qualified; runtime API alone does not assert it. |
| RTX 3080 12 GB, Linux x86_64, driver 620.70.10 / API 13050 | Prior package receipt (historical package, not current candidate) | Historical reference only, not an automatic qualification of a new package. |
| Dual RTX 3060 Ti 8 GB, driver 580.196.07 / API 13000 | External CON-009 campaign | Research evidence for native-cubin compatibility; not integrated production qualification. |
| Dual RTX 5060 Ti 16 GB, driver 595.99.02 / API 13020 | External CON-012 campaign | Native-cubin correctness and hardware-only scaling evidence; production launcher rejected API 13020; not production qualification. |
| All other architecture/driver/OS pairings | None | Compatible execution may be eligible; physical qualification is pending until tested and receipted. |

## D1-R2 findings and corrections

| ID | Finding | Correction and regression coverage |
| --- | --- | --- |
| F-01 | Probe treated `cuCtxGetCurrent` as optional, but `V2Executor` requires it; launcher could admit then fail or abort on a missing symbol. | `cuCtxGetCurrent` is now a required fail-closed symbol. Synthetic missing-symbol tests cover required `cuDriverGetVersion`, `cuCtxGetCurrent`, and legacy memory ABI failures. |
| F-02 | Probe treated PCI/UUID as optional, but `src/cuda/native.cpp` hard-called them via direct import, so a driver missing those optional symbols could not actually mine. | Optional identity functions are dynamically resolved (trusted `nvcuda.dll` System32 on Windows, `libcuda.so.1` on Linux) with empty fallback; probe warnings and launcher admission tests cover missing PCI/UUID without blocking safe single-GPU mining. |
| F-03 | Shipping pool solvers link CUDA Runtime API (`CUDA::cudart_static`, CUDA 13.5) and use runtime calls as well as the Driver API, but D1 only mapped PTX errors in the host Driver API executors; `swap_sm86.relay.cu` mapped unsupported PTX/newer-driver runtime errors generically. Documentation incorrectly claimed no CUDA runtime library is linked. | Shared `classify_cuda_status`/`cuda_status_guidance` is used by `native.cpp`, `executor.cpp`, `v2_executor.cpp` and `swap_sm86.relay.cu`. Build-contract audit records the static CUDA 13.5 runtime linkage and minor-version compatibility constraints. CPU `cuda-tests` regressions cover codes 35/36/46/100/101/209/218/222/223/700/709/719. |
| F-04 | `cuDriverGetVersion` malformed values were accepted/truncated, and API 13050 was labelled "release API baseline ... qualified separately" with an `ok` diagnostics state, risking a recent-version qualification implication. | API encoding is validated (`>=1000`, multiple of 10); unknown/inconsistent reporting fails closed. Qualification text now reports `pending` and `compatible but not physically qualified` for all un-receipted compatible pairings, including API 13050. Tests cover 12080, 13000, 13010, 13020, 13050, 13060, 14000 and malformed values. |
| F-05 | Launchers duplicated the API/architecture gate, and diagnostics had no single launch-compatibility verdict; a PTX-fallback GPU on API 13000 could look "compatible" in the global line while the launcher rejected it. | Shared `evaluate_launch_compatibility` and `launch_admission_error` drive both Linux/Windows launchers and diagnostics/setup; diagnostics reports `Launch compatibility` and per-GPU `Compatibility`, `Kernel` and action for every GPU. Source contract checks both launcher paths. |
| F-06 | Setup wizard selected `gpus.front().pci` for Guardian instead of fixed solver ordinal 0, contradicting the documented GPU 0 binding. | Setup wizard now uses `primary_gpu(probe)` for Guardian PCI prefill/enablement. PTY test covers missing GPU 0 with GPU 1 present and rejects Guardian using the wrong GPU. |
| F-07 | Diagnostics only reported driver "available/unavailable" and generic recommendations; initialization failure, missing required symbols, device-query failure and optional NVML absence were not clearly separated. | Diagnostics reports driver status category, sanitized detail, launch admission/action, physical qualification status, optional NVML as non-CUDA-incompatibility, and status-specific recommendations. Optional driver release from NVML is display-only. |
| F-08 | Adversarial coverage omitted several required API/architecture/symbol/UX cases. | Added software-only coverage for pre-baseline 12080, 13000/13010/13020/13050/13060/14000, malformed reporting, native sm_86/89/120, PTX fallback, mixed-architecture devices, missing required/optional symbols, initialization failure, launcher/diagnostics agreement, setup/diagnostics messaging, driverless CLI/config, and qualification vs compatibility. |

## Audit of RC-001/D1 driver gates

| Location | Previous restriction | D1-R2 disposition |
| --- | --- | --- |
| `include/tst/hardware_discovery.hpp` | Hard-coded API 13050; D1 split 13000/13050 | Capability contract with API validation, probe status, shared launch assessment, per-architecture/kernel and separate qualification helpers. |
| `src/cli/hardware.cpp` | 13050 minimum and messages demanding CUDA 13.5 | Well-formed API validation, required/optional symbol split, explicit driver status, shared launch compatibility, physical qualification pending/unqualified labels. |
| `research/x10.17-relay/cuda/ship_launcher_linux.cpp` | Rejected API 13020 before storage admission; D1 duplicated checks | Uses shared `launch_admission_error`; native sm_86/sm_89/sm_120 admitted API 13000+; PTX fallback gated at 13050; driver/GPU0 bound. |
| `research/x10.17-relay/cuda/ship_launcher.cpp` | Same Windows gate | Same shared contract; trusted System32 `nvcuda.dll` loading unchanged. |
| `src/cli/setup_wizard.cpp` | Restrictive compatibility string; D1 still used `gpus.front()` for Guardian PCI | Shared compatibility/physical messaging; Guardian PCI bound to `primary_gpu` GPU 0; driverless-capable. |
| `src/cli/diagnostics.cpp` | API 13050 minimum; D1 had no single launch verdict or status-specific actions | Reports driver status, API, optional NVML release, compatibility, physical qualification, per-GPU kernel/compatibility/qualification, launch admission/actions and status-specific recommendations. |
| `src/cuda/native.cpp`, `executor.cpp`, `v2_executor.cpp`, `swap_sm86.relay.cu` | Unsupported PTX/newer-driver runtime errors mapped generically; optional identity hard-linked | Shared numeric status classification/guidance used everywhere; optional identity symbols dynamically resolved; required `cuCtxGetCurrent` fail-closed. |
| `src/cuda/solver.cpp` / packaged SCH1-64K solver images | Existing PTX/launch errors fail closed | No CUDA kernel/device code, SASS, PTX or solver algorithm source changed; `swap_sm86.relay.cu` changed only host-side `check_cuda` error classification/guidance. |
| Package README/manifest strings | Claimed a CUDA 13.5 API runtime requirement | Updated to CUDA 13.x R580+ compatibility, embedded CUDA 13.5 static runtime note, and separate pending physical qualification. |

## Shipping build-contract audit

- `research/x10.17-relay/rp047/build/CMakeLists.rp047.txt` builds the Windows
  `tst_x10_swap` with `tst_cuda`, `CUDA::cuda_driver` and
  `CUDA::cudart_static` from the CUDA 13.5 toolkit; `ship_build.py` compiles the
  pool variant with `-gencode` targets `sm_86`+`compute_86`, `sm_89`, and
  `sm_120`+`compute_120`.
- `ship_build_linux.py` uses the pinned CUDA 13.5.1 build image and the same
  gencode set. Package receipts show the solvers depend at runtime only on
  `libcuda.so.1` (plus glibc/static libstdc++/libgcc), not `libcudart.so` or a
  toolkit. The static runtime API and the CUDA Driver API still require an
  official driver in the R580+ family.
- NVIDIA's official CUDA Compatibility documentation states CUDA 13.x
  applications can run on drivers >= 580 (API 13000) with minor-version
  compatibility, except features newly tied to a newer driver (reported as
  `cudaErrorCallRequiresNewerDriver`) and PTX JIT (not covered by older
  driver minor-version compatibility). The audited shipping runtime calls
  (`cudaSetDevice`, `cudaMemGetInfo`, allocation/memcpy/memset, stream/event,
  graph capture/launch, `cudaFuncSetAttribute`, device properties/PCI, version
  queries) predate the CUDA 13.5 feature delta; error 36 and PTX/error 209/218/
  222/223 are mapped fail-closed with guidance. No newer host-side API symbol
  requirement was found that would raise the native-cubin baseline above 13000.
- The native cubins themselves carry no 13.5-driver-only requirement beyond the
  R580+/API 13000 family baseline; PTX fallback remains conservatively gated at
  the CUDA 13.5 toolkit API 13050 baseline. Pre-R580 / CUDA 12.x remains
  rejected because CUDA 13.x minor-version compatibility does not cross the
  580 driver family boundary without unsupported compatibility packages, which
  this release does not use.
- The Windows launcher loads `nvcuda.dll` only from trusted System32 and does not
  link `cuda.lib`; the Linux launcher lazy-loads `libcuda.so.1` through the shared
  probe. Help/version/configuration/setup/diagnostics stay driverless.

## Final driver compatibility matrix

| Observed driver/runtime and GPU | Kernel image | Compatibility | Physical qualification | Admission |
| --- | --- | --- | --- | --- |
| Missing library, load failure, missing required symbol, initialization or device-query failure | Unknown/unmeasured | Blocked (specific driver status/action) | Unknown/not applicable | Reject, exit 2, no solver/network |
| Well-formed API < 13000 (pre-R580, e.g. CUDA 12.8 / 12080) | Any | Blocked (`pre-R580 drivers are not supported`) | Not applicable | Reject before solver/network |
| Unmeasured, non-positive or malformed API (e.g. 13005) | Any | Blocked (unknown/inconsistent reporting) | Unknown | Reject before solver/network |
| API >= 13000 (e.g. 13000, 13010, 13020, 13050, 14000) on `sm_86`, `sm_89` or `sm_120` | Native `sm_XX` cubin | Eligible | Pending / compatible but not physically qualified unless a receipted pairing exists | Admit; warn once if not API 13050 baseline |
| API 13000..13049 on other compute capability >= 8.6 (`sm_87`, `sm_90`, ...) | PTX fallback only | Blocked (`PTX JIT requires CUDA 13.5 / API 13050 or newer`) | Not physically qualified | Reject before solver/network |
| API >= 13050 on other compute capability >= 8.6 | PTX fallback only | Eligible via PTX JIT only | Pending/unqualified; PTX fallback is unqualified | Admit with one-time PTX/unqualified warning |
| API supported but compute capability unknown (`0.0`) | Unknown | Blocked (compute capability unmeasured) | Unknown | Reject |
| Compute capability < 8.6 (`sm_80` or older) | Unsupported | Blocked | Not applicable | Reject |
| Native package image absent despite compatible architecture | Native target missing | Runtime `cudaErrorNoKernelImageForDevice` -> kernels unavailable | Not applicable | Fail closed with actionable native/PTX guidance |

Optional NVML/NVAPI/Aurel or optional PCI/UUID identity failures never change the
CUDA compatibility verdict and never independently block safe single-GPU
mining; Guardian thermal protection still requires its configured PCI/sensors
and remains unchanged.

## Verification boundary

CPU-only tests exercise synthetic `libcuda` mocks and fake drivers at APIs
12080, 13000, 13010, 13020, 13050, 13060, 14000, malformed 13005/0, required and
optional symbol variants, initialization/query failures, unsupported and
mixed architectures, setup/diagnostics launcher agreement and driverless
configuration commands. These validate policy, messaging and fail-closed
classification only; they are not physical GPU or driver qualification.

Final-tree CPU verification (all exit status 0):

| Suite | Result |
| --- | --- |
| GCC 15.2.0 Release (`TST_ENABLE_CUDA=OFF`) | **54/54 passed** |
| GCC 15.2.0 Debug (`TST_ENABLE_CUDA=OFF`) | **54/54 passed** |
| Clang 21.1.8 Release (`TST_ENABLE_CUDA=OFF`) | **54/54 passed** |
| GCC ASan+UBSan Debug, `sentinel-sanitizer` label | **25/25 passed** |
| GCC TSan targeted set (`host-admission-policy`, `cuda-backend-interface`, `cuda-solver-host`, `watchdog-supervisor`, `constellation-c2`, `guardian-protection`, `setup-wizard-model`, `diagnostics-redaction`) | **8/8 passed** |
| Native Windows build/runtime, CUDA toolkit package build/SASS inspection, physical older-driver qualification | **NOT RUN** in this workstream |

Remaining physical/qualification gates:

- Native Windows compilation/packaging and native Windows runtime execution of
  the final D1-R2 tree.
- Physical production qualification of older CUDA 13.x driver pairings
  (API 13000/13010/13020 and future >13050) on each required GPU/OS/layout row,
  including correctness, proof verification, pool acceptance, endurance and
  paired performance/energy gates in `docs/HARDWARE-QUALIFICATION-MATRIX.md`.
- Rebuild and inspect final packages for SASS/PTX identity before any claim of
  package preservation; this workstream changed host compatibility/error
  handling and did not build a package.
- Independent audit/review and supervisor decision before RC-002 convergence or
  public release.
