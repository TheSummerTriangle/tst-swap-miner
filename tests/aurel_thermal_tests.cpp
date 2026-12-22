// SPDX-License-Identifier: GPL-3.0-or-later
// Isolated native Aurel provider, BoardMonitor integration and Guardian
// isolation tests. Uses independent fake NVAPI/NVML shared libraries.
#include "aurel_thermal.hpp"
#include "aurel_installer.hpp"
#include "console_panels.hpp"
#include "guardian.hpp"
#include "nvapi_abi.hpp"
#include "observatory.hpp"
#include "pool_telemetry.hpp"
#include "yyjson.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
int checks = 0;
void check(bool ok, const char* why) {
    ++checks;
    if (!ok) throw std::runtime_error(why);
}
void near(double a, double b, double eps, const char* why) {
    if (!(std::abs(a - b) <= eps)) {
        std::cerr << "got " << a << " expected " << b << "\n";
        throw std::runtime_error(why);
    }
    ++checks;
}
void set_env(const char* name, const std::string& value) { setenv(name, value.c_str(), 1); }
void unset_env(const char* name) { unsetenv(name); }

struct FakeNvapiControl {
    void* handle = nullptr;
    void (*reset)() = nullptr;
    void (*set_gpu_count)(int) = nullptr;
    void (*set_gpu_bus)(int, unsigned) = nullptr;
    void (*set_gpu_slot)(int, unsigned) = nullptr;
    void (*set_gpu_pci)(int, unsigned, unsigned, unsigned, unsigned) = nullptr;
    void (*set_gpu_arch)(int, unsigned, unsigned) = nullptr;
    void (*set_initialize_status)(int) = nullptr;
    void (*set_enumeration_status)(int) = nullptr;
    void (*set_thermal_sensors_status)(int) = nullptr;
    void (*set_sensor_bit_limit)(int) = nullptr;
    void (*set_mask_probe_fail_status)(int) = nullptr;
    void (*set_raw)(int, int) = nullptr;
    void (*set_returned_mask_override)(int, unsigned) = nullptr;
    void (*set_sensors_fail_count)(int, int) = nullptr;
    void (*invalidate_next_sensor_call)() = nullptr;
    void (*set_reorder)(int) = nullptr;
    void (*set_missing_interface)(unsigned) = nullptr;
    unsigned (*init_calls)() = nullptr;
    unsigned (*unload_calls)() = nullptr;
    unsigned (*enum_calls)() = nullptr;
    unsigned (*sensor_calls)() = nullptr;

    template <class Fn>
    Fn sym(const char* name) const {
        return reinterpret_cast<Fn>(dlsym(handle, name));
    }
    explicit FakeNvapiControl(const char* path) {
        handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        check(handle != nullptr, "fake NVAPI dlopen failed");
        reset = sym<decltype(reset)>("tst_fake_nvapi_reset");
        set_gpu_count = sym<decltype(set_gpu_count)>("tst_fake_nvapi_set_gpu_count");
        set_gpu_bus = sym<decltype(set_gpu_bus)>("tst_fake_nvapi_set_gpu_bus");
        set_gpu_slot = sym<decltype(set_gpu_slot)>("tst_fake_nvapi_set_gpu_slot");
        set_gpu_pci = sym<decltype(set_gpu_pci)>("tst_fake_nvapi_set_gpu_pci");
        set_gpu_arch = sym<decltype(set_gpu_arch)>("tst_fake_nvapi_set_gpu_arch");
        set_initialize_status =
            sym<decltype(set_initialize_status)>("tst_fake_nvapi_set_initialize_status");
        set_enumeration_status =
            sym<decltype(set_enumeration_status)>("tst_fake_nvapi_set_enumeration_status");
        set_thermal_sensors_status =
            sym<decltype(set_thermal_sensors_status)>("tst_fake_nvapi_set_thermal_sensors_status");
        set_sensor_bit_limit =
            sym<decltype(set_sensor_bit_limit)>("tst_fake_nvapi_set_sensor_bit_limit");
        set_mask_probe_fail_status =
            sym<decltype(set_mask_probe_fail_status)>("tst_fake_nvapi_set_mask_probe_fail_status");
        set_raw = sym<decltype(set_raw)>("tst_fake_nvapi_set_raw");
        set_returned_mask_override = sym<decltype(set_returned_mask_override)>(
            "tst_fake_nvapi_set_returned_mask_override");
        set_sensors_fail_count =
            sym<decltype(set_sensors_fail_count)>("tst_fake_nvapi_set_sensors_fail_count");
        invalidate_next_sensor_call = sym<decltype(invalidate_next_sensor_call)>(
            "tst_fake_nvapi_invalidate_next_sensor_call");
        set_reorder = sym<decltype(set_reorder)>("tst_fake_nvapi_set_reorder");
        set_missing_interface =
            sym<decltype(set_missing_interface)>("tst_fake_nvapi_set_missing_interface");
        init_calls = sym<decltype(init_calls)>("tst_fake_nvapi_init_calls");
        unload_calls = sym<decltype(unload_calls)>("tst_fake_nvapi_unload_calls");
        enum_calls = sym<decltype(enum_calls)>("tst_fake_nvapi_enum_calls");
        sensor_calls = sym<decltype(sensor_calls)>("tst_fake_nvapi_sensor_calls");
        check(reset && set_gpu_count && set_gpu_bus && set_gpu_slot && set_gpu_pci &&
                  set_gpu_arch && set_initialize_status && set_enumeration_status &&
                  set_thermal_sensors_status && set_sensor_bit_limit &&
                  set_mask_probe_fail_status && set_raw && set_returned_mask_override &&
                  set_sensors_fail_count && invalidate_next_sensor_call && set_reorder &&
                  set_missing_interface && init_calls && unload_calls && enum_calls &&
                  sensor_calls,
              "fake NVAPI control symbols missing");
    }
};

struct FakeNvmlControl {
    void* handle = nullptr;
    void (*reset)() = nullptr;
    void (*set_core_temp)(int) = nullptr;
    void (*set_power_mw)(unsigned) = nullptr;
    void (*set_power_usage_supported)(int) = nullptr;
    void (*set_power_fields_supported)(int) = nullptr;
    void (*set_energy_supported)(int) = nullptr;
    void (*set_energy_field_supported)(int) = nullptr;
    void (*set_temperature_v_supported)(int) = nullptr;
    void (*set_legacy_temperature_supported)(int) = nullptr;
    void (*set_thermal_settings_supported)(int) = nullptr;
    void (*set_field_values_supported)(int) = nullptr;
    void (*set_field_failure)(unsigned, int) = nullptr;
    void (*set_margin_supported)(int) = nullptr;
    void (*set_architecture)(unsigned) = nullptr;
    void (*set_driver_version)(const char*) = nullptr;

    template <class Fn>
    Fn sym(const char* name) const {
        return reinterpret_cast<Fn>(dlsym(handle, name));
    }
    explicit FakeNvmlControl(const char* path) {
        handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        check(handle != nullptr, "fake NVML dlopen failed");
        reset = sym<decltype(reset)>("tst_fake_nvml_reset");
        set_core_temp = sym<decltype(set_core_temp)>("tst_fake_nvml_set_core_temp");
        set_power_mw = sym<decltype(set_power_mw)>("tst_fake_nvml_set_power_mw");
        set_power_usage_supported =
            sym<decltype(set_power_usage_supported)>("tst_fake_nvml_set_power_usage_supported");
        set_power_fields_supported =
            sym<decltype(set_power_fields_supported)>("tst_fake_nvml_set_power_fields_supported");
        set_energy_supported =
            sym<decltype(set_energy_supported)>("tst_fake_nvml_set_energy_supported");
        set_energy_field_supported =
            sym<decltype(set_energy_field_supported)>("tst_fake_nvml_set_energy_field_supported");
        set_temperature_v_supported = sym<decltype(set_temperature_v_supported)>(
            "tst_fake_nvml_set_temperature_v_supported");
        set_legacy_temperature_supported = sym<decltype(set_legacy_temperature_supported)>(
            "tst_fake_nvml_set_legacy_temperature_supported");
        set_thermal_settings_supported = sym<decltype(set_thermal_settings_supported)>(
            "tst_fake_nvml_set_thermal_settings_supported");
        set_field_values_supported =
            sym<decltype(set_field_values_supported)>("tst_fake_nvml_set_field_values_supported");
        set_field_failure = sym<decltype(set_field_failure)>("tst_fake_nvml_set_field_failure");
        set_margin_supported =
            sym<decltype(set_margin_supported)>("tst_fake_nvml_set_margin_supported");
        set_architecture = sym<decltype(set_architecture)>("tst_fake_nvml_set_architecture");
        set_driver_version = sym<decltype(set_driver_version)>("tst_fake_nvml_set_driver_version");
        check(reset && set_core_temp && set_power_mw && set_power_usage_supported &&
                  set_power_fields_supported && set_energy_supported &&
                  set_energy_field_supported && set_temperature_v_supported &&
                  set_legacy_temperature_supported && set_thermal_settings_supported &&
                  set_field_values_supported && set_field_failure && set_margin_supported &&
                  set_architecture && set_driver_version,
              "fake NVML control symbols missing");
    }
};

tst::aurel::ProviderOptions options_for(std::string pci = "0000:0a:00.0",
                                        std::string stack = "conventional_nvidia",
                                        std::string version = "620.70.10") {
    tst::aurel::ProviderOptions options;
    options.enabled = true;
    options.pci = std::move(pci);
    options.driver_stack = std::move(stack);
    options.driver_version = std::move(version);
    return options;
}

tst::console::BoardSample wait_sample(tst::console::BoardMonitor& monitor, unsigned ms = 200) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    return monitor.read();
}

void provider_abi_and_decode() {
    using namespace tst::aurel;
    double value = 0.0;
    check(decode_temperature_raw(9088, value), "raw 9088 accepted");
    near(value, 35.5, 1e-12, "raw 9088 fixed point");
    check(decode_temperature_raw(-1024, value), "negative raw accepted");
    near(value, -4.0, 1e-12, "negative signed fixed point");
    check(decode_temperature_raw(1, value), "small positive raw accepted");
    near(value, 1.0 / 256.0, 1e-12, "small positive fixed point");
    check(!decode_temperature_raw(0, value), "zero raw rejected");
    check(!decode_temperature_raw(65280, value), "255 C sentinel rejected");
    check(!decode_temperature_raw(40000, value), "implausible high raw rejected");
    check(!decode_temperature_raw(-30000, value), "implausible low raw rejected");
    static_assert(tst::aurel::nvapi::kThermalSensorsVersion == 0x000200A8u);
    static_assert(sizeof(tst::aurel::nvapi::NvThermalSensors) == 168);
    static_assert(sizeof(tst::aurel::nvapi::NvGpuThermalSettings) == 68);
}

void provider_disabled_and_loader_failures(const std::string& fake_path,
                                           const std::string& no_query_path,
                                           FakeNvapiControl& fake) {
    using namespace tst::aurel;
    const auto now = std::chrono::steady_clock::now();
    set_env("TST_NVAPI_LIBRARY", fake_path);
    fake.reset();
    {
        ProviderOptions options;
        AurelThermalProvider provider(options);
        provider.poll(now);
        const auto state = provider.telemetry();
        check(state.state == "disabled" && !state.enabled, "disabled provider state");
        check(state.hotspot.validity == "disabled", "disabled sensor state");
        check(!state.library_available, "disabled provider did not load library");
    }

    set_env("TST_NVAPI_LIBRARY", "/tmp/tst-aurel-definitely-missing-libnvidia-api.so.1");
    {
        AurelThermalProvider provider(options_for());
        provider.poll(now);
        const auto state = provider.telemetry();
        check(state.state == "library_missing" && !state.library_available,
              "missing library state");
        check(state.reason == "thermal_library_missing", "missing library reason");
        check(state.hotspot.validity == "unavailable" &&
              state.memory_junction.validity == "unavailable",
              "missing library leaves sensors unavailable");
    }

    {
        set_env("TST_NVAPI_LIBRARY", "relative/libnvidia-api.so.1");
        AurelThermalProvider provider(options_for());
        provider.poll(now);
        const auto state = provider.telemetry();
        check(state.state == "library_load_failed", "relative path rejected");
        check(state.reason == "thermal_library_path_untrusted", "relative path reason");
    }

    const auto scratch = std::filesystem::path("/tmp") /
        ("tst-aurel-untrusted-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(scratch);
    ::chmod(scratch.c_str(), 0700);
    const auto writable = scratch / "libnvidia-api.so.1";
    {
        std::ofstream file(writable, std::ios::binary);
        file << "not a library";
    }
    ::chmod(writable.c_str(), 0666);
    set_env("TST_NVAPI_LIBRARY", writable.string());
    {
        AurelThermalProvider provider(options_for());
        provider.poll(now);
        const auto state = provider.telemetry();
        check(state.state == "library_load_failed", "world-writable path rejected");
        check(state.reason == "thermal_library_path_untrusted", "world-writable path reason");
    }
    ::chmod(writable.c_str(), 0600);
    {
        AurelThermalProvider provider(options_for());
        provider.poll(now);
        const auto state = provider.telemetry();
        check(state.state == "library_load_failed", "invalid ELF classified as load failure");
        check(state.reason == "thermal_library_load_failed", "invalid ELF reason");
    }
    std::filesystem::remove_all(scratch);

    set_env("TST_NVAPI_LIBRARY", no_query_path);
    {
        AurelThermalProvider provider(options_for());
        provider.poll(now);
        const auto state = provider.telemetry();
        check(state.state == "query_interface_missing", "missing query interface state");
        check(state.library_available, "library file available when interface missing");
        check(state.reason == "nvapi_query_interface_missing", "missing query interface reason");
    }

    set_env("TST_NVAPI_LIBRARY", fake_path);
    fake.reset();
    fake.set_initialize_status(-1);
    {
        AurelThermalProvider provider(options_for());
        provider.poll(now);
        const auto state = provider.telemetry();
        check(state.state == "initialization_failed", "initialization failure state");
        check(state.reason == "nvapi_initialize_failed", "initialization failure reason");
        check(!state.initialized && state.library_available, "initialization failure metadata");
    }

    fake.reset();
    fake.set_missing_interface(tst::aurel::nvapi::kInterfaceGpuGetThermalSensors);
    {
        AurelThermalProvider provider(options_for());
        provider.poll(now);
        const auto state = provider.telemetry();
        check(state.state == "unsupported", "missing thermal sensor function unsupported");
        check(state.reason == "thermal_sensors_function_missing", "missing function reason");
    }
}

void provider_happy_path_and_guards(const std::string& fake_path, FakeNvapiControl& fake) {
    using namespace tst::aurel;
    set_env("TST_NVAPI_LIBRARY", fake_path);
    const auto start = std::chrono::steady_clock::now();
    fake.reset();
    {
        AurelThermalProvider provider(options_for());
        provider.poll(start);
        auto state = provider.telemetry();
        check(state.state == "available", "qualified provider available");
        check(state.initialized && state.library_available, "provider initialized metadata");
        check(state.capability_mask_known && state.capability_mask == 0x000003FFu,
              "capability mask discovery");
        check(state.hotspot.valid && state.hotspot.channel == 1 &&
              state.hotspot.source == "nvapi:GetThermalSensors[ch1]",
              "hotspot channel 1");
        near(state.hotspot.celsius, 35.5, 1e-9, "hotspot fixed point value");
        check(state.memory_junction.valid && state.memory_junction.channel == 9,
              "memory junction channel 9");
        near(state.memory_junction.celsius, 36.0, 1e-9, "memory junction value");
        check(state.hotspot.qualification == "reference_physically_correlated" &&
              state.memory_junction.qualification == "reference_physically_correlated",
              "qualified reference mapping label");
        check(state.driver_compatibility == "qualified_linux_conventional_620.70.10",
              "qualified driver pairing");
        check(state.hotspot.display_only && !state.memory_junction.display_only,
              "qualified memory junction is authoritative; hotspot stays display-only");
        const auto calls_after_init = fake.sensor_calls();
        check(calls_after_init == 12, "mask discovery plus one query call count");
        provider.poll(start + std::chrono::seconds(1));
        check(fake.sensor_calls() == calls_after_init + 1,
              "normal polling reuses cached mask without rediscovery");
        check(fake.init_calls() == 1 && fake.enum_calls() == 1,
              "library initialized and devices enumerated once");
        state = provider.telemetry();
        check(state.state == "available", "provider remains available");
    }

    fake.reset();
    fake.set_returned_mask_override(1, 0x001u);
    {
        AurelThermalProvider provider(options_for());
        provider.poll(start);
        const auto state = provider.telemetry();
        check(state.state == "available", "provider available with returned-mask mismatch");
        check(!state.hotspot.valid && state.hotspot.reason == "channel_not_in_returned_mask",
              "hotspot requires returned mask bit");
        check(!state.memory_junction.valid &&
              state.memory_junction.reason == "channel_not_in_returned_mask",
              "memory junction requires returned mask bit");
        provider.poll(start + std::chrono::seconds(1));
        check(fake.sensor_calls() == 13, "returned-mask guard does not probe channels");
    }
    fake.reset();
    fake.set_raw(1, -1024);
    fake.set_raw(9, 0);
    {
        AurelThermalProvider provider(options_for());
        provider.poll(start);
        const auto state = provider.telemetry();
        check(state.hotspot.valid, "negative signed fixed-point channel accepted");
        near(state.hotspot.celsius, -4.0, 1e-9, "negative hotspot value");
        check(!state.memory_junction.valid &&
              state.memory_junction.validity == "invalid" &&
              state.memory_junction.reason == "implausible_raw_value",
              "zero raw memory junction rejected");
    }
    fake.reset();
    fake.set_raw(1, 65280);
    fake.set_raw(9, 40000);
    {
        AurelThermalProvider provider(options_for());
        provider.poll(start);
        const auto state = provider.telemetry();
        check(!state.hotspot.valid && state.hotspot.validity == "invalid",
              "255 C sentinel rejected");
        check(!state.memory_junction.valid && state.memory_junction.validity == "invalid",
              "implausible raw value rejected");
    }
    // Unqualified driver pairing is labelled, not silently qualified.
    fake.reset();
    {
        AurelThermalProvider provider(options_for("0000:0a:00.0", "conventional_nvidia", "999.01"));
        provider.poll(start);
        const auto state = provider.telemetry();
        check(state.state == "available", "unqualified driver pairing still display-only");
        check(state.driver_compatibility == "unqualified_driver", "unqualified driver label");
        check(state.hotspot.qualification ==
                  "reference_physically_correlated_unqualified_driver",
              "sensor driver qualification label");
        check(state.memory_junction.display_only,
              "unqualified driver memory junction remains display-only");
    }
}

void provider_capability_and_identity(const std::string& fake_path, FakeNvapiControl& fake) {
    using namespace tst::aurel;
    set_env("TST_NVAPI_LIBRARY", fake_path);
    const auto start = std::chrono::steady_clock::now();

    fake.reset();
    {
        AurelThermalProvider provider(options_for("0000:0a:00.0", "community_nvdriver", "620.70.10"));
        provider.poll(start);
        const auto state = provider.telemetry();
        check(state.state == "unsupported" &&
              state.reason == "community_driver_has_no_genuine_advanced_thermal",
              "community driver unsupported");
        check(state.driver_compatibility == "unsupported_community_driver",
              "community driver compatibility label");
        check(fake.sensor_calls() == 0, "community driver does not probe thermal channels");
    }

    fake.reset();
    fake.set_gpu_arch(0, tst::aurel::nvapi::kArchitectureAda, 2);
    {
        AurelThermalProvider provider(options_for());
        provider.poll(start);
        check(provider.telemetry().state == "unsupported" &&
              provider.telemetry().reason == "no_qualified_mapping_for_device",
              "Ada unqualified mapping");
    }
    fake.reset();
    fake.set_gpu_pci(0, 0x220610DEu, 0x48683842u, 0xA1, 0x2206u);
    {
        AurelThermalProvider provider(options_for());
        provider.poll(start);
        check(provider.telemetry().reason == "no_qualified_mapping_for_device",
              "unknown device ID unqualified");
    }
    fake.reset();
    fake.set_gpu_pci(0, 0x220Au, 0x48683842u, 0xA1, 0);
    {
        AurelThermalProvider provider(options_for());
        provider.poll(start);
        check(provider.telemetry().state == "available", "extended device identifier fallback");
    }

    fake.reset();
    fake.set_gpu_count(2);
    fake.set_gpu_bus(0, 0x0A);
    fake.set_gpu_bus(1, 0x0B);
    fake.set_reorder(1);
    {
        AurelThermalProvider provider(options_for("0000:0b:00.0"));
        provider.poll(start);
        check(provider.telemetry().state == "available",
              "reversed enumeration matched by PCI bus");
    }
    {
        AurelThermalProvider provider(options_for("0000:0c:00.0"));
        provider.poll(start);
        check(provider.telemetry().state == "device_unmatched" &&
              provider.telemetry().reason == "pci_device_not_found",
              "missing device unmatched");
    }
    fake.reset();
    fake.set_gpu_count(2);
    fake.set_gpu_bus(0, 0x0A);
    fake.set_gpu_bus(1, 0x0A);
    {
        AurelThermalProvider provider(options_for("0000:0a:00.0"));
        provider.poll(start);
        check(provider.telemetry().state == "device_unmatched" &&
              provider.telemetry().reason == "ambiguous_pci_identity",
              "identical GPUs ambiguous");
    }
    fake.reset();
    {
        AurelThermalProvider provider(options_for("not-a-pci-address"));
        provider.poll(start);
        check(provider.telemetry().state == "device_unmatched" &&
              provider.telemetry().reason == "pci_identity_invalid",
              "invalid PCI identity rejected");
    }
    fake.reset();
    fake.set_gpu_slot(0, 8);
    {
        AurelThermalProvider provider(options_for("0000:0a:01.0"));
        provider.poll(start);
        check(provider.telemetry().state == "available", "devfn slot match accepted");
    }

    fake.reset();
    fake.set_sensor_bit_limit(0);
    {
        AurelThermalProvider provider(options_for());
        provider.poll(start);
        auto state = provider.telemetry();
        check(state.state == "driver_error" &&
              state.reason == "thermal_capability_unavailable",
              "capability failure driver error");
        const auto calls = fake.sensor_calls();
        provider.poll(start + std::chrono::seconds(1));
        check(fake.sensor_calls() == calls, "persistent failure backoff avoids probe storm");
        provider.poll(start + std::chrono::seconds(31));
        check(fake.sensor_calls() == calls + 1, "bounded retry after backoff");
        state = provider.telemetry();
        check(state.state == "driver_error", "capability failure remains after retry");
    }
    fake.reset();
    fake.set_sensor_bit_limit(0);
    fake.set_mask_probe_fail_status(static_cast<int>(tst::aurel::nvapi::Status::NotSupported));
    {
        AurelThermalProvider provider(options_for());
        provider.poll(start);
        check(provider.telemetry().state == "unsupported" &&
              provider.telemetry().reason == "thermal_sensors_not_supported",
              "unsupported thermal sensor interface");
        const auto calls = fake.sensor_calls();
        provider.poll(start + std::chrono::seconds(3600));
        check(fake.sensor_calls() == calls, "unsupported capability stays dormant");
    }
    fake.reset();
    fake.set_sensor_bit_limit(1);
    {
        AurelThermalProvider provider(options_for());
        provider.poll(start);
        check(provider.telemetry().state == "unsupported" &&
              provider.telemetry().reason == "mapped_channels_not_in_capability_mask",
              "mapped channels absent from capability mask");
    }
}

void provider_runtime_failures_and_recovery(const std::string& fake_path,
                                            FakeNvapiControl& fake) {
    using namespace tst::aurel;
    set_env("TST_NVAPI_LIBRARY", fake_path);
    const auto start = std::chrono::steady_clock::now();

    fake.reset();
    {
        AurelThermalProvider provider(options_for());
        provider.poll(start);
        check(provider.telemetry().state == "available", "provider initial available");
        fake.set_sensors_fail_count(2, static_cast<int>(tst::aurel::nvapi::Status::Error));
        provider.poll(start + std::chrono::seconds(1));
        auto state = provider.telemetry();
        check(state.state == "driver_error" &&
              state.reason == "thermal_sensors_query_failed",
              "transient query failure state");
        check(!state.hotspot.valid && state.hotspot.validity == "temporarily_unavailable",
              "transient failure leaves sensor null");
        provider.poll(start + std::chrono::seconds(2));
        check(provider.telemetry().state == "driver_error", "second transient failure");
        provider.poll(start + std::chrono::seconds(3));
        state = provider.telemetry();
        check(state.state == "available" && state.hotspot.valid &&
              state.memory_junction.valid, "transient failure recovered on next sample");
    }

    fake.reset();
    {
        AurelThermalProvider provider(options_for());
        provider.poll(start);
        fake.set_thermal_sensors_status(static_cast<int>(tst::aurel::nvapi::Status::Error));
        provider.poll(start + std::chrono::seconds(1));
        provider.poll(start + std::chrono::seconds(2));
        provider.poll(start + std::chrono::seconds(3));
        auto state = provider.telemetry();
        check(state.state == "driver_error" &&
              state.reason == "thermal_sensors_persistently_failed",
              "persistent failure enters backoff");
        check(!state.hotspot.valid &&
              state.hotspot.reason == "provider_backoff",
              "persistent failure sensor backoff metadata");
        const auto calls = fake.sensor_calls();
        provider.poll(start + std::chrono::seconds(4));
        check(fake.sensor_calls() == calls, "backoff blocks per-sample retries");
        provider.poll(start + std::chrono::seconds(33));
        check(fake.sensor_calls() == calls + 1, "bounded retry after initial backoff");
        const auto after_retry = fake.sensor_calls();
        provider.poll(start + std::chrono::seconds(40));
        check(fake.sensor_calls() == after_retry, "backoff doubles after persistent failure");
        fake.set_thermal_sensors_status(0);
        provider.poll(start + std::chrono::seconds(100));
        state = provider.telemetry();
        check(state.state == "available" && state.hotspot.valid &&
              state.memory_junction.valid, "persistent failure recovers after backoff");
    }

    fake.reset();
    {
        AurelThermalProvider provider(options_for());
        provider.poll(start);
        fake.set_thermal_sensors_status(
            static_cast<int>(tst::aurel::nvapi::Status::NotSupported));
        provider.poll(start + std::chrono::seconds(1));
        check(provider.telemetry().state == "unsupported" &&
              provider.telemetry().reason == "thermal_sensors_not_supported",
              "permanent unsupported query");
        const auto calls = fake.sensor_calls();
        provider.poll(start + std::chrono::seconds(3600));
        check(fake.sensor_calls() == calls, "unsupported query stays dormant");
    }

    fake.reset();
    {
        AurelThermalProvider provider(options_for());
        provider.poll(start);
        const auto enums_before = fake.enum_calls();
        const auto calls_before = fake.sensor_calls();
        fake.invalidate_next_sensor_call();
        provider.poll(start + std::chrono::seconds(1));
        const auto state = provider.telemetry();
        check(state.state == "available" && state.hotspot.valid &&
              state.memory_junction.valid,
              "handle invalidation re-enumerated and recovered");
        check(fake.enum_calls() > enums_before, "handle invalidation re-enumerated devices");
        check(fake.sensor_calls() > calls_before + 1,
              "handle invalidation rediscovered capabilities and retried query");
    }

    fake.reset();
    {
        const auto init_before = fake.init_calls();
        const auto unload_before = fake.unload_calls();
        {
            AurelThermalProvider provider(options_for());
            provider.poll(start);
            check(provider.telemetry().state == "available", "first provider available");
        }
        check(fake.unload_calls() == unload_before + 1,
              "NvAPI_Unload called once on destruction");
        {
            AurelThermalProvider provider(options_for());
            provider.poll(start);
            check(provider.telemetry().state == "available", "second provider available");
        }
        check(fake.init_calls() == init_before + 2 && fake.unload_calls() == unload_before + 2,
              "repeated provider lifecycle initializes and shuts down once each");
    }
}

void wsl2_driver_stack_detection(const std::string& fake_path, FakeNvapiControl& fake) {
    using namespace tst::aurel;
    check(classify_driver_stack("6.18.58.1-microsoft-standard-WSL2",
                                "Linux version 6.18.58.1-microsoft-standard-WSL2 (root@host)",
                                false, false, false, "") == "wsl2",
          "WSL2 kernel release classified as wsl2");
    check(classify_driver_stack("custom-release",
                                "Linux version 5.15.0-microsoft-standard-WSL2",
                                false, false, false, "") == "wsl2",
          "WSL2 kernel version marker classified as wsl2");
    check(classify_driver_stack("6.18.58.1-microsoft-standard-WSL2", "", true, false, true,
                                "nvdriver") == "wsl2",
          "WSL2 classification takes precedence over stale module markers");
    check(classify_driver_stack("4.4.0-19041-Microsoft",
                                "Linux version 4.4.0-19041-Microsoft (Microsoft@Microsoft.com)",
                                false, false, false, "") == "wsl2",
          "WSL1 kernel release classified as WSL (not native Linux)");
    check(classify_driver_stack("6.1.21-custom", "Linux version 6.1.21-custom (user@host)",
                                false, false, false, "", true) == "wsl2",
          "WSL interop registration classifies custom WSL kernels");
    // A native kernel whose build string merely mentions Microsoft is not WSL.
    check(classify_driver_stack("6.8.0-151-generic",
                                "Linux version 6.8.0-151-generic (builder@microsoft.com) "
                                "(gcc (Microsoft toolchain) 13.2.0)",
                                false, true, true,
                                "NVRM version: NVIDIA UNIX x86_64 Kernel Module 620.70.10") ==
              "conventional_nvidia",
          "native kernel mentioning Microsoft was misclassified as WSL");
    check(classify_driver_stack("6.6.64.2-azure", "Linux version 6.6.64.2-azure (root@Microsoft)",
                                false, true, false, "") == "conventional_nvidia",
          "Microsoft-built native kernel was misclassified as WSL");
    check(classify_driver_stack("6.8.0-151-generic",
                                "Linux version 6.8.0-151-generic (buildd@host)",
                                false, true, true,
                                "NVRM version: NVIDIA UNIX x86_64 Kernel Module 620.70.10") ==
              "conventional_nvidia",
          "native conventional Linux classified accurately");
    check(classify_driver_stack("6.8.0-151-generic", "", false, false, true,
                                "nvdriver clean-room 620.70.10") == "community_nvdriver",
          "community nvdriver classified accurately");
    check(classify_driver_stack("6.8.0-151-generic", "", false, false, false, "") == "unknown",
          "unknown driver stack classified accurately");

    set_env("TST_NVAPI_LIBRARY", fake_path);
    fake.reset();
    {
        AurelThermalProvider provider(options_for("0000:0a:00.0", "wsl2", "610.88"));
        provider.poll(std::chrono::steady_clock::now());
        const auto state = provider.telemetry();
        check(state.state == "unsupported" &&
              state.reason == "wsl2_wddm_not_native_linux" &&
              state.driver_stack == "wsl2" &&
              state.driver_compatibility == "unsupported_wsl2",
              "WSL2 reports explicit limitation instead of unknown/driver error");
        check(!state.library_available && fake.init_calls() == 0 && fake.sensor_calls() == 0,
              "WSL2 does not load or probe native Linux NVAPI");
        check(!state.memory_junction.valid &&
              state.memory_junction.validity == "unsupported" &&
              state.memory_junction.display_only,
              "WSL2 memory junction remains unsupported/display-only");
    }
#ifndef _WIN32
    {
        installer::Context context;
        context.linux_supported = true;
        context.driver_available = true;
        context.gpu_available = true;
        context.architecture = "x86_64";
        context.driver_version = "610.88";
        context.driver_stack = "wsl2";
        context.gpu_name = "NVIDIA GeForce RTX 3080";
        context.pci = "0000:0a:00.0";
        const auto status = installer::check_status(context, {}, false, false);
        check(status.state == "unsupported_platform" &&
              status.reason == "unsupported_wsl2" &&
              status.package_status == "unavailable" &&
              status.probe_state == "unsupported",
              "WSL2 installer status reports native Linux limitation");
        const auto resolution = installer::resolve_standalone_package(context, {}, {});
        check(resolution.state == "unavailable" && resolution.reason == "unsupported_wsl2",
              "WSL2 package resolution fails closed without network");
    }
#endif
}

void board_monitor_integration(const std::string& fake_path, FakeNvapiControl& fake,
                               FakeNvmlControl& nvml) {
    using namespace tst::console;
    set_env("TST_NVAPI_LIBRARY", fake_path);

    fake.reset();
    fake.set_gpu_bus(0, 0x01);
    nvml.reset();
    nvml.set_driver_version("620.70.10");
    nvml.set_core_temp(30);
    nvml.set_power_mw(340000);
    nvml.set_temperature_v_supported(0);
    nvml.set_legacy_temperature_supported(0);
    nvml.set_thermal_settings_supported(0);
    nvml.set_field_failure(82, 3);
    fake.set_gpu_bus(0, 0x01);
    const auto coverage = probe_guardian_thermal("0000:01:00.0");
    check(coverage.core && !coverage.hotspot && !coverage.memory &&
              !coverage.memory_junction &&
              coverage.memory_junction_reason ==
                  "reference_physically_correlated_unqualified_driver",
          "Guardian setup probe rejects unqualified memory-junction coverage");
    check(fake.init_calls() > 0, "Guardian setup probe checks memory junction telemetry");
    const auto qualified_coverage =
        probe_guardian_thermal("0000:01:00.0", "conventional_nvidia");
    check(qualified_coverage.core && !qualified_coverage.hotspot &&
              !qualified_coverage.memory && qualified_coverage.memory_junction &&
              qualified_coverage.memory_junction_reason == "reference_physically_correlated",
          "Guardian setup probe reports qualified memory-junction coverage");
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30), true);
        const auto sample = wait_sample(monitor);
        check(sample.temperature && std::abs(*sample.temperature - 30.0) < 1e-9,
              "NVML core preserved with Aurel enabled");
        check(sample.hotspot_c && std::abs(*sample.hotspot_c - 35.5) < 1e-9,
              "Aurel hotspot supplements missing NVML hotspot");
        check(sample.hotspot_sensor.source == "nvapi:GetThermalSensors[ch1]" &&
              sample.hotspot_sensor.validity == "valid" &&
              sample.hotspot_sensor.display_only,
              "Aurel hotspot provenance and display-only flag");
        check(sample.hotspot_sensor.qualification ==
                  "reference_physically_correlated_unqualified_driver",
              "driver pairing qualification exposed");
        check(!sample.memory_c, "generic memory remains null");
        check(sample.memory_junction_c && std::abs(*sample.memory_junction_c - 36.0) < 1e-9,
              "memory junction is a separate measurement");
        check(sample.memory_junction_sensor.source == "nvapi:GetThermalSensors[ch9]" &&
              sample.memory_junction_sensor.validity == "valid" &&
              sample.memory_junction_sensor.display_only,
              "memory junction provenance");
        check(sample.hotspot_delta_c &&
              std::abs(*sample.hotspot_delta_c - 5.5) < 1e-9,
              "hotspot delta derived from core and hotspot");
        check(sample.watts && std::abs(*sample.watts - 340.0) < 1e-9,
              "NVML power unaffected by Aurel");
        check(sample.advanced_thermal.enabled && sample.advanced_thermal.state == "available",
              "provider state published");
        check(sample.advanced_thermal.qualification ==
                  "reference_physically_correlated_unqualified_driver",
              "provider qualification published");
    }

    fake.reset();
    fake.set_gpu_bus(0, 0x01);
    nvml.reset();
    nvml.set_core_temp(30);
    nvml.set_power_mw(340000);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30), true);
        const auto sample = wait_sample(monitor);
        check(sample.hotspot_c && std::abs(*sample.hotspot_c - 72.0) < 1e-9,
              "qualified NVML hotspot is not overwritten");
        check(sample.hotspot_sensor.source.find("nvapi:") == std::string::npos,
              "NVML hotspot provenance preserved");
        check(sample.memory_c && std::abs(*sample.memory_c - 68.0) < 1e-9,
              "generic NVML memory temperature preserved");
        check(sample.memory_junction_c && std::abs(*sample.memory_junction_c - 36.0) < 1e-9,
              "VRAM junction distinct from generic memory temperature");
    }

    set_env("TST_NVAPI_LIBRARY", "/tmp/tst-aurel-missing-integration.so.1");
    nvml.reset();
    nvml.set_core_temp(31);
    nvml.set_power_mw(335000);
    nvml.set_temperature_v_supported(0);
    nvml.set_legacy_temperature_supported(0);
    nvml.set_thermal_settings_supported(0);
    nvml.set_field_failure(82, 3);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30), true);
        const auto sample = wait_sample(monitor);
        check(sample.temperature && sample.watts && std::abs(*sample.watts - 335.0) < 1e-9,
              "NVML functional when optional Aurel library is missing");
        check(sample.advanced_thermal.state == "library_missing",
              "missing optional library state");
        check(!sample.memory_junction_c &&
              sample.memory_junction_sensor.validity == "unavailable" &&
              sample.memory_junction_sensor.reason == "thermal_library_missing",
              "missing library leaves junction null with diagnostic reason");
        check(!sample.hotspot_c &&
              sample.hotspot_sensor.validity == "unavailable",
              "missing library leaves unsupported hotspot null");
    }

    set_env("TST_NVAPI_LIBRARY", fake_path);
    fake.reset();
    fake.set_gpu_bus(0, 0x01);
    nvml.reset();
    nvml.set_core_temp(32);
    nvml.set_power_mw(300000);
    {
        BoardMonitor monitor("0000:01:00.0", true, std::chrono::milliseconds(30), true);
        const auto sample = wait_sample(monitor);
        check(sample.advanced_thermal.enabled && sample.advanced_thermal.state == "available",
              "thermal-only monitor exposes memory junction as display-only for unqualified driver");
        check(fake.init_calls() > 0, "thermal-only monitor loads NVAPI for display-only telemetry");
        check(sample.memory_junction_sensor.display_only,
              "unqualified driver monitor keeps memory junction display-only");
        check(sample.hotspot_c && std::abs(*sample.hotspot_c - 72.0) < 1e-9,
              "Guardian monitor hotspot remains NVML-only");
        check(sample.memory_junction_c && std::abs(*sample.memory_junction_c - 36.0) < 1e-9,
              "thermal-only monitor retains separate VRAM junction telemetry");
        tst::guardian::Options config;
        config.directory = "test";
        config.pci = "0000:01:00.0";
        config.limits = {80, 0, 0};
        config.validate();
        tst::guardian::ThermalGate gate(config);
        const auto decision = gate.check(sample, std::chrono::steady_clock::now());
        check(decision.action == tst::supervisor::Action::run &&
              gate.vram_protection().state == "unsupported",
              "unqualified monitor sample armed automatic VRAM protection");
    }
    fake.reset();
    fake.set_gpu_bus(0, 0x01);
    fake.set_raw(9, 24320); // 95 C memory junction
    nvml.reset();
    nvml.set_driver_version("620.70.10");
    nvml.set_core_temp(30);
    nvml.set_power_mw(340000);
    {
        BoardMonitor monitor("0000:01:00.0", true, std::chrono::milliseconds(30), true,
                             "conventional_nvidia");
        const auto sample = wait_sample(monitor);
        check(sample.memory_junction_c && std::abs(*sample.memory_junction_c - 95.0) < 1e-9,
              "qualified monitor hot junction reading");
        check(!sample.memory_junction_sensor.display_only &&
              sample.memory_junction_sensor.qualification ==
                  "reference_physically_correlated" &&
              sample.advanced_thermal.driver_compatibility ==
                  "qualified_linux_conventional_620.70.10",
              "qualified RTX 3080 junction is authoritative");
        tst::guardian::Options config;
        config.directory = "test";
        config.pci = "0000:01:00.0";
        config.driver_stack = "conventional_nvidia";
        config.limits = {80, 0, 0};
        config.validate();
        tst::guardian::ThermalGate gate(config);
        const auto decision = gate.check(sample, std::chrono::steady_clock::now());
        check(decision.action == tst::supervisor::Action::pause &&
              decision.reason == "memory_junction_hot",
              "automatic VRAM protection did not pause on hot qualified memory junction");
        check(gate.vram_protection().state == "cooling" &&
              gate.vram_protection().limit_c == 95,
              "automatic VRAM protection status after qualified monitor sample");
    }
    {
        const auto root = std::filesystem::path("/tmp") /
            ("tst-guardian-vram-" +
             std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        tst::guardian::Options config;
        config.directory = root;
        config.pci = "0000:01:00.0";
        config.driver_stack = "conventional_nvidia";
        config.validate();
        std::vector<std::string> events;
        tst::guardian::Guardian guardian(config, root / "snapshot",
            [&](std::string_view event) { events.emplace_back(event); });
        tst::supervisor::Policy policy;
        guardian.attach(policy);
        bool announced = false;
        for (int i = 0; i < 40 && !announced; ++i) {
            const auto gate = policy.gate(false);
            if (gate.action == tst::supervisor::Action::pause &&
                gate.reason == "memory_junction_hot") announced = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        check(announced, "Guardian did not pause on hot qualified physical-model junction telemetry");
        check(std::any_of(events.begin(), events.end(), [](const auto& event) {
            return event.find("\"event\":\"guardian\"") != std::string::npos &&
                   event.find("\"action\":\"vram_protection\"") != std::string::npos &&
                   (event.find("\"state\":\"armed\"") != std::string::npos ||
                    event.find("\"state\":\"cooling\"") != std::string::npos) &&
                   event.find("\"limit_c\":95") != std::string::npos;
        }), "Guardian did not emit automatic VRAM protection status");
        tst::supervisor::Outcome outcome;
        outcome.reason = "memory_junction_hot";
        outcome.exit_code = 5;
        guardian.finish(outcome);
        std::filesystem::remove_all(root);
    }

    fake.reset();
    fake.set_gpu_bus(0, 0x01);
    nvml.reset();
    nvml.set_core_temp(33);
    nvml.set_power_mw(310000);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30), false);
        const auto sample = wait_sample(monitor);
        check(sample.advanced_thermal.state == "disabled" &&
              !sample.memory_junction_c,
              "provider remains disabled by default");
        check(fake.init_calls() == 0, "disabled provider never loads NVAPI");
        check(sample.temperature && sample.watts &&
              std::abs(*sample.temperature - 33.0) < 1e-9 &&
              std::abs(*sample.watts - 310.0) < 1e-9,
              "NVML baseline unchanged when provider disabled");
    }
}

void guardian_isolation() {
    using namespace tst::guardian;
    using tst::supervisor::Action;
    Options config;
    config.directory = "test";
    config.pci = "0000:01:00.0";
    config.limits = {80, 95, 100};
    config.validate();
    const auto start = Clock::now();

    auto baseline = [&] {
        tst::console::BoardSample sample;
        sample.sampled_at = start;
        sample.temperature = 60.0;
        sample.hotspot_c = 90.0;
        sample.memory_c = 75.0;
        sample.core_sensor.validity = "valid";
        sample.hotspot_sensor.validity = "valid";
        sample.memory_sensor.validity = "valid";
        return sample;
    };

    ThermalGate gate(config);
    auto sample = baseline();
    const auto base_decision = gate.check(sample, start + std::chrono::seconds(1));
    check(base_decision.action == Action::run, "baseline Guardian decision");

    auto with_advanced = sample;
    with_advanced.memory_junction_c = 150.0;
    with_advanced.memory_junction_sensor.validity = "valid";
    with_advanced.memory_junction_sensor.qualification = "experimental";
    with_advanced.advanced_thermal.enabled = true;
    with_advanced.advanced_thermal.state = "available";
    with_advanced.advanced_thermal.hotspot.valid = true;
    with_advanced.advanced_thermal.hotspot.celsius = 150.0;
    with_advanced.advanced_thermal.memory_junction.valid = true;
    with_advanced.advanced_thermal.memory_junction.celsius = 150.0;
    const auto enriched_decision =
        ThermalGate(config).check(with_advanced, start + std::chrono::seconds(1));
    check(enriched_decision.action == base_decision.action &&
          enriched_decision.reason == base_decision.reason,
          "advanced provider data does not change Guardian decision");

    // Excessively hot display-only alternative hotspot must not trip Guardian.
    auto alternative_hot = baseline();
    alternative_hot.hotspot_c = 150.0;
    alternative_hot.hotspot_sensor.source = "nvapi:GetThermalSensors[ch1]";
    alternative_hot.hotspot_sensor.qualification = "reference_physically_correlated";
    alternative_hot.hotspot_sensor.display_only = true;
    alternative_hot.memory_junction_c = 150.0;
    alternative_hot.memory_junction_sensor.validity = "valid";
    alternative_hot.memory_junction_sensor.qualification = "experimental";
    alternative_hot.advanced_thermal.enabled = true;
    alternative_hot.advanced_thermal.state = "available";
    const auto alternative_decision =
        ThermalGate(config).check(alternative_hot, start + std::chrono::seconds(1));
    check(alternative_decision.action == Action::pause &&
          alternative_decision.reason == "waiting_for_temperature",
          "excessive display-only Aurel hotspot does not trigger hotspot_hot");
    Options core_only_config = config;
    core_only_config.limits = {80, 0, 0};
    core_only_config.validate();
    const auto core_only_decision =
        ThermalGate(core_only_config).check(alternative_hot, start + std::chrono::seconds(1));
    check(core_only_decision.action == Action::run,
          "display-only alternative ignored for unconfigured hotspot limit");

    // Invalid/missing/stale alternative hotspot is ignored and does not
    // fabricate a hot sensor; with NVML other sensors valid Guardian runs.
    Options hotspot_config = config;
    hotspot_config.limits = {80, 95, 0};
    hotspot_config.validate();
    auto missing_hotspot = baseline();
    missing_hotspot.hotspot_c.reset();
    missing_hotspot.hotspot_sensor.validity = "unavailable";
    missing_hotspot.hotspot_sensor.reason = "thermal_library_missing";
    missing_hotspot.hotspot_sensor.display_only = true;
    const auto missing_decision =
        ThermalGate(hotspot_config).check(missing_hotspot, start + std::chrono::seconds(1));
    check(missing_decision.action == Action::pause &&
          missing_decision.reason == "waiting_for_temperature",
          "missing configured hotspot remains fail-safe, not Aurel-derived");

    auto provider_failure = missing_hotspot;
    provider_failure.hotspot_c = 150.0;
    provider_failure.hotspot_sensor.display_only = true;
    provider_failure.advanced_thermal.enabled = true;
    provider_failure.advanced_thermal.state = "driver_error";
    provider_failure.advanced_thermal.reason = "thermal_sensors_query_failed";
    provider_failure.memory_junction_c.reset();
    const auto failure_decision =
        ThermalGate(hotspot_config).check(provider_failure, start + std::chrono::seconds(1));
    check(failure_decision.action == Action::pause &&
          failure_decision.reason == "waiting_for_temperature",
          "provider runtime failure cannot inject alternative protection input");

    // Stale observation parity with and without alternative fields.
    Options core_config = config;
    core_config.limits = {80, 0, 0};
    core_config.validate();
    auto stale_base = baseline();
    stale_base.sampled_at = start - std::chrono::seconds(10);
    auto stale_alt = stale_base;
    stale_alt.hotspot_c = 150.0;
    stale_alt.hotspot_sensor.display_only = true;
    stale_alt.memory_junction_c = 150.0;
    const auto stale_base_decision =
        ThermalGate(core_config).check(stale_base, start);
    const auto stale_alt_decision =
        ThermalGate(core_config).check(stale_alt, start);
    check(stale_base_decision.action == stale_alt_decision.action &&
          stale_base_decision.reason == stale_alt_decision.reason &&
          stale_base_decision.action == Action::pause,
          "stale alternative data does not alter Guardian transition");

    // Provider startup failure parity: no Aurel values equals NVML-only.
    auto startup_failure = baseline();
    startup_failure.advanced_thermal.enabled = true;
    startup_failure.advanced_thermal.state = "library_missing";
    startup_failure.advanced_thermal.reason = "thermal_library_missing";
    startup_failure.memory_junction_c.reset();
    const auto startup_decision =
        ThermalGate(config).check(startup_failure, start + std::chrono::seconds(1));
    check(startup_decision.action == base_decision.action &&
          startup_decision.reason == base_decision.reason,
          "provider startup failure leaves Guardian decision unchanged");

    // Decision sequence parity through hot/cool transitions.
    auto sequence = [&](bool enriched) {
        Options seq_config = config;
        seq_config.validate();
        ThermalGate seq_gate(seq_config);
        std::vector<std::pair<Action, std::string>> out;
        for (int i = 0; i < 12; ++i) {
            auto s = baseline();
            s.sampled_at = start + std::chrono::seconds(i);
            if (i == 3) s.hotspot_c = 96.0;
            if (i == 4) s.hotspot_c = 96.0;
            if (enriched) {
                s.memory_junction_c = 150.0;
                s.memory_junction_sensor.validity = "valid";
                s.memory_junction_sensor.qualification = "experimental";
                s.advanced_thermal.enabled = true;
                s.advanced_thermal.state = "available";
                s.hotspot_sensor.display_only = false;
            }
            const auto decision = seq_gate.check(s, s.sampled_at);
            out.emplace_back(decision.action, decision.reason);
        }
        return out;
    };
    const auto base_sequence = sequence(false);
    const auto enriched_sequence = sequence(true);
    check(base_sequence.size() == enriched_sequence.size(), "sequence sizes match");
    for (std::size_t i = 0; i < base_sequence.size(); ++i) {
        check(base_sequence[i] == enriched_sequence[i],
              "Guardian decision sequence unchanged with Aurel fields");
    }
}

void api_and_panel_convergence() {
    using namespace tst::console;
    tst::observatory::Snapshot snapshot;
    snapshot.sampled_unix_ms = 20000;
    snapshot.mining.elapsed_ms = 100000;
    tst::observatory::DeviceSample device;
    device.identity.id = "gpu-0";
    device.identity.name = "NVIDIA GeForce RTX 3080";
    device.identity.architecture = "sm_86";
    device.identity.layout = "12G";
    device.state = "active";
    device.sampled_unix_ms = 20000;
    device.board.sampled_at = std::chrono::steady_clock::now();
    device.board.temperature = 56.4;
    device.board.hotspot_c = 67.2;
    device.board.memory_c = 64.0;
    device.board.memory_junction_c = 72.0;
    device.board.hotspot_delta_c = 10.8;
    device.board.watts = 341.2;
    device.board.power_session_average_w = 338.6;
    device.board.power_peak_w = 354.1;
    device.useful_graphs_per_joule = 0.0000461;
    device.board.joules = 1231200.0;
    device.board.energy_source = "hardware_counter";
    device.board.energy_coverage = 1.0;
    device.board.energy_active_j = 1231200.0;
    device.board.energy_inactive_j = 0.0;
    device.board.core_sensor.source = "NVML_FI_DEV_GPU_TEMP";
    device.board.core_sensor.validity = "valid";
    device.board.core_sensor.qualification = "qualified";
    device.board.hotspot_sensor.source = "nvapi:GetThermalSensors[ch1]";
    device.board.hotspot_sensor.validity = "valid";
    device.board.hotspot_sensor.qualification = "reference_physically_correlated";
    device.board.hotspot_sensor.display_only = true;
    device.board.memory_sensor.source = "NVML_FI_DEV_MEMORY_TEMP";
    device.board.memory_sensor.validity = "valid";
    device.board.memory_sensor.qualification = "experimental";
    device.board.memory_junction_sensor.source = "nvapi:GetThermalSensors[ch9]";
    device.board.memory_junction_sensor.validity = "valid";
    device.board.memory_junction_sensor.qualification = "reference_physically_correlated";
    device.board.memory_junction_sensor.display_only = false;
    device.board.advanced_thermal.enabled = true;
    device.board.advanced_thermal.state = "available";
    device.board.advanced_thermal.library_source = "system";
    device.board.advanced_thermal.library_available = true;
    device.board.advanced_thermal.initialized = true;
    device.board.advanced_thermal.driver_stack = "conventional_nvidia";
    device.board.advanced_thermal.driver_version = "620.70.10";
    device.board.advanced_thermal.driver_compatibility =
        "qualified_linux_conventional_620.70.10";
    device.board.advanced_thermal.qualification = "reference_physically_correlated";
    device.board.advanced_thermal.capability_mask = 0x3FF;
    device.board.advanced_thermal.capability_mask_known = true;
    device.board.advanced_thermal.hotspot.valid = true;
    device.board.advanced_thermal.hotspot.celsius = 67.2;
    device.board.advanced_thermal.hotspot.source = "nvapi:GetThermalSensors[ch1]";
    device.board.advanced_thermal.hotspot.qualification =
        "reference_physically_correlated";
    device.board.advanced_thermal.memory_junction.valid = true;
    device.board.advanced_thermal.memory_junction.celsius = 72.0;
    device.board.advanced_thermal.memory_junction.source = "nvapi:GetThermalSensors[ch9]";
    device.board.advanced_thermal.memory_junction.qualification =
        "reference_physically_correlated";
    snapshot.devices.push_back(device);

    const auto raw = tst::observatory::json(snapshot);
    std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> doc(
        yyjson_read(raw.data(), raw.size(), 0), yyjson_doc_free);
    check(bool(doc), "API JSON parses");
    auto* root = yyjson_doc_get_root(doc.get());
    auto* item = yyjson_arr_get(yyjson_obj_get(root, "devices"), 0);
    check(yyjson_get_num(yyjson_obj_get(item, "memory_junction_temperature_c")) == 72.0,
          "API memory junction field");
    auto* advanced = yyjson_obj_get(item, "advanced_thermal");
    check(advanced && std::string(yyjson_get_str(yyjson_obj_get(advanced, "state"))) ==
                         "available",
          "API provider state");
    check(std::string(yyjson_get_str(yyjson_obj_get(advanced, "driver_stack"))) ==
              "conventional_nvidia",
          "API driver stack");
    check(yyjson_get_uint(yyjson_obj_get(advanced, "capability_mask")) == 0x3FFu,
          "API capability mask");
    auto* sensors = yyjson_obj_get(item, "sensor_status");
    auto* junction = yyjson_obj_get(sensors, "memory_junction_temperature");
    check(junction &&
              std::string(yyjson_get_str(yyjson_obj_get(junction, "source"))) ==
                  "nvapi:GetThermalSensors[ch9]",
          "API memory junction sensor source");
    check(yyjson_get_bool(yyjson_obj_get(junction, "display_only")) == 0,
          "API qualified memory junction is not display-only");
    auto* hotspot = yyjson_obj_get(sensors, "hotspot_temperature");
    check(yyjson_get_bool(yyjson_obj_get(hotspot, "display_only")) == 1,
          "API hotspot display_only flag");

    PanelContext context;
    context.engine = "sch1";
    context.profile = "test";
    context.width = 80;
    context.unicode = false;
    Options panel_options;
    panel_options.output = "human";
    panel_options.color = "never";
    panel_options.unicode = "never";
    for (const unsigned width : {40u, 60u, 80u}) {
        context.width = width;
        const auto hardware =
            render_panel_text('G', raw, context, panel_options);
        if (!(hardware.find("VRAM junction") != std::string::npos &&
              hardware.find("Memory temp") != std::string::npos &&
              hardware.find("72") != std::string::npos &&
              hardware.find("Aurel active") != std::string::npos &&
              hardware.find("NVML active") != std::string::npos)) {
            std::cerr << "PANEL width=" << width << "\n" << hardware << "\n";
            throw std::runtime_error("Mocha hardware panel shows distinct VRAM junction and provider state");
        }
        ++checks;
        std::size_t line_width = 0;
        for (const char c : hardware) {
            if (c == '\n') line_width = 0;
            else if (static_cast<unsigned char>(c) < 128 && ++line_width > width)
                throw std::runtime_error("Aurel hardware panel exceeds width");
        }
    }

    auto disabled_snapshot = snapshot;
    auto& disabled = disabled_snapshot.devices[0].board;
    disabled.memory_junction_c.reset();
    disabled.memory_junction_sensor.validity = "disabled";
    disabled.memory_junction_sensor.reason = "advanced_thermal_disabled";
    disabled.advanced_thermal = {};
    disabled.advanced_thermal.enabled = false;
    disabled.advanced_thermal.state = "disabled";
    disabled.advanced_thermal.reason = "advanced_thermal_disabled";
    const auto disabled_raw = tst::observatory::json(disabled_snapshot);
    context.width = 60;
    const auto disabled_panel =
        render_panel_text('G', disabled_raw, context, panel_options);
    check(disabled_panel.find("N/A (disabled)") != std::string::npos &&
          disabled_panel.find("Aurel disabled") != std::string::npos,
          "Mocha panel explicit disabled/unavailable state");
}

} // namespace

int main(int argc, char** argv) {
    try {
        check(argc >= 4, "usage: tst-aurel-tests FAKE_NVML FAKE_NVAPI FAKE_NVAPI_NO_QUERY");
        const auto private_root = std::filesystem::path("/tmp") /
            ("tst-aurel-private-" +
             std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(private_root);
        ::chmod(private_root.c_str(), 0700);
        const auto nvml_path = private_root / "libnvidia-ml-fake.so";
        const auto nvapi_path = private_root / "libnvidia-api-fake.so.1";
        const auto no_query_path = private_root / "libnvidia-api-fake-no-query.so.1";
        std::filesystem::copy_file(argv[1], nvml_path);
        std::filesystem::copy_file(argv[2], nvapi_path);
        std::filesystem::copy_file(argv[3], no_query_path);
        ::chmod(nvml_path.c_str(), 0600);
        ::chmod(nvapi_path.c_str(), 0600);
        ::chmod(no_query_path.c_str(), 0600);
        struct Cleanup {
            std::filesystem::path path;
            ~Cleanup() { std::filesystem::remove_all(path); }
        } cleanup{private_root};
        set_env("TST_NVML_LIBRARY", nvml_path.string());
        set_env("TST_NVAPI_LIBRARY", nvapi_path.string());
        FakeNvapiControl fake(nvapi_path.c_str());
        FakeNvmlControl nvml(nvml_path.c_str());
        provider_abi_and_decode();
        provider_disabled_and_loader_failures(nvapi_path.string(), no_query_path.string(), fake);
        provider_happy_path_and_guards(nvapi_path.string(), fake);
        provider_capability_and_identity(nvapi_path.string(), fake);
        provider_runtime_failures_and_recovery(nvapi_path.string(), fake);
        wsl2_driver_stack_detection(nvapi_path.string(), fake);
        board_monitor_integration(nvapi_path.string(), fake, nvml);
        guardian_isolation();
        api_and_panel_convergence();
        std::cout << "PASS: " << checks << " Aurel provider, integration, Guardian and panel assertions\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << "\n";
        return 1;
    }
}
