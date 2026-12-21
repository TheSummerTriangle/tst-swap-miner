# SPDX-License-Identifier: GPL-3.0-or-later
"""Static cross-platform launcher and Windows driver-loading security contract.

This is a source audit, not native Windows execution. It verifies the shared
admission/dispatch headers are used by both launchers, trusted system-library
resolution is required on Windows, 64-bit v2 memory symbols are mandatory, and
the Windows launcher build does not link cuda.lib.
"""
import pathlib
import sys

root = pathlib.Path(sys.argv[1])
checks = 0


def check(ok, why):
    global checks
    if not ok:
        raise AssertionError(why)
    checks += 1


def text(relative):
    return (root / relative).read_text()


linux = text("research/x10.17-relay/cuda/ship_launcher_linux.cpp")
windows = text("research/x10.17-relay/cuda/ship_launcher.cpp")
hardware = text("src/cli/hardware.cpp")
diagnostics = text("src/cli/diagnostics.cpp")
package = text("research/x10.17-relay/cuda/ship_package.py")
linux_build = text("research/x10.17-relay/cuda/ship_build_linux.py")

for name, source in (("linux", linux), ("windows", windows)):
    for header in ("tst/launcher_dispatch.hpp", "tst/hardware_discovery.hpp",
                   "tst/memory_admission.hpp", "tst/device_selection.hpp"):
        check(header in source, f"{name} launcher does not use shared {header}")
    check("tst::hardware::probe()" in source, f"{name} launcher bypasses shared hardware probe")
    check("tst::launcher::resolve_configuration" in source,
          f"{name} launcher does not resolve effective configuration before dispatch")
    check("live_pool |=" not in source,
          f"{name} launcher still derives admission from a literal --pool token")

check('LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)' in hardware,
      "Windows CUDA driver load does not use trusted system32 resolution")
check('LoadLibraryW(L"nvcuda.dll")' not in hardware,
      "Windows CUDA driver uses unsafe default DLL search")
check('LoadLibraryExW(L"nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)' in diagnostics,
      "Windows NVML load does not use trusted system32 resolution")
check('LoadLibraryW(L"nvml.dll")' not in diagnostics,
      "Windows NVML uses unsafe default DLL search")
for symbol in ("cuMemGetInfo_v2", "cuDeviceTotalMem_v2", "cuDriverGetVersion"):
    check(f'"{symbol}"' in hardware, f"required CUDA symbol {symbol} not required")
check('"cuMemGetInfo")' not in hardware and '"cuDeviceTotalMem")' not in hardware,
      "unsafe legacy CUDA memory symbol ABI fallback present")
check("std::size_t*, std::size_t*" in hardware and "std::size_t*, CUdevice" in hardware,
      "64-bit CUDA memory symbol signatures not typed")
aurel = text("src/cli/aurel_thermal.cpp")
check('LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)' in aurel,
      "Windows NVAPI load does not use trusted system32 resolution")
check('LoadLibraryW(L"nvapi' not in aurel and 'dlopen("libnvidia-api.so.1"' not in aurel,
      "optional NVAPI library uses unsafe default library search")
check('realpath' in aurel and 'S_IWGRP' in aurel and 'TST_NVAPI_LIBRARY' in aurel,
      "Linux NVAPI explicit path lacks trust validation contract")
check("cuda.lib" not in package, "Windows launcher build still links cuda.lib")
check("ship_launcher.cpp" in package and "src/cli/hardware.cpp" in package and
      "src/config/config.cpp" in package and "third_party/yyjson/yyjson.c" in package,
      "Windows launcher build recipe missing shared launcher sources")
check("ship_launcher_linux.cpp" in linux_build and "src/cli/hardware.cpp" in linux_build and
      "src/config/config.cpp" in linux_build and "third_party/yyjson/yyjson.c" in linux_build,
      "Linux launcher build recipe missing shared launcher sources")
setup = text("src/cli/setup_wizard.cpp")
autotune = text("src/autotune/autotune.cpp")
# MOCHA-006 (#69) simplified the wizard: layout availability now comes from the
# shared memory admission policy and device selection planner rather than the
# hardware-discovery display helpers.
check("memory::admit(" in setup and "memory::parse_layout(" in setup and
      "plan_selection(" in setup,
      "setup wizard does not use the shared memory admission/device selection policy")
for field in ("driver_api_version_text", "memory_budget_text", "engine_compatibility_text",
              "layout_eligibility_text"):
    check(field in diagnostics, f"diagnostics missing shared hardware field {field}")
check("tst/memory_admission.hpp" in hardware,
      "hardware discovery does not use shared memory admission")
check("tst/memory_admission.hpp" in autotune and "usable_vram_mib(const Device" in autotune,
      "autotuner does not use shared memory admission")
check("11ull << 30" not in setup and "11 GiB" not in setup and "11 GiB" not in hardware,
      "old 11 GiB total-VRAM recommendation remains")
hardware_header = text("include/tst/hardware_discovery.hpp")
for name, source in (("linux", linux), ("windows", windows)):
    check("primary_gpu(probe)" in source,
          f"{name} launcher does not bind admission to fixed GPU ordinal 0")
    check("gpus.front()" not in source,
          f"{name} launcher still assumes the first enumerated GPU is ordinal 0")
    check("launch_admission_error" in source and "classify_architecture" in source
          and "driver_api_version_release_baseline" in source
          and "driver_api_version_supported" in source,
          f"{name} launcher does not enforce shared driver API/architecture compatibility policy")
    check("resolution.constellation" in source and "plan_selection" in source,
          f"{name} launcher does not enforce driver API/architecture/selection policy")
    check("parsed.target == tst::launcher::Target::mining" in source,
          f"{name} launcher does not forward explicit selected layout for mining sessions")
check("minimum_driver_api_version = 13000" in hardware_header,
      "minimum CUDA 13.x / R580+ driver API policy missing")
check("minimum_ptx_jit_driver_api_version = 13050" in hardware_header,
      "PTX JIT driver API policy missing")
check("release_qualified_driver_api_version = 13050" in hardware_header,
      "release baseline vs compatibility distinction missing")
check("architecture_driver_compatible" in hardware_header and
      "driver_api_qualification_text" in hardware_header and
      "physical_qualification_text" in hardware_header and
      "evaluate_launch_compatibility" in hardware_header and
      "launch_admission_error" in hardware_header and
      "api_version_inconsistent" in hardware_header and
      "driver_api_version_valid" in hardware_header,
      "capability-based driver compatibility contract missing")
check("cuCtxGetCurrent" in hardware and
      'require(api.cuCtxGetCurrent, "cuCtxGetCurrent")' in hardware,
      "required cuCtxGetCurrent symbol is not fail-closed")
check("cuDeviceGetPCIBusId is unavailable" in hardware and
      "cuDeviceGetUuid is unavailable" in hardware,
      "optional identity symbol warnings missing")
check("PTX fallback" in hardware and "unqualified" in hardware,
      "PTX fallback is not distinguished from native/qualified support")
for implementation in ("src/cuda/executor.cpp", "src/cuda/v2_executor.cpp",
                       "src/cuda/native.cpp", "research/x10.17-relay/cuda/swap_sm86.relay.cu"):
    implementation_text = text(implementation)
    check("classify_cuda_status" in implementation_text and
          "cuda_status_guidance" in implementation_text,
          f"{implementation} bypasses shared CUDA status classification")
native = text("src/cuda/native.cpp")
check("optional_driver_symbol" in native and "cuDeviceGetUuid_v2" in native and
      "checked(cuDeviceGetPCIBusId" not in native and
      "checked(cuDeviceGetUuid" not in native,
      "optional identity symbols remain hard-linked in the native driver")
check("primary_gpu" in hardware and "gpu.index == 0" in hardware,
      "shared discovery does not identify fixed ordinal 0")
check("cuMemAlloc" not in hardware and "cuMemFree" not in hardware and
      "cuCtxCreate" not in hardware,
      "control-path probe must not allocate GPU memory or create contexts")
for name, source in (("linux", linux), ("windows", windows)):
    check("TST_CONSTELLATION_DEVICES" in source,
          f"{name} launcher does not forward resolved Constellation device selection")
    check("device.gpu->uuid" in source and "device.compact" in source,
          f"{name} launcher does not forward stable per-device layout identity")
check("finalize_windows_package" in package and "tst-cli.exe" in package,
      "Windows package manifest coverage not routed through finalizer")
for name, package_source in (("windows", package),
                             ("linux", text("research/x10.17-relay/cuda/ship_package_linux.py"))):
    check("13000" in package_source and "13050" in package_source and
          "physical" in package_source.lower(),
          f"{name} package manifest/docs lost driver compatibility contract")

contract = text("include/tst/cli_contract.hpp")
check("--advanced-thermal-run-fallback" in contract,
      "explicit large-download fallback flag missing from CLI contract")
check("--guardian-memory-junction-c" in contract,
      "Guardian VRAM junction option missing from launcher CLI contract")
installer = text("src/cli/aurel_installer.cpp")
for fingerprint in ("EB693B3035CD5710E231E123A4B469963BF863CC",
                    "02182E60104FCDC26EAE1B8597A5D4CB8793F200"):
    check(fingerprint in installer, f"pinned NVIDIA signing fingerprint missing: {fingerprint}")
check("https://developer.download.nvidia.com/compute/cuda/repos/" in installer and
      "https://download.nvidia.com/XFree86/" in installer,
      "official NVIDIA distribution endpoints missing from installer")
check("dpkg -i" not in installer and "apt-get" not in installer and "pkexec" not in installer and
      "sudo" not in installer,
      "installer must never invoke system package installation or elevation")
check('"--disable"' in installer and '"--location"' not in installer and
      '"--max-filesize"' not in installer and '"--max-redirs", "0"' in installer,
      "curl isolation/bounded-transfer arguments missing")
check("kill(-pid" in installer and "O_NOFOLLOW" in installer and "flock(" in installer,
      "bounded process cleanup, secure file opens or cache/install locking missing")

print(f"PASS: {checks} static launcher source and Windows library-loading contract assertions")
