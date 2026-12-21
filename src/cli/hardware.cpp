// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "hardware.hpp"
#include "tst/coin_registry.hpp"
#include "tst/memory_admission.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <type_traits>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#ifndef LOAD_LIBRARY_SEARCH_SYSTEM32
#define LOAD_LIBRARY_SEARCH_SYSTEM32 0x00000800
#endif
#else
#include <dlfcn.h>
#endif

namespace tst::hardware {
namespace {
using CUresult = int;
using CUdevice = int;
constexpr CUresult cuda_success = 0;
constexpr std::uint64_t max_plausible_vram_bytes = 1ULL << 54;

#ifdef _WIN32
#define TST_CUDA_CALL WINAPI
#else
#define TST_CUDA_CALL
#endif

struct UuidBytes { unsigned char bytes[16]{}; };

struct DriverApi {
#ifdef _WIN32
    HMODULE handle = nullptr;
#else
    void* handle = nullptr;
#endif
    using Init = CUresult (TST_CUDA_CALL *)(unsigned);
    using DeviceGetCount = CUresult (TST_CUDA_CALL *)(int*);
    using DeviceGet = CUresult (TST_CUDA_CALL *)(CUdevice*, int);
    using DeviceGetName = CUresult (TST_CUDA_CALL *)(char*, int, CUdevice);
    using DeviceGetAttribute = CUresult (TST_CUDA_CALL *)(int*, int, CUdevice);
    using DriverGetVersion = CUresult (TST_CUDA_CALL *)(int*);
    using DeviceTotalMem = CUresult (TST_CUDA_CALL *)(std::size_t*, CUdevice);
    using MemGetInfo = CUresult (TST_CUDA_CALL *)(std::size_t*, std::size_t*);
    using PrimaryCtxRetain = CUresult (TST_CUDA_CALL *)(void**, CUdevice);
    using CtxSetCurrent = CUresult (TST_CUDA_CALL *)(void*);
    using CtxGetCurrent = CUresult (TST_CUDA_CALL *)(void**);
    using PrimaryCtxRelease = CUresult (TST_CUDA_CALL *)(CUdevice);
    using GetErrorString = CUresult (TST_CUDA_CALL *)(CUresult, const char**);
    using DeviceGetPCIBusId = CUresult (TST_CUDA_CALL *)(char*, int, CUdevice);
    using DeviceGetUuid = CUresult (TST_CUDA_CALL *)(UuidBytes*, CUdevice);

    Init cuInit = nullptr;
    DeviceGetCount cuDeviceGetCount = nullptr;
    DeviceGet cuDeviceGet = nullptr;
    DeviceGetName cuDeviceGetName = nullptr;
    DeviceGetAttribute cuDeviceGetAttribute = nullptr;
    DriverGetVersion cuDriverGetVersion = nullptr;
    DeviceTotalMem cuDeviceTotalMem = nullptr;
    MemGetInfo cuMemGetInfo = nullptr;
    PrimaryCtxRetain cuDevicePrimaryCtxRetain = nullptr;
    CtxSetCurrent cuCtxSetCurrent = nullptr;
    CtxGetCurrent cuCtxGetCurrent = nullptr;
    PrimaryCtxRelease cuDevicePrimaryCtxRelease = nullptr;
    GetErrorString cuGetErrorString = nullptr;
    DeviceGetPCIBusId cuDeviceGetPCIBusId = nullptr;
    DeviceGetUuid cuDeviceGetUuid = nullptr;

    ~DriverApi() {
        if (!handle) return;
#ifdef _WIN32
        FreeLibrary(handle);
#else
        dlclose(handle);
#endif
    }
};

template <class Fn>
Fn symbol(DriverApi& api, const char* name) {
#ifdef _WIN32
    return reinterpret_cast<Fn>(GetProcAddress(api.handle, name));
#else
    return reinterpret_cast<Fn>(dlsym(api.handle, name));
#endif
}

std::string cuda_error_text(DriverApi& api, CUresult result) {
    std::string text = "CUDA error " + std::to_string(result);
    if (api.cuGetErrorString) {
        const char* message = nullptr;
        if (api.cuGetErrorString(result, &message) == cuda_success && message && *message) {
            text += " (";
            text += message;
            text += ")";
        }
    }
    return text;
}

bool load(DriverApi& api, Probe& result) {
#ifdef _WIN32
    result.library = "nvcuda.dll";
#ifdef TST_ALLOW_SYNTHETIC_CUDA_DRIVER
    const char* requested = std::getenv("TST_CUDA_DRIVER_LIB");
    if (requested && *requested) {
        const int size = MultiByteToWideChar(CP_UTF8, 0, requested, -1, nullptr, 0);
        if (size <= 0) {
            result.status = ProbeStatus::driver_unavailable;
            result.detail = "synthetic CUDA driver path is not valid UTF-8";
            return false;
        }
        std::wstring wide(static_cast<std::size_t>(size), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, requested, -1, wide.data(), size);
        if (!wide.empty() && wide.back() == L'\0') wide.pop_back();
        result.library = requested;
        api.handle = LoadLibraryExW(wide.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR);
        if (!api.handle) {
            result.status = ProbeStatus::driver_unavailable;
            result.detail = "synthetic CUDA driver library (" + result.library +
                ") is not available";
            return false;
        }
    } else {
        api.handle = LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    }
#else
    api.handle = LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
#endif
#else
    const char* requested = std::getenv("TST_CUDA_DRIVER_LIB");
    result.library = requested && *requested ? requested : "libcuda.so.1";
    api.handle = dlopen(result.library.c_str(), RTLD_LAZY | RTLD_LOCAL);
#endif
    if (!api.handle) {
        result.status = ProbeStatus::driver_unavailable;
        result.detail = "NVIDIA CUDA driver library (" + result.library +
            ") is not available. Install an official NVIDIA R580+ driver with CUDA 13.x driver API "
            "support (API 13000 or newer). A CUDA toolkit is not required.";
        return false;
    }
    api.cuGetErrorString = symbol<DriverApi::GetErrorString>(api, "cuGetErrorString");
    const auto require = [&](auto& target, const char* name) -> bool {
        target = symbol<std::remove_reference_t<decltype(target)>>(api, name);
        if (target) return true;
        result.status = ProbeStatus::unsupported_driver;
        result.detail = "NVIDIA CUDA driver library (" + result.library +
            ") is missing required symbol " + name +
            "; update or reinstall an official NVIDIA R580+ driver with CUDA 13.x driver API "
            "support. A CUDA toolkit is not required.";
        return false;
    };
    if (!require(api.cuInit, "cuInit") ||
        !require(api.cuDeviceGetCount, "cuDeviceGetCount") ||
        !require(api.cuDeviceGet, "cuDeviceGet") ||
        !require(api.cuDeviceGetName, "cuDeviceGetName") ||
        !require(api.cuDeviceGetAttribute, "cuDeviceGetAttribute") ||
        !require(api.cuDriverGetVersion, "cuDriverGetVersion") ||
        !require(api.cuDeviceTotalMem, "cuDeviceTotalMem_v2") ||
        !require(api.cuMemGetInfo, "cuMemGetInfo_v2") ||
        !require(api.cuDevicePrimaryCtxRetain, "cuDevicePrimaryCtxRetain") ||
        !require(api.cuCtxGetCurrent, "cuCtxGetCurrent") ||
        !require(api.cuCtxSetCurrent, "cuCtxSetCurrent")) return false;
    api.cuDevicePrimaryCtxRelease = symbol<DriverApi::PrimaryCtxRelease>(api, "cuDevicePrimaryCtxRelease_v2");
    if (!api.cuDevicePrimaryCtxRelease)
        api.cuDevicePrimaryCtxRelease = symbol<DriverApi::PrimaryCtxRelease>(api, "cuDevicePrimaryCtxRelease");
    if (!api.cuDevicePrimaryCtxRelease) {
        result.status = ProbeStatus::unsupported_driver;
        result.detail = "NVIDIA CUDA driver library (" + result.library +
            ") is missing required symbol cuDevicePrimaryCtxRelease_v2/cuDevicePrimaryCtxRelease; "
            "update or reinstall an official NVIDIA R580+ driver with CUDA 13.x driver API support.";
        return false;
    }
    // Identity queries are optional metadata; safe single-GPU mining and
    // diagnostics must not fail solely because PCI/UUID are unavailable.
    api.cuDeviceGetPCIBusId = symbol<DriverApi::DeviceGetPCIBusId>(api, "cuDeviceGetPCIBusId");
    api.cuDeviceGetUuid = symbol<DriverApi::DeviceGetUuid>(api, "cuDeviceGetUuid");
    if (!api.cuDeviceGetPCIBusId) {
        result.partial = true;
        result.warnings.push_back("driver API cuDeviceGetPCIBusId is unavailable; PCI identity is unknown");
    }
    if (!api.cuDeviceGetUuid) {
        result.partial = true;
        result.warnings.push_back("driver API cuDeviceGetUuid is unavailable; stable GPU UUID is unknown");
    }
    return true;
}

std::string uuid_text(const UuidBytes& value) {
    char buffer[48]{};
    std::snprintf(buffer, sizeof(buffer),
        "GPU-%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        value.bytes[0], value.bytes[1], value.bytes[2], value.bytes[3],
        value.bytes[4], value.bytes[5], value.bytes[6], value.bytes[7],
        value.bytes[8], value.bytes[9], value.bytes[10], value.bytes[11],
        value.bytes[12], value.bytes[13], value.bytes[14], value.bytes[15]);
    return buffer;
}
} // namespace

Probe probe() {
    Probe result;
    DriverApi api;
    if (!load(api, result)) return result;

    const auto init = api.cuInit(0);
    if (init != cuda_success) {
        result.status = ProbeStatus::driver_init_failed;
        result.detail = "driver initialization failed: " + cuda_error_text(api, init) +
            "; verify the official NVIDIA R580+ driver installation, kernel module and GPU visibility";
        return result;
    }

    int api_version = 0;
    const auto version_result = api.cuDriverGetVersion(&api_version);
    if (version_result == cuda_success && api_version > 0 && driver_api_version_valid(api_version)) {
        result.api_version_measured = true;
        result.driver_api_version = api_version;
    } else if (version_result == cuda_success) {
        result.api_version_inconsistent = true;
        result.driver_api_version = api_version;
        result.partial = true;
        result.warnings.push_back("driver API version query returned an inconsistent value (API " +
            std::to_string(api_version) + "); expected encoding major*1000+minor*10");
    } else {
        result.partial = true;
        result.warnings.push_back("driver API version query failed: " +
            cuda_error_text(api, version_result));
    }

    int count = 0;
    const auto counted = api.cuDeviceGetCount(&count);
    if (counted != cuda_success || count < 0) {
        result.status = ProbeStatus::device_query_failed;
        result.detail = counted != cuda_success
            ? "driver device count query failed: " + cuda_error_text(api, counted) +
                "; verify GPU visibility and driver state"
            : "driver did not report a valid device count";
        return result;
    }

    result.driver_available = true;
    result.status = ProbeStatus::ready;
    for (int index = 0; index < count; ++index) {
        CUdevice device = 0;
        const auto selected = api.cuDeviceGet(&device, index);
        if (selected != cuda_success) {
            result.partial = true;
            result.warnings.push_back("GPU " + std::to_string(index) +
                " selection failed: " + cuda_error_text(api, selected));
            continue;
        }
        Gpu gpu;
        gpu.index = index;
        char name[256]{};
        if (api.cuDeviceGetName(name, static_cast<int>(sizeof(name)), device) == cuda_success && name[0]) {
            name[sizeof(name) - 1] = '\0';
            gpu.name = name;
        } else {
            result.partial = true;
            gpu.warnings.push_back("GPU name could not be queried");
        }
        const auto attribute = [&](int key, int& out, const char* label) {
            const auto code = api.cuDeviceGetAttribute(&out, key, device);
            if (code != cuda_success) {
                result.partial = true;
                gpu.warnings.push_back(std::string("GPU ") + label + " query failed: " +
                    cuda_error_text(api, code));
                out = 0;
            }
        };
        attribute(75, gpu.compute_major, "compute capability major");
        attribute(76, gpu.compute_minor, "compute capability minor");
        attribute(16, gpu.multiprocessors, "multiprocessor count");

        std::size_t total = 0;
        const auto total_result = api.cuDeviceTotalMem(&total, device);
        if (total_result == cuda_success && total > 0 &&
            static_cast<std::uint64_t>(total) <= max_plausible_vram_bytes) {
            gpu.total_memory_measured = true;
            gpu.total_memory_bytes = total;
        } else {
            result.partial = true;
            gpu.warnings.push_back(total_result != cuda_success
                ? "GPU total VRAM query failed: " + cuda_error_text(api, total_result)
                : "driver returned an invalid total VRAM value");
        }

        if (api.cuDeviceGetPCIBusId) {
            char pci[32]{};
            if (api.cuDeviceGetPCIBusId(pci, static_cast<int>(sizeof(pci)), device) == cuda_success) {
                pci[sizeof(pci) - 1] = '\0';
                gpu.pci = pci;
            } else {
                result.partial = true;
                gpu.warnings.push_back("GPU PCI address query failed");
            }
        }
        if (api.cuDeviceGetUuid) {
            UuidBytes uuid{};
            if (api.cuDeviceGetUuid(&uuid, device) == cuda_success)
                gpu.uuid = uuid_text(uuid);
            else {
                result.partial = true;
                gpu.warnings.push_back("GPU UUID query failed");
            }
        }

        void* context = nullptr;
        const auto retained = api.cuDevicePrimaryCtxRetain(&context, device);
        if (retained != cuda_success) {
            result.partial = true;
            gpu.warnings.push_back("GPU free VRAM query failed: " + cuda_error_text(api, retained));
        } else {
            void* previous = nullptr;
            bool have_previous = false;
            if (api.cuCtxGetCurrent &&
                api.cuCtxGetCurrent(&previous) == cuda_success) have_previous = true;
            const auto activated = api.cuCtxSetCurrent(context);
            std::size_t free_bytes = 0, context_total = 0;
            CUresult queried = activated;
            if (activated == cuda_success) {
                queried = api.cuMemGetInfo(&free_bytes, &context_total);
            }
            const auto restored = api.cuCtxSetCurrent(have_previous ? previous : nullptr);
            const auto released = api.cuDevicePrimaryCtxRelease(device);
            if (activated != cuda_success) {
                result.partial = true;
                gpu.warnings.push_back("GPU free VRAM query failed: " +
                    cuda_error_text(api, activated));
            } else if (queried != cuda_success) {
                result.partial = true;
                gpu.warnings.push_back("GPU free VRAM query failed: " +
                    cuda_error_text(api, queried));
            } else if (restored != cuda_success) {
                result.partial = true;
                gpu.warnings.push_back("GPU context restore failed: " +
                    cuda_error_text(api, restored));
            } else if (released != cuda_success) {
                result.partial = true;
                gpu.warnings.push_back("GPU context release failed: " +
                    cuda_error_text(api, released));
            } else {
                const bool total_consistent = context_total > 0 &&
                    context_total <= max_plausible_vram_bytes &&
                    free_bytes <= context_total &&
                    (!gpu.total_memory_measured || free_bytes <= gpu.total_memory_bytes);
                if (!total_consistent) {
                    result.partial = true;
                    gpu.warnings.push_back(
                        "GPU free VRAM query returned inconsistent free/total values");
                } else {
                    gpu.free_memory_measured = true;
                    gpu.free_memory_bytes = free_bytes;
                }
            }
            if (!gpu.warnings.empty()) result.partial = true;
        }
        result.gpus.push_back(std::move(gpu));
    }
    if (result.gpus.empty()) {
        result.detail = result.partial
            ? "driver ready; device enumeration failed or returned no usable data"
            : "driver ready; no NVIDIA devices detected";
    } else {
        result.detail = result.partial
            ? "official driver ready; partial device data"
            : "official driver ready (CUDA 13.x R580+ capability contract)";
    }
    return result;
}

const Gpu* primary_gpu(const Probe& probe) noexcept {
    for (const auto& gpu : probe.gpus)
        if (gpu.index == 0) return &gpu;
    return nullptr;
}

std::string short_gpu_name(std::string_view name) {
    for (const std::string_view prefix : {"NVIDIA GeForce ", "NVIDIA ", "GeForce "})
        if (name.starts_with(prefix)) { name.remove_prefix(prefix.size()); break; }
    return name.empty() ? "NVIDIA GPU" : std::string(name);
}

std::string architecture_name(int major, int minor) {
    if (major == 0 && minor == 0) return "unknown";
    std::ostringstream out;
    out << "sm_" << major << minor;
    std::string family;
    if (major == 8 && (minor == 0 || minor == 6 || minor == 7)) family = "Ampere";
    else if (major == 8 && minor == 9) family = "Ada";
    else if (major == 9 && minor == 0) family = "Hopper";
    else if (major == 10 || major == 12) family = "Blackwell";
    if (!family.empty()) out << " (" << family << ")";
    return out.str();
}

std::string describe_mib(std::uint64_t bytes) {
    if (!bytes) return "unknown";
    return std::to_string(bytes >> 20) + " MiB";
}

std::string describe_optional_mib(bool measured, std::uint64_t bytes) {
    if (!measured) return "unknown (not measured)";
    return std::to_string(bytes >> 20) + " MiB";
}

std::string probe_status_text(ProbeStatus status) {
    switch (status) {
    case ProbeStatus::driver_unavailable:
        return "driver unavailable (library missing or could not be loaded)";
    case ProbeStatus::unsupported_driver:
        return "driver library unsupported (required symbol missing)";
    case ProbeStatus::driver_init_failed:
        return "driver initialization failed";
    case ProbeStatus::device_query_failed:
        return "device query failed";
    case ProbeStatus::ready:
        return "driver ready and device query succeeded";
    }
    return "unknown";
}

bool driver_api_version_valid(int raw_version) noexcept {
    return raw_version >= 1000 && raw_version % 10 == 0;
}

std::string driver_api_version_name(int raw_version) {
    if (raw_version <= 0) return "unknown (not measured)";
    if (!driver_api_version_valid(raw_version))
        return "inconsistent (reported API " + std::to_string(raw_version) + ")";
    const auto major = raw_version / 1000;
    const auto minor = (raw_version % 1000) / 10;
    return "CUDA " + std::to_string(major) + "." + std::to_string(minor) +
        " (API " + std::to_string(raw_version) + ")";
}

std::string driver_api_version_text(const Probe& probe) {
    if (probe.api_version_inconsistent)
        return "inconsistent (reported API " + std::to_string(probe.driver_api_version) + ")";
    if (!probe.api_version_measured) return "unknown (not measured)";
    return driver_api_version_name(probe.driver_api_version);
}

bool driver_api_version_supported(const Probe& probe) noexcept {
    return !probe.api_version_inconsistent &&
        probe.api_version_measured &&
        driver_api_version_valid(probe.driver_api_version) &&
        probe.driver_api_version >= minimum_driver_api_version;
}

bool driver_api_version_release_baseline(const Probe& probe) noexcept {
    return !probe.api_version_inconsistent &&
        probe.api_version_measured &&
        driver_api_version_valid(probe.driver_api_version) &&
        probe.driver_api_version == release_qualified_driver_api_version;
}

std::string driver_api_compatibility_text(const Probe& probe) {
    if (probe.api_version_inconsistent)
        return "unsupported (driver API version reporting is inconsistent: " +
            driver_api_version_text(probe) + "; expected encoding major*1000+minor*10; "
            "requires an official NVIDIA R580+ driver with CUDA 13.x driver API, 13000 or newer)";
    if (!probe.api_version_measured)
        return "unsupported (driver API version not measured; requires an official NVIDIA R580+ "
            "driver with CUDA 13.x driver API, 13000 or newer)";
    if (!driver_api_version_valid(probe.driver_api_version))
        return "unsupported (driver API version reporting is inconsistent; expected encoding "
            "major*1000+minor*10; requires an official NVIDIA R580+ driver with CUDA 13.x "
            "driver API, 13000 or newer)";
    if (probe.driver_api_version < minimum_driver_api_version)
        return "unsupported (" + driver_api_version_name(probe.driver_api_version) +
            "; requires an official NVIDIA R580+ driver with CUDA 13.x driver API, 13000 or newer; "
            "pre-R580 drivers are not supported)";
    return "compatible (" + driver_api_version_name(probe.driver_api_version) +
        "; CUDA 13.x R580+ minor-version compatibility; not a physical qualification claim)";
}

std::string driver_api_qualification_text(const Probe& probe) {
    if (probe.api_version_inconsistent || !probe.api_version_measured ||
        !driver_api_version_valid(probe.driver_api_version))
        return "unknown (physical qualification not determined; driver API unavailable or inconsistent)";
    if (!driver_api_version_supported(probe)) return "not applicable (driver unsupported)";
    if (driver_api_version_release_baseline(probe))
        return "pending (CUDA 13.5 / API 13050 is the release API baseline only; compatible but "
            "not physically qualified until a receipted GPU/OS/driver-release pairing is verified)";
    if (probe.driver_api_version < release_qualified_driver_api_version)
        return "pending (compatibility-only; compatible but not physically qualified; older CUDA 13.x "
            "driver pairing requires a receipted physical qualification)";
    return "pending (compatibility-only; compatible but not physically qualified; newer than the "
        "release API baseline requires a receipted physical qualification)";
}

namespace {
bool established_reference_gpu(const Gpu& gpu) noexcept {
    if (gpu.compute_major != 8 || gpu.compute_minor != 6) return false;
    if (!gpu.total_memory_measured) return false;
    constexpr std::uint64_t twelve_gib = 12ULL << 30;
    constexpr std::uint64_t tolerance = 256ULL << 20;
    if (gpu.total_memory_bytes < twelve_gib - tolerance ||
        gpu.total_memory_bytes > twelve_gib + tolerance) return false;
    return short_gpu_name(gpu.name) == "RTX 3080";
}

bool established_qualification_pairing(const Probe& probe, const Gpu& gpu) noexcept {
    return driver_api_version_release_baseline(probe) && established_reference_gpu(gpu);
}
} // namespace

std::string physical_qualification_text(const Probe& probe, int major, int minor) {
    const auto architecture = classify_architecture(major, minor);
    if (architecture == ArchitectureCompatibility::unknown)
        return "unknown (compute capability not measured)";
    if (architecture == ArchitectureCompatibility::unsupported)
        return "not applicable (device unsupported)";
    if (!driver_api_version_supported(probe))
        return "not applicable (driver unsupported)";
    if (architecture == ArchitectureCompatibility::ptx_fallback)
        return "unqualified (PTX fallback is not physically qualified)";
    return driver_api_qualification_text(probe);
}

std::string physical_qualification_text(const Probe& probe, const Gpu& gpu) {
    const auto architecture = classify_architecture(gpu.compute_major, gpu.compute_minor);
    if (architecture == ArchitectureCompatibility::unknown)
        return "unknown (compute capability not measured)";
    if (architecture == ArchitectureCompatibility::unsupported)
        return "not applicable (device unsupported)";
    if (!driver_api_version_supported(probe))
        return "not applicable (driver unsupported)";
    if (architecture == ArchitectureCompatibility::ptx_fallback)
        return "unqualified (PTX fallback is not physically qualified)";
    if (established_qualification_pairing(probe, gpu))
        return "physically qualified (established RTX 3080 12 GB release qualification evidence; receipted GPU/OS/driver pairing)";
    return driver_api_qualification_text(probe);
}

bool engine_compiled_for_arch(int major, int minor) {
    return (major == 8 && (minor == 6 || minor == 9)) || (major == 12 && minor == 0);
}

ArchitectureCompatibility classify_architecture(int major, int minor) noexcept {
    if (major == 0 && minor == 0) return ArchitectureCompatibility::unknown;
    if (major < 8 || (major == 8 && minor < 6))
        return ArchitectureCompatibility::unsupported;
    if (engine_compiled_for_arch(major, minor))
        return ArchitectureCompatibility::native_compiled;
    return ArchitectureCompatibility::ptx_fallback;
}

bool architecture_driver_compatible(const Probe& probe, int major, int minor) noexcept {
    if (!driver_api_version_supported(probe)) return false;
    switch (classify_architecture(major, minor)) {
    case ArchitectureCompatibility::native_compiled: return true;
    case ArchitectureCompatibility::ptx_fallback:
        return probe.driver_api_version >= minimum_ptx_jit_driver_api_version;
    case ArchitectureCompatibility::unknown:
    case ArchitectureCompatibility::unsupported: return false;
    }
    return false;
}

std::string architecture_driver_compatibility_text(const Probe& probe, int major, int minor) {
    const auto architecture = classify_architecture(major, minor);
    if (architecture == ArchitectureCompatibility::unknown)
        return "unsupported (compute capability not measured)";
    if (architecture == ArchitectureCompatibility::unsupported)
        return "unsupported (" + architecture_name(major, minor) +
            " is below the minimum supported compute capability 8.6)";
    if (probe.api_version_inconsistent)
        return "unsupported (driver API version reporting is inconsistent: " +
            driver_api_version_text(probe) + "; requires an official NVIDIA R580+ driver "
            "with CUDA 13.x driver API)";
    if (!probe.api_version_measured)
        return "unsupported (driver API version not measured; requires an official NVIDIA R580+ "
            "driver with CUDA 13.x driver API)";
    if (!driver_api_version_supported(probe))
        return "unsupported (" + driver_api_version_text(probe) +
            "; requires an official NVIDIA R580+ driver with CUDA 13.x driver API, 13000 or newer)";
    if (architecture == ArchitectureCompatibility::native_compiled) {
        const auto image = (major == 8 && minor == 6) ? "sm_86" :
            (major == 8 && minor == 9) ? "sm_89" : "sm_120";
        return std::string("compatible (native compiled ") + image + " cubin; " +
            driver_api_version_name(probe.driver_api_version) + "; " +
            (driver_api_version_release_baseline(probe)
                ? "release API baseline; physical qualification pending)"
                : "compatibility-only driver pairing; not physically qualified)");
    }
    if (probe.driver_api_version < minimum_ptx_jit_driver_api_version) {
        return "unsupported (" + architecture_name(major, minor) +
            " has no native compiled cubin; PTX JIT requires CUDA 13.5 / API 13050 or newer; "
            "installed " + driver_api_version_name(probe.driver_api_version) + ")";
    }
    return "compatible via PTX JIT only (" + architecture_name(major, minor) +
        " has no native compiled cubin; PTX fallback is unqualified; requires driver API 13050+)";
}

std::string architecture_driver_compatibility_text(const Probe& probe, const Gpu& gpu) {
    auto text = architecture_driver_compatibility_text(probe, gpu.compute_major, gpu.compute_minor);
    if (established_qualification_pairing(probe, gpu)) {
        constexpr std::string_view pending = "release API baseline; physical qualification pending)";
        constexpr std::string_view qualified = "release API baseline; established RTX 3080 12 GB qualification)";
        if (text.ends_with(pending))
            text.replace(text.size() - pending.size(), pending.size(), qualified);
    }
    return text;
}

std::string kernel_image_text([[maybe_unused]] const Probe& probe, int major, int minor) {
    switch (classify_architecture(major, minor)) {
    case ArchitectureCompatibility::unknown:
        return "Unknown (compute capability not measured)";
    case ArchitectureCompatibility::unsupported:
        return "Unsupported (" + architecture_name(major, minor) + ")";
    case ArchitectureCompatibility::native_compiled:
        if (major == 8 && minor == 6) return "Native sm_86";
        if (major == 8 && minor == 9) return "Native sm_89";
        return "Native sm_120";
    case ArchitectureCompatibility::ptx_fallback:
        return "PTX fallback (" + architecture_name(major, minor) +
            "; no native cubin)";
    }
    return "Unknown";
}

LaunchCompatibility evaluate_launch_compatibility(const Probe& probe, const Gpu& gpu) {
    LaunchCompatibility out;
    out.kernel = kernel_image_text(probe, gpu.compute_major, gpu.compute_minor);
    out.status = "Blocked";
    if (!probe.driver_available || probe.status != ProbeStatus::ready) {
        out.detail = probe.detail.empty() ? probe_status_text(probe.status) : probe.detail;
        switch (probe.status) {
        case ProbeStatus::driver_unavailable:
            out.action = "Install an official NVIDIA R580+ driver with CUDA 13.x driver API support (API 13000+); a CUDA toolkit is not required.";
            break;
        case ProbeStatus::unsupported_driver:
            out.action = "Update or reinstall an official NVIDIA R580+ driver with CUDA 13.x driver API support.";
            break;
        case ProbeStatus::driver_init_failed:
            out.action = "Verify the official NVIDIA driver installation, kernel module and GPU visibility, then retry.";
            break;
        case ProbeStatus::device_query_failed:
            out.action = "Verify GPU visibility and driver state, then retry.";
            break;
        case ProbeStatus::ready:
            out.action = "Re-probe the driver and retry.";
            break;
        }
        return out;
    }
    if (probe.api_version_inconsistent) {
        out.detail = "CUDA driver API version reporting is inconsistent (" +
            driver_api_version_text(probe) + "); expected encoding major*1000+minor*10";
        out.action = "Install or update an official NVIDIA R580+ driver with CUDA 13.x driver API support";
        return out;
    }
    if (!probe.api_version_measured) {
        out.detail = "CUDA driver API version could not be measured";
        out.action = "Install or update an official NVIDIA R580+ driver with CUDA 13.x driver API support";
        return out;
    }
    if (!driver_api_version_supported(probe)) {
        out.detail = "unsupported CUDA driver: " + driver_api_compatibility_text(probe);
        out.action = "Install or update an official NVIDIA R580+ driver with CUDA 13.x driver API support";
        return out;
    }
    const auto architecture = classify_architecture(gpu.compute_major, gpu.compute_minor);
    if (architecture == ArchitectureCompatibility::unknown) {
        out.detail = "GPU " + std::to_string(gpu.index) + " compute capability could not be measured";
        out.action = "Verify GPU 0 visibility and driver device queries";
        return out;
    }
    if (architecture == ArchitectureCompatibility::unsupported) {
        out.detail = "GPU " + std::to_string(gpu.index) + " " +
            architecture_name(gpu.compute_major, gpu.compute_minor) +
            " is not supported: " +
            engine_compatibility_text(gpu.compute_major, gpu.compute_minor);
        out.action = "Use a supported NVIDIA GPU with compute capability >= 8.6";
        return out;
    }
    if (!architecture_driver_compatible(probe, gpu.compute_major, gpu.compute_minor)) {
        out.detail = "GPU " + std::to_string(gpu.index) + " " +
            architecture_name(gpu.compute_major, gpu.compute_minor) +
            " cannot execute with this driver: " +
            architecture_driver_compatibility_text(probe, gpu);
        out.action = "Use a native compiled package (sm_86/sm_89/sm_120) or install/update an official NVIDIA driver with API 13050+ for PTX fallback";
        return out;
    }
    out.compatible = true;
    out.status = "Eligible";
    out.detail = architecture_driver_compatibility_text(probe, gpu);
    return out;
}

std::string launch_admission_error(const Probe& probe, const Gpu& gpu) {
    if (!probe.driver_available || probe.status != ProbeStatus::ready)
        return probe.detail.empty() ? probe_status_text(probe.status) : probe.detail;
    const auto compatibility = evaluate_launch_compatibility(probe, gpu);
    if (compatibility.compatible) return {};
    std::string error = compatibility.detail;
    if (!compatibility.action.empty()) error += "; " + compatibility.action;
    return error;
}

std::string engine_compatibility_text(int major, int minor) {
    switch (classify_architecture(major, minor)) {
    case ArchitectureCompatibility::unknown:
        return "SCH1-64K: unknown (compute capability not measured)";
    case ArchitectureCompatibility::unsupported:
        return "SCH1-64K: not compiled for " + architecture_name(major, minor) +
            " (requires compute capability >= 8.6; release images target sm_86, sm_89, sm_120)";
    case ArchitectureCompatibility::native_compiled:
        if (major == 8 && minor == 6)
            return "SCH1-64K: native compiled sm_86 image; detection is not physical qualification";
        if (major == 8 && minor == 9)
            return "SCH1-64K: native compiled sm_89 image; physical qualification pending";
        return "SCH1-64K: native compiled sm_120 image; physical qualification pending";
    case ArchitectureCompatibility::ptx_fallback:
        return "SCH1-64K: PTX fallback only (compute_86/compute_120 images; no native image for " +
            architecture_name(major, minor) + "); unqualified";
    }
    return "SCH1-64K: unknown (compute capability not measured)";
}

namespace {
std::optional<memory::Mib> safe_cap(std::optional<memory::Mib> cap) {
    if (cap) return cap;
    try { return vram_cap_mib(); } catch (const std::invalid_argument&) { return {}; }
}
} // namespace

std::optional<memory::Mib> vram_cap_mib() {
#ifdef _WIN32
    std::array<wchar_t, 64> buffer{};
    SetLastError(0);
    const auto length = GetEnvironmentVariableW(L"TST_VRAM_CAP_MIB", buffer.data(),
                                                static_cast<DWORD>(buffer.size()));
    if (!length && GetLastError() == ERROR_ENVVAR_NOT_FOUND) return {};
    if (length >= buffer.size()) throw std::invalid_argument("TST_VRAM_CAP_MIB is outside the supported range");
    std::string text(length, '\0');
    for (DWORD i = 0; i < length; ++i) {
        if (buffer[i] < L'0' || buffer[i] > L'9')
            throw std::invalid_argument("TST_VRAM_CAP_MIB must be a positive MiB count");
        text[i] = static_cast<char>('0' + (buffer[i] - L'0'));
    }
    return memory::parse_cap_mib(text);
#else
    const char* value = std::getenv("TST_VRAM_CAP_MIB");
    if (!value) return {};
    return memory::parse_cap_mib(value);
#endif
}

memory::MemoryBudget budget_for(const Gpu& gpu, const Algo::MemoryPlan& plan,
                                std::optional<memory::Mib> cap) {
    return memory::from_bytes(
        gpu.total_memory_measured ? gpu.total_memory_bytes : 0,
        gpu.free_memory_measured ? std::optional<std::uint64_t>(gpu.free_memory_bytes) : std::nullopt,
        plan, cap);
}

memory::MemoryBudget admission_budget(const Gpu& gpu, const Algo::MemoryPlan& plan) {
    try {
        return budget_for(gpu, plan, vram_cap_mib());
    } catch (const std::invalid_argument&) {
        return budget_for(gpu, plan);
    }
}

std::string memory_budget_text(const Gpu& gpu, const Algo::MemoryPlan& plan,
                               std::optional<memory::Mib> cap) {
    const auto effective_cap = safe_cap(cap);
    const auto budget = budget_for(gpu, plan, effective_cap);
    std::string out = "total " + describe_optional_mib(gpu.total_memory_measured, gpu.total_memory_bytes) +
        " · free " + describe_optional_mib(gpu.free_memory_measured, gpu.free_memory_bytes) +
        " · reserved " + std::to_string(plan.reserve_mib) + " MiB · usable " +
        (budget.usable_mib ? std::to_string(*budget.usable_mib) + " MiB" : std::string("unknown (not measured)"));
    if (effective_cap) out += " · operator cap " + std::to_string(*effective_cap) + " MiB";
    return out;
}

std::string layout_eligibility_text(const Gpu& gpu, const Algo::MemoryPlan& plan,
                                    std::optional<memory::Mib> cap) {
    const auto effective_cap = safe_cap(cap);
    const auto budget = budget_for(gpu, plan, effective_cap);
    if (budget.malformed)
        return "malformed memory budget (free exceeds total or invalid cap)";
    if (!budget.usable_mib)
        return "auto (free/usable VRAM not measured; launcher probes at start)";
    const auto decision = memory::admit(plan, memory::LayoutPreference::auto_select, budget);
    if (decision.admitted && decision.selected == memory::LayoutPreference::layout_12g)
        return "12g eligible (usable " + std::to_string(*budget.usable_mib) +
            " MiB >= 9216 MiB; 8g threshold 7168 MiB)";
    if (decision.admitted && decision.selected == memory::LayoutPreference::layout_8g)
        return "8g eligible (12g needs 9216 MiB usable; usable " +
            std::to_string(*budget.usable_mib) + " MiB)";
    return "insufficient usable VRAM (need " + std::to_string(plan.min_8g_usable_mib) +
        " MiB, have " + std::to_string(*budget.usable_mib) + " MiB)";
}

std::string memory_layout_recommendation(const Probe& probe) {
    const auto* gpu = primary_gpu(probe);
    if (!probe.driver_available || !gpu) return "auto";
    const auto& plan = default_coin.algo.memory;
    const auto budget = admission_budget(*gpu, plan);
    if (budget.malformed || !budget.usable_mib) return "auto";
    const auto decision = memory::admit(plan, memory::LayoutPreference::auto_select, budget);
    if (decision.admitted) return std::string(memory::layout_name(decision.selected));
    return "insufficient";
}

std::string render_device_list(const Probe& probe) {
    std::ostringstream out;
    out << "CUDA driver API: " << driver_api_version_text(probe);
    if (!probe.library.empty()) out << "  (" << probe.library << ")";
    out << "\nDriver status: " << probe_status_text(probe.status);
    out << "\nDriver API compatibility: " << driver_api_compatibility_text(probe);
    const auto* primary = primary_gpu(probe);
    out << "\nPhysical qualification: "
        << (primary ? physical_qualification_text(probe, *primary)
                    : driver_api_qualification_text(probe));
    out << "\nCUDA devices\n";
    if (probe.gpus.empty()) {
        out << "  No NVIDIA CUDA devices detected.\n";
    } else {
        const auto& plan = default_coin.algo.memory;
        const auto cap = [&]() -> std::optional<memory::Mib> {
            try { return vram_cap_mib(); } catch (const std::invalid_argument&) { return {}; }
        }();
        for (const auto& gpu : probe.gpus) {
            const auto compatibility = evaluate_launch_compatibility(probe, gpu);
            out << "  #" << gpu.index << "  "
                << (gpu.name.empty() ? "unknown GPU" : gpu.name) << "\n";
            out << "      " << architecture_name(gpu.compute_major, gpu.compute_minor)
                << "  compute " << gpu.compute_major << "." << gpu.compute_minor
                << "  multiprocessors " << gpu.multiprocessors << "\n";
            out << "      " << memory_budget_text(gpu, plan, cap) << "\n";
            out << "      engine compatibility: "
                << engine_compatibility_text(gpu.compute_major, gpu.compute_minor) << "\n";
            out << "      kernel: " << compatibility.kernel << "\n";
            out << "      compatibility: " << compatibility.status;
            if (!compatibility.detail.empty()) out << " (" << compatibility.detail << ")";
            out << "\n";
            out << "      driver compatibility: "
                << architecture_driver_compatibility_text(probe, gpu) << "\n";
            out << "      physical qualification: "
                << physical_qualification_text(probe, gpu) << "\n";
            out << "      memory layout eligibility: "
                << layout_eligibility_text(gpu, plan, cap) << "\n";
            if (!compatibility.compatible && !compatibility.action.empty())
                out << "      action: " << compatibility.action << "\n";
            if (!gpu.pci.empty()) out << "      pci " << gpu.pci << "\n";
            for (const auto& warning : gpu.warnings)
                out << "      warning: " << warning << "\n";
        }
    }
    for (const auto& warning : probe.warnings)
        out << "warning: " << warning << "\n";
    out << "CPU reference\n  Available  (no GPU required)\n";
    return out.str();
}

bool verify_worker_device_identity(std::string_view uuid, std::string_view pci, std::string& error) {
    error.clear();
    if (uuid.empty()) {
        error = "worker device UUID is empty";
        return false;
    }
    const auto detected = probe();
    if (!detected.driver_available || detected.status != ProbeStatus::ready) {
        error = detected.detail.empty() ? "NVIDIA CUDA driver is not ready" : detected.detail;
        return false;
    }
    if (detected.gpus.size() != 1) {
        error = "CUDA_VISIBLE_DEVICES isolation did not yield exactly one process-local GPU (visible=" +
            std::to_string(detected.gpus.size()) + ")";
        return false;
    }
    const auto* gpu = primary_gpu(detected);
    if (!gpu) {
        error = "process-local CUDA GPU 0 could not be established";
        return false;
    }
    if (gpu->uuid.empty() || gpu->pci.empty()) {
        error = "process-local GPU lacks stable UUID/PCI identity";
        return false;
    }
    if (gpu->uuid != uuid) {
        error = "process-local GPU 0 UUID " + gpu->uuid +
            " does not match assigned worker UUID " + std::string(uuid);
        return false;
    }
    if (!pci.empty() && gpu->pci != pci) {
        error = "process-local GPU 0 PCI " + gpu->pci +
            " does not match assigned worker PCI " + std::string(pci);
        return false;
    }
    return true;
}

} // namespace tst::hardware
