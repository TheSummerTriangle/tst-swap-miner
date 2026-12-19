<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Hardware admission and discovery contract

This document defines the single host-side memory-admission policy and the
hardware-discovery contract shared by the Linux launcher, Windows launcher,
setup wizard, diagnostics, hardware discovery and future autotuner consumers.
The implementation is header-based in `include/tst/memory_admission.hpp`,
`include/tst/hardware_discovery.hpp` and `include/tst/launcher_dispatch.hpp`,
with one probe implementation in `src/cli/hardware.cpp`.

## Authoritative memory policy

The qualified coin registry remains authoritative:

| Value | MiB | Source |
| --- | ---: | --- |
| Reserved memory | 512 | `default_coin.algo.memory.reserve_mib` |
| Minimum usable VRAM for 12G layout | 9216 | `min_12g_usable_mib` |
| Minimum usable VRAM for 8G layout | 7168 | `min_8g_usable_mib` |

These are qualified admission values and are not changed by this work.
Physical capacity alone is never presented as usable availability.

### Terms

- **Total VRAM**: device total reported by `cuDeviceTotalMem_v2` (64-bit).
- **Free VRAM**: measured `cuMemGetInfo_v2` free bytes at admission time. If the
  query fails or returns inconsistent data, free VRAM is **unknown**, never
  zero and never estimated from total.
- **Operator cap** (`TST_VRAM_CAP_MIB`): optional documented test hook that
  caps the measured free VRAM budget before applying the reserve.
- **Reserved memory**: 512 MiB removed from usable capacity.
- **Usable VRAM**: `min(effective_free, total > reserve ? total - reserve : 0)`,
  where `effective_free` is free VRAM capped by the optional operator cap.
  If total or free is unknown, usable VRAM is unknown.

All byte-to-MiB conversions use floor division (`bytes >> 20`). A card whose
total is at or below the reserve has zero usable VRAM.

### Selection and overrides

1. Effective layout preference precedence:
   built-in defaults < configuration `defaults` < selected configuration
   profile < persistent preferences (profile selection and console keys) <
   command-line `--mem-mode`.
2. `auto` selects `12g` when usable VRAM is at least 9216 MiB, otherwise `8g`
   when usable VRAM is at least 7168 MiB, otherwise fails with an actionable
   insufficient-VRAM error.
3. Explicit `8g` requires at least 7168 MiB usable; explicit `12g` requires at
   least 9216 MiB usable. Explicit overrides fail closed and never silently
   fall back.
4. Unknown free VRAM fails closed for launch admission. Wizard and diagnostics
   recommendations prefer `auto` when live free memory is unknown rather than
   inferring an answer from total capacity.
5. Malformed memory budgets fail closed: free greater than total, a zero total
   budget, or a zero operator cap are marked malformed and never admitted or
   recommended. A measured free value of zero is preserved as measured `0 MiB`
   (insufficient), not converted to unknown.
6. The launcher passes the selected layout explicitly to the chosen solver for
   mining sessions, including `--mem-mode 12g` as well as `--mem-mode 8g`, so
   the child cannot reload an incompatible config/profile/preference layout.
   Legacy `--selftest` and direct positional invocations keep their prior
   argument contract: no unsupported `--mem-mode 12g` is appended to
   non-`X10_MEM8` executables; an 8G selection still passes `--mem-mode 8g` to
   the 8G build.

### Synthetic capacity-class coverage

Tests exercise synthetic memory budgets for 6, 8, 10, 12, 16, 24 and 32 GB
nominal classes, exact 512 MiB reserve behavior, display-reserved free-memory
loss, exact 7168/9216 MiB usable boundaries, explicit overrides, operator cap
boundaries, unknown free/total values and malformed driver data. Synthetic
admission results are **not physical hardware qualification**. In particular,
a synthetic 10 GB card with enough measured usable VRAM can satisfy the
preserved 9216 MiB usable threshold; this does not qualify any physical 10 GB
model. RTX 30/40/50 physical qualification requirements in REL-001 remain
mandatory and unchanged.

## Configuration-driven mining dispatch

Both launchers use the shared option contract (`include/tst/cli_contract.hpp`)
and shared configuration loader (`tst::config::load`) before probing VRAM or
selecting a solver executable:

- Help/version and control commands (`--validate-config`, `--generate-config`,
  `--list-profiles`, `--setup`, `--diagnostics`) run without a driver and never
  start a solver or network session.
- `--list-devices` is handled by both launchers through the shared driver probe
  on every OS rather than through a CPU-only CLI build.
- Admission is bound to the fixed solver device ordinal 0, not merely the first
  successfully enumerated GPU. If ordinal 0 discovery or its required fields
  fail, the launcher fails closed even when a higher ordinal is enumerable;
  wizard/diagnostics recommendations likewise use ordinal 0 only.
- Mining resolves effective configuration, profile, preferences and
  command-line overrides (`--config`, `--profile`, `--mem-mode`) before
  selecting `tst-miner-8g`/`tst-miner-12g` (or `.exe`).
- Wizard-generated `--run --config PATH --profile NAME`, documented
  `--config PATH --profile NAME --run`, legacy `--run --pool HOST:PORT ...`,
  `--selftest` and direct positional invocation are supported.
- Paths containing spaces and quotes are preserved as single argv tokens and
  forwarded unchanged (apart from launcher-owned coin/memory-mode handling).
- Invalid configurations, missing profiles, invalid CLI options, invalid
  layouts and insufficient/unknown VRAM fail with exit code 2 before any solver
  or network startup.
- Control commands and configuration parsing never open a socket, allocate GPU
  memory, retain a context or start mining.

The schema validator accepts `auto`, `12g` and `8g` on all builds. Runtime
layout enforcement remains build-specific: the 8G solver is the compact
`X10_MEM8` build; the 12G solver accepts `auto`/`12g`; a build that lacks the
8G package rejects runtime `8g` before connecting to a pool.

## Hardware discovery contract

Both operating systems use one lazy, read-only driver probe implemented in
`src/cli/hardware.cpp`. It reports:

- driver library presence and actionable missing-driver/missing-symbol errors;
- measured CUDA driver API version (`cuDriverGetVersion`), for example
  `CUDA 13.5 (API 13050)`;
- driver API compatibility: official NVIDIA R580+ / CUDA 13.x driver API
  (well-formed measured 13000 or newer) for native cubins
  (`sm_86`/`sm_89`/`sm_120`); PTX fallback for other >= 8.6 architectures
  requires API 13050 or newer; pre-R580, unsupported, inconsistent or unmeasured
  drivers fail closed with an actionable error;
- driver status: unavailable, missing required symbol/driver unsupported,
  initialization failed, device-query failed or ready;
- physical qualification: reported separately from compatibility
  (`pending` / compatible but not physically qualified unless a receipted
  GPU/OS/driver-release pairing verifies it; API 13050 is the release baseline
  only);
- GPU device index and name;
- architecture and compute capability (`sm_86`, `sm_89`, `sm_120`, etc.);
- total VRAM and measured available/free VRAM, with unknown explicitly marked
  as not measured;
- engine compatibility, distinguishing:
  - native compiled SASS targets (`sm_86`, `sm_89`, `sm_120`);
  - PTX fallback eligibility for other compute capability >= 8.6 targets
    (compute_86/compute_120 PTX images present in packages), explicitly marked
    unqualified and warned at launch;
  - unsupported architectures (< 8.6 or unmeasured compute capability), which
    fail closed at launch;
- memory-layout eligibility from the shared admission policy.

It distinguishes driverless/missing-library, unsupported driver/ABI, driver
initialization failure, device-query failure, no devices, partial field data
and ready states. The probe only queries metadata and, where needed, retains
the primary context to call `cuMemGetInfo_v2`, restores the prior context and
releases it; it never allocates GPU memory or creates additional contexts.
Control/help/config paths do not initialize the driver. A detected compute
capability or compiled image is **not** a physical qualification claim:
`sm_86` is described as a native compiled image with detection distinct from
qualification; `sm_89` (Ada) and `sm_120` (Blackwell) are described as native
compiled with physical qualification pending; other >= 8.6 architectures are
PTX fallback/unqualified; < 8.6 or unknown compute capability is unsupported.
Only the qualified model/OS/driver/package combinations recorded in release
receipts are support claims. The shared capability contract is documented in
[DRIVER-COMPATIBILITY.md](DRIVER-COMPATIBILITY.md): native compiled targets use
CUDA 13.x minor-version compatibility from API 13000, while PTX fallback
targets require API 13050. Compatible execution (`Eligible`) is not a physical
qualification claim for any un-receipted pairing, including API 13050. Required
`cuCtxGetCurrent` and other core symbols fail closed; optional identity symbols
(`cuDeviceGetPCIBusId`, `cuDeviceGetUuid`) and optional NVML/NVAPI/Aurel
failures warn or report unknown values and do not block safe single-GPU mining.
Real CUDA Driver/Runtime initialization, execution and correctness failures
remain fail-closed.

### Windows library-loading security

The shared probe loads `nvcuda.dll` with
`LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_SYSTEM32)` (trusted system directory),
never the default DLL search path. Diagnostics loads `nvml.dll` the same way.
The Windows launcher no longer links `cuda.lib`; CUDA symbols are resolved
lazily only for GPU-dependent operations.

64-bit memory symbols `cuMemGetInfo_v2` and `cuDeviceTotalMem_v2` are required
with typed `size_t*` signatures. The legacy `cuMemGetInfo`/`cuDeviceTotalMem`
symbols are not cast to 64-bit signatures. `cuDevicePrimaryCtxRelease_v2` is
preferred with a same-ABI fallback to `cuDevicePrimaryCtxRelease`. Missing
required symbols (including `cuCtxGetCurrent`), inconsistent or failed
version-query results, allocation/context failures and inconsistent free/total
values produce useful errors or explicit partial warnings; unknown values are
never displayed as measured zero. Optional identity symbols are resolved
dynamically on both OSes so their absence cannot abort native execution.

Diagnostic privacy is preserved: diagnostics reports no GPU UUIDs, wallet,
credentials, pool endpoints, personal paths, hostname, username or environment
values; `--diagnostics-export` uses the same redaction.

## Verification boundary

CPU tests validate the shared policy (including malformed and measured-zero
budgets), synthetic single/multi-device driver probes, GPU ordinal 0 binding,
API/architecture policy, launcher dispatch and child-side effective
configuration forwarding, configuration precedence, control-command driverless
behavior, malformed driver data, package manifest serialization and Windows
source security contract. Build recipe inputs and remaining private package
inputs are recorded in [BUILD-INPUTS.md](BUILD-INPUTS.md). Native Windows execution,
physical GPU execution, final packages and public-pool qualification remain
separate REL-001 gates and are recorded as `NOT RUN` or `BLOCKED` in the
Sentinel receipt where not executed. No CUDA source, kernel, solver binary or
qualified artifact identity is changed by this contract.
