// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "diagnostics.hpp"
#include "console_style.hpp"
#include "pool_telemetry.hpp"
#include "aurel_thermal.hpp"
#include "aurel_installer.hpp"
#include "hardware.hpp"
#include "sha256.hpp"
#include "tst/config.hpp"
#include "tst/version.hpp"
#include "yyjson.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <system_error>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <io.h>
#ifndef LOAD_LIBRARY_SEARCH_SYSTEM32
#define LOAD_LIBRARY_SEARCH_SYSTEM32 0x00000800
#endif
#else
#include <dlfcn.h>
#include <sys/utsname.h>
#include <unistd.h>
#endif

#ifndef TST_BUILD_IDENTITY
#define TST_BUILD_IDENTITY "development"
#endif

namespace tst::diagnostics {
namespace {
using namespace tst::console;
using namespace tst::console::style;

std::filesystem::path executable_directory() {
#ifdef _WIN32
    std::wstring module(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    if (!length || length == module.size()) return {};
    module.resize(length);
    return std::filesystem::path(module).parent_path();
#else
    std::string buffer(4096, '\0');
    const auto length = readlink("/proc/self/exe", buffer.data(), buffer.size() - 1);
    if (length <= 0) return {};
    buffer.resize(static_cast<std::size_t>(length));
    return std::filesystem::path(buffer).parent_path();
#endif
}

std::string platform_name() {
#ifdef _WIN32
    return "Windows x64";
#else
    utsname info{};
    if (uname(&info) != 0) return "Linux";
    return std::string(info.sysname) + " " + info.release + " " + info.machine;
#endif
}

std::string json_quote(std::string_view value) {
    std::string out;
    out.reserve(value.size() + 2);
    out += '"';
    for (const char c : value) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) < 32) out += ' ';
            else out += c;
        }
    }
    out += '"';
    return out;
}

std::string sanitized(const std::string& message, const std::filesystem::path& config) {
    auto text = message;
    const auto replace_all = [&](std::string_view needle, std::string_view with) {
        if (needle.empty()) return;
        std::size_t position = 0;
        while ((position = text.find(needle, position)) != std::string::npos) {
            text.replace(position, needle.size(), with);
            position += with.size();
        }
    };
    if (!config.empty()) replace_all(config.string(), "<config>");
    if (const auto* home = std::getenv("HOME")) replace_all(home, "<home>");
    if (const auto* home = std::getenv("USERPROFILE")) replace_all(home, "<home>");
    // Any remaining absolute path is replaced rather than displayed.
    for (const char separator : {'/', '\\'}) {
        std::size_t position = 0;
        while ((position = text.find(separator, position)) != std::string::npos) {
            auto start = position;
            while (start > 0 && text[start - 1] != ' ' && text[start - 1] != '(' && text[start - 1] != ',')
                --start;
            auto end = position;
            while (end < text.size() && text[end] != ' ' && text[end] != ')' && text[end] != ',') ++end;
            if (end > start) {
                text.replace(start, end - start, separator == '/' ? "<path>" : "<path>");
                position = start + 6;
            } else {
                ++position;
            }
        }
    }
    return text;
}

[[maybe_unused]] bool nvml_available() {
#ifdef _WIN32
    const auto library = LoadLibraryExW(L"nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!library) return false;
    const auto init = reinterpret_cast<int (*)()>(GetProcAddress(library, "nvmlInit_v2"));
    const auto shutdown = reinterpret_cast<int (*)()>(GetProcAddress(library, "nvmlShutdown"));
    const bool ready = init && shutdown && init() == 0;
    if (ready) shutdown();
    FreeLibrary(library);
    return ready;
#else
    return tst::console::probe_nvml().available;
#endif
}


void add(Group& group, std::string label, std::string value, std::string state = "info") {
    group.items.push_back({std::move(label), std::move(value), std::move(state)});
}

void mark_errors(Report& report) {
    for (const auto& group : report.groups)
        for (const auto& item : group.items)
            if (item.state == "error") report.has_error = true;
}

struct ManifestResult {
    bool present = false;
    bool verified = false;
    std::vector<std::string> failures;
    std::string version;
    std::size_t checked = 0;
};

bool safe_entry(std::string_view name) {
    if (name.empty() || name == "." || name == "..") return false;
    return name.find_first_of("/\\") == std::string_view::npos &&
        name.find('\0') == std::string_view::npos;
}

ManifestResult verify_manifest(const std::filesystem::path& directory, std::string& detail) {
    ManifestResult result;
    const auto path = directory / "manifest.json";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
        detail = "no manifest in this directory (source build or incomplete package)";
        return result;
    }
    result.present = true;
    std::ifstream file(path, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    if (!file || text.size() > 4 * 1024 * 1024) {
        detail = "manifest is unreadable or too large";
        result.failures.push_back(detail);
        return result;
    }
    yyjson_read_err error{};
    auto* document = yyjson_read_opts(text.data(), text.size(), 0, nullptr, &error);
    if (!document) {
        detail = "manifest is not valid JSON";
        result.failures.push_back(detail);
        return result;
    }
    auto* root = yyjson_doc_get_root(document);
    auto* version = yyjson_obj_get(root, "version");
    if (yyjson_is_str(version)) result.version = yyjson_get_str(version);
    auto* files = yyjson_obj_get(root, "files");
    if (!yyjson_is_obj(files)) {
        detail = "manifest has no file table";
        result.failures.push_back(detail);
        yyjson_doc_free(document);
        return result;
    }
    std::size_t index, count;
    yyjson_val *key, *record;
    yyjson_obj_foreach(files, index, count, key, record) {
        const auto name = std::string(yyjson_get_str(key), yyjson_get_len(key));
        if (!safe_entry(name)) {
            result.failures.push_back("unsafe manifest entry ignored");
            continue;
        }
        auto* digest = yyjson_is_obj(record) ? yyjson_obj_get(record, "sha256") : nullptr;
        if (!yyjson_is_str(digest)) {
            result.failures.push_back(name + ": missing sha256");
            continue;
        }
        std::string hash_error;
        const auto actual = crypto::file_sha256(directory / name, hash_error);
        if (actual.empty()) {
            result.failures.push_back(name + ": " + hash_error);
            continue;
        }
        ++result.checked;
        const std::string expected(yyjson_get_str(digest), yyjson_get_len(digest));
        if (actual != expected) result.failures.push_back(name + ": SHA-256 mismatch");
    }
    yyjson_doc_free(document);
    result.verified = result.failures.empty();
    detail = result.verified ?
        "verified " + std::to_string(result.checked) + " file(s)" :
        std::to_string(result.failures.size()) + " problem(s) in " + std::to_string(result.checked) + " checked file(s)";
    return result;
}

bool package_component(const std::filesystem::path& directory, std::string_view name) {
    std::error_code ec;
    return std::filesystem::is_regular_file(directory / name, ec) && !ec;
}

std::string fan_status_text(std::string_view status) {
    if (status == "supported") return "Supported (intended-speed readings; read-only)";
    if (status == "board_percentage_only") return "Board fan percentage only";
    if (status == "missing_symbol") return "Unavailable (NVML fan query symbols missing)";
    if (status == "unsupported") return "Unsupported (device reports no fan telemetry)";
    if (status == "temporarily_unavailable") return "Temporarily unavailable (retry later)";
    if (status == "permission_denied")
        return "Unavailable (read permission denied; check NVIDIA device access)";
    if (status == "version_mismatch") return "Unavailable (NVML fan ABI version mismatch)";
    if (status == "device_lost") return "Temporarily unavailable (device lost)";
    if (status == "invalid") return "Unavailable (invalid fan telemetry)";
    return status.empty() ? "Unavailable" : std::string(status);
}

std::string advanced_state_text(std::string_view state) {
    if (state == "available") return "Available";
    if (state == "disabled") return "Disabled";
    if (state == "library_missing") return "Unavailable (thermal library missing)";
    if (state == "library_load_failed") return "Unavailable (thermal library load failed)";
    if (state == "query_interface_missing") return "Unavailable (incompatible thermal library)";
    if (state == "initialization_failed") return "Unavailable (driver initialization failed)";
    if (state == "device_unmatched") return "Unavailable (matching NVIDIA GPU not found)";
    if (state == "unsupported") return "Unsupported";
    if (state == "driver_error") return "Unavailable (driver error)";
    return state.empty() ? "Unavailable" : std::string(state);
}

std::string advanced_reason_text(std::string_view reason) {
    if (reason == "advanced_thermal_disabled") return "Advanced thermal telemetry is disabled";
    if (reason == "thermal_library_missing") return "Optional NVIDIA thermal library is not installed";
    if (reason == "thermal_library_load_failed") return "NVIDIA thermal library could not be loaded";
    if (reason == "thermal_library_path_untrusted") return "Thermal library path is not trusted";
    if (reason == "nvapi_query_interface_missing") return "Thermal library is missing nvapi_QueryInterface";
    if (reason == "nvapi_initialize_failed") return "NVIDIA thermal interface initialization failed";
    if (reason == "community_driver_has_no_genuine_advanced_thermal")
        return "Community NVIDIA driver does not expose genuine hotspot or memory junction";
    if (reason == "wsl2_wddm_not_native_linux")
        return "WSL2 uses the Windows WDDM driver; native Linux NVAPI thermal telemetry is unavailable";
    if (reason == "no_qualified_mapping_for_device")
        return "Device is not physically qualified for reference channel mappings";
    if (reason == "no_qualified_mapping_for_architecture")
        return "Device architecture has no qualified channel mapping";
    if (reason == "pci_device_not_found" || reason == "pci_identity_required" ||
        reason == "pci_identity_invalid" || reason == "ambiguous_pci_identity")
        return "NVIDIA GPU identity could not be reconciled safely";
    if (reason == "thermal_sensors_not_supported" || reason == "thermal_sensors_function_missing")
        return "NVIDIA driver does not expose the thermal sensor interface";
    if (reason == "thermal_capability_unavailable" || reason == "thermal_sensors_persistently_failed")
        return "NVIDIA thermal interface is temporarily unavailable";
    if (reason == "no_nvidia_gpu" || reason == "gpu_enumeration_failed")
        return "No NVIDIA GPU was enumerated";
    return reason.empty() ? "Provider unavailable" : std::string(reason);
}

std::string driver_stack_text(const std::string& stack, const std::string& version) {
    std::string text;
    if (stack == "conventional_nvidia") text = "NVIDIA conventional Linux";
    else if (stack == "community_nvdriver") text = "NVIDIA community (nvidia_rs)";
    else if (stack == "nvidia_windows") text = "NVIDIA Windows";
    else if (stack == "wsl2") text = "WSL2 (Windows WDDM driver passthrough)";
    else text = "NVIDIA driver stack unknown";
    if (!version.empty()) text += " " + version;
    return text;
}

std::string advanced_sensor_text(const aurel::SensorTelemetry& sensor) {
    if (sensor.valid) {
        if (sensor.qualification == "reference_physically_correlated")
            return "Reference-correlated";
        if (sensor.qualification == "reference_physically_correlated_unqualified_driver")
            return "Reference mapping (driver pairing unqualified; display-only)";
        return sensor.qualification.empty() ? "Valid" : sensor.qualification;
    }
    return "Unavailable (" + advanced_reason_text(sensor.reason) + ")";
}
} // namespace

Report collect(const std::filesystem::path& explicit_config, const std::string& profile) {
    Report report;
    report.version = std::string(tst::version);
    report.build = TST_BUILD_IDENTITY;
    report.platform = platform_name();
    const auto directory = executable_directory();
    const auto probe = hardware::probe();
    const auto nvml_probe = tst::console::probe_nvml();
    report.driver_available = probe.driver_available;

    std::string manifest_detail;
    const auto manifest = verify_manifest(directory, manifest_detail);
    report.package_mode = manifest.present ? "release package manifest" : "source or standalone build";

    Group identity{"Identity"};
    add(identity, "Version", std::string(tst::mocha) + " (" + std::string(tst::version) + ")", "ok");
    add(identity, "Build identity", report.build);
    add(identity, "Platform", report.platform);
    add(identity, "Package", report.package_mode,
        manifest.present ? (manifest.verified ? "ok" : "error") : "info");
    report.groups.push_back(std::move(identity));

    Group hardware{"Hardware"};
    add(hardware, "Driver API", probe.driver_available ? "available" : "unavailable",
        probe.driver_available ? "ok" : "warn");
    add(hardware, "Driver status", hardware::probe_status_text(probe.status),
        probe.status == hardware::ProbeStatus::ready ? "ok" : "warn");
    add(hardware, "Driver API version", hardware::driver_api_version_text(probe),
        probe.api_version_measured && !probe.api_version_inconsistent ? "ok" : "info");
    add(hardware, "Driver release",
        probe.driver_available
            ? (nvml_probe.driver_version.empty() ? "unknown (optional NVML unavailable)"
                                                 : nvml_probe.driver_version)
            : "not available",
        "info");
    add(hardware, "Driver API compatibility", hardware::driver_api_compatibility_text(probe),
        hardware::driver_api_version_supported(probe) ? "ok" : "warn");
    add(hardware, "Driver qualification",
        hardware::driver_api_version_supported(probe)
            ? "compatible; physical GPU/driver pairing qualification is separate"
            : "unsupported",
        hardware::driver_api_version_supported(probe) ? "info" : "warn");
    const auto* launch_gpu = hardware::primary_gpu(probe);
    add(hardware, "Physical qualification",
        launch_gpu ? hardware::physical_qualification_text(probe, *launch_gpu)
                   : hardware::driver_api_qualification_text(probe),
        hardware::driver_api_version_supported(probe) ? "info" : "warn");
    add(hardware, "Driver detail", sanitized(probe.detail, std::filesystem::path{}),
        probe.driver_available ? "info" : "warn");
    add(hardware, "Driver API target",
        "CUDA 13.x R580+ compatibility (API 13000 minimum; native cubins); PTX fallback requires API 13050+; physical qualification is separate; no CUDA toolkit required");
    const auto& memory_plan = tst::default_coin.algo.memory;
    add(hardware, "Launch device", launch_gpu ? "GPU 0 (fixed solver ordinal)"
        : (probe.gpus.empty() ? "none detected" : "GPU 0 missing; admission fails closed"),
        launch_gpu || probe.gpus.empty() ? "info" : "warn");
    if (launch_gpu) {
        const auto launch = hardware::evaluate_launch_compatibility(probe, *launch_gpu);
        add(hardware, "Launch compatibility",
            launch.status + (launch.detail.empty() ? std::string() : " (" + launch.detail + ")"),
            launch.compatible ? "ok" : "warn");
        if (!launch.compatible && !launch.action.empty())
            add(hardware, "Launch action", launch.action, "warn");
    }
    if (probe.gpus.empty()) {
        add(hardware, "GPU", "no NVIDIA device detected", probe.driver_available ? "warn" : "info");
    } else {
        for (const auto& gpu : probe.gpus) {
            const auto name = gpu.name.empty() ? std::string("unknown GPU")
                                               : hardware::short_gpu_name(gpu.name);
            const auto compatibility = hardware::evaluate_launch_compatibility(probe, gpu);
            add(hardware, "GPU " + std::to_string(gpu.index),
                name + " · " + hardware::architecture_name(gpu.compute_major, gpu.compute_minor) +
                " · compute " + std::to_string(gpu.compute_major) + "." + std::to_string(gpu.compute_minor),
                gpu.warnings.empty() ? "ok" : "warn");
            add(hardware, "GPU " + std::to_string(gpu.index) + " memory",
                hardware::memory_budget_text(gpu, memory_plan),
                gpu.total_memory_measured && gpu.free_memory_measured ? "ok" : "warn");
            add(hardware, "GPU " + std::to_string(gpu.index) + " multiprocessors",
                std::to_string(gpu.multiprocessors));
            add(hardware, "GPU " + std::to_string(gpu.index) + " kernel",
                compatibility.kernel, "info");
            add(hardware, "GPU " + std::to_string(gpu.index) + " engine",
                hardware::engine_compatibility_text(gpu.compute_major, gpu.compute_minor),
                hardware::engine_compiled_for_arch(gpu.compute_major, gpu.compute_minor) ? "info" : "warn");
            add(hardware, "GPU " + std::to_string(gpu.index) + " compatibility",
                compatibility.status + (compatibility.detail.empty() ? std::string() : " (" + compatibility.detail + ")"),
                compatibility.compatible ? "ok" : "warn");
            if (!compatibility.compatible && !compatibility.action.empty())
                add(hardware, "GPU " + std::to_string(gpu.index) + " action",
                    compatibility.action, "warn");
            add(hardware, "GPU " + std::to_string(gpu.index) + " driver compatibility",
                hardware::architecture_driver_compatibility_text(
                    probe, gpu.compute_major, gpu.compute_minor),
                hardware::architecture_driver_compatible(
                    probe, gpu.compute_major, gpu.compute_minor) ? "ok" : "warn");
            add(hardware, "GPU " + std::to_string(gpu.index) + " physical qualification",
                hardware::physical_qualification_text(probe, gpu), "info");
            add(hardware, "GPU " + std::to_string(gpu.index) + " layout",
                hardware::layout_eligibility_text(gpu, memory_plan),
                gpu.free_memory_measured ? "info" : "warn");
            for (const auto& warning : gpu.warnings)
                add(hardware, "GPU " + std::to_string(gpu.index) + " warning", warning, "warn");
        }
    }
    for (const auto& warning : probe.warnings)
        add(hardware, "Probe warning", warning, "warn");
    add(hardware, "Hardware qualification",
        "detected capabilities only; physical qualification requires receipted GPU/OS/driver pairing", "info");
    add(hardware, "GPU UUIDs", "omitted by privacy policy");
    report.groups.push_back(std::move(hardware));

    Group engines{"Engines and layouts"};
    for (const auto& engine : tst::config::known_engines())
        add(engines, engine.name, engine.implemented ? "implemented" : engine.status,
            engine.implemented ? "ok" : "info");
    const bool solver12 = package_component(directory, "tst-miner-12g") ||
        package_component(directory, "tst-miner-12g.exe");
    const bool solver8 = package_component(directory, "tst-miner-8g") ||
        package_component(directory, "tst-miner-8g.exe");
    add(engines, "Layout auto", "selects from usable VRAM at launch");
    add(engines, "Layout 12G", solver12 ? "solver present" : "solver not found in this directory",
        solver12 ? "ok" : (manifest.present ? "warn" : "info"));
    add(engines, "Layout 8G", solver8 ? "solver present" : "solver not found in this directory",
        solver8 ? "ok" : (manifest.present ? "warn" : "info"));
    add(engines, "CPU reference", "available (verification and tests only)", "ok");
    report.groups.push_back(std::move(engines));

    Group configuration{"Configuration"};
    std::optional<tst::config::GuardianSettings> guardian_limits;
    try {
        const auto loaded = tst::config::load(explicit_config, profile);
        add(configuration, "Status", "valid", "ok");
        add(configuration, "File", loaded.used_config ? "discovered configuration loaded" : "built-in defaults (no file)");
        add(configuration, "Profile", loaded.profile);
        add(configuration, "Pool endpoints", std::to_string(loaded.settings.pool.endpoints.size()) +
            " endpoint(s) (values redacted)");
        add(configuration, "Pool login", loaded.settings.pool.login.empty() ? "not set" : "set (redacted)");
        add(configuration, "Worker credential", loaded.settings.pool.password.empty() ? "not set" : "set (redacted)");
        add(configuration, "Memory layout", loaded.settings.device.memory_layout);
        std::string selection = "device " + std::to_string(loaded.settings.device.index);
        if (loaded.settings.device.uuid && !loaded.settings.device.uuid->empty())
            selection = "stable UUID selected";
        if (loaded.settings.multi_gpu.enabled)
            selection = "multi_gpu " + (loaded.settings.multi_gpu.devices.empty()
                ? std::string("all detected devices")
                : std::to_string(loaded.settings.multi_gpu.devices.size()) + " selected devices");
        add(configuration, "Device selection", selection);
        add(configuration, "Engine", loaded.settings.engine.id);
        add(configuration, "Guardian", loaded.settings.guardian_requested() ? "requested" : "disabled");
        if (loaded.settings.guardian_requested()) guardian_limits = loaded.settings.guardian;
        add(configuration, "Watchdog", loaded.settings.watchdog.enabled ? "enabled" : "disabled",
            loaded.settings.watchdog.enabled ? "ok" : "warn");
        if (!loaded.warnings.empty())
            add(configuration, "Warnings", std::to_string(loaded.warnings.size()) + " preference warning(s)", "warn");
        if (!loaded.used_config)
            report.recommendations.push_back("Run ./tst-swap-miner --setup to create a named configuration.");
    } catch (const std::exception& error) {
        const auto path = explicit_config.empty() ? tst::config::discovery_config_path() : explicit_config;
        add(configuration, "Status", "invalid configuration", "error");
        add(configuration, "Detail", sanitized(error.what(), path), "error");
        report.recommendations.push_back("Run ./tst-swap-miner --validate-config PATH to inspect the failing field.");
    }
    report.groups.push_back(std::move(configuration));

    Group runtime{"Runtime and dependencies"};
    add(runtime, "NVIDIA driver library", probe.driver_available ? "available" : "not available",
        probe.driver_available ? "ok" : "warn");
    add(runtime, "CUDA toolkit", "not required at runtime", "ok");
    add(runtime, "CPU CLI", "available (this tool)", "ok");
    const bool launcher_present = package_component(directory, "tst-swap-miner") ||
        package_component(directory, "tst-swap-miner.exe") || package_component(directory, "tst-miner") ||
        package_component(directory, "tst-miner.exe");
    add(runtime, "Launcher", launcher_present ? "present" : "not beside this tool", launcher_present ? "ok" : "info");
    add(runtime, "Manifest", manifest.present ? (manifest.verified ? "present and verified" : "present with problems") :
        "not present", manifest.present ? (manifest.verified ? "ok" : "error") : "info");
    add(runtime, "Automatic upload", "never; diagnostics are local only", "ok");
    report.groups.push_back(std::move(runtime));

    Group protection{"Guardian and sensors"};
#ifdef _WIN32
    const bool nvml = nvml_available() && nvml_probe.available;
#else
    const bool nvml = nvml_probe.available;
#endif
    add(protection, "Sensor backend", nvml ? "NVML available" : "NVML not available",
        nvml ? "ok" : (probe.gpus.empty() ? "info" : "warn"));
    if (nvml) {
        add(protection, "NVML driver", nvml_probe.driver_version.empty() ? "unknown" : nvml_probe.driver_version);
        add(protection, "NVML version", nvml_probe.nvml_version.empty() ? "unknown" : nvml_probe.nvml_version);
        for (std::size_t index = 0; index < nvml_probe.devices.size() && index < 8; ++index) {
            const auto& device = nvml_probe.devices[index];
            const auto sensor = [](bool available) { return available ? "yes" : "no"; };
            add(protection, "GPU " + std::to_string(index) + " sensor coverage",
                std::string("core ") + sensor(device.core_temp) + " · hotspot " + sensor(device.hotspot_temp) +
                " · VRAM " + sensor(device.memory_temp) + " · power " + sensor(device.power) +
                " · power avg " + sensor(device.power_average) +
                " · power instant " + sensor(device.power_instantaneous) +
                " · limits " + sensor(device.power_limit) + " · energy " + sensor(device.energy_counter) +
                " · throttle " + sensor(device.throttle_reasons) +
                " · thresholds " + sensor(device.temperature_thresholds) +
                " · margin " + sensor(device.thermal_margin) + " (read-only)");
            const bool fan_supported = device.fan_status == "supported" ||
                device.fan_status == "board_percentage_only";
            const bool fan_retryable = device.fan_status == "temporarily_unavailable" ||
                device.fan_status == "device_lost" || device.fan_status == "permission_denied";
            add(protection, "GPU " + std::to_string(index) + " fan telemetry",
                fan_status_text(device.fan_status), fan_supported ? "ok" : fan_retryable ? "warn" : "info");
            add(protection, "GPU " + std::to_string(index) + " fan coverage",
                std::string("board percentage ") + sensor(device.fan_speed) +
                " · fans " + (device.fan_count ? std::to_string(device.fan_count_value) : std::string("unknown")) +
                " · individual percentage " + sensor(device.fan_individual_speed) +
                " · RPM " + sensor(device.fan_rpm) +
                " · target " + sensor(device.fan_target) +
                " · policy " + sensor(device.fan_policy) +
                " (read-only, intended-speed semantics)");
        }
        if (nvml_probe.devices.empty())
            add(protection, "Fan telemetry", "Unavailable (NVML reported no accessible device)", "info");
    } else {
        add(protection, "Fan telemetry", "Unavailable (NVML not available)", "info");
    }
    if (!nvml && !nvml_probe.error.empty() && nvml_probe.error.find(" libnvidia") == std::string::npos &&
               nvml_probe.error.find("nvml.dll") == std::string::npos) {
        add(protection, "NVML detail", sanitized(nvml_probe.error, {}), "info");
    }
    if (guardian_limits) {
        const auto& limits = *guardian_limits;
        const auto coverage = tst::console::probe_guardian_thermal(limits.pci);
        const auto check_limit = [&](const std::string& label, const std::string& key,
                                     unsigned limit, bool available) {
            const bool incompatible = limit && !available;
            add(protection, "Guardian " + label + " limit",
                tst::console::guardian_limit_text(limit, available),
                incompatible ? "error" : limit ? "ok" : "info");
            if (incompatible)
                report.recommendations.push_back(
                    "Guardian " + key + " requires an unavailable NVML sensor on the configured PCI device. "
                    "Verify the PCI address and NVIDIA driver, then rerun diagnostics. If you explicitly "
                    "accept losing this sensor's protection, set guardian." + key +
                    " to 0 in the selected profile; keep other safety limits.");
            return incompatible;
        };
        const bool core_blocked = check_limit("core", "core_c", limits.core_c, coverage.core);
        const bool hotspot_blocked = check_limit("hotspot", "hotspot_c", limits.hotspot_c, coverage.hotspot);
        const bool memory_blocked = check_limit("memory", "memory_c", limits.memory_c, coverage.memory);
        if (core_blocked || hotspot_blocked || memory_blocked) {
            if (coverage.core && !limits.core_c)
                report.recommendations.push_back(
                    "NVML core temperature is available. Consider enabling guardian.core_c (setup default 80 C) "
                    "when reviewing the thermal limits; existing limits require explicit changes.");
            add(protection, "Guardian thermal readiness",
                "Blocked: missing configured sensor(s); Guardian pauses then stops if readings remain unavailable.",
                "error");
        }
    }
    add(protection, "Thermal coverage", "per-sensor availability is checked at session start; diagnostics never heats the board");
    add(protection, "Emergency pause", "watchdog and Guardian remain opt-in and independent of diagnostics", "ok");
    report.groups.push_back(std::move(protection));

    Group advanced_group{"Advanced thermal telemetry"};
    bool advanced_config_valid = true;
    bool advanced_enabled = false;
    try {
        const auto loaded = tst::config::load(explicit_config, profile);
        advanced_enabled = loaded.settings.observatory.advanced_thermal;
    } catch (const std::exception&) {
        advanced_config_valid = false;
    }
    if (!advanced_config_valid) {
        add(advanced_group, "Aurel", "Unavailable until the configuration is valid", "warn");
    } else if (!advanced_enabled) {
        add(advanced_group, "Aurel", "Disabled (optional; enable with --advanced-thermal)", "info");
        add(advanced_group, "Mining unaffected", "NVML telemetry and mining operate normally", "ok");
    } else {
        tst::aurel::ProviderOptions options;
        options.enabled = true;
        if (launch_gpu) options.pci = launch_gpu->pci;
        options.driver_version = nvml_probe.driver_version;
        const auto advanced = tst::aurel::probe_aurel_thermal(options);
        const bool available = advanced.state == "available";
        add(advanced_group, "Aurel", advanced_state_text(advanced.state),
            available ? "ok" : "warn");
        add(advanced_group, "Driver", driver_stack_text(advanced.driver_stack,
                                                        advanced.driver_version), "info");
        add(advanced_group, "Thermal library",
            advanced.library_available ? "Available" : "Not available",
            advanced.library_available ? "ok" : "warn");
        if (available) {
            add(advanced_group, "Hotspot", advanced_sensor_text(advanced.hotspot),
                advanced.hotspot.valid ? "ok" : "warn");
            add(advanced_group, "Memory junction",
                advanced_sensor_text(advanced.memory_junction),
                advanced.memory_junction.valid ? "ok" : "warn");
            if (advanced.capability_mask_known) {
                char mask[16] = {};
                std::snprintf(mask, sizeof(mask), "0x%08X", advanced.capability_mask);
                add(advanced_group, "Capability mask", mask, "info");
            }
            if (advanced.driver_compatibility == "unqualified_driver") {
                add(advanced_group, "Driver qualification",
                    "Unqualified driver pairing; reference mapping is display-only", "warn");
            } else {
                add(advanced_group, "Driver qualification",
                    "Physically qualified reference pairing", "ok");
            }
        } else {
            add(advanced_group, "Reason", advanced_reason_text(advanced.reason), "warn");
            add(advanced_group, "Mining unaffected",
                "Optional thermal telemetry unavailable; NVML telemetry and mining continue", "ok");
            if (advanced.reason == "community_driver_has_no_genuine_advanced_thermal") {
                report.recommendations.push_back(
                    "Community NVIDIA drivers do not expose genuine hotspot or memory junction; "
                    "advanced thermal telemetry remains display-only and mining is unaffected.");
            } else {
                report.recommendations.push_back(
                    "Optional advanced thermal telemetry is unavailable; verify the NVIDIA driver "
                    "library or disable --advanced-thermal. Mining is unaffected.");
            }
        }
    }
    Group aurel_installer_group{"Aurel installer"};
    {
        tst::aurel::installer::Context install_context;
#ifndef _WIN32
        install_context.linux_supported = true;
#endif
        install_context.architecture = tst::aurel::installer::host_architecture();
        install_context.driver_version = !nvml_probe.driver_version.empty()
            ? nvml_probe.driver_version : tst::aurel::installer::detect_driver_version();
        install_context.driver_stack = tst::aurel::installer::detect_driver_stack_name();
        if (launch_gpu) {
            install_context.gpu_available = true;
            install_context.gpu_name = launch_gpu->name;
            install_context.pci = launch_gpu->pci;
        }
        const auto install_status = tst::aurel::installer::check_status(
            install_context, {}, false, false);
        if (install_status.private_verified) {
            add(aurel_installer_group, "Private installation",
                "verified (" + install_status.version_key + ")", "ok");
            add(aurel_installer_group, "Acquisition method", install_status.acquisition_method, "info");
            add(aurel_installer_group, "Package format",
                install_status.package_format +
                (install_status.package_filename.empty() ? "" : " (" + install_status.package_filename + ")"), "info");
            if (install_status.package_bytes > 0) {
                add(aurel_installer_group, "Package size",
                    std::to_string(install_status.package_bytes) + " bytes", "info");
            }
            if (install_status.repository_metadata_bytes > 0) {
                add(aurel_installer_group, "Repository metadata",
                    std::to_string(install_status.repository_metadata_bytes) + " bytes"
                    + (install_status.metadata_network_bytes > 0 ? " (network " +
                        std::to_string(install_status.metadata_network_bytes) + " bytes)" : ""), "info");
            }
            if (install_status.total_network_bytes > 0) {
                add(aurel_installer_group, "Total network",
                    std::to_string(install_status.total_network_bytes) + " bytes", "info");
            }
            if (install_status.network_accounting_present) {
                add(aurel_installer_group, "Application payload",
                    std::to_string(install_status.application_payload_bytes) + " bytes", "info");
                add(aurel_installer_group, "Network transport",
                    std::to_string(install_status.network_transport_bytes) + " bytes (headers " +
                    std::to_string(install_status.network_header_bytes) + " bytes)", "info");
                add(aurel_installer_group, "Transport overhead",
                    std::to_string(install_status.transport_overhead_bytes) + " bytes; failed attempts " +
                    std::to_string(install_status.failed_attempt_bytes) + " bytes", "info");
                add(aurel_installer_group, "Cache I/O",
                    "read " + std::to_string(install_status.cache_read_bytes) + " bytes, write " +
                    std::to_string(install_status.cache_write_bytes) + " bytes", "info");
                add(aurel_installer_group, "Network accounting",
                    install_status.network_accounting_complete ? "complete" : "incomplete (observed lower bound)",
                    install_status.network_accounting_complete ? "ok" : "warn");
            }
            if (install_status.installation_duration_ms > 0) {
                add(aurel_installer_group, "Installation duration",
                    std::to_string(install_status.installation_duration_ms) + " ms", "info");
            }
            if (!install_status.repository_identity.empty()) {
                add(aurel_installer_group, "Repository", install_status.repository_identity, "info");
            }
            if (!install_status.signing_key_fingerprint.empty()) {
                add(aurel_installer_group, "Signing key",
                    install_status.signing_key_fingerprint +
                    (install_status.signing_key_uid.empty() ? "" : " (" + install_status.signing_key_uid + ")"), "info");
            }
            if (!install_status.cache_utilization.empty()) {
                add(aurel_installer_group, "Cache utilization", install_status.cache_utilization, "info");
            }
            if (!install_status.fallback_reason.empty()) {
                add(aurel_installer_group, "Fallback reason", install_status.fallback_reason, "info");
            }
            if (!install_status.library_sha256.empty()) {
                add(aurel_installer_group, "Library SHA-256", install_status.library_sha256, "info");
            }
            if (!install_status.package_sha256.empty()) {
                add(aurel_installer_group, "Package SHA-256", install_status.package_sha256, "info");
            }
        } else if (install_status.private_installed) {
            add(aurel_installer_group, "Private installation", "invalid (" +
                (install_status.private_reason.empty() ? std::string("verification_failed") :
                 install_status.private_reason) + ")", "warn");
        } else {
            add(aurel_installer_group, "Private installation", "not installed", "info");
            add(aurel_installer_group, "Lightweight package",
                "not queried by diagnostics (local read-only report; no network)", "info");
        }
    }
    report.groups.push_back(std::move(advanced_group));
    report.groups.push_back(std::move(aurel_installer_group));

    Group local{"Observatory and statistics"};
    try {
        const auto loaded = tst::config::load(explicit_config, profile);
        if (loaded.settings.observatory.monitor_port)
            add(local, "Observatory", "configured on loopback port " +
                std::to_string(*loaded.settings.observatory.monitor_port) + " (not opened here)", "ok");
        else
            add(local, "Observatory", "disabled by default");
        add(local, "Persistent statistics", loaded.settings.statistics.persist ? "enabled" : "disabled",
            loaded.settings.statistics.persist ? "ok" : "info");
        if (loaded.settings.statistics.persist) {
            const auto default_path = tst::config::default_statistics_path();
            std::error_code ec;
            const bool exists = !default_path.empty() && std::filesystem::is_regular_file(default_path, ec) && !ec;
            add(local, "Statistics file", exists ? "present (path redacted)" : "will be created on first session");
        }
        add(local, "Electricity cost", loaded.settings.statistics.electricity_rate_per_kwh ?
            "configured (optional estimate)" : "not configured");
        add(local, "Node monitor", loaded.settings.node.enabled ? "enabled (loopback read-only)" : "disabled by default");
    } catch (...) {
        add(local, "Observatory", "unavailable until the configuration is valid", "warn");
    }
    report.groups.push_back(std::move(local));

    Group package{"Package integrity"};
    if (manifest.present) {
        add(package, "Manifest version", manifest.version.empty() ? "unknown" : manifest.version);
        add(package, "Verification", manifest_detail, manifest.verified ? "ok" : "error");
        for (const auto& failure : manifest.failures) add(package, "Problem", failure, "error");
        if (!manifest.version.empty() && manifest.version != tst::version)
            add(package, "Version mismatch", "manifest " + manifest.version + " vs running " + std::string(tst::version), "warn");
    } else {
        add(package, "Verification", manifest_detail, "info");
        add(package, "Note", "integrity checks run automatically when a release manifest is present");
    }
    report.groups.push_back(std::move(package));

    if (!probe.driver_available || probe.status != hardware::ProbeStatus::ready) {
        if (probe.status == hardware::ProbeStatus::driver_unavailable) {
            report.recommendations.push_back(
                "Install an official NVIDIA R580+ driver with CUDA 13.x driver API support (API 13000+); "
                "a CUDA toolkit is not required.");
        } else if (probe.status == hardware::ProbeStatus::unsupported_driver) {
            report.recommendations.push_back(
                "The NVIDIA driver library is incomplete or incompatible; update or reinstall an official "
                "NVIDIA R580+ driver with CUDA 13.x driver API support.");
        } else if (probe.status == hardware::ProbeStatus::driver_init_failed) {
            report.recommendations.push_back(
                "NVIDIA driver initialization failed; verify the official driver installation, kernel module "
                "and GPU visibility, then retry.");
        } else {
            report.recommendations.push_back(
                "The NVIDIA driver device query failed; verify GPU visibility and driver state, then retry.");
        }
    } else if (probe.gpus.empty()) {
        report.recommendations.push_back("Connect an NVIDIA GPU and verify it is visible to the driver.");
    } else if (!launch_gpu) {
        report.recommendations.push_back(
            "GPU 0 could not be discovered; launch admission is bound to fixed solver ordinal 0.");
    } else {
        const auto launch = hardware::evaluate_launch_compatibility(probe, *launch_gpu);
        if (!launch.compatible) {
            report.recommendations.push_back(
                "Mining cannot start: " + launch.detail +
                (launch.action.empty() ? std::string() : ". " + launch.action));
        }
        for (const auto& gpu : probe.gpus) {
            if (gpu.compute_major == 8 && gpu.compute_minor == 9)
                report.recommendations.push_back(
                    "RTX 40-series (sm_89) builds exist but community verification is still pending.");
            else if (gpu.compute_major == 12)
                report.recommendations.push_back(
                    "RTX 50-series (sm_120) builds exist but community verification is still pending.");
            else if (!(gpu.compute_major == 8 && gpu.compute_minor == 6))
                report.recommendations.push_back(
                    "This GPU architecture is not release-qualified; detection is not a support claim.");
        }
    }
    if (manifest.present && !manifest.verified)
        report.recommendations.push_back(
            "Re-extract the release package from the published archive; do not run a failed integrity check.");
    if (!nvml && !probe.gpus.empty())
        report.recommendations.push_back(
            "Optional NVML is unavailable (not a CUDA driver incompatibility); Guardian thermal limits require NVML sensors.");
    if (report.recommendations.empty())
        report.recommendations.push_back("No action required. Use --setup for a guided configuration.");

    report.redactions = {
        "wallet and pool login values", "worker credentials", "pool endpoint hostnames",
        "GPU UUIDs", "personal filesystem paths", "hostname and username", "environment variables"};
    mark_errors(report);
    return report;
}

std::string render_human(const Report& report, unsigned width, bool color, bool unicode) {
    if (width < 24) width = 24;
    Block block;
    block.push_back(rule_line("TST Swap Miner", mauve, width, unicode));
    block.push_back({});
    Line header;
    header.push_back({" " + std::string(tst::mocha), lavender});
    header.push_back({"  ·  ", surface});
    header.push_back({"DIAGNOSTICS", sapphire});
    block.push_back(header);
    for (const auto& line : wrap(report.version + "  ·  " + report.platform,
                                 width > 2 ? width - 2 : width, unicode))
        block.push_back({{" " + line, subtext}});
    block.push_back({});

    for (const auto& group : report.groups) {
        block.push_back(rule_line(group.title, blue, width, unicode));
        unsigned label_column = 0;
        for (const auto& item : group.items)
            label_column = std::max(label_column, static_cast<unsigned>(visible_width(item.label)));
        if (width < 48 && label_column * 2 > width) {
            for (const auto& item : group.items) {
                const auto rgb = item.state == "ok" ? green : item.state == "warn" ? yellow :
                    item.state == "error" ? red : text;
                block.push_back(Line{{" ", text}, {item.label, overlay}});
                for (const auto& row : wrap(item.value, width > 5 ? width - 5 : width, unicode))
                    block.push_back(Line{{"   ", text}, {row, rgb}});
            }
        } else {
            for (const auto& item : group.items) {
                const auto rgb = item.state == "ok" ? green : item.state == "warn" ? yellow :
                    item.state == "error" ? red : text;
                const auto label_width = static_cast<unsigned>(visible_width(item.label));
                const auto remaining = width > label_column + 4 ? width - label_column - 4 : 8;
                const auto lines = wrap(item.value, remaining, unicode);
                const auto padded = " " + item.label + std::string(label_column - label_width, ' ');
                if (lines.empty()) {
                    block.push_back(field_line(padded, "", rgb));
                    continue;
                }
                block.push_back(field_line(padded, lines.front(), rgb));
                for (std::size_t i = 1; i < lines.size(); ++i)
                    block.push_back(Line{{std::string(label_column + 3, ' '), text}, {lines[i], rgb}});
            }
        }
        block.push_back({});
    }

    block.push_back(rule_line("Recommendations", yellow, width, unicode));
    const std::string bullet = unicode ? "• " : "- ";
    for (const auto& recommendation : report.recommendations) {
        const auto lines = wrap(recommendation, width > 4 ? width - 4 : width, unicode);
        if (lines.empty()) continue;
        Line first{{" " + bullet, yellow}, {lines.front(), text}};
        block.push_back(first);
        for (std::size_t i = 1; i < lines.size(); ++i)
            block.push_back(Line{{"    ", text}, {lines[i], text}});
    }
    block.push_back({});
    block.push_back(rule_line("", surface, width, unicode));
    for (const auto& line : wrap(
             "Local only: no upload, account or telemetry. Wallet, credentials, endpoints, UUIDs and personal paths are redacted.",
             width > 2 ? width - 2 : width, unicode))
        block.push_back(Line{{" " + line, overlay}});

    std::string out;
    for (const auto& line : block) {
        for (const auto& span : line)
            out += paint(unicode ? span.text : ascii_fallback(span.text), span.rgb, color);
        out += '\n';
    }
    return out;
}

std::string to_json(const Report& report) {
    std::ostringstream out;
    out << "{\n"
        << "  \"format\": \"tst-miner-diagnostics-v1\",\n"
        << "  \"version\": " << json_quote(report.version) << ",\n"
        << "  \"build_identity\": " << json_quote(report.build) << ",\n"
        << "  \"platform\": " << json_quote(report.platform) << ",\n"
        << "  \"package\": " << json_quote(report.package_mode) << ",\n"
        << "  \"driver_available\": " << (report.driver_available ? "true" : "false") << ",\n"
        << "  \"healthy\": " << (report.has_error ? "false" : "true") << ",\n"
        << "  \"groups\": [\n";
    for (std::size_t g = 0; g < report.groups.size(); ++g) {
        const auto& group = report.groups[g];
        out << "    {\"title\": " << json_quote(group.title) << ", \"items\": [\n";
        for (std::size_t i = 0; i < group.items.size(); ++i) {
            const auto& item = group.items[i];
            out << "      {\"label\": " << json_quote(item.label)
                << ", \"value\": " << json_quote(item.value)
                << ", \"state\": " << json_quote(item.state) << "}";
            if (i + 1 != group.items.size()) out << ',';
            out << '\n';
        }
        out << "    ]}";
        if (g + 1 != report.groups.size()) out << ',';
        out << '\n';
    }
    out << "  ],\n  \"recommendations\": [";
    for (std::size_t i = 0; i < report.recommendations.size(); ++i) {
        if (i) out << ", ";
        out << json_quote(report.recommendations[i]);
    }
    out << "],\n  \"redactions\": [";
    for (std::size_t i = 0; i < report.redactions.size(); ++i) {
        if (i) out << ", ";
        out << json_quote(report.redactions[i]);
    }
    out << "]\n}\n";
    return out.str();
}

namespace {
bool write_atomic(const std::filesystem::path& path, std::string_view data, std::string& error) {
    try {
        if (path.empty()) { error = "empty export path"; return false; }
        if (!path.parent_path().empty()) {
            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(), ec);
            if (ec) { error = "cannot create export directory"; return false; }
        }
        auto temporary = path;
        temporary += ".tmp";
        {
            std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
            file.write(data.data(), static_cast<std::streamsize>(data.size()));
            file.flush();
            if (!file) { error = "cannot write export file"; return false; }
        }
        std::error_code ec;
#ifdef _WIN32
        std::filesystem::remove(path, ec);
#endif
        std::filesystem::rename(temporary, path, ec);
        if (ec) {
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
            error = "cannot replace export file";
            return false;
        }
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}
} // namespace

int run_diagnostics(const std::filesystem::path& explicit_config, const std::string& profile,
                    const std::filesystem::path& export_path) {
    const auto report = collect(explicit_config, profile);
    const bool color = use_color("auto");
    const bool unicode = use_unicode("auto");
    std::cout << render_human(report, terminal_width(), color, unicode);
    if (!export_path.empty()) {
        std::cout << "\nExport preview (redacted JSON):\n"
                  << "  identity, hardware, engines, configuration, runtime, protection,\n"
                  << "  observatory, statistics, package integrity and recommendations.\n"
                  << "  Excluded: wallet, credentials, pool endpoints, GPU UUIDs, personal\n"
                  << "  paths, hostname, username and environment values.\n";
        const auto document = to_json(report);
        std::string error;
        if (!write_atomic(export_path, document, error)) {
            std::cerr << "tst-swap-miner: diagnostics export failed: " << error << '\n';
            return 2;
        }
        std::cout << "Diagnostics export written: " << export_path.string() << " ("
                  << document.size() << " bytes)\n";
    }
    return report.has_error ? 1 : 0;
}

} // namespace tst::diagnostics
