// SPDX-License-Identifier: GPL-3.0-or-later
#include "pool_telemetry.hpp"
#include "aurel_thermal.hpp"
#include "energy_accounting.hpp"
#include "nvml_abi.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <cstring>
#include <exception>
#include <mutex>
#include <thread>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#ifndef LOAD_LIBRARY_SEARCH_SYSTEM32
#define LOAD_LIBRARY_SEARCH_SYSTEM32 0x00000800
#endif
#else
#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace tst::console {
namespace {
using Clock = std::chrono::steady_clock;
using telemetry::EnergyAccounting;
using telemetry::EnergyCounterSource;
using telemetry::EnergyPowerSource;
using telemetry::EnergySource;
using telemetry::EnergyTotals;

constexpr double gib = 1024.0 * 1024.0 * 1024.0;

struct NvmlApi {
    using InitFn = nvmlReturn_t (*)();
    using ShutdownFn = nvmlReturn_t (*)();
    using CountFn = nvmlReturn_t (*)(unsigned int*);
    using HandleByPciFn = nvmlReturn_t (*)(const char*, nvmlDevice_t*);
    using HandleByIndexFn = nvmlReturn_t (*)(unsigned int, nvmlDevice_t*);
    using TemperatureFn = nvmlReturn_t (*)(nvmlDevice_t, nvmlTemperatureSensors_t, unsigned int*);
    using TemperatureVFn = nvmlReturn_t (*)(nvmlDevice_t, nvmlTemperature_t*);
    using ThresholdFn = nvmlReturn_t (*)(nvmlDevice_t, nvmlTemperatureThresholds_t, unsigned int*);
    using MarginFn = nvmlReturn_t (*)(nvmlDevice_t, nvmlMarginTemperature_t*);
    using ThermalSettingsFn = nvmlReturn_t (*)(nvmlDevice_t, unsigned int, nvmlGpuThermalSettings_t*);
    using FieldValuesFn = nvmlReturn_t (*)(nvmlDevice_t, int, nvmlFieldValue_t*);
    using PowerFn = nvmlReturn_t (*)(nvmlDevice_t, unsigned int*);
    using EnergyFn = nvmlReturn_t (*)(nvmlDevice_t, unsigned long long*);
    using PowerLimitFn = nvmlReturn_t (*)(nvmlDevice_t, unsigned int*);
    using PowerConstraintsFn = nvmlReturn_t (*)(nvmlDevice_t, unsigned int*, unsigned int*);
    using ThrottleFn = nvmlReturn_t (*)(nvmlDevice_t, unsigned long long*);
    using NameFn = nvmlReturn_t (*)(nvmlDevice_t, char*, unsigned int);
    using ArchitectureFn = nvmlReturn_t (*)(nvmlDevice_t, unsigned int*);
    using CudaComputeFn = nvmlReturn_t (*)(nvmlDevice_t, int*, int*);
    using BoardIdFn = nvmlReturn_t (*)(nvmlDevice_t, unsigned int*);
    using SystemVersionFn = nvmlReturn_t (*)(char*, unsigned int);
    using ClockInfoFn = nvmlReturn_t (*)(nvmlDevice_t, unsigned int, unsigned int*);
    using MemoryInfoFn = nvmlReturn_t (*)(nvmlDevice_t, nvmlMemory_t*);
    using UtilizationFn = nvmlReturn_t (*)(nvmlDevice_t, nvmlUtilization_t*);
    using FanSpeedFn = nvmlReturn_t (*)(nvmlDevice_t, unsigned int*);
    using NumFansFn = nvmlReturn_t (*)(nvmlDevice_t, unsigned int*);
    using FanSpeedV2Fn = nvmlReturn_t (*)(nvmlDevice_t, unsigned int, unsigned int*);
    using FanSpeedRpmFn = nvmlReturn_t (*)(nvmlDevice_t, nvmlFanSpeedInfo_t*);
    using TargetFanSpeedFn = nvmlReturn_t (*)(nvmlDevice_t, unsigned int, unsigned int*);
    using FanControlPolicyFn = nvmlReturn_t (*)(nvmlDevice_t, unsigned int, nvmlFanControlPolicy_t*);

#ifdef _WIN32
    HMODULE library = nullptr;
#else
    void* library = nullptr;
#endif
    bool initialized = false;
    bool library_found = false;
    bool required_symbols = false;
    std::string library_path;
    std::string driver_version;
    std::string nvml_version;
    std::string error;

    InitFn init = nullptr;
    ShutdownFn shutdown = nullptr;
    CountFn get_count = nullptr;
    HandleByPciFn handle_by_pci = nullptr;
    HandleByIndexFn handle_by_index = nullptr;
    TemperatureFn temperature = nullptr;
    TemperatureVFn temperature_v = nullptr;
    ThresholdFn threshold = nullptr;
    MarginFn margin = nullptr;
    ThermalSettingsFn thermal_settings = nullptr;
    FieldValuesFn field_values = nullptr;
    PowerFn power_usage = nullptr;
    EnergyFn total_energy = nullptr;
    PowerLimitFn power_limit = nullptr;
    PowerLimitFn enforced_power_limit = nullptr;
    PowerLimitFn power_default_limit = nullptr;
    PowerConstraintsFn power_constraints = nullptr;
    ThrottleFn throttle_reasons = nullptr;
    ThrottleFn supported_throttle_reasons = nullptr;
    NameFn device_name = nullptr;
    NameFn device_uuid = nullptr;
    NameFn board_part_number = nullptr;
    ArchitectureFn architecture = nullptr;
    CudaComputeFn cuda_compute = nullptr;
    BoardIdFn board_id = nullptr;
    ClockInfoFn clock_info = nullptr;
    MemoryInfoFn memory_info = nullptr;
    UtilizationFn utilization = nullptr;
    SystemVersionFn system_driver_version = nullptr;
    SystemVersionFn system_nvml_version = nullptr;
    FanSpeedFn fan_speed = nullptr;
    NumFansFn num_fans = nullptr;
    FanSpeedV2Fn fan_speed_v2 = nullptr;
    FanSpeedRpmFn fan_speed_rpm = nullptr;
    TargetFanSpeedFn target_fan_speed = nullptr;
    FanControlPolicyFn fan_control_policy = nullptr;

    template <class Fn> Fn resolve(const char* name) const {
#ifdef _WIN32
        return reinterpret_cast<Fn>(GetProcAddress(library, name));
#else
        return reinterpret_cast<Fn>(dlsym(library, name));
#endif
    }

    bool open_library() {
#ifdef _WIN32
#ifdef TST_ALLOW_SYNTHETIC_NVML
        const char* override_path = std::getenv("TST_NVML_LIBRARY");
        if (override_path && *override_path) {
            const int size = MultiByteToWideChar(CP_UTF8, 0, override_path, -1, nullptr, 0);
            if (size <= 0) {
                error = "TST_NVML_LIBRARY path is not valid UTF-8";
                return false;
            }
            std::wstring wide(static_cast<std::size_t>(size), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, override_path, -1, wide.data(), size);
            if (!wide.empty() && wide.back() == L'\0') wide.pop_back();
            library_path = override_path;
            library = LoadLibraryExW(wide.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR);
            if (!library) {
                error = "NVML runtime library " + library_path + " is not available";
                return false;
            }
        } else {
            library = LoadLibraryExW(L"nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            library_path = "nvml.dll";
        }
#else
        library = LoadLibraryExW(L"nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        library_path = "nvml.dll";
#endif
        if (!library) {
            error = "NVML runtime library nvml.dll is not available";
            return false;
        }
#else
        std::string requested = "libnvidia-ml.so.1";
        if (const char* override_path = std::getenv("TST_NVML_LIBRARY");
            override_path && *override_path) {
            // Explicit override is intended for deterministic fake-NVML tests
            // and diagnostics. Restrict it to a non-writable regular file and
            // never use it to select an untrusted shared object implicitly.
            struct stat info {};
            if (override_path[0] != '/' || ::stat(override_path, &info) != 0 ||
                !S_ISREG(info.st_mode) || (info.st_mode & S_IWOTH) != 0 ||
                info.st_uid != ::geteuid()) {
                error = "TST_NVML_LIBRARY must name an owned, non-world-writable regular absolute file";
                return false;
            }
            requested = override_path;
        }
        library = dlopen(requested.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!library && requested == "libnvidia-ml.so.1") {
            requested = "libnvidia-ml.so";
            library = dlopen(requested.c_str(), RTLD_NOW | RTLD_LOCAL);
        }
        library_path = requested;
        if (!library) {
            error = "NVML runtime library " + requested + " is not available";
            return false;
        }
#endif
        library_found = true;
        return true;
    }

    std::string availability_status() const {
        if (!library_found) return "runtime_unavailable";
        if (!required_symbols) return "runtime_unsupported";
        if (!initialized) return "runtime_unavailable";
        return "available";
    }

    void initialize() {
        if (!open_library()) return;
        init = resolve<InitFn>("nvmlInit_v2");
        if (!init) init = resolve<InitFn>("nvmlInit");
        shutdown = resolve<ShutdownFn>("nvmlShutdown");
        if (!init || !shutdown) {
            error = "NVML runtime is missing required init/shutdown symbols";
            return;
        }
        required_symbols = true;
        get_count = resolve<CountFn>("nvmlDeviceGetCount_v2");
        handle_by_pci = resolve<HandleByPciFn>("nvmlDeviceGetHandleByPciBusId_v2");
        if (!handle_by_pci)
            handle_by_pci = resolve<HandleByPciFn>("nvmlDeviceGetHandleByPciBusId");
        handle_by_index = resolve<HandleByIndexFn>("nvmlDeviceGetHandleByIndex_v2");
        temperature = resolve<TemperatureFn>("nvmlDeviceGetTemperature");
        temperature_v = resolve<TemperatureVFn>("nvmlDeviceGetTemperatureV");
        threshold = resolve<ThresholdFn>("nvmlDeviceGetTemperatureThreshold");
        margin = resolve<MarginFn>("nvmlDeviceGetMarginTemperature");
        thermal_settings = resolve<ThermalSettingsFn>("nvmlDeviceGetThermalSettings");
        field_values = resolve<FieldValuesFn>("nvmlDeviceGetFieldValues");
        power_usage = resolve<PowerFn>("nvmlDeviceGetPowerUsage");
        total_energy = resolve<EnergyFn>("nvmlDeviceGetTotalEnergyConsumption");
        power_limit = resolve<PowerLimitFn>("nvmlDeviceGetPowerManagementLimit");
        enforced_power_limit = resolve<PowerLimitFn>("nvmlDeviceGetEnforcedPowerLimit");
        power_default_limit = resolve<PowerLimitFn>("nvmlDeviceGetPowerManagementDefaultLimit");
        power_constraints = resolve<PowerConstraintsFn>("nvmlDeviceGetPowerManagementLimitConstraints");
        throttle_reasons = resolve<ThrottleFn>("nvmlDeviceGetCurrentClocksThrottleReasons");
        supported_throttle_reasons = resolve<ThrottleFn>("nvmlDeviceGetSupportedClocksThrottleReasons");
        device_name = resolve<NameFn>("nvmlDeviceGetName");
        device_uuid = resolve<NameFn>("nvmlDeviceGetUUID");
        board_part_number = resolve<NameFn>("nvmlDeviceGetBoardPartNumber");
        architecture = resolve<ArchitectureFn>("nvmlDeviceGetArchitecture");
        cuda_compute = resolve<CudaComputeFn>("nvmlDeviceGetCudaComputeCapability");
        board_id = resolve<BoardIdFn>("nvmlDeviceGetBoardId");
        clock_info = resolve<ClockInfoFn>("nvmlDeviceGetClockInfo");
        memory_info = resolve<MemoryInfoFn>("nvmlDeviceGetMemoryInfo");
        utilization = resolve<UtilizationFn>("nvmlDeviceGetUtilizationRates");
        system_driver_version = resolve<SystemVersionFn>("nvmlSystemGetDriverVersion");
        system_nvml_version = resolve<SystemVersionFn>("nvmlSystemGetNVMLVersion");
        // Fan queries are optional. None of these symbols is required for
        // initialization, mining, Guardian, Observatory or Aurel operation.
        fan_speed = resolve<FanSpeedFn>("nvmlDeviceGetFanSpeed");
        num_fans = resolve<NumFansFn>("nvmlDeviceGetNumFans");
        fan_speed_v2 = resolve<FanSpeedV2Fn>("nvmlDeviceGetFanSpeed_v2");
        fan_speed_rpm = resolve<FanSpeedRpmFn>("nvmlDeviceGetFanSpeedRPM");
        target_fan_speed = resolve<TargetFanSpeedFn>("nvmlDeviceGetTargetFanSpeed");
        fan_control_policy = resolve<FanControlPolicyFn>("nvmlDeviceGetFanControlPolicy_v2");

        const nvmlReturn_t rc = init();
        if (rc != NVML_SUCCESS) {
            error = "nvmlInit returned " + std::to_string(static_cast<int>(rc));
            return;
        }
        initialized = true;
        char buffer[256]{};
        if (system_driver_version && system_driver_version(buffer, sizeof(buffer)) == NVML_SUCCESS)
            driver_version = buffer;
        buffer[0] = '\0';
        if (system_nvml_version && system_nvml_version(buffer, sizeof(buffer)) == NVML_SUCCESS)
            nvml_version = buffer;
    }

    ~NvmlApi() {
        if (initialized && shutdown) shutdown();
        if (!library) return;
#ifdef _WIN32
        FreeLibrary(library);
#else
        dlclose(library);
#endif
    }
};

NvmlApi& runtime() {
    static NvmlApi api;
    return api;
}

bool ensure_initialized(NvmlApi& api) {
    static std::once_flag once;
    std::call_once(once, [&] { api.initialize(); });
    return api.initialized;
}

bool plausible_temperature(double value) {
    return std::isfinite(value) && value >= -100.0 && value <= 200.0;
}

std::string validity_for(nvmlReturn_t rc) {
    switch (rc) {
    case NVML_SUCCESS: return "valid";
    case NVML_ERROR_NOT_SUPPORTED: return "unsupported";
    case NVML_ERROR_FUNCTION_NOT_FOUND:
    case NVML_ERROR_LIBRARY_NOT_FOUND: return "missing_symbol";
    case NVML_ERROR_NO_PERMISSION: return "permission_denied";
    case NVML_ERROR_ARGUMENT_VERSION_MISMATCH: return "version_mismatch";
    case NVML_ERROR_TIMEOUT:
    case NVML_ERROR_NOT_READY: return "temporarily_unavailable";
    case NVML_ERROR_GPU_IS_LOST: return "device_lost";
    case NVML_ERROR_UNINITIALIZED:
    case NVML_ERROR_DRIVER_NOT_LOADED: return "unavailable";
    default: return "invalid";
    }
}

std::string freshness_for_validity(const std::string& validity, bool timestamp_known) {
    if (validity == "valid") return timestamp_known ? "fresh" : "timestamp_unknown";
    if (validity == "cached") return "cached";
    if (validity == "stale") return "stale";
    if (validity == "invalid") return "invalid";
    if (validity == "temporarily_unavailable") return "unavailable";
    return "unsupported";
}

SensorInfo sensor_info(std::string source, std::string qualification, std::string validity = "valid") {
    SensorInfo info;
    info.source = std::move(source);
    info.validity = validity;
    info.qualification = std::move(qualification);
    info.freshness = freshness_for_validity(info.validity, false);
    return info;
}

SensorInfo failed_sensor(std::string source, std::string qualification, nvmlReturn_t rc) {
    auto info = sensor_info(std::move(source), std::move(qualification), validity_for(rc));
    info.freshness = freshness_for_validity(info.validity, false);
    return info;
}

constexpr unsigned int kMaxFanCount = 32;
constexpr auto kFanPollInterval = std::chrono::seconds(2);

bool plausible_fan_percent(double value) {
    return std::isfinite(value) && value >= 0.0 && value <= 10000.0;
}

bool plausible_fan_rpm(double value) {
    return std::isfinite(value) && value >= 0.0 && value <= 1000000.0;
}

SensorInfo fan_sensor_info(std::string source, std::string validity = "valid") {
    SensorInfo info;
    info.source = std::move(source);
    info.validity = std::move(validity);
    info.qualification = "vendor_reported";
    info.display_only = true;
    if (info.validity == "valid") {
        info.freshness = "collection_time_only";
        info.sample_age_ms = 0;
    } else {
        info.freshness = freshness_for_validity(info.validity, false);
    }
    return info;
}

SensorInfo fan_failed_sensor(std::string source, nvmlReturn_t rc) {
    auto info = fan_sensor_info(std::move(source), validity_for(rc));
    info.return_code = static_cast<int>(rc);
    info.has_return_code = true;
    return info;
}

bool terminal_fan_rc(nvmlReturn_t rc, bool indexed, std::string& validity) {
    switch (rc) {
    case NVML_ERROR_NOT_SUPPORTED:
        validity = "unsupported";
        return true;
    case NVML_ERROR_FUNCTION_NOT_FOUND:
        validity = "missing_symbol";
        return true;
    case NVML_ERROR_ARGUMENT_VERSION_MISMATCH:
        validity = "version_mismatch";
        return true;
    case NVML_ERROR_INVALID_ARGUMENT:
        if (!indexed) return false;
        validity = "invalid";
        return true;
    default:
        return false;
    }
}

struct FanTerminalState {
    std::string speed, rpm, target, policy;
};

struct FanPoll {
    bool have = false;
    Clock::time_point sampled_at{};
    std::int64_t sampled_unix_ms = 0;
    std::optional<double> board_speed;
    SensorInfo board_sensor;
    std::optional<std::uint64_t> count;
    SensorInfo count_sensor;
    std::vector<FanSample> fans;
};

void mark_cached_fan_sensor(SensorInfo& info, std::int64_t age_ms) {
    if (info.validity != "valid") return;
    info.repeated_cached = true;
    info.sample_age_ms = age_ms;
    if (age_ms > 5000) {
        info.validity = "stale";
        info.freshness = "stale";
    } else {
        info.freshness = "cached";
    }
}

void apply_fan_poll(BoardSample& sample, const FanPoll& poll, bool cached, std::int64_t age_ms) {
    sample.fan_sampled_unix_ms = poll.sampled_unix_ms;
    sample.fan_count = poll.count;
    sample.fan_count_sensor = poll.count_sensor;
    sample.fan_speed_percent = poll.board_speed;
    sample.fan_speed_sensor = poll.board_sensor;
    sample.fans = poll.fans;
    if (!cached) return;
    mark_cached_fan_sensor(sample.fan_count_sensor, age_ms);
    if (sample.fan_count_sensor.validity == "stale") sample.fan_count.reset();
    mark_cached_fan_sensor(sample.fan_speed_sensor, age_ms);
    if (sample.fan_speed_sensor.validity == "stale") sample.fan_speed_percent.reset();
    for (auto& fan : sample.fans) {
        mark_cached_fan_sensor(fan.speed_sensor, age_ms);
        if (fan.speed_sensor.validity == "stale") fan.speed_percent.reset();
        mark_cached_fan_sensor(fan.rpm_sensor, age_ms);
        if (fan.rpm_sensor.validity == "stale") fan.speed_rpm.reset();
        mark_cached_fan_sensor(fan.target_sensor, age_ms);
        if (fan.target_sensor.validity == "stale") fan.target_percent.reset();
        mark_cached_fan_sensor(fan.policy_sensor, age_ms);
        if (fan.policy_sensor.validity == "stale") fan.control_policy.reset();
    }
}

SensorInfo provider_sensor_info(const aurel::SensorTelemetry& telemetry) {
    SensorInfo info;
    info.source = telemetry.source.empty() ? "aurel_thermal" : telemetry.source;
    info.validity = telemetry.validity;
    info.qualification = telemetry.qualification;
    info.freshness = telemetry.freshness;
    info.latency_us = telemetry.latency_us;
    info.sample_age_ms = telemetry.validity == "valid" ? 0 : -1;
    info.reason = telemetry.reason;
    info.return_code = telemetry.return_code;
    info.has_return_code = telemetry.has_return_code;
    info.display_only = telemetry.display_only;
    return info;
}

void apply_provider_reading(BoardSample& sample, const aurel::ProviderTelemetry& provider) {
    sample.advanced_thermal = provider;
    if (!provider.enabled) return;
    if (!sample.hotspot_c) {
        sample.hotspot_sensor = provider_sensor_info(provider.hotspot);
        if (provider.hotspot.valid) sample.hotspot_c = provider.hotspot.celsius;
        else sample.hotspot_c.reset();
    }
    sample.memory_junction_sensor = provider_sensor_info(provider.memory_junction);
    if (provider.memory_junction.valid) sample.memory_junction_c = provider.memory_junction.celsius;
    else sample.memory_junction_c.reset();
    if (sample.temperature && sample.hotspot_c)
        sample.hotspot_delta_c = *sample.hotspot_c - *sample.temperature;
    else
        sample.hotspot_delta_c.reset();
}

enum FieldSlot {
    field_memory_temp = 0,
    field_gpu_temp,
    field_power_average,
    field_power_instant,
    field_shutdown_tlimit,
    field_slowdown_tlimit,
    field_mem_max_tlimit,
    field_gpu_max_tlimit,
    field_energy,
    field_slot_count
};

struct FieldSpec {
    FieldSlot slot;
    unsigned int id;
    unsigned int scope_id;
};

constexpr std::array<FieldSpec, field_slot_count> field_specs{{
    {field_memory_temp, NVML_FI_DEV_MEMORY_TEMP, NVML_FI_POWER_SCOPE_GPU_ONLY},
    {field_gpu_temp, NVML_FI_DEV_GPU_TEMP, NVML_FI_POWER_SCOPE_GPU_ONLY},
    {field_power_average, NVML_FI_DEV_POWER_AVERAGE, NVML_FI_POWER_SCOPE_GPU_ONLY},
    {field_power_instant, NVML_FI_DEV_POWER_INSTANT, NVML_FI_POWER_SCOPE_GPU_ONLY},
    {field_shutdown_tlimit, NVML_FI_DEV_TEMPERATURE_SHUTDOWN_TLIMIT, NVML_FI_POWER_SCOPE_GPU_ONLY},
    {field_slowdown_tlimit, NVML_FI_DEV_TEMPERATURE_SLOWDOWN_TLIMIT, NVML_FI_POWER_SCOPE_GPU_ONLY},
    {field_mem_max_tlimit, NVML_FI_DEV_TEMPERATURE_MEM_MAX_TLIMIT, NVML_FI_POWER_SCOPE_GPU_ONLY},
    {field_gpu_max_tlimit, NVML_FI_DEV_TEMPERATURE_GPU_MAX_TLIMIT, NVML_FI_POWER_SCOPE_GPU_ONLY},
    {field_energy, NVML_FI_DEV_ENERGY, NVML_FI_POWER_SCOPE_GPU_ONLY},
}};

struct FieldMeta {
    bool present = false;
    bool timestamp_known = false;
    std::int64_t timestamp_us = 0;
    std::int64_t latency_us = 0;
    std::int64_t age_ms = -1;
    bool fresh = false;
    bool repeated_cached = false;
    std::string validity = "unsupported";
};

struct FieldReadings {
    std::array<std::optional<double>, field_slot_count> numbers;
    std::optional<std::uint64_t> energy_mj;
    std::array<FieldMeta, field_slot_count> meta;
};

bool is_static_field_slot(FieldSlot slot) {
    return slot == field_shutdown_tlimit || slot == field_slowdown_tlimit ||
        slot == field_mem_max_tlimit || slot == field_gpu_max_tlimit;
}

SensorInfo field_sensor_info(const std::string& source, const std::string& qualification,
                             const FieldMeta& meta, bool field_api_available) {
    SensorInfo info;
    info.source = source;
    info.qualification = qualification;
    info.driver_timestamp_us = meta.timestamp_us;
    info.latency_us = meta.latency_us;
    info.sample_age_ms = meta.age_ms;
    info.timestamp_known = meta.timestamp_known;
    info.repeated_cached = meta.repeated_cached;
    info.validity = meta.present ? meta.validity
        : (field_api_available ? "unsupported" : "missing_symbol");
    info.freshness = freshness_for_validity(info.validity,
        info.timestamp_known && info.validity == "valid");
    return info;
}

SensorInfo field_sensor_info(const std::string& source, const std::string& qualification,
                             const FieldReadings& readings, FieldSlot slot, bool field_api_available) {
    return field_sensor_info(source, qualification,
        readings.meta[static_cast<std::size_t>(slot)], field_api_available);
}

std::optional<double> field_number(const nvmlFieldValue_t& field) {
    if (field.nvmlReturn != NVML_SUCCESS) return {};
    switch (field.valueType) {
    case NVML_VALUE_TYPE_DOUBLE:
        return std::isfinite(field.value.dVal) ? std::optional<double>(field.value.dVal) : std::nullopt;
    case NVML_VALUE_TYPE_UNSIGNED_INT: return static_cast<double>(field.value.uiVal);
    case NVML_VALUE_TYPE_UNSIGNED_LONG: return static_cast<double>(field.value.ulVal);
    case NVML_VALUE_TYPE_UNSIGNED_LONG_LONG: return static_cast<double>(field.value.ullVal);
    case NVML_VALUE_TYPE_SIGNED_LONG_LONG: return static_cast<double>(field.value.sllVal);
    case NVML_VALUE_TYPE_SIGNED_INT: return static_cast<double>(field.value.siVal);
    case NVML_VALUE_TYPE_UNSIGNED_SHORT: return static_cast<double>(field.value.usVal);
    default: return {};
    }
}

std::optional<std::uint64_t> field_unsigned(const nvmlFieldValue_t& field) {
    if (field.nvmlReturn != NVML_SUCCESS) return {};
    switch (field.valueType) {
    case NVML_VALUE_TYPE_UNSIGNED_INT: return static_cast<std::uint64_t>(field.value.uiVal);
    case NVML_VALUE_TYPE_UNSIGNED_LONG: return static_cast<std::uint64_t>(field.value.ulVal);
    case NVML_VALUE_TYPE_UNSIGNED_LONG_LONG: return static_cast<std::uint64_t>(field.value.ullVal);
    case NVML_VALUE_TYPE_SIGNED_LONG_LONG:
        if (field.value.sllVal >= 0) return static_cast<std::uint64_t>(field.value.sllVal);
        return {};
    case NVML_VALUE_TYPE_SIGNED_INT:
        if (field.value.siVal >= 0) return static_cast<std::uint64_t>(field.value.siVal);
        return {};
    case NVML_VALUE_TYPE_UNSIGNED_SHORT: return static_cast<std::uint64_t>(field.value.usVal);
    default: return {};
    }
}

class DeviceReader {
public:
    explicit DeviceReader(NvmlApi& api, std::string pci)
        : api_(api), pci_(std::move(pci)) {}

    DeviceReader(NvmlApi& api, nvmlDevice_t handle)
        : api_(api), handle_(handle), acquired_(handle != nullptr),
          ever_acquired_(handle != nullptr), availability_(handle ? "available" : "temporarily_unavailable") {
        read_identity();
        reset_symbol_flags();
    }

    bool acquire(Clock::time_point now) {
        if (!api_.initialized) {
            availability_ = api_.availability_status();
            return false;
        }
        if (!api_.handle_by_pci) {
            availability_ = "runtime_unsupported";
            return false;
        }
        if (handle_ && !lost_) return true;
        if (now < next_acquire_) return false;
        next_acquire_ = now + std::chrono::seconds(1);
        const bool had_prior_attempt = acquisition_attempted_;
        acquisition_attempted_ = true;
        nvmlDevice_t handle = nullptr;
        const auto rc = api_.handle_by_pci(pci_.c_str(), &handle);
        if (rc != NVML_SUCCESS || !handle) {
            last_error_ = rc;
            lost_ = rc == NVML_ERROR_GPU_IS_LOST;
            switch (rc) {
            case NVML_ERROR_GPU_IS_LOST:
                availability_ = "device_lost";
                break;
            case NVML_ERROR_NOT_FOUND:
            case NVML_ERROR_GPU_NOT_FOUND:
            case NVML_ERROR_TIMEOUT:
            case NVML_ERROR_NOT_READY:
            case NVML_ERROR_RESET_REQUIRED:
            case NVML_ERROR_DRIVER_NOT_LOADED:
            case NVML_ERROR_UNINITIALIZED:
            case NVML_ERROR_IN_USE:
            case NVML_ERROR_INSUFFICIENT_RESOURCES:
                availability_ = "temporarily_unavailable";
                break;
            case NVML_ERROR_NOT_SUPPORTED:
            case NVML_ERROR_INVALID_ARGUMENT:
            case NVML_ERROR_NO_PERMISSION:
                availability_ = "unsupported_device";
                break;
            default:
                availability_ = "temporarily_unavailable";
                break;
            }
            return false;
        }
        handle_ = handle;
        lost_ = false;
        acquired_ = true;
        just_reacquired_ = had_prior_attempt || ever_acquired_;
        ever_acquired_ = true;
        availability_ = "available";
        reset_symbol_flags();
        const std::string previous_uuid = uuid_;
        identity_changed_ = false;
        read_identity();
        if (!previous_uuid.empty() && !uuid_.empty() && previous_uuid != uuid_)
            identity_changed_ = true;
        return true;
    }

    bool device_lost() const { return lost_; }
    const std::string& availability() const { return availability_; }
    const std::string& name() const { return name_; }
    const std::string& uuid() const { return uuid_; }

    bool read(BoardSample& sample, std::optional<std::uint64_t>& counter_mj, bool thermal_only) {
        sample = BoardSample{};
        sample.gpu_name = name_;
        sample.gpu_uuid = uuid_;
        sample.identity_changed = identity_changed_;
        sample.reacquired = just_reacquired_;
        sample.availability = availability_;
        identity_changed_ = false;
        just_reacquired_ = false;
        counter_mj.reset();
        if (!handle_) {
            sample.availability = availability_;
            if (lost_) sample.device_lost = true;
            return availability_ == "available";
        }
        reset_sensor_statuses(sample);

        const auto wall_now_us = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        FieldReadings fields;
        read_fields(fields, sample, wall_now_us);

        // Core temperature: prefer sub-degree GPU_TEMP field, then versioned
        // GetTemperatureV, then deprecated integer GetTemperature.
        bool got_core = false;
        if (fields.numbers[field_gpu_temp]) {
            sample.core_sensor = field_sensor_info(
                "NVML_FI_DEV_GPU_TEMP", "qualified", fields, field_gpu_temp, api_.field_values != nullptr);
            if (plausible_temperature(*fields.numbers[field_gpu_temp])) {
                sample.temperature = *fields.numbers[field_gpu_temp];
                got_core = true;
            } else {
                sample.core_sensor.validity = "invalid";
                sample.core_sensor.freshness = "invalid";
                got_core = true;
            }
        } else if (fields.meta[field_gpu_temp].present &&
                   fields.meta[field_gpu_temp].validity != "valid") {
            sample.core_sensor = field_sensor_info(
                "NVML_FI_DEV_GPU_TEMP", "qualified", fields, field_gpu_temp, api_.field_values != nullptr);
        }
        if (!got_core && api_.temperature_v && temp_v_core_enabled_) {
            nvmlTemperature_v1_t temperature{};
            temperature.version = nvmlTemperature_v1;
            temperature.sensorType = NVML_TEMPERATURE_GPU;
            const auto rc = api_.temperature_v(handle_, &temperature);
            if (rc == NVML_SUCCESS) {
                if (plausible_temperature(static_cast<double>(temperature.temperature))) {
                    sample.temperature = static_cast<double>(temperature.temperature);
                    sample.core_sensor = sensor_info("nvmlDeviceGetTemperatureV[NVML_TEMPERATURE_GPU]", "qualified");
                } else {
                    sample.core_sensor = sensor_info("nvmlDeviceGetTemperatureV[NVML_TEMPERATURE_GPU]", "qualified", "invalid");
                }
                got_core = true;
            } else {
                if (rc == NVML_ERROR_NOT_SUPPORTED || rc == NVML_ERROR_FUNCTION_NOT_FOUND ||
                    rc == NVML_ERROR_ARGUMENT_VERSION_MISMATCH || rc == NVML_ERROR_INVALID_ARGUMENT)
                    temp_v_core_enabled_ = false;
                sample.core_sensor = failed_sensor(
                    "nvmlDeviceGetTemperatureV[NVML_TEMPERATURE_GPU]", "qualified", rc);
                if (rc == NVML_ERROR_GPU_IS_LOST) mark_lost(sample);
            }
        }
        if (!got_core && api_.temperature && legacy_core_enabled_) {
            unsigned int value = 0;
            const auto rc = api_.temperature(handle_, NVML_TEMPERATURE_GPU, &value);
            if (rc == NVML_SUCCESS) {
                if (plausible_temperature(static_cast<double>(value))) {
                    sample.temperature = static_cast<double>(value);
                    sample.core_sensor = sensor_info("nvmlDeviceGetTemperature[NVML_TEMPERATURE_GPU]", "qualified");
                } else {
                    sample.core_sensor = sensor_info("nvmlDeviceGetTemperature[NVML_TEMPERATURE_GPU]", "qualified", "invalid");
                }
                got_core = true;
            } else {
                if (rc == NVML_ERROR_NOT_SUPPORTED || rc == NVML_ERROR_FUNCTION_NOT_FOUND)
                    legacy_core_enabled_ = false;
                sample.core_sensor = failed_sensor(
                    "nvmlDeviceGetTemperature[NVML_TEMPERATURE_GPU]", "qualified", rc);
                if (rc == NVML_ERROR_GPU_IS_LOST) mark_lost(sample);
            }
        }
        if (!got_core && sample.core_sensor.validity == "unsupported" && api_.temperature_v &&
            temp_v_core_enabled_)
            sample.core_sensor.validity = "invalid";

        // Maximum current die temperature (NVML_TEMPERATURE_GPU_MAX). This is
        // the die hotspot; it is never inferred from a memory or threshold API.
        bool got_hotspot = false;
        if (api_.temperature_v && temp_v_max_enabled_) {
            nvmlTemperature_v1_t temperature{};
            temperature.version = nvmlTemperature_v1;
            temperature.sensorType = NVML_TEMPERATURE_GPU_MAX;
            const auto rc = api_.temperature_v(handle_, &temperature);
            if (rc == NVML_SUCCESS) {
                if (plausible_temperature(static_cast<double>(temperature.temperature))) {
                    sample.hotspot_c = static_cast<double>(temperature.temperature);
                    sample.hotspot_sensor = sensor_info(
                        "nvmlDeviceGetTemperatureV[NVML_TEMPERATURE_GPU_MAX]", "experimental");
                } else {
                    sample.hotspot_sensor = sensor_info(
                        "nvmlDeviceGetTemperatureV[NVML_TEMPERATURE_GPU_MAX]", "experimental", "invalid");
                }
                got_hotspot = true;
            } else {
                if (rc == NVML_ERROR_NOT_SUPPORTED || rc == NVML_ERROR_FUNCTION_NOT_FOUND ||
                    rc == NVML_ERROR_ARGUMENT_VERSION_MISMATCH || rc == NVML_ERROR_INVALID_ARGUMENT)
                    temp_v_max_enabled_ = false;
                sample.hotspot_sensor = failed_sensor(
                    "nvmlDeviceGetTemperatureV[NVML_TEMPERATURE_GPU_MAX]", "experimental", rc);
                if (rc == NVML_ERROR_GPU_IS_LOST) mark_lost(sample);
            }
        }
        if (!got_hotspot && api_.temperature && legacy_max_enabled_) {
            unsigned int value = 0;
            const auto rc = api_.temperature(handle_, NVML_TEMPERATURE_GPU_MAX, &value);
            if (rc == NVML_SUCCESS) {
                if (plausible_temperature(static_cast<double>(value))) {
                    sample.hotspot_c = static_cast<double>(value);
                    sample.hotspot_sensor = sensor_info(
                        "nvmlDeviceGetTemperature[NVML_TEMPERATURE_GPU_MAX]", "experimental");
                } else {
                    sample.hotspot_sensor = sensor_info(
                        "nvmlDeviceGetTemperature[NVML_TEMPERATURE_GPU_MAX]", "experimental", "invalid");
                }
                got_hotspot = true;
            } else {
                if (rc == NVML_ERROR_NOT_SUPPORTED || rc == NVML_ERROR_FUNCTION_NOT_FOUND)
                    legacy_max_enabled_ = false;
                sample.hotspot_sensor = failed_sensor(
                    "nvmlDeviceGetTemperature[NVML_TEMPERATURE_GPU_MAX]", "experimental", rc);
                if (rc == NVML_ERROR_GPU_IS_LOST) mark_lost(sample);
            }
        }

        // Memory temperature: field NVML_FI_DEV_MEMORY_TEMP, then documented
        // NVML_THERMAL_TARGET_MEMORY currentTemp in GetThermalSettings.
        bool got_memory = false;
        if (fields.numbers[field_memory_temp]) {
            sample.memory_sensor = field_sensor_info(
                "NVML_FI_DEV_MEMORY_TEMP", "experimental", fields, field_memory_temp, api_.field_values != nullptr);
            if (plausible_temperature(*fields.numbers[field_memory_temp])) {
                sample.memory_c = *fields.numbers[field_memory_temp];
                got_memory = true;
            } else {
                sample.memory_sensor.validity = "invalid";
                sample.memory_sensor.freshness = "invalid";
            }
        } else if (fields.meta[field_memory_temp].present &&
                   fields.meta[field_memory_temp].validity != "valid") {
            sample.memory_sensor = field_sensor_info(
                "NVML_FI_DEV_MEMORY_TEMP", "experimental", fields, field_memory_temp, api_.field_values != nullptr);
        }
        bool read_thermal_settings = !got_memory || !got_core;
        if (read_thermal_settings && api_.thermal_settings && thermal_settings_enabled_) {
            nvmlGpuThermalSettings_t settings{};
            const auto rc = api_.thermal_settings(handle_, 0, &settings);
            if (rc == NVML_SUCCESS) {
                const unsigned int count = std::min<unsigned int>(
                    settings.count, NVML_MAX_THERMAL_SENSORS_PER_GPU);
                for (unsigned int i = 0; i < count; ++i) {
                    const auto& sensor = settings.sensor[i];
                    const double current = static_cast<double>(sensor.currentTemp);
                    if (sensor.target == NVML_THERMAL_TARGET_GPU && !got_core && plausible_temperature(current)) {
                        sample.temperature = current;
                        sample.core_sensor = sensor_info("nvmlDeviceGetThermalSettings[GPU]", "qualified");
                        got_core = true;
                    } else if (sensor.target == NVML_THERMAL_TARGET_MEMORY &&
                               !got_memory && plausible_temperature(current)) {
                        sample.memory_c = current;
                        sample.memory_sensor = sensor_info("nvmlDeviceGetThermalSettings[MEMORY]", "experimental");
                        got_memory = true;
                    }
                }
                if (!got_memory && sample.memory_sensor.validity == "unsupported")
                    sample.memory_sensor = sensor_info(
                        "nvmlDeviceGetThermalSettings[MEMORY]", "experimental", "unsupported");
            } else {
                if (rc == NVML_ERROR_NOT_SUPPORTED || rc == NVML_ERROR_FUNCTION_NOT_FOUND)
                    thermal_settings_enabled_ = false;
                if (!got_memory)
                    sample.memory_sensor = failed_sensor(
                        "nvmlDeviceGetThermalSettings[MEMORY]", "experimental", rc);
                if (rc == NVML_ERROR_GPU_IS_LOST) mark_lost(sample);
            }
        }
        if (!got_memory && sample.memory_sensor.validity == "unsupported" && !api_.thermal_settings &&
            !fields.numbers[field_memory_temp])
            sample.memory_sensor = sensor_info("memory_temperature", "experimental", "missing_symbol");
        if (sample.temperature && sample.hotspot_c)
            sample.hotspot_delta_c = *sample.hotspot_c - *sample.temperature;

        read_thresholds(fields, sample);
        read_margin(sample);

        if (!thermal_only) {
            read_power(fields, sample);
            read_throttle(sample);
            read_energy(fields, counter_mj, sample);
        } else {
            sample.power_sensor = sensor_info("power", "qualified", "unsupported");
            sample.power_limit_sensor = sensor_info("power_limit", "qualified", "unsupported");
            sample.energy_sensor = sensor_info("energy", "qualified", "unsupported");
            sample.throttle_sensor = sensor_info("throttle", "qualified", "unsupported");
        }
        read_utilization(sample, thermal_only);
        if (!thermal_only) read_fans(sample, wall_now_us);
        if (lost_) {
            sample.device_lost = true;
            handle_ = nullptr;
        }
        return !sample.device_lost;
    }

private:
    void reset_sensor_statuses(BoardSample& sample) const {
        sample.core_sensor = sensor_info("core_temperature", "qualified", "unsupported");
        sample.hotspot_sensor = sensor_info("hotspot_temperature", "experimental", "unsupported");
        sample.memory_sensor = sensor_info("memory_temperature", "experimental", "unsupported");
        sample.memory_junction_sensor = sensor_info("aurel_thermal", "unavailable", "disabled");
        sample.memory_junction_sensor.freshness = "disabled";
        sample.memory_junction_sensor.display_only = true;
        sample.advanced_thermal.enabled = false;
        sample.advanced_thermal.state = "disabled";
        sample.advanced_thermal.reason = "advanced_thermal_disabled";
        sample.power_sensor = sensor_info("nvmlDeviceGetPowerUsage", "qualified", "unsupported");
        sample.power_usage_sensor = sample.power_sensor;
        sample.power_instantaneous_sensor = sensor_info("NVML_FI_DEV_POWER_INSTANT", "qualified", "unsupported");
        sample.power_driver_average_sensor = sensor_info("NVML_FI_DEV_POWER_AVERAGE", "qualified", "unsupported");
        sample.power_integration_sensor = sensor_info("power_integration", "qualified", "unsupported");
        sample.power_limit_sensor = sensor_info("nvmlDeviceGetEnforcedPowerLimit", "qualified", "unsupported");
        sample.energy_sensor = sensor_info("nvmlDeviceGetTotalEnergyConsumption", "qualified", "unsupported");
        sample.throttle_sensor = sensor_info("nvmlDeviceGetCurrentClocksThrottleReasons", "qualified", "unsupported");
        sample.thermal_margin_sensor = sensor_info("nvmlDeviceGetMarginTemperature", "experimental", "unsupported");
        sample.fan_speed_sensor = fan_sensor_info("nvmlDeviceGetFanSpeed", "unsupported");
        sample.fan_count_sensor = fan_sensor_info("nvmlDeviceGetNumFans", "unsupported");
    }

    void reset_symbol_flags() {
        field_values_enabled_ = api_.field_values != nullptr;
        temp_v_core_enabled_ = api_.temperature_v != nullptr;
        temp_v_max_enabled_ = api_.temperature_v != nullptr;
        legacy_core_enabled_ = api_.temperature != nullptr;
        legacy_max_enabled_ = api_.temperature != nullptr;
        thermal_settings_enabled_ = api_.thermal_settings != nullptr;
        margin_enabled_ = api_.margin != nullptr;
        power_enabled_ = api_.power_usage != nullptr;
        limit_enabled_ = api_.power_limit != nullptr;
        enforced_limit_enabled_ = api_.enforced_power_limit != nullptr;
        energy_enabled_ = api_.total_energy != nullptr;
        throttle_enabled_ = api_.throttle_reasons != nullptr;
        for (auto& value : field_slot_enabled_) value = api_.field_values != nullptr;
        for (auto& value : legacy_threshold_enabled_) value = api_.threshold != nullptr;
        field_timestamp_seen_.fill(false);
        previous_field_timestamp_.fill(0);
        board_fan_terminal_validity_.clear();
        num_fans_terminal_validity_.clear();
        fan_count_known_.reset();
        fan_terminals_.clear();
        fan_poll_ = FanPoll{};
    }

    void mark_lost(BoardSample& sample) {
        lost_ = true;
        sample.device_lost = true;
        sample.fan_speed_percent.reset();
        sample.fan_count.reset();
        sample.fans.clear();
        fan_poll_ = FanPoll{};
        next_acquire_ = Clock::now() + std::chrono::seconds(1);
    }

    void read_identity() {
        if (!handle_) return;
        char buffer[256]{};
        if (api_.device_name && api_.device_name(handle_, buffer, sizeof(buffer)) == NVML_SUCCESS)
            name_ = buffer;
        buffer[0] = '\0';
        if (api_.device_uuid && api_.device_uuid(handle_, buffer, sizeof(buffer)) == NVML_SUCCESS)
            uuid_ = buffer;
        unsigned int arch = NVML_DEVICE_ARCH_UNKNOWN;
        if (api_.architecture && api_.architecture(handle_, &arch) == NVML_SUCCESS)
            architecture_ = arch;
        int major = 0, minor = 0;
        if (api_.cuda_compute && api_.cuda_compute(handle_, &major, &minor) == NVML_SUCCESS) {
            compute_major_ = major;
            compute_minor_ = minor;
        }
    }

    void read_fields(FieldReadings& readings, BoardSample& sample, std::int64_t wall_now_us) {
        if (!api_.field_values || !field_values_enabled_) return;
        std::array<nvmlFieldValue_t, field_slot_count> values{};
        std::array<int, field_slot_count> slots{};
        int count = 0;
        for (const auto& spec : field_specs) {
            if (!field_slot_enabled_[spec.slot]) continue;
            values[static_cast<std::size_t>(count)].fieldId = spec.id;
            values[static_cast<std::size_t>(count)].scopeId = spec.scope_id;
            slots[static_cast<std::size_t>(count)] = static_cast<int>(spec.slot);
            ++count;
        }
        if (!count) return;
        const auto rc = api_.field_values(handle_, count, values.data());
        if (rc != NVML_SUCCESS) {
            if (rc == NVML_ERROR_NOT_SUPPORTED || rc == NVML_ERROR_FUNCTION_NOT_FOUND ||
                rc == NVML_ERROR_INVALID_ARGUMENT)
                field_values_enabled_ = false;
            for (int i = 0; i < count; ++i) {
                const auto slot = static_cast<FieldSlot>(slots[static_cast<std::size_t>(i)]);
                auto& meta = readings.meta[static_cast<std::size_t>(slot)];
                meta.present = true;
                meta.validity = validity_for(rc);
            }
            if (rc == NVML_ERROR_GPU_IS_LOST) mark_lost(sample);
            return;
        }
        constexpr std::int64_t max_age_us = 5'000'000;
        constexpr std::int64_t future_tolerance_us = 1'000'000;
        for (int i = 0; i < count; ++i) {
            const auto& value = values[static_cast<std::size_t>(i)];
            const auto slot = static_cast<FieldSlot>(slots[static_cast<std::size_t>(i)]);
            auto& meta = readings.meta[static_cast<std::size_t>(slot)];
            if (value.fieldId != field_specs[static_cast<std::size_t>(slot)].id) continue;
            meta.present = true;
            meta.timestamp_us = static_cast<std::int64_t>(value.timestamp);
            meta.latency_us = static_cast<std::int64_t>(value.latencyUsec);
            meta.timestamp_known = value.timestamp > 0;
            if (value.nvmlReturn != NVML_SUCCESS) {
                meta.validity = validity_for(value.nvmlReturn);
                if (value.nvmlReturn == NVML_ERROR_NOT_SUPPORTED ||
                    value.nvmlReturn == NVML_ERROR_FUNCTION_NOT_FOUND ||
                    value.nvmlReturn == NVML_ERROR_INVALID_ARGUMENT)
                    field_slot_enabled_[slot] = false;
                if (value.nvmlReturn == NVML_ERROR_GPU_IS_LOST) mark_lost(sample);
                continue;
            }
            if (is_static_field_slot(slot)) {
                meta.validity = "valid";
                meta.fresh = true;
                if (meta.timestamp_known) meta.age_ms = (wall_now_us - meta.timestamp_us) / 1000;
                readings.numbers[static_cast<std::size_t>(slot)] = field_number(value);
                continue;
            }
            if (meta.timestamp_known) {
                const auto age_us = wall_now_us - meta.timestamp_us;
                meta.age_ms = age_us / 1000;
                if (age_us > max_age_us || age_us < -future_tolerance_us) {
                    meta.validity = "stale";
                    meta.fresh = false;
                    continue;
                }
                if (field_timestamp_seen_[slot] &&
                    meta.timestamp_us == previous_field_timestamp_[slot]) {
                    meta.repeated_cached = true;
                    meta.validity = "cached";
                    meta.fresh = false;
                    continue;
                }
                field_timestamp_seen_[slot] = true;
                previous_field_timestamp_[slot] = meta.timestamp_us;
            }
            meta.validity = "valid";
            meta.fresh = true;
            if (slot == field_energy) {
                readings.energy_mj = field_unsigned(value);
                if (!readings.energy_mj) meta.validity = "invalid";
            } else {
                readings.numbers[static_cast<std::size_t>(slot)] = field_number(value);
                if (!readings.numbers[static_cast<std::size_t>(slot)]) meta.validity = "invalid";
            }
        }
    }

    std::optional<double> threshold_value(
        nvmlTemperatureThresholds_t type, FieldSlot field_slot,
        const FieldReadings& fields, BoardSample& sample, bool prefer_field) {
        const auto index = static_cast<std::size_t>(type);
        const bool prefer_fields = prefer_field || !legacy_threshold_enabled_[index];
        const auto valid = [](double value) {
            return std::isfinite(value) && value >= 0.0 && value <= 200.0;
        };
        if (prefer_fields && fields.numbers[field_slot] && valid(*fields.numbers[field_slot]))
            return fields.numbers[field_slot];
        if (api_.threshold && legacy_threshold_enabled_[index]) {
            unsigned int value = 0;
            const auto rc = api_.threshold(handle_, type, &value);
            if (rc == NVML_SUCCESS && valid(static_cast<double>(value)))
                return static_cast<double>(value);
            if (rc == NVML_ERROR_NOT_SUPPORTED || rc == NVML_ERROR_FUNCTION_NOT_FOUND ||
                rc == NVML_ERROR_INVALID_ARGUMENT)
                legacy_threshold_enabled_[index] = false;
            if (rc == NVML_ERROR_GPU_IS_LOST) mark_lost(sample);
        }
        if (!prefer_fields && fields.numbers[field_slot] && valid(*fields.numbers[field_slot]))
            return fields.numbers[field_slot];
        return {};
    }

    void read_thresholds(const FieldReadings& fields, BoardSample& sample) {
        const bool ada_or_later = architecture_ != NVML_DEVICE_ARCH_UNKNOWN &&
            architecture_ >= NVML_DEVICE_ARCH_ADA;
        auto shutdown = threshold_value(
            NVML_TEMPERATURE_THRESHOLD_SHUTDOWN, field_shutdown_tlimit, fields, sample, ada_or_later);
        if (shutdown) sample.shutdown_threshold_c = shutdown;
        auto slowdown = threshold_value(
            NVML_TEMPERATURE_THRESHOLD_SLOWDOWN, field_slowdown_tlimit, fields, sample, ada_or_later);
        if (slowdown) sample.slowdown_threshold_c = slowdown;
        auto mem_max = threshold_value(
            NVML_TEMPERATURE_THRESHOLD_MEM_MAX, field_mem_max_tlimit, fields, sample, ada_or_later);
        if (mem_max) sample.memory_max_threshold_c = mem_max;
        auto gpu_max = threshold_value(
            NVML_TEMPERATURE_THRESHOLD_GPU_MAX, field_gpu_max_tlimit, fields, sample, ada_or_later);
        if (gpu_max) sample.gpu_max_threshold_c = gpu_max;
    }

    void read_margin(BoardSample& sample) {
        if (!api_.margin || !margin_enabled_) return;
        nvmlMarginTemperature_t margin{};
        margin.version = nvmlMarginTemperature_v1;
        const auto rc = api_.margin(handle_, &margin);
        if (rc == NVML_SUCCESS) {
            if (std::isfinite(static_cast<double>(margin.marginTemperature)) &&
                margin.marginTemperature >= -200 && margin.marginTemperature <= 200) {
                sample.thermal_margin_c = static_cast<double>(margin.marginTemperature);
                sample.thermal_margin_delta_c = sample.thermal_margin_c;
                sample.thermal_margin_sensor = sensor_info("nvmlDeviceGetMarginTemperature", "experimental");
                sample.thermal_margin_sensor.freshness = "collection_time_only";
            } else {
                sample.thermal_margin_sensor = sensor_info("nvmlDeviceGetMarginTemperature", "experimental", "invalid");
            }
        } else {
            if (rc == NVML_ERROR_NOT_SUPPORTED || rc == NVML_ERROR_FUNCTION_NOT_FOUND ||
                rc == NVML_ERROR_ARGUMENT_VERSION_MISMATCH || rc == NVML_ERROR_INVALID_ARGUMENT)
                margin_enabled_ = false;
            sample.thermal_margin_sensor = failed_sensor(
                "nvmlDeviceGetMarginTemperature", "experimental", rc);
            if (rc == NVML_ERROR_GPU_IS_LOST) mark_lost(sample);
        }
    }

    std::string power_usage_semantics() const {
        if (architecture_ == NVML_DEVICE_ARCH_UNKNOWN) return "unknown";
        const bool averaged_arch = architecture_ >= NVML_DEVICE_ARCH_AMPERE;
        if (!averaged_arch) return "instantaneous";
        // Ampere (except GA100) and newer return power averaged over 1 second.
        if (architecture_ == NVML_DEVICE_ARCH_AMPERE &&
            compute_major_ == 8 && compute_minor_ == 0)
            return "instantaneous";
        return "driver_averaged_1s";
    }

    void read_power(const FieldReadings& fields, BoardSample& sample) {
        sample.power_usage_semantics = power_usage_semantics();
        if (api_.power_usage && power_enabled_) {
            unsigned int milliwatts = 0;
            const auto rc = api_.power_usage(handle_, &milliwatts);
            if (rc == NVML_SUCCESS) {
                const double value = telemetry::watts_from_milliwatts(milliwatts);
                if (std::isfinite(value) && value >= 0.0 && value <= 100000.0) {
                    sample.watts = value;
                    sample.power_usage_w = value;
                    sample.power_usage_sensor = sensor_info("nvmlDeviceGetPowerUsage", "qualified");
                    sample.power_usage_sensor.freshness = "collection_time_only";
                    sample.power_sensor = sample.power_usage_sensor;
                } else {
                    sample.power_usage_sensor = sensor_info("nvmlDeviceGetPowerUsage", "qualified", "invalid");
                    sample.power_sensor = sample.power_usage_sensor;
                }
            } else {
                if (rc == NVML_ERROR_NOT_SUPPORTED || rc == NVML_ERROR_FUNCTION_NOT_FOUND)
                    power_enabled_ = false;
                sample.power_usage_sensor = failed_sensor("nvmlDeviceGetPowerUsage", "qualified", rc);
                sample.power_sensor = sample.power_usage_sensor;
                if (rc == NVML_ERROR_GPU_IS_LOST) mark_lost(sample);
            }
        } else if (!api_.power_usage) {
            sample.power_usage_sensor = sensor_info("nvmlDeviceGetPowerUsage", "qualified", "missing_symbol");
            sample.power_sensor = sample.power_usage_sensor;
        }

        const bool field_api = api_.field_values != nullptr;
        sample.power_driver_average_sensor = field_sensor_info(
            "NVML_FI_DEV_POWER_AVERAGE", "qualified", fields, field_power_average, field_api);
        if (fields.numbers[field_power_average]) {
            const double value = *fields.numbers[field_power_average] / 1000.0;
            if (std::isfinite(value) && value >= 0.0 && value <= 100000.0) {
                sample.power_driver_average_w = value;
            } else {
                sample.power_driver_average_sensor.validity = "invalid";
                sample.power_driver_average_sensor.freshness = "invalid";
            }
        } else if (fields.meta[field_power_average].present &&
                   fields.meta[field_power_average].validity == "valid") {
            sample.power_driver_average_sensor.validity = "invalid";
            sample.power_driver_average_sensor.freshness = "invalid";
        }

        sample.power_instantaneous_sensor = field_sensor_info(
            "NVML_FI_DEV_POWER_INSTANT", "qualified", fields, field_power_instant, field_api);
        if (fields.numbers[field_power_instant]) {
            const double value = *fields.numbers[field_power_instant] / 1000.0;
            if (std::isfinite(value) && value >= 0.0 && value <= 100000.0) {
                sample.power_instantaneous_w = value;
            } else {
                sample.power_instantaneous_sensor.validity = "invalid";
                sample.power_instantaneous_sensor.freshness = "invalid";
            }
        } else if (fields.meta[field_power_instant].present &&
                   fields.meta[field_power_instant].validity == "valid") {
            sample.power_instantaneous_sensor.validity = "invalid";
            sample.power_instantaneous_sensor.freshness = "invalid";
        }

        // Select one integration source per sample, preferring verified
        // averaged board-power semantics over instantaneous readings.
        if (sample.power_driver_average_w) {
            sample.power_integration_w = sample.power_driver_average_w;
            sample.power_integration_source = "NVML_FI_DEV_POWER_AVERAGE";
            sample.power_integration_sensor = sample.power_driver_average_sensor;
        } else if (sample.power_usage_w) {
            sample.power_integration_w = sample.power_usage_w;
            sample.power_integration_source = "nvmlDeviceGetPowerUsage";
            sample.power_integration_sensor = sample.power_usage_sensor;
        } else if (sample.power_instantaneous_w) {
            sample.power_integration_w = sample.power_instantaneous_w;
            sample.power_integration_source = "NVML_FI_DEV_POWER_INSTANT";
            sample.power_integration_sensor = sample.power_instantaneous_sensor;
        } else {
            sample.power_integration_sensor = sensor_info("power_integration", "qualified", "unavailable");
        }

        if (api_.power_limit && limit_enabled_) {
            unsigned int milliwatts = 0;
            const auto rc = api_.power_limit(handle_, &milliwatts);
            if (rc == NVML_SUCCESS) {
                const double value = telemetry::watts_from_milliwatts(milliwatts);
                if (std::isfinite(value) && value >= 0.0 && value <= 100000.0)
                    sample.power_limit_w = value;
            } else if (rc == NVML_ERROR_NOT_SUPPORTED || rc == NVML_ERROR_FUNCTION_NOT_FOUND) {
                limit_enabled_ = false;
            }
            if (rc == NVML_ERROR_GPU_IS_LOST) mark_lost(sample);
        }
        if (api_.enforced_power_limit && enforced_limit_enabled_) {
            unsigned int milliwatts = 0;
            const auto rc = api_.enforced_power_limit(handle_, &milliwatts);
            if (rc == NVML_SUCCESS) {
                const double value = telemetry::watts_from_milliwatts(milliwatts);
                if (std::isfinite(value) && value >= 0.0 && value <= 100000.0)
                    sample.enforced_power_limit_w = value;
            } else if (rc == NVML_ERROR_NOT_SUPPORTED || rc == NVML_ERROR_FUNCTION_NOT_FOUND) {
                enforced_limit_enabled_ = false;
            }
            if (rc == NVML_ERROR_GPU_IS_LOST) mark_lost(sample);
        }
        if (sample.power_limit_w || sample.enforced_power_limit_w) {
            const bool missing_symbol = (!api_.power_limit && !api_.enforced_power_limit);
            sample.power_limit_sensor = sensor_info(
                "nvmlDeviceGetEnforcedPowerLimit", "qualified",
                missing_symbol ? "missing_symbol" : "valid");
            if (!missing_symbol && !sample.enforced_power_limit_w)
                sample.power_limit_sensor.validity = "unsupported";
        } else if (!api_.power_limit && !api_.enforced_power_limit) {
            sample.power_limit_sensor = sensor_info(
                "nvmlDeviceGetEnforcedPowerLimit", "qualified", "missing_symbol");
        }
    }

    void read_throttle(BoardSample& sample) {
        if (!api_.throttle_reasons || !throttle_enabled_) {
            if (!api_.throttle_reasons)
                sample.throttle_sensor = sensor_info(
                    "nvmlDeviceGetCurrentClocksThrottleReasons", "qualified", "missing_symbol");
            return;
        }
        unsigned long long reasons = 0;
        const auto rc = api_.throttle_reasons(handle_, &reasons);
        if (rc == NVML_SUCCESS) {
            sample.throttle_reasons = static_cast<std::uint64_t>(reasons);
            sample.thermal_throttle =
                (reasons & (NVML_CLOCKS_EVENT_REASON_HW_THERMAL_SLOWDOWN |
                            NVML_CLOCKS_EVENT_REASON_SW_THERMAL_SLOWDOWN)) != 0;
            sample.power_throttle =
                (reasons & (NVML_CLOCKS_EVENT_REASON_SW_POWER_CAP |
                            NVML_CLOCKS_EVENT_REASON_HW_POWER_BRAKE)) != 0;
            sample.throttle_sensor = sensor_info(
                "nvmlDeviceGetCurrentClocksThrottleReasons", "qualified");
        } else {
            if (rc == NVML_ERROR_NOT_SUPPORTED || rc == NVML_ERROR_FUNCTION_NOT_FOUND)
                throttle_enabled_ = false;
            sample.throttle_sensor = failed_sensor(
                "nvmlDeviceGetCurrentClocksThrottleReasons", "qualified", rc);
            if (rc == NVML_ERROR_GPU_IS_LOST) mark_lost(sample);
        }
    }

    void read_energy(const FieldReadings& fields, std::optional<std::uint64_t>& counter_mj,
                     BoardSample& sample) {
        const bool field_api = api_.field_values != nullptr;
        SensorInfo total_info = sensor_info("nvmlDeviceGetTotalEnergyConsumption", "qualified", "unsupported");
        if (api_.total_energy && energy_enabled_) {
            unsigned long long millijoules = 0;
            const auto rc = api_.total_energy(handle_, &millijoules);
            if (rc == NVML_SUCCESS) {
                counter_mj = static_cast<std::uint64_t>(millijoules);
                sample.energy_sensor = sensor_info("nvmlDeviceGetTotalEnergyConsumption", "qualified");
                sample.energy_sensor.freshness = "collection_time_only";
                sample.energy_counter_source = "nvmlDeviceGetTotalEnergyConsumption";
                return;
            }
            if (rc == NVML_ERROR_NOT_SUPPORTED || rc == NVML_ERROR_FUNCTION_NOT_FOUND)
                energy_enabled_ = false;
            total_info = failed_sensor("nvmlDeviceGetTotalEnergyConsumption", "qualified", rc);
            if (rc == NVML_ERROR_GPU_IS_LOST) mark_lost(sample);
        } else if (!api_.total_energy) {
            total_info = sensor_info("nvmlDeviceGetTotalEnergyConsumption", "qualified", "missing_symbol");
        }
        const auto field_info = field_sensor_info(
            "NVML_FI_DEV_ENERGY", "qualified", fields, field_energy, field_api);
        if (fields.energy_mj) {
            counter_mj = *fields.energy_mj;
            sample.energy_sensor = field_info;
            sample.energy_counter_source = "NVML_FI_DEV_ENERGY";
            return;
        }
        if (fields.meta[field_energy].present && fields.meta[field_energy].validity != "valid") {
            sample.energy_sensor = field_info;
        } else {
            sample.energy_sensor = total_info;
        }
    }

    void read_utilization(BoardSample& sample, bool thermal_only) {
        if (thermal_only) return;
        if (api_.clock_info) {
            unsigned int value = 0;
            if (api_.clock_info(handle_, NVML_CLOCK_GRAPHICS, &value) == NVML_SUCCESS)
                sample.core_mhz = static_cast<double>(value);
            if (api_.clock_info(handle_, NVML_CLOCK_MEM, &value) == NVML_SUCCESS)
                sample.memory_mhz = static_cast<double>(value);
        }
        if (api_.utilization) {
            nvmlUtilization_t utilization{};
            if (api_.utilization(handle_, &utilization) == NVML_SUCCESS)
                sample.utilization = static_cast<double>(utilization.gpu);
        }
        if (api_.memory_info) {
            nvmlMemory_t memory{};
            if (api_.memory_info(handle_, &memory) == NVML_SUCCESS) {
                sample.used_gib = static_cast<double>(memory.used) / gib;
                sample.total_gib = static_cast<double>(memory.total) / gib;
            }
        }
        if (api_.cuda_compute) {
            int major = 0, minor = 0;
            if (api_.cuda_compute(handle_, &major, &minor) == NVML_SUCCESS) {
                compute_major_ = major;
                compute_minor_ = minor;
            }
        }
    }

    void refresh_fans(BoardSample& sample, Clock::time_point now, std::int64_t wall_now_us) {
        FanPoll poll;
        poll.have = true;
        poll.sampled_at = now;
        poll.sampled_unix_ms = wall_now_us / 1000;

        const char* board_source = "nvmlDeviceGetFanSpeed";
        if (!api_.fan_speed) {
            poll.board_sensor = fan_sensor_info(board_source, "missing_symbol");
        } else if (!board_fan_terminal_validity_.empty()) {
            poll.board_sensor = fan_sensor_info(board_source, board_fan_terminal_validity_);
        } else {
            unsigned int speed = 0;
            const auto rc = api_.fan_speed(handle_, &speed);
            if (rc == NVML_SUCCESS) {
                if (plausible_fan_percent(static_cast<double>(speed))) {
                    poll.board_speed = static_cast<double>(speed);
                    poll.board_sensor = fan_sensor_info(board_source);
                } else {
                    poll.board_sensor = fan_sensor_info(board_source, "invalid");
                }
            } else {
                std::string terminal;
                if (terminal_fan_rc(rc, false, terminal)) board_fan_terminal_validity_ = terminal;
                poll.board_sensor = fan_failed_sensor(board_source, rc);
                if (rc == NVML_ERROR_GPU_IS_LOST) mark_lost(sample);
            }
        }

        const char* count_source = "nvmlDeviceGetNumFans";
        if (fan_count_known_) {
            poll.count = *fan_count_known_;
            poll.count_sensor = fan_sensor_info(count_source);
        } else if (!api_.num_fans) {
            poll.count_sensor = fan_sensor_info(count_source, "missing_symbol");
        } else if (!num_fans_terminal_validity_.empty()) {
            poll.count_sensor = fan_sensor_info(count_source, num_fans_terminal_validity_);
        } else {
            unsigned int count = 0;
            const auto rc = api_.num_fans(handle_, &count);
            if (rc == NVML_SUCCESS) {
                if (count <= kMaxFanCount) {
                    fan_count_known_ = static_cast<std::uint64_t>(count);
                    fan_terminals_.resize(count);
                    poll.count = fan_count_known_;
                    poll.count_sensor = fan_sensor_info(count_source);
                } else {
                    num_fans_terminal_validity_ = "invalid";
                    poll.count_sensor = fan_sensor_info(count_source, "invalid");
                    fan_count_known_.reset();
                    fan_terminals_.clear();
                }
            } else {
                std::string terminal;
                if (terminal_fan_rc(rc, false, terminal)) num_fans_terminal_validity_ = terminal;
                poll.count_sensor = fan_failed_sensor(count_source, rc);
                if (rc == NVML_ERROR_GPU_IS_LOST) mark_lost(sample);
            }
        }

        if (poll.count && *poll.count > 0 && !lost_) {
            const auto count = static_cast<unsigned int>(*poll.count);
            if (fan_terminals_.size() < count) fan_terminals_.resize(count);
            poll.fans.reserve(count);
            for (unsigned int i = 0; i < count && !lost_; ++i) {
                FanSample fan;
                fan.index = i;
                auto& terminal = fan_terminals_[i];

                const char* speed_source = "nvmlDeviceGetFanSpeed_v2";
                if (!api_.fan_speed_v2) {
                    fan.speed_sensor = fan_sensor_info(speed_source, "missing_symbol");
                } else if (!terminal.speed.empty()) {
                    fan.speed_sensor = fan_sensor_info(speed_source, terminal.speed);
                } else {
                    unsigned int value = 0;
                    const auto rc = api_.fan_speed_v2(handle_, i, &value);
                    if (rc == NVML_SUCCESS) {
                        if (plausible_fan_percent(static_cast<double>(value))) {
                            fan.speed_percent = static_cast<double>(value);
                            fan.speed_sensor = fan_sensor_info(speed_source);
                        } else {
                            fan.speed_sensor = fan_sensor_info(speed_source, "invalid");
                        }
                    } else {
                        std::string reason;
                        if (terminal_fan_rc(rc, true, reason)) terminal.speed = reason;
                        fan.speed_sensor = fan_failed_sensor(speed_source, rc);
                        if (rc == NVML_ERROR_GPU_IS_LOST) mark_lost(sample);
                    }
                }

                const char* rpm_source = "nvmlDeviceGetFanSpeedRPM";
                if (!api_.fan_speed_rpm) {
                    fan.rpm_sensor = fan_sensor_info(rpm_source, "missing_symbol");
                } else if (!terminal.rpm.empty()) {
                    fan.rpm_sensor = fan_sensor_info(rpm_source, terminal.rpm);
                } else {
                    nvmlFanSpeedInfo_v1_t info{};
                    info.version = nvmlFanSpeedInfo_v1;
                    info.fan = i;
                    const auto rc = api_.fan_speed_rpm(handle_, &info);
                    if (rc == NVML_SUCCESS) {
                        if (info.version != nvmlFanSpeedInfo_v1) {
                            terminal.rpm = "version_mismatch";
                            fan.rpm_sensor = fan_sensor_info(rpm_source, terminal.rpm);
                        } else if (info.fan != i) {
                            fan.rpm_sensor = fan_sensor_info(rpm_source, "invalid");
                        } else if (plausible_fan_rpm(static_cast<double>(info.speed))) {
                            fan.speed_rpm = static_cast<double>(info.speed);
                            fan.rpm_sensor = fan_sensor_info(rpm_source);
                        } else {
                            fan.rpm_sensor = fan_sensor_info(rpm_source, "invalid");
                        }
                    } else {
                        std::string reason;
                        if (terminal_fan_rc(rc, true, reason)) terminal.rpm = reason;
                        fan.rpm_sensor = fan_failed_sensor(rpm_source, rc);
                        if (rc == NVML_ERROR_GPU_IS_LOST) mark_lost(sample);
                    }
                }

                const char* target_source = "nvmlDeviceGetTargetFanSpeed";
                if (!api_.target_fan_speed) {
                    fan.target_sensor = fan_sensor_info(target_source, "missing_symbol");
                } else if (!terminal.target.empty()) {
                    fan.target_sensor = fan_sensor_info(target_source, terminal.target);
                } else {
                    unsigned int value = 0;
                    const auto rc = api_.target_fan_speed(handle_, i, &value);
                    if (rc == NVML_SUCCESS) {
                        if (plausible_fan_percent(static_cast<double>(value))) {
                            fan.target_percent = static_cast<double>(value);
                            fan.target_sensor = fan_sensor_info(target_source);
                        } else {
                            fan.target_sensor = fan_sensor_info(target_source, "invalid");
                        }
                    } else {
                        std::string reason;
                        if (terminal_fan_rc(rc, true, reason)) terminal.target = reason;
                        fan.target_sensor = fan_failed_sensor(target_source, rc);
                        if (rc == NVML_ERROR_GPU_IS_LOST) mark_lost(sample);
                    }
                }

                const char* policy_source = "nvmlDeviceGetFanControlPolicy_v2";
                if (!api_.fan_control_policy) {
                    fan.policy_sensor = fan_sensor_info(policy_source, "missing_symbol");
                } else if (!terminal.policy.empty()) {
                    fan.policy_sensor = fan_sensor_info(policy_source, terminal.policy);
                } else {
                    nvmlFanControlPolicy_t policy = 0;
                    const auto rc = api_.fan_control_policy(handle_, i, &policy);
                    if (rc == NVML_SUCCESS) {
                        if (policy == NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW) {
                            fan.control_policy = "automatic";
                            fan.policy_sensor = fan_sensor_info(policy_source);
                        } else if (policy == NVML_FAN_POLICY_MANUAL) {
                            fan.control_policy = "manual";
                            fan.policy_sensor = fan_sensor_info(policy_source);
                        } else {
                            fan.policy_sensor = fan_sensor_info(policy_source, "invalid");
                        }
                    } else {
                        std::string reason;
                        if (terminal_fan_rc(rc, true, reason)) terminal.policy = reason;
                        fan.policy_sensor = fan_failed_sensor(policy_source, rc);
                        if (rc == NVML_ERROR_GPU_IS_LOST) mark_lost(sample);
                    }
                }
                if (!lost_) poll.fans.push_back(std::move(fan));
            }
        }
        fan_poll_ = std::move(poll);
    }

    void read_fans(BoardSample& sample, std::int64_t wall_now_us) {
        if (lost_) return;
        const auto now = Clock::now();
        if (!fan_poll_.have || now - fan_poll_.sampled_at >= kFanPollInterval) {
            refresh_fans(sample, now, wall_now_us);
            if (!lost_) apply_fan_poll(sample, fan_poll_, false, 0);
        } else {
            auto age_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                now - fan_poll_.sampled_at).count();
            if (age_ms < 0) age_ms = 0;
            apply_fan_poll(sample, fan_poll_, true, age_ms);
        }
    }

    NvmlApi& api_;
    std::string pci_;
    nvmlDevice_t handle_ = nullptr;
    bool acquired_ = false;
    bool ever_acquired_ = false;
    bool acquisition_attempted_ = false;
    bool lost_ = false;
    bool just_reacquired_ = false;
    Clock::time_point next_acquire_{};
    std::string availability_ = "temporarily_unavailable";
    nvmlReturn_t last_error_ = NVML_SUCCESS;
    std::string name_, uuid_;
    unsigned int architecture_ = NVML_DEVICE_ARCH_UNKNOWN;
    int compute_major_ = 0, compute_minor_ = 0;
    bool temp_v_core_enabled_ = false;
    bool temp_v_max_enabled_ = false;
    bool legacy_core_enabled_ = false;
    bool legacy_max_enabled_ = false;
    bool thermal_settings_enabled_ = false;
    bool margin_enabled_ = false;
    bool field_values_enabled_ = true;
    bool power_enabled_ = false;
    bool limit_enabled_ = false;
    bool enforced_limit_enabled_ = false;
    bool energy_enabled_ = false;
    bool throttle_enabled_ = false;
    std::array<bool, field_slot_count> field_slot_enabled_{};
    std::array<bool, 4> legacy_threshold_enabled_{};
    std::array<bool, field_slot_count> field_timestamp_seen_{};
    std::array<std::int64_t, field_slot_count> previous_field_timestamp_{};
    bool identity_changed_ = false;
    std::string board_fan_terminal_validity_;
    std::string num_fans_terminal_validity_;
    std::optional<std::uint64_t> fan_count_known_;
    std::vector<FanTerminalState> fan_terminals_;
    FanPoll fan_poll_;
};

EnergyPowerSource power_source_from_name(const std::string& name) {
    if (name == "NVML_FI_DEV_POWER_AVERAGE") return EnergyPowerSource::driver_average;
    if (name == "NVML_FI_DEV_POWER_INSTANT") return EnergyPowerSource::driver_instant;
    if (name == "nvmlDeviceGetPowerUsage") return EnergyPowerSource::conventional_usage;
    return EnergyPowerSource::unknown;
}
EnergyCounterSource counter_source_from_name(const std::string& name) {
    if (name == "nvmlDeviceGetTotalEnergyConsumption")
        return EnergyCounterSource::total_energy_consumption;
    if (name == "NVML_FI_DEV_ENERGY") return EnergyCounterSource::field_energy;
    return EnergyCounterSource::unknown;
}
std::string session_average_source(EnergySource source) {
    switch (source) {
    case EnergySource::counter: return "session_energy_counter";
    case EnergySource::integrated: return "session_integrated_power";
    case EnergySource::mixed: return "session_mixed_energy";
    case EnergySource::estimated: return "session_estimated_energy";
    default: return "unavailable";
    }
}

void classify_fan_summary(const BoardSample& sample, NvmlDeviceSummary& device) {
    bool individual_speed = false;
    for (const auto& fan : sample.fans) {
        if (fan.speed_percent) {
            individual_speed = true;
            device.fan_individual_speed = true;
        }
        if (fan.speed_rpm) device.fan_rpm = true;
        if (fan.target_percent) device.fan_target = true;
        if (fan.control_policy) device.fan_policy = true;
    }
    device.fan_speed = sample.fan_speed_percent.has_value();
    device.fan_count = sample.fan_count.has_value();
    if (sample.fan_count) device.fan_count_value = *sample.fan_count;

    std::vector<std::string> failures;
    const auto collect = [&](const SensorInfo& sensor) {
        if (sensor.validity != "valid" && !sensor.validity.empty())
            failures.push_back(sensor.validity);
    };
    if (!sample.fan_speed_percent) collect(sample.fan_speed_sensor);
    if (!sample.fan_count) collect(sample.fan_count_sensor);
    for (const auto& fan : sample.fans) {
        if (!fan.speed_percent) collect(fan.speed_sensor);
        if (!fan.speed_rpm) collect(fan.rpm_sensor);
        if (!fan.target_percent) collect(fan.target_sensor);
        if (!fan.control_policy) collect(fan.policy_sensor);
    }
    const auto has = [&](std::string_view validity) {
        return std::find(failures.begin(), failures.end(), validity) != failures.end();
    };
    if (device.fan_speed || individual_speed) {
        device.fan_status = device.fan_speed && !individual_speed
            ? "board_percentage_only" : "supported";
        return;
    }
    if (has("temporarily_unavailable") || has("stale") || has("cached"))
        device.fan_status = "temporarily_unavailable";
    else if (has("permission_denied"))
        device.fan_status = "permission_denied";
    else if (has("device_lost"))
        device.fan_status = "device_lost";
    else if (has("version_mismatch"))
        device.fan_status = "version_mismatch";
    else if (has("invalid"))
        device.fan_status = "invalid";
    else if (!failures.empty() && std::all_of(failures.begin(), failures.end(),
             [](const std::string& value) { return value == "missing_symbol"; }))
        device.fan_status = "missing_symbol";
    else if (!failures.empty() && std::all_of(failures.begin(), failures.end(),
             [](const std::string& value) { return value == "unsupported"; }))
        device.fan_status = "unsupported";
    else
        device.fan_status = "unavailable";
}
} // namespace

struct BoardMonitor::Impl {
    struct State {
        std::mutex mutex;
        std::condition_variable_any wake;
        BoardSample latest;
        bool exited = false;
    };
    std::shared_ptr<State> state = std::make_shared<State>();
    std::shared_ptr<std::atomic<bool>> active = std::make_shared<std::atomic<bool>>(true);
    std::jthread sampler;

    Impl(std::string pci, bool thermal_only, std::chrono::milliseconds interval,
         bool advanced_thermal, std::string driver_stack)
        : sampler([state = state, active = active, pci = std::move(pci), thermal_only, interval,
                   advanced_thermal, driver_stack = std::move(driver_stack)](std::stop_token stop) {
            NvmlApi& api = runtime();
            if (!ensure_initialized(api)) {
                BoardSample unavailable;
                unavailable.sampled_at = Clock::now();
                unavailable.collection_unix_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count();
                unavailable.mining_active = active->load();
                unavailable.telemetry_stale = true;
                unavailable.availability = api.availability_status();
                {
                    std::lock_guard lock(state->mutex);
                    state->latest = unavailable;
                    state->exited = true;
                }
                state->wake.notify_all();
                return;
            }
            DeviceReader reader(api, pci);
            std::unique_ptr<aurel::AurelThermalProvider> advanced_provider;
            bool advanced_failed = false;
            if (advanced_thermal) {
                try {
                    aurel::ProviderOptions options;
                    options.enabled = true;
                    options.pci = pci;
                    options.driver_version = api.driver_version;
                    options.driver_stack = driver_stack;
                    advanced_provider = std::make_unique<aurel::AurelThermalProvider>(
                        std::move(options));
                } catch (const std::exception&) {
                    advanced_failed = true;
                }
            }
            EnergyAccounting accounting;
            struct PowerObservation {
                std::int64_t timestamp_us;
                double watts;
            };
            std::deque<PowerObservation> power_history;
            std::string power_history_source;
            while (!stop.stop_requested()) {
                const auto sampled_at = Clock::now();
                const auto timestamp_us = std::chrono::duration_cast<std::chrono::microseconds>(
                    sampled_at.time_since_epoch()).count();
                const bool mining_active = active->load();
                BoardSample sample;
                std::optional<std::uint64_t> counter_mj;
                const bool acquired = reader.acquire(sampled_at);
                bool healthy = false;
                if (acquired) {
                    healthy = reader.read(sample, counter_mj, thermal_only);
                } else {
                    sample.gpu_name = reader.name();
                    sample.gpu_uuid = reader.uuid();
                    sample.device_lost = reader.device_lost();
                    sample.availability = reader.availability();
                    sample.telemetry_stale = true;
                }
                if (advanced_provider) {
                    if (!sample.device_lost) {
                        try { advanced_provider->poll(sampled_at); } catch (...) {}
                    }
                    if (healthy && !sample.device_lost) {
                        apply_provider_reading(sample, advanced_provider->telemetry());
                    } else {
                        sample.advanced_thermal = advanced_provider->telemetry();
                    }
                } else if (advanced_failed) {
                    aurel::ProviderTelemetry failed;
                    failed.enabled = true;
                    failed.state = "driver_error";
                    failed.reason = "internal_error";
                    failed.hotspot.validity = "temporarily_unavailable";
                    failed.hotspot.reason = "internal_error";
                    failed.memory_junction.validity = "temporarily_unavailable";
                    failed.memory_junction.reason = "internal_error";
                    apply_provider_reading(sample, failed);
                }
                if (sample.device_lost) sample.availability = "device_lost";
                sample.collection_unix_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count();
                sample.mining_active = mining_active;
                sample.sampled_at = sampled_at;

                if (!thermal_only) {
                    if (sample.identity_changed || sample.reacquired) {
                        power_history.clear();
                        power_history_source.clear();
                        // Never bridge an old device/counter anchor into a new
                        // identity or a reacquisition boundary.
                        accounting.on_unavailable(timestamp_us, sample.mining_active);
                    }
                    if (healthy && !sample.device_lost &&
                        (sample.power_integration_w || counter_mj)) {
                        accounting.on_sample(timestamp_us, sample.power_integration_w, counter_mj,
                            sample.mining_active,
                            power_source_from_name(sample.power_integration_source),
                            counter_source_from_name(sample.energy_counter_source));
                        if (sample.power_integration_w) {
                            if (!power_history_source.empty() &&
                                !sample.power_integration_source.empty() &&
                                power_history_source != sample.power_integration_source)
                                power_history.clear();
                            if (!sample.power_integration_source.empty())
                                power_history_source = sample.power_integration_source;
                            power_history.push_back({timestamp_us, *sample.power_integration_w});
                            while (power_history.size() > 3600) power_history.pop_front();
                        }
                    } else {
                        accounting.on_unavailable(timestamp_us, sample.mining_active);
                        power_history.clear();
                        power_history_source.clear();
                    }
                    const EnergyTotals totals = accounting.totals();
                    if (totals.samples > 0 || totals.power_observed || totals.counter_observed ||
                        totals.intervals > 0 || totals.unavailable_observations > 0) {
                        const bool has_covered_energy = totals.covered_seconds > 0.0 ||
                            totals.counter_j > 0.0 || totals.integrated_j > 0.0 ||
                            totals.estimated_j > 0.0;
                        if (has_covered_energy) {
                            sample.joules = totals.session_j();
                            sample.energy_source = telemetry::energy_source_name(totals.source());
                            sample.energy_power_source = sample.power_integration_source;
                            sample.estimated_energy = totals.source() != EnergySource::counter;
                            sample.energy_counter_j = totals.counter_j;
                            sample.energy_integrated_j = totals.integrated_j;
                            sample.energy_estimated_j = totals.estimated_j;
                            sample.energy_inactive_j = totals.inactive_j;
                            sample.energy_active_j = totals.active_j();
                            sample.energy_coverage = totals.coverage_fraction();
                            sample.energy_active_coverage = totals.active_coverage_fraction();
                        }
                        sample.energy_unknown_intervals = totals.unknown_intervals;
                        sample.energy_counter_discontinuities = totals.counter_discontinuities;
                        sample.energy_counter_source_transitions = totals.counter_source_transitions;
                        sample.energy_power_source_transitions = totals.power_source_transitions;
                        sample.energy_continuity_breaks = totals.continuity_breaks;
                        sample.energy_unavailable_observations = totals.unavailable_observations;
                        sample.energy_power_samples = totals.power_samples;
                        sample.energy_non_monotonic_timestamps = totals.non_monotonic_timestamps;
                        sample.energy_repeated_timestamps = totals.repeated_timestamps;
                        sample.power_sample_average_w = totals.average_power_w();
                        sample.power_counter_average_w = totals.counter_average_power_w();
                        sample.power_integrated_average_w = totals.integrated_average_power_w();
                        sample.power_average_w = sample.power_sample_average_w;
                        sample.power_valid_samples = totals.power_samples;
                        if (totals.has_power) sample.power_peak_w = totals.peak_power_w;
                        const bool complete = has_covered_energy && totals.total_seconds > 0.0 &&
                            totals.coverage_fraction() >= 0.999999;
                        if (complete) {
                            sample.power_session_average_w = totals.session_average_power_w();
                            sample.power_session_average_source = session_average_source(totals.source());
                        } else if (sample.power_sample_average_w) {
                            sample.power_session_average_w = sample.power_sample_average_w;
                            sample.power_session_average_source = "sampled_power_partial_coverage";
                        }
                        if (!power_history.empty()) {
                            double sum = 0.0;
                            std::uint64_t rolling_count = 0;
                            std::vector<double> values;
                            values.reserve(power_history.size());
                            for (const auto& observation : power_history) {
                                values.push_back(observation.watts);
                                if (observation.timestamp_us >= timestamp_us - 60'000'000) {
                                    sum += observation.watts;
                                    ++rolling_count;
                                }
                            }
                            if (rolling_count) {
                                sample.power_rolling_average_w =
                                    sum / static_cast<double>(rolling_count);
                            }
                            std::sort(values.begin(), values.end());
                            const auto rank = static_cast<std::size_t>(
                                std::ceil(0.95 * static_cast<double>(values.size())));
                            const auto index = rank == 0 ? 0 : std::min(values.size() - 1, rank - 1);
                            sample.power_p95_w = values[index];
                            sample.power_p95_samples = values.size();
                        }
                    }
                }
                if (sample.device_lost) {
                    sample.temperature.reset();
                    sample.hotspot_c.reset();
                    sample.hotspot_delta_c.reset();
                    sample.memory_c.reset();
                    sample.memory_junction_c.reset();
                    sample.watts.reset();
                    sample.power_usage_w.reset();
                    sample.power_instantaneous_w.reset();
                    sample.power_driver_average_w.reset();
                    sample.power_integration_w.reset();
                    sample.power_peak_w.reset();
                    sample.power_average_w.reset();
                    sample.power_session_average_w.reset();
                    sample.power_rolling_average_w.reset();
                    sample.power_p95_w.reset();
                    sample.power_limit_w.reset();
                    sample.enforced_power_limit_w.reset();
                    sample.shutdown_threshold_c.reset();
                    sample.slowdown_threshold_c.reset();
                    sample.gpu_max_threshold_c.reset();
                    sample.memory_max_threshold_c.reset();
                    sample.thermal_margin_c.reset();
                    sample.thermal_margin_delta_c.reset();
                    sample.throttle_reasons.reset();
                    sample.thermal_throttle = false;
                    sample.power_throttle = false;
                    sample.fan_speed_percent.reset();
                    sample.fan_count.reset();
                    sample.fans.clear();
                    sample.fan_sampled_unix_ms = 0;
                    sample.fan_speed_sensor = fan_sensor_info("nvmlDeviceGetFanSpeed", "device_lost");
                    sample.fan_count_sensor = fan_sensor_info("nvmlDeviceGetNumFans", "device_lost");
                }
                {
                    std::lock_guard lock(state->mutex);
                    state->latest = sample;
                }
                const auto until = sampled_at + interval;
                std::unique_lock lock(state->mutex);
                state->wake.wait_until(lock, stop, until, [] { return false; });
            }
            {
                std::lock_guard lock(state->mutex);
                state->exited = true;
            }
            state->wake.notify_all();
        }) {}

    ~Impl() {
        sampler.request_stop();
        std::unique_lock lock(state->mutex);
        if (!state->wake.wait_for(lock, std::chrono::milliseconds(250), [&] { return state->exited; }))
            sampler.detach();
    }
};

BoardMonitor::BoardMonitor(const std::string& pci, bool thermal_only,
                           std::chrono::milliseconds interval, bool advanced_thermal,
                           std::string driver_stack)
    : impl_(std::make_unique<Impl>(pci, thermal_only, interval, advanced_thermal,
                                   std::move(driver_stack))) {}
BoardMonitor::~BoardMonitor() = default;
BoardSample BoardMonitor::read() const {
    std::lock_guard lock(impl_->state->mutex);
    return impl_->state->latest;
}
void BoardMonitor::set_active(bool active) {
    impl_->active->store(active);
}

GuardianThermalCoverage probe_guardian_thermal(std::string pci, std::string driver_stack) {
    if (pci.empty()) return {};
    // Guardian accepts both four- and eight-digit PCI domains.
    if (pci.size() == 16 && pci.starts_with("0000")) pci.erase(0, 4);
    for (auto& character : pci)
        if (character >= 'A' && character <= 'F') character += 'a' - 'A';

    NvmlApi& api = runtime();
    if (!ensure_initialized(api)) return {};
    DeviceReader reader(api, pci);
    if (!reader.acquire(Clock::now())) return {};
    BoardSample sample;
    std::optional<std::uint64_t> counter_mj;
    if (!reader.read(sample, counter_mj, true)) return {};
    const auto usable = [](const std::optional<double>& reading, const SensorInfo& sensor) {
        // Use the same acceptable temperature range as Guardian's ThermalGate.
        return reading && std::isfinite(*reading) && *reading >= -30 && *reading <= 160 &&
            sensor.validity == "valid" && !sensor.display_only;
    };
    GuardianThermalCoverage result{usable(sample.temperature, sample.core_sensor),
                                   usable(sample.hotspot_c, sample.hotspot_sensor),
                                   usable(sample.memory_c, sample.memory_sensor)};
    aurel::ProviderOptions options;
    options.enabled = true;
    options.pci = pci;
    options.driver_version = api.driver_version;
    options.driver_stack = std::move(driver_stack);
    const auto advanced = aurel::probe_aurel_thermal(options);
    const bool junction_reliable = advanced.state == "available" &&
        advanced.qualification == "reference_physically_correlated" &&
        aurel::is_authoritative_memory_junction(advanced.memory_junction,
                                                advanced.driver_compatibility) &&
        std::isfinite(advanced.memory_junction.celsius) &&
        advanced.memory_junction.celsius >= -30.0 && advanced.memory_junction.celsius <= 160.0;
    result.memory_junction = junction_reliable;
    if (junction_reliable) {
        result.memory_junction_reason = advanced.memory_junction.qualification;
    } else if (advanced.memory_junction.valid && advanced.memory_junction.display_only) {
        result.memory_junction_reason = advanced.memory_junction.qualification.empty()
            ? "memory_junction_display_only" : advanced.memory_junction.qualification;
    } else if (!advanced.memory_junction.reason.empty()) {
        result.memory_junction_reason = advanced.memory_junction.reason;
    } else {
        result.memory_junction_reason = advanced.reason;
    }
    return result;
}

std::string guardian_limit_text(unsigned limit, bool available) {
    const auto value = limit ? std::to_string(limit) + " C" : std::string("disabled");
    return value + (available ? " (NVML available)" :
                    limit ? " (NVML unavailable; mining blocked)" : " (NVML unavailable)");
}

NvmlSummary probe_nvml() {
    NvmlSummary summary;
    NvmlApi& api = runtime();
    if (!ensure_initialized(api)) {
        summary.error = api.error;
        return summary;
    }
    summary.available = true;
    summary.library_path = api.library_path;
    summary.driver_version = api.driver_version;
    summary.nvml_version = api.nvml_version;
    if (!api.get_count || !api.handle_by_index) {
        summary.error = "NVML index query symbols are not available";
        return summary;
    }
    unsigned int count = 0;
    const auto count_rc = api.get_count(&count);
    if (count_rc != NVML_SUCCESS) {
        summary.error = "nvmlDeviceGetCount returned " + std::to_string(static_cast<int>(count_rc));
        return summary;
    }
    count = std::min<unsigned int>(count, 64);
    for (unsigned int i = 0; i < count; ++i) {
        nvmlDevice_t handle = nullptr;
        if (api.handle_by_index(i, &handle) != NVML_SUCCESS || !handle) continue;
        DeviceReader reader(api, handle);
        BoardSample sample;
        std::optional<std::uint64_t> counter_mj;
        const bool healthy = reader.read(sample, counter_mj, false);
        (void)healthy;
        NvmlDeviceSummary device;
        device.name = sample.gpu_name;
        device.core_temp = sample.core_sensor.validity == "valid";
        device.hotspot_temp = sample.hotspot_sensor.validity == "valid";
        device.memory_temp = sample.memory_sensor.validity == "valid";
        device.power = sample.power_usage_sensor.validity == "valid";
        device.power_average = sample.power_driver_average_sensor.validity == "valid";
        device.power_instantaneous = sample.power_instantaneous_sensor.validity == "valid";
        device.power_limit = sample.power_limit_sensor.validity == "valid";
        device.energy_counter = sample.energy_sensor.validity == "valid";
        device.throttle_reasons = sample.throttle_sensor.validity == "valid";
        device.temperature_thresholds = sample.shutdown_threshold_c || sample.slowdown_threshold_c ||
            sample.gpu_max_threshold_c || sample.memory_max_threshold_c;
        device.thermal_margin = sample.thermal_margin_c.has_value();
        classify_fan_summary(sample, device);
        summary.devices.push_back(std::move(device));
    }
    return summary;
}

} // namespace tst::console
