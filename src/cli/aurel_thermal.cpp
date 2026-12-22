// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "aurel_thermal.hpp"

#include "aurel_installer.hpp"
#include "nvapi_abi.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#ifndef LOAD_LIBRARY_SEARCH_SYSTEM32
#define LOAD_LIBRARY_SEARCH_SYSTEM32 0x00000800
#endif
#else
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <cerrno>
#include <dlfcn.h>
#include <link.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace tst::aurel {
namespace {
using namespace std::chrono_literals;
using nvapi::NvGpuArchInfo;
using nvapi::NvPhysicalGpuHandle;
using nvapi::NvU32;
using nvapi::Status;

constexpr double kMinPlausibleCelsius = -50.0;
constexpr double kMaxPlausibleCelsius = 150.0;
constexpr auto kInitialBackoff = std::chrono::milliseconds(30000);
constexpr auto kMaxBackoff = std::chrono::milliseconds(300000);
constexpr int kPersistentFailureThreshold = 3;

using QueryInterfaceFn = void* (*)(NvU32);
using InitializeFn = Status (*)();
using UnloadFn = Status (*)();
using EnumPhysicalGPUsFn = Status (*)(NvPhysicalGpuHandle*, NvU32*);
using GpuGetFullNameFn = Status (*)(NvPhysicalGpuHandle, char*);
using GpuGetBusIdFn = Status (*)(NvPhysicalGpuHandle, NvU32*);
using GpuGetBusSlotIdFn = Status (*)(NvPhysicalGpuHandle, NvU32*);
using GpuGetPciIdentifiersFn = Status (*)(NvPhysicalGpuHandle, NvU32*, NvU32*, NvU32*, NvU32*);
using GpuGetThermalSensorsFn = Status (*)(NvPhysicalGpuHandle, nvapi::NvThermalSensors*);
using GpuGetArchInfoFn = Status (*)(NvPhysicalGpuHandle, NvGpuArchInfo*);

template <class Fn>
Fn pointer_to_function(void* pointer) {
    Fn function{};
    static_assert(sizeof(function) == sizeof(pointer));
    std::memcpy(&function, &pointer, sizeof(function));
    return function;
}

template <class Fn>
void* function_to_pointer(Fn function) {
    void* pointer = nullptr;
    static_assert(sizeof(function) == sizeof(pointer));
    std::memcpy(&pointer, &function, sizeof(pointer));
    return pointer;
}

struct Bindings {
    QueryInterfaceFn query_interface = nullptr;
    InitializeFn initialize = nullptr;
    UnloadFn unload = nullptr;
    EnumPhysicalGPUsFn enum_physical_gpus = nullptr;
    GpuGetFullNameFn get_full_name = nullptr;
    GpuGetBusIdFn get_bus_id = nullptr;
    GpuGetBusSlotIdFn get_bus_slot_id = nullptr;
    GpuGetPciIdentifiersFn get_pci_identifiers = nullptr;
    GpuGetThermalSensorsFn get_thermal_sensors = nullptr;
    GpuGetArchInfoFn get_arch_info = nullptr;
};

struct DeviceIdentity {
    NvU32 bus = 0;
    NvU32 slot = 0;
    bool has_slot = false;
    NvU32 vendor_id = 0;
    NvU32 device_id = 0;
    NvU32 subsystem_id = 0;
    NvU32 revision_id = 0;
    bool has_pci_ids = false;
    bool has_arch = false;
    NvU32 architecture = 0;
    NvU32 implementation = 0;
    std::string stable_id;
};

struct MatchedDevice {
    NvPhysicalGpuHandle handle = nullptr;
    DeviceIdentity identity;
};

struct DeviceList {
    std::vector<MatchedDevice> devices;
    Status status = Status::Ok;
};

struct PciAddress {
    unsigned bus = 0;
    unsigned device = 0;
    unsigned function = 0;
};

bool parse_hex_digits(std::string_view text, unsigned& value) {
    if (text.empty() || text.size() > 4) return false;
    unsigned parsed = 0;
    for (const char c : text) {
        parsed <<= 4;
        if (c >= '0' && c <= '9') parsed |= static_cast<unsigned>(c - '0');
        else if (c >= 'a' && c <= 'f') parsed |= static_cast<unsigned>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') parsed |= static_cast<unsigned>(c - 'A' + 10);
        else return false;
    }
    value = parsed;
    return true;
}

bool parse_pci_address(std::string_view input, PciAddress& address) {
    const auto first_colon = input.find(':');
    if (first_colon == std::string_view::npos) return false;
    std::string_view rest = input;
    if (input.find(':', first_colon + 1) != std::string_view::npos) {
        unsigned domain = 0;
        if (!parse_hex_digits(input.substr(0, first_colon), domain)) return false;
        rest = input.substr(first_colon + 1);
    }
    const auto colon = rest.find(':');
    const auto dot = rest.find('.');
    if (colon == std::string_view::npos || dot == std::string_view::npos || dot <= colon) return false;
    unsigned bus = 0, device = 0, function = 0;
    if (!parse_hex_digits(rest.substr(0, colon), bus) ||
        !parse_hex_digits(rest.substr(colon + 1, dot - colon - 1), device) ||
        !parse_hex_digits(rest.substr(dot + 1), function)) return false;
    if (bus > 0xFF || device > 0x1F || function > 0x7) return false;
    address.bus = bus;
    address.device = device;
    address.function = function;
    return true;
}

bool version_matches(const std::string& actual, std::string_view qualified) {
    if (actual == qualified) return true;
    if (actual.size() <= qualified.size() || actual.compare(0, qualified.size(), qualified) != 0)
        return false;
    const char next = actual[qualified.size()];
    return next == '.' || next == '-';
}

void set_sensor_disabled(SensorTelemetry& sensor, std::string reason) {
    sensor = {};
    sensor.source = "aurel_thermal";
    sensor.validity = "disabled";
    sensor.qualification = "unavailable";
    sensor.reason = std::move(reason);
    sensor.freshness = "disabled";
    sensor.display_only = true;
}

void set_sensor_unavailable(SensorTelemetry& sensor, std::string validity, std::string reason,
                            int return_code = 0, bool has_return_code = false) {
    sensor.valid = false;
    sensor.celsius = 0.0;
    sensor.raw = 0;
    sensor.has_raw = false;
    sensor.channel = -1;
    sensor.source = "aurel_thermal";
    sensor.validity = std::move(validity);
    sensor.qualification = "unavailable";
    sensor.reason = std::move(reason);
    sensor.freshness = sensor.validity == "temporarily_unavailable" ? "unavailable" : "unsupported";
    sensor.latency_us = 0;
    sensor.return_code = return_code;
    sensor.has_return_code = has_return_code;
    sensor.display_only = true;
}

void mark_sensor_provider_failure(ProviderTelemetry& telemetry, std::string validity,
                                  std::string reason) {
    set_sensor_unavailable(telemetry.hotspot, validity, reason);
    set_sensor_unavailable(telemetry.memory_junction, validity, reason);
}

struct LibraryOpen {
    void* handle = nullptr;
    bool missing = false;
    std::string reason;
};

#ifdef _WIN32
LibraryOpen load_library(const std::string&) {
    LibraryOpen result;
#if defined(_WIN64)
    constexpr const wchar_t* name = L"nvapi64.dll";
#else
    constexpr const wchar_t* name = L"nvapi.dll";
#endif
    HMODULE module = LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) {
        const DWORD error = GetLastError();
        result.missing = error == ERROR_MOD_NOT_FOUND || error == ERROR_FILE_NOT_FOUND;
        result.reason = result.missing ? "thermal_library_missing" : "thermal_library_load_failed";
        return result;
    }
    result.handle = reinterpret_cast<void*>(module);
    return result;
}

void unload_library(void* handle) {
    if (handle) FreeLibrary(reinterpret_cast<HMODULE>(handle));
}

QueryInterfaceFn resolve_query_interface(void* handle) {
    if (!handle) return nullptr;
    FARPROC proc = GetProcAddress(reinterpret_cast<HMODULE>(handle), "nvapi_QueryInterface");
    if (!proc) return nullptr;
    return pointer_to_function<QueryInterfaceFn>(function_to_pointer(proc));
}
#else
enum class TrustResult { trusted, missing, invalid };

TrustResult trusted_path(const std::string& path, std::string& canonical, std::string& reason) {
    if (path.empty() || path[0] != '/') {
        reason = "thermal_library_path_untrusted";
        return TrustResult::invalid;
    }
    struct stat info {};
    if (::stat(path.c_str(), &info) != 0) {
        if (errno == ENOENT || errno == ENOTDIR) {
            reason = "thermal_library_missing";
            return TrustResult::missing;
        }
        reason = "thermal_library_load_failed";
        return TrustResult::invalid;
    }
    char* resolved = ::realpath(path.c_str(), nullptr);
    if (!resolved) {
        if (errno == ENOENT || errno == ENOTDIR) {
            reason = "thermal_library_missing";
            return TrustResult::missing;
        }
        reason = "thermal_library_load_failed";
        return TrustResult::invalid;
    }
    std::string target(resolved);
    std::free(resolved);
    if (::stat(target.c_str(), &info) != 0 || !S_ISREG(info.st_mode) || info.st_size <= 0) {
        reason = "thermal_library_path_untrusted";
        return TrustResult::invalid;
    }
    if ((info.st_mode & (S_IWGRP | S_IWOTH)) != 0 ||
        (info.st_uid != ::geteuid() && info.st_uid != 0)) {
        reason = "thermal_library_path_untrusted";
        return TrustResult::invalid;
    }
    const auto euid = ::geteuid();
    std::string parent = target;
    for (;;) {
        const auto slash = parent.find_last_of('/');
        if (slash == std::string::npos) break;
        parent.resize(slash == 0 ? 1 : slash);
        struct stat dir_info {};
        if (::stat(parent.c_str(), &dir_info) != 0 || !S_ISDIR(dir_info.st_mode)) {
            reason = "thermal_library_path_untrusted";
            return TrustResult::invalid;
        }
        if (dir_info.st_uid != euid && dir_info.st_uid != 0) {
            reason = "thermal_library_path_untrusted";
            return TrustResult::invalid;
        }
        if ((dir_info.st_mode & (S_IWGRP | S_IWOTH)) != 0 &&
            (dir_info.st_mode & S_ISVTX) == 0) {
            reason = "thermal_library_path_untrusted";
            return TrustResult::invalid;
        }
        if (parent == "/") break;
    }
    canonical = std::move(target);
    return TrustResult::trusted;
}

LibraryOpen load_library(const std::string& explicit_path) {
    LibraryOpen result;
    std::string requested;
    std::string reason;
    if (!explicit_path.empty()) {
        std::string canonical;
        const auto trust = trusted_path(explicit_path, canonical, reason);
        if (trust == TrustResult::missing) {
            result.missing = true;
            result.reason = "thermal_library_missing";
            return result;
        }
        if (trust != TrustResult::trusted) {
            result.reason = reason.empty() ? "thermal_library_path_untrusted" : reason;
            return result;
        }
        requested = canonical;
    } else {
        constexpr std::array<const char*, 8> candidates{{
            "/usr/lib/x86_64-linux-gnu/libnvidia-api.so.1",
            "/usr/lib/aarch64-linux-gnu/libnvidia-api.so.1",
            "/usr/lib64/libnvidia-api.so.1",
            "/lib/x86_64-linux-gnu/libnvidia-api.so.1",
            "/lib/aarch64-linux-gnu/libnvidia-api.so.1",
            "/lib64/libnvidia-api.so.1",
            "/usr/lib/libnvidia-api.so.1",
            "/lib/libnvidia-api.so.1"}};
        bool saw_any = false;
        std::string saw_reason;
        for (const char* candidate : candidates) {
            std::string canonical;
            const auto trust = trusted_path(candidate, canonical, reason);
            if (trust == TrustResult::missing) continue;
            saw_any = true;
            if (trust != TrustResult::trusted) {
                saw_reason = reason;
                continue;
            }
            requested = canonical;
            break;
        }
        if (requested.empty()) {
            if (!saw_any) {
                result.missing = true;
                result.reason = "thermal_library_missing";
            } else {
                result.reason = saw_reason.empty() ? "thermal_library_path_untrusted" : saw_reason;
            }
            return result;
        }
    }
    void* handle = ::dlopen(requested.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        result.reason = "thermal_library_load_failed";
        return result;
    }
    struct link_map* map = nullptr;
    if (::dlinfo(handle, RTLD_DI_LINKMAP, &map) != 0 || !map || !map->l_name ||
        map->l_name[0] != '/') {
        ::dlclose(handle);
        result.reason = "thermal_library_path_untrusted";
        return result;
    }
    std::string resolved;
    const auto trust = trusted_path(map->l_name, resolved, reason);
    if (trust != TrustResult::trusted) {
        ::dlclose(handle);
        result.reason = trust == TrustResult::missing ? "thermal_library_load_failed"
                                                       : (reason.empty() ? "thermal_library_path_untrusted" : reason);
        return result;
    }
    result.handle = handle;
    return result;
}

void unload_library(void* handle) {
    if (handle) ::dlclose(handle);
}

QueryInterfaceFn resolve_query_interface(void* handle) {
    if (!handle) return nullptr;
    ::dlerror();
    void* symbol = ::dlsym(handle, "nvapi_QueryInterface");
    if (!symbol) return nullptr;
    return pointer_to_function<QueryInterfaceFn>(symbol);
}
#endif

template <class Fn>
Fn resolve_id(QueryInterfaceFn query, NvU32 id) {
    if (!query) return nullptr;
    return pointer_to_function<Fn>(query(id));
}

DeviceList enumerate_devices(const Bindings& bindings) {
    DeviceList result;
    NvPhysicalGpuHandle handles[nvapi::kMaxPhysicalGpus] = {};
    NvU32 count = 0;
    result.status = bindings.enum_physical_gpus(handles, &count);
    if (result.status != Status::Ok) return result;
    if (count > nvapi::kMaxPhysicalGpus) count = nvapi::kMaxPhysicalGpus;
    result.devices.reserve(count);
    for (NvU32 index = 0; index < count; ++index) {
        NvPhysicalGpuHandle handle = handles[index];
        if (!handle) continue;
        MatchedDevice device;
        device.handle = handle;
        NvU32 bus = 0;
        if (!bindings.get_bus_id || bindings.get_bus_id(handle, &bus) != Status::Ok) {
            // A device without a PCI bus cannot be reconciled safely.
            continue;
        }
        device.identity.bus = bus;
        NvU32 slot = 0;
        if (bindings.get_bus_slot_id && bindings.get_bus_slot_id(handle, &slot) == Status::Ok) {
            device.identity.has_slot = true;
            device.identity.slot = slot;
        }
        if (bindings.get_pci_identifiers) {
            NvU32 raw_device = 0, subsystem = 0, revision = 0, extended = 0;
            if (bindings.get_pci_identifiers(handle, &raw_device, &subsystem, &revision, &extended) ==
                Status::Ok) {
                device.identity.has_pci_ids = true;
                const NvU32 low_vendor = raw_device & 0xFFFFu;
                const NvU32 high_device = (raw_device >> 16) & 0xFFFFu;
                if (raw_device > 0xFFFFu && low_vendor == nvapi::kPciVendorNvidia) {
                    device.identity.vendor_id = low_vendor;
                    device.identity.device_id = high_device;
                } else {
                    device.identity.vendor_id = nvapi::kPciVendorNvidia;
                    device.identity.device_id = extended != 0 ? extended : raw_device;
                }
                device.identity.subsystem_id = subsystem;
                device.identity.revision_id = revision;
            }
        }
        NvGpuArchInfo arch{};
        arch.version = nvapi::kArchInfoVersion;
        if (bindings.get_arch_info && bindings.get_arch_info(handle, &arch) == Status::Ok) {
            device.identity.has_arch = true;
            device.identity.architecture = arch.architecture;
            device.identity.implementation = arch.implementation;
        }
        char stable[128] = {};
        std::snprintf(stable, sizeof(stable),
                      "bus=0x%02X;slot=0x%02X;has_slot=%u;dev=0x%04X;subsys=0x%08X;vendor=0x%04X",
                      device.identity.bus, device.identity.slot,
                      device.identity.has_slot ? 1u : 0u, device.identity.device_id,
                      device.identity.subsystem_id, device.identity.vendor_id);
        device.identity.stable_id = stable;
        result.devices.push_back(device);
    }
    return result;
}

bool slot_matches(const DeviceIdentity& identity, const PciAddress& expected) {
    if (!identity.has_slot) return true;
    const unsigned devfn = (expected.device << 3) | expected.function;
    return identity.slot == expected.device || identity.slot == devfn;
}

bool select_device(const DeviceList& list, const std::string& requested_pci,
                   MatchedDevice& matched, std::string& reason) {
    if (requested_pci.empty()) {
        reason = "pci_identity_required";
        return false;
    }
    PciAddress expected;
    if (!parse_pci_address(requested_pci, expected)) {
        reason = "pci_identity_invalid";
        return false;
    }
    std::vector<std::size_t> matches;
    for (std::size_t i = 0; i < list.devices.size(); ++i) {
        const auto& identity = list.devices[i].identity;
        if (identity.bus != expected.bus) continue;
        if (!slot_matches(identity, expected)) continue;
        matches.push_back(i);
    }
    if (matches.empty()) {
        reason = "pci_device_not_found";
        return false;
    }
    if (matches.size() > 1) {
        reason = "ambiguous_pci_identity";
        return false;
    }
    const auto index = matches.front();
    const auto stable = list.devices[index].identity.stable_id;
    for (std::size_t i = 0; i < list.devices.size(); ++i) {
        if (i != index && !stable.empty() && list.devices[i].identity.stable_id == stable) {
            reason = "ambiguous_pci_identity";
            return false;
        }
    }
    matched = list.devices[index];
    return true;
}

} // namespace

SystemLibraryInspection inspect_system_library() {
    SystemLibraryInspection result;
#ifdef _WIN32
#if defined(_WIN64)
    constexpr const wchar_t* name = L"nvapi64.dll";
#else
    constexpr const wchar_t* name = L"nvapi.dll";
#endif
    HMODULE module = LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) {
        const DWORD error = GetLastError();
        result.reason = (error == ERROR_MOD_NOT_FOUND || error == ERROR_FILE_NOT_FOUND)
            ? "thermal_library_missing" : "thermal_library_load_failed";
        return result;
    }
    FreeLibrary(module);
    result.present = true;
    result.trusted = true;
    return result;
#else
    constexpr std::array<const char*, 8> candidates{{
        "/usr/lib/x86_64-linux-gnu/libnvidia-api.so.1",
        "/usr/lib/aarch64-linux-gnu/libnvidia-api.so.1",
        "/usr/lib64/libnvidia-api.so.1",
        "/lib/x86_64-linux-gnu/libnvidia-api.so.1",
        "/lib/aarch64-linux-gnu/libnvidia-api.so.1",
        "/lib64/libnvidia-api.so.1",
        "/usr/lib/libnvidia-api.so.1",
        "/lib/libnvidia-api.so.1"}};
    bool saw_any = false;
    std::string first_reason;
    for (const char* candidate : candidates) {
        std::string canonical, reason;
        const auto trust = trusted_path(candidate, canonical, reason);
        if (trust == TrustResult::missing) continue;
        saw_any = true;
        if (trust == TrustResult::trusted) {
            result.present = true;
            result.trusted = true;
            return result;
        }
        if (first_reason.empty()) first_reason = reason;
    }
    result.present = saw_any;
    result.reason = !saw_any ? "thermal_library_missing" :
        (first_reason.empty() ? "thermal_library_path_untrusted" : first_reason);
    return result;
#endif
}

namespace {
std::string ascii_lower(std::string_view text) {
    std::string out(text);
    for (auto& character : out)
        if (character >= 'A' && character <= 'Z')
            character = static_cast<char>(character - 'A' + 'a');
    return out;
}

// Matches only kernel identifiers that WSL itself ships: WSL2
// "<ver>-microsoft-standard-WSL2" and WSL1 "<ver>-<build>-Microsoft". A native
// kernel whose build string merely mentions Microsoft (builder address, vendor
// text) is not WSL.
bool wsl_kernel_marker(const std::string& text) {
    if (text.find("microsoft-standard") != std::string::npos ||
        text.find("wsl2") != std::string::npos)
        return true;
    for (auto pos = text.find("-microsoft"); pos != std::string::npos;
         pos = text.find("-microsoft", pos + 1)) {
        const auto end = pos + std::string_view("-microsoft").size();
        if (end == text.size() || text[end] == ' ' || text[end] == '(' || text[end] == '#')
            return true;
    }
    return false;
}

bool looks_like_wsl(std::string_view kernel_release, std::string_view kernel_version) {
    return wsl_kernel_marker(ascii_lower(kernel_release)) ||
        wsl_kernel_marker(ascii_lower(kernel_version));
}

std::string read_first_line(const char* path) {
    std::ifstream file(path);
    if (!file) return {};
    std::string line;
    std::getline(file, line);
    return line;
}
}

std::string classify_driver_stack(std::string_view kernel_release,
                                  std::string_view kernel_version,
                                  bool has_nvidia_rs_module,
                                  bool has_nvidia_module,
                                  bool has_proc_driver_version,
                                  std::string_view proc_driver_version,
                                  bool has_wsl_interop) {
    if (has_wsl_interop || looks_like_wsl(kernel_release, kernel_version))
        return "wsl2";
    if (has_nvidia_rs_module ||
        proc_driver_version.find("nvdriver") != std::string_view::npos ||
        proc_driver_version.find("clean-room") != std::string_view::npos)
        return "community_nvdriver";
    if (has_proc_driver_version &&
        proc_driver_version.find("NVIDIA") != std::string_view::npos)
        return "conventional_nvidia";
    if (has_nvidia_module)
        return "conventional_nvidia";
    return "unknown";
}

std::string detect_driver_stack() {
#ifdef _WIN32
    return "nvidia_windows";
#else
    std::error_code ec;
    const bool nvidia_rs = std::filesystem::is_directory("/sys/module/nvidia_rs", ec) && !ec;
    const bool nvidia = std::filesystem::is_directory("/sys/module/nvidia", ec) && !ec;
    const std::string proc_version = read_first_line("/proc/driver/nvidia/version");
    // WSL registers its Windows interop handler here even with custom kernels.
    const bool wsl_interop =
        (std::filesystem::exists("/proc/sys/fs/binfmt_misc/WSLInterop", ec) && !ec) ||
        (std::filesystem::exists("/proc/sys/fs/binfmt_misc/WSLInterop-late", ec) && !ec);
    return classify_driver_stack(read_first_line("/proc/sys/kernel/osrelease"),
                                 read_first_line("/proc/version"),
                                 nvidia_rs, nvidia, !proc_version.empty(), proc_version,
                                 wsl_interop);
#endif
}

bool is_qualified_driver_compatibility(std::string_view driver_compatibility) noexcept {
    return driver_compatibility == "qualified_linux_conventional_620.70.10" ||
        driver_compatibility == "qualified_windows_nvidia_621.01";
}

bool is_authoritative_memory_junction(const SensorTelemetry& sensor,
                                      std::string_view driver_compatibility) noexcept {
    return sensor.valid && sensor.validity == "valid" && !sensor.display_only &&
        sensor.qualification == "reference_physically_correlated" &&
        is_qualified_driver_compatibility(driver_compatibility);
}

bool decode_temperature_raw(std::int32_t raw, double& celsius) noexcept {
    if (raw == 0) return false;
    const double decoded = static_cast<double>(raw) / 256.0;
    if (!std::isfinite(decoded) || decoded < kMinPlausibleCelsius ||
        decoded > kMaxPlausibleCelsius)
        return false;
    celsius = decoded;
    return true;
}

struct AurelThermalProvider::Impl {
    explicit Impl(ProviderOptions options) : options_(std::move(options)) {
        if (options_.library_path.empty()) {
#ifdef _WIN32
            options_.library_path.clear();
            library_source_ = "system";
#else
            if (const char* env = std::getenv("TST_NVAPI_LIBRARY"); env && *env) {
                options_.library_path = env;
                library_source_ = "explicit";
            } else {
                std::string private_reason;
                const auto private_library = installer::active_private_library(
                    options_.driver_version, &private_reason);
                if (!private_library.empty()) {
                    options_.library_path = private_library.string();
                    library_source_ = "private";
                } else {
                    library_source_ = "system";
                }
            }
#endif
        } else {
            library_source_ = "explicit";
        }
        telemetry_.enabled = options_.enabled;
        telemetry_.driver_version = options_.driver_version;
        telemetry_.driver_stack = options_.driver_stack.empty()
            ? detect_driver_stack() : options_.driver_stack;
        telemetry_.library_source = library_source_;
        if (!options_.enabled) {
            telemetry_.state = "disabled";
            telemetry_.reason = "advanced_thermal_disabled";
            set_sensor_disabled(telemetry_.hotspot, "advanced_thermal_disabled");
            set_sensor_disabled(telemetry_.memory_junction, "advanced_thermal_disabled");
        } else {
            telemetry_.state = "initializing";
            telemetry_.reason = "not_initialized";
            set_sensor_unavailable(telemetry_.hotspot, "unavailable", "not_initialized");
            set_sensor_unavailable(telemetry_.memory_junction, "unavailable", "not_initialized");
        }
    }

    ~Impl() {
        std::lock_guard lock(mutex_);
        close_session();
    }

    void poll(std::chrono::steady_clock::time_point now) noexcept {
        std::lock_guard lock(mutex_);
        try {
            poll_locked(now);
        } catch (...) {
            telemetry_.state = "driver_error";
            telemetry_.reason = "internal_error";
            telemetry_.initialized = initialized_;
            mark_sensor_provider_failure(telemetry_, "temporarily_unavailable", "internal_error");
            next_retry_ = now + kMaxBackoff;
        }
    }

    ProviderTelemetry telemetry() const {
        std::lock_guard lock(mutex_);
        return telemetry_;
    }

    void poll_locked(std::chrono::steady_clock::time_point now) {
        if (!options_.enabled || permanent_) return;
        if (now < next_retry_) return;
        if (telemetry_.driver_stack == "wsl2") {
            telemetry_.driver_compatibility = "unsupported_wsl2";
            telemetry_.qualification = "unavailable";
            schedule_failure(now, "unsupported", "wsl2_wddm_not_native_linux",
                             "unsupported", true);
            return;
        }
        if (!ensure_initialized(now)) return;
        if (!matched_) {
            if (!enumerate_and_match(now)) return;
        }
        if (!capabilities_ready_) {
            if (!discover_capabilities(now)) return;
        }
        query_thermal(now, true);
    }

    bool ensure_initialized(std::chrono::steady_clock::time_point now) {
        if (!library_) {
            LibraryOpen loaded = load_library(options_.library_path);
            telemetry_.library_source = library_source_;
            if (!loaded.handle) {
                telemetry_.library_available = false;
                telemetry_.initialized = false;
                schedule_failure(now, loaded.missing ? "library_missing" : "library_load_failed",
                                 loaded.reason, "unavailable");
                return false;
            }
            library_ = loaded.handle;
            telemetry_.library_available = true;
#ifdef _WIN32
            telemetry_.library_name = "nvapi64.dll";
#else
            telemetry_.library_name = "libnvidia-api.so.1";
#endif
            QueryInterfaceFn query = resolve_query_interface(library_);
            if (!query) {
                unload_library(library_);
                library_ = nullptr;
                schedule_failure(now, "query_interface_missing",
                                 "nvapi_query_interface_missing", "unavailable");
                return false;
            }
            Bindings bindings;
            bindings.query_interface = query;
            bindings.initialize = resolve_id<InitializeFn>(query, nvapi::kInterfaceInitialize);
            bindings.unload = resolve_id<UnloadFn>(query, nvapi::kInterfaceUnload);
            bindings.enum_physical_gpus =
                resolve_id<EnumPhysicalGPUsFn>(query, nvapi::kInterfaceEnumPhysicalGpus);
            bindings.get_full_name =
                resolve_id<GpuGetFullNameFn>(query, nvapi::kInterfaceGpuGetFullName);
            bindings.get_bus_id = resolve_id<GpuGetBusIdFn>(query, nvapi::kInterfaceGpuGetBusId);
            bindings.get_bus_slot_id =
                resolve_id<GpuGetBusSlotIdFn>(query, nvapi::kInterfaceGpuGetBusSlotId);
            bindings.get_pci_identifiers = resolve_id<GpuGetPciIdentifiersFn>(
                query, nvapi::kInterfaceGpuGetPciIdentifiers);
            bindings.get_thermal_sensors = resolve_id<GpuGetThermalSensorsFn>(
                query, nvapi::kInterfaceGpuGetThermalSensors);
            bindings.get_arch_info =
                resolve_id<GpuGetArchInfoFn>(query, nvapi::kInterfaceGpuGetArchInfo);
            if (!bindings.initialize || !bindings.enum_physical_gpus || !bindings.get_bus_id ||
                !bindings.get_pci_identifiers || !bindings.get_arch_info) {
                unload_library(library_);
                library_ = nullptr;
                schedule_failure(now, "unsupported", "nvapi_required_function_missing",
                                 "unsupported", true);
                return false;
            }
            if (!bindings.get_thermal_sensors) {
                unload_library(library_);
                library_ = nullptr;
                schedule_failure(now, "unsupported", "thermal_sensors_function_missing",
                                 "unsupported", true);
                return false;
            }
            bindings_ = bindings;
        }
        if (!initialized_) {
            const Status status = bindings_.initialize();
            if (status != Status::Ok) {
                close_session();
                telemetry_.initialized = false;
                schedule_failure(now, "initialization_failed", "nvapi_initialize_failed",
                                 "unavailable", false, static_cast<int>(status), true);
                return false;
            }
            initialized_ = true;
            telemetry_.initialized = true;
        }
        return true;
    }

    bool enumerate_and_match(std::chrono::steady_clock::time_point now) {
        DeviceList list = enumerate_devices(bindings_);
        if (list.status != Status::Ok) {
            schedule_failure(now, "device_unmatched", "gpu_enumeration_failed", "unavailable",
                             false, static_cast<int>(list.status), true);
            return false;
        }
        if (list.devices.empty()) {
            schedule_failure(now, "device_unmatched", "no_nvidia_gpu", "unavailable");
            return false;
        }
        MatchedDevice matched;
        std::string reason;
        if (!select_device(list, options_.pci, matched, reason)) {
            schedule_failure(now, "device_unmatched", reason, "unavailable");
            return false;
        }
        device_ = matched;
        matched_ = true;
        telemetry_.driver_stack = options_.driver_stack.empty()
            ? detect_driver_stack() : options_.driver_stack;
        if (telemetry_.driver_stack == "wsl2") {
            telemetry_.driver_compatibility = "unsupported_wsl2";
            telemetry_.qualification = "unavailable";
            schedule_failure(now, "unsupported", "wsl2_wddm_not_native_linux",
                             "unsupported", true);
            return false;
        }
        if (telemetry_.driver_stack == "community_nvdriver") {
            telemetry_.driver_compatibility = "unsupported_community_driver";
            telemetry_.qualification = "unavailable";
            schedule_failure(now, "unsupported",
                             "community_driver_has_no_genuine_advanced_thermal",
                             "unsupported", true);
            return false;
        }
        const auto& identity = device_.identity;
        const bool mapping_ok = identity.has_arch &&
            identity.architecture == nvapi::kArchitectureAmpere &&
            identity.implementation == nvapi::kImplementationGa102 &&
            identity.has_pci_ids && identity.vendor_id == nvapi::kPciVendorNvidia &&
            identity.device_id == nvapi::kPciDeviceRtx3080;
        if (!mapping_ok) {
            telemetry_.driver_compatibility = driver_compatibility_text();
            telemetry_.qualification = "unavailable";
            schedule_failure(now, "unsupported", "no_qualified_mapping_for_device",
                             "unsupported", true);
            return false;
        }
        const bool linux_qualified = telemetry_.driver_stack == "conventional_nvidia" &&
            version_matches(options_.driver_version, "620.70.10");
        const bool windows_qualified = telemetry_.driver_stack == "nvidia_windows" &&
            version_matches(options_.driver_version, "621.01");
        if (linux_qualified) {
            telemetry_.driver_compatibility = "qualified_linux_conventional_620.70.10";
        } else if (windows_qualified) {
            telemetry_.driver_compatibility = "qualified_windows_nvidia_621.01";
        } else {
            telemetry_.driver_compatibility = "unqualified_driver";
        }
        qualification_ = (linux_qualified || windows_qualified)
            ? "reference_physically_correlated"
            : "reference_physically_correlated_unqualified_driver";
        telemetry_.qualification = qualification_;
        telemetry_.mapping_source =
            "LibreHardwareMonitor/Aurel Ampere GA102 reference mapping (OBS-003D physical correlation)";
        return true;
    }

    bool discover_capabilities(std::chrono::steady_clock::time_point now) {
        NvU32 discovered = 0;
        int first_failure_bit = -1;
        Status first_failure_status = Status::Ok;
        std::string failure_reason;
        for (int bit = 0; bit < 32; ++bit) {
            nvapi::NvThermalSensors sensors{};
            sensors.version = nvapi::kThermalSensorsVersion;
            sensors.mask = 1u << bit;
            const Status status = bindings_.get_thermal_sensors(device_.handle, &sensors);
            if (status == Status::Ok) {
                if ((sensors.mask & (1u << bit)) == 0) {
                    first_failure_bit = bit;
                    first_failure_status = Status::InvalidArgument;
                    failure_reason = "thermal_sensor_mask_mismatch";
                    break;
                }
                discovered |= 1u << bit;
                continue;
            }
            first_failure_bit = bit;
            first_failure_status = status;
            break;
        }
        if (first_failure_bit < 0) discovered = 0xFFFFFFFFu;
        telemetry_.capability_mask = discovered;
        telemetry_.capability_mask_known = discovered != 0 && failure_reason.empty();
        if (!failure_reason.empty()) {
            telemetry_.capability_mask_known = false;
            schedule_failure(now, "driver_error", failure_reason, "driver_error", false,
                             static_cast<int>(first_failure_status), true);
            capabilities_ready_ = false;
            mask_ = 0;
            return false;
        }
        if (discovered == 0) {
            telemetry_.capability_mask_known = false;
            if (first_failure_status == Status::NotSupported ||
                first_failure_status == Status::FunctionNotFound ||
                first_failure_status == Status::IncompatibleStructVersion) {
                schedule_failure(now, "unsupported",
                                 first_failure_status == Status::IncompatibleStructVersion
                                     ? "thermal_sensors_version_mismatch"
                                     : "thermal_sensors_not_supported",
                                 "unsupported", true, static_cast<int>(first_failure_status), true);
            } else if (!failure_reason.empty()) {
                schedule_failure(now, "driver_error", failure_reason, "driver_error", false,
                                 static_cast<int>(first_failure_status), true);
            } else {
                schedule_failure(now, "driver_error", "thermal_capability_unavailable",
                                 "driver_error", false, static_cast<int>(first_failure_status), true);
            }
            capabilities_ready_ = false;
            mask_ = 0;
            return false;
        }
        const bool has_hotspot = (discovered & (1u << nvapi::kHotspotChannel)) != 0;
        const bool has_memory = (discovered & (1u << nvapi::kMemoryJunctionChannel)) != 0;
        if (!has_hotspot && !has_memory) {
            schedule_failure(now, "unsupported", "mapped_channels_not_in_capability_mask",
                             "unsupported", true);
            capabilities_ready_ = false;
            mask_ = 0;
            return false;
        }
        mask_ = discovered;
        capabilities_ready_ = true;
        consecutive_failures_ = 0;
        backoff_ = kInitialBackoff;
        next_retry_ = {};
        telemetry_.capability_mask = mask_;
        telemetry_.capability_mask_known = true;
        telemetry_.state = "available";
        telemetry_.reason.clear();
        telemetry_.qualification = qualification_;
        return true;
    }

    void fill_channel_sensor(SensorTelemetry& sensor, int channel, Status status,
                             NvU32 returned_mask, const nvapi::NvThermalSensors& sensors,
                             std::int64_t latency_us) {
        const std::string source =
            "nvapi:GetThermalSensors[ch" + std::to_string(channel) + "]";
        if ((mask_ & (1u << channel)) == 0) {
            set_sensor_unavailable(sensor, "unsupported", "channel_not_in_capability_mask",
                                   static_cast<int>(status), true);
            sensor.source = source;
            sensor.latency_us = latency_us;
            return;
        }
        if ((returned_mask & (1u << channel)) == 0) {
            set_sensor_unavailable(sensor, "unavailable", "channel_not_in_returned_mask",
                                   static_cast<int>(status), true);
            sensor.source = source;
            sensor.latency_us = latency_us;
            return;
        }
        const std::int32_t raw = sensors.temperatures[channel];
        double celsius = 0.0;
        if (!decode_temperature_raw(raw, celsius)) {
            sensor.valid = false;
            sensor.celsius = 0.0;
            sensor.raw = raw;
            sensor.has_raw = true;
            sensor.channel = channel;
            sensor.source = source;
            sensor.validity = "invalid";
            sensor.qualification = qualification_;
            sensor.reason = "implausible_raw_value";
            sensor.freshness = "invalid";
            sensor.latency_us = latency_us;
            sensor.return_code = static_cast<int>(status);
            sensor.has_return_code = true;
            sensor.display_only = true;
            return;
        }
        sensor.valid = true;
        sensor.celsius = celsius;
        sensor.raw = raw;
        sensor.has_raw = true;
        sensor.channel = channel;
        sensor.source = source;
        sensor.validity = "valid";
        sensor.qualification = qualification_;
        sensor.reason.clear();
        sensor.freshness = "collection_time_only";
        sensor.latency_us = latency_us;
        sensor.return_code = static_cast<int>(status);
        sensor.has_return_code = true;
        const bool authoritative = channel == nvapi::kMemoryJunctionChannel &&
            qualification_ == "reference_physically_correlated" &&
            is_qualified_driver_compatibility(telemetry_.driver_compatibility);
        sensor.display_only = !authoritative;
    }

    void query_thermal(std::chrono::steady_clock::time_point now, bool allow_reinit) {
        if (!capabilities_ready_ || mask_ == 0 || !device_.handle) return;
        const auto started = std::chrono::steady_clock::now();
        nvapi::NvThermalSensors sensors{};
        sensors.version = nvapi::kThermalSensorsVersion;
        sensors.mask = mask_;
        const Status status = bindings_.get_thermal_sensors(device_.handle, &sensors);
        const auto latency_us = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - started).count();
        telemetry_.query_latency_us = latency_us;
        if (status == Status::Ok) {
            consecutive_failures_ = 0;
            backoff_ = kInitialBackoff;
            next_retry_ = {};
            telemetry_.state = "available";
            telemetry_.reason.clear();
            telemetry_.qualification = qualification_;
            telemetry_.initialized = initialized_;
            fill_channel_sensor(telemetry_.hotspot, nvapi::kHotspotChannel, status,
                                sensors.mask, sensors, latency_us);
            fill_channel_sensor(telemetry_.memory_junction,
                                nvapi::kMemoryJunctionChannel, status, sensors.mask, sensors,
                                latency_us);
            return;
        }
        if (status == Status::HandleInvalidated || status == Status::InvalidHandle) {
            if (!allow_reinit || !initialized_) {
                schedule_failure(now, "driver_error", "handle_invalidated", "driver_error", false,
                                 static_cast<int>(status), true);
                return;
            }
            matched_ = false;
            capabilities_ready_ = false;
            mask_ = 0;
            telemetry_.capability_mask_known = false;
            telemetry_.state = "driver_error";
            telemetry_.reason = "handle_invalidated";
            if (!enumerate_and_match(now)) return;
            if (!discover_capabilities(now)) return;
            query_thermal(now, false);
            return;
        }
        if (status == Status::NotSupported || status == Status::FunctionNotFound ||
            status == Status::IncompatibleStructVersion) {
            schedule_failure(now, "unsupported",
                             status == Status::IncompatibleStructVersion
                                 ? "thermal_sensors_version_mismatch"
                                 : "thermal_sensors_not_supported",
                             "unsupported", true, static_cast<int>(status), true);
            return;
        }
        ++consecutive_failures_;
        const bool persistent = consecutive_failures_ >= kPersistentFailureThreshold;
        telemetry_.state = "driver_error";
        telemetry_.reason = persistent ? "thermal_sensors_persistently_failed"
                                       : "thermal_sensors_query_failed";
        telemetry_.qualification = qualification_;
        telemetry_.initialized = initialized_;
        telemetry_.query_latency_us = latency_us;
        mark_sensor_provider_failure(telemetry_, "temporarily_unavailable",
                                     persistent ? "provider_backoff"
                                                : "thermal_sensors_query_failed");
        telemetry_.hotspot.latency_us = latency_us;
        telemetry_.memory_junction.latency_us = latency_us;
        telemetry_.hotspot.return_code = static_cast<int>(status);
        telemetry_.hotspot.has_return_code = true;
        telemetry_.memory_junction.return_code = static_cast<int>(status);
        telemetry_.memory_junction.has_return_code = true;
        if (persistent) {
            next_retry_ = now + backoff_;
            backoff_ = std::min(backoff_ * 2, kMaxBackoff);
        }
    }

    std::string driver_compatibility_text() const {
        if (telemetry_.driver_stack == "wsl2")
            return "unsupported_wsl2";
        if (telemetry_.driver_stack == "community_nvdriver")
            return "unsupported_community_driver";
        return "unqualified_driver";
    }

    void schedule_failure(std::chrono::steady_clock::time_point now, std::string state,
                          std::string reason, std::string validity, bool permanent = false,
                          int return_code = 0, bool has_return_code = false) {
        telemetry_.state = std::move(state);
        telemetry_.reason = std::move(reason);
        telemetry_.initialized = initialized_;
        if (permanent) {
            permanent_ = true;
            next_retry_ = {};
        } else {
            next_retry_ = now + backoff_;
            backoff_ = std::min(backoff_ * 2, kMaxBackoff);
        }
        mark_sensor_provider_failure(telemetry_, std::move(validity), telemetry_.reason);
        if (has_return_code) {
            telemetry_.hotspot.return_code = return_code;
            telemetry_.hotspot.has_return_code = true;
            telemetry_.memory_junction.return_code = return_code;
            telemetry_.memory_junction.has_return_code = true;
        }
    }

    void close_session() {
        if (initialized_ && bindings_.unload) (void)bindings_.unload();
        initialized_ = false;
        if (library_) {
            unload_library(library_);
            library_ = nullptr;
        }
        bindings_ = {};
        matched_ = false;
        capabilities_ready_ = false;
        mask_ = 0;
        device_ = {};
    }

    ProviderOptions options_;
    std::string library_source_ = "system";
    mutable std::mutex mutex_;
    ProviderTelemetry telemetry_;
    void* library_ = nullptr;
    Bindings bindings_;
    bool initialized_ = false;
    bool matched_ = false;
    MatchedDevice device_;
    std::string qualification_ = "unavailable";
    bool permanent_ = false;
    bool capabilities_ready_ = false;
    NvU32 mask_ = 0;
    int consecutive_failures_ = 0;
    std::chrono::steady_clock::time_point next_retry_{};
    std::chrono::milliseconds backoff_ = kInitialBackoff;
};

AurelThermalProvider::AurelThermalProvider(ProviderOptions options)
    : impl_(std::make_unique<Impl>(std::move(options))) {}
AurelThermalProvider::~AurelThermalProvider() = default;

void AurelThermalProvider::poll(std::chrono::steady_clock::time_point now) noexcept {
    impl_->poll(now);
}

ProviderTelemetry AurelThermalProvider::telemetry() const {
    return impl_->telemetry();
}

ProviderTelemetry probe_aurel_thermal(const ProviderOptions& options) {
    AurelThermalProvider provider(options);
    provider.poll(std::chrono::steady_clock::now());
    return provider.telemetry();
}

} // namespace tst::aurel
