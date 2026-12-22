// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
//
// Optional native Aurel thermal provider. Windows uses the NVIDIA system
// nvapi64.dll; Linux uses the official libnvidia-api.so.1 through a trusted
// absolute path. Values are read-only and capability-gated. The provider is
// derived from the physically qualified OBS-003D/L1/L2/L3 research kit;
// Guardian may use qualified, authoritative memory-junction telemetry for
// automatic VRAM protection. Hotspot and unqualified/unavailable readings stay
// display-only.
#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace tst::aurel {

struct SensorTelemetry {
    bool valid = false;
    double celsius = 0.0;
    std::int32_t raw = 0;
    bool has_raw = false;
    int channel = -1;
    std::string source;
    std::string validity = "disabled";
    std::string qualification = "unavailable";
    std::string reason;
    std::string freshness = "disabled";
    std::int64_t latency_us = 0;
    int return_code = 0;
    bool has_return_code = false;
    bool display_only = true;
};

struct ProviderTelemetry {
    bool enabled = false;
    std::string state = "disabled";
    std::string reason;
    std::string library_source = "not_checked";
    bool library_available = false;
    bool initialized = false;
    std::string library_name;
    std::string driver_stack = "unknown";
    std::string driver_version;
    std::string driver_compatibility = "unknown";
    std::string qualification = "unavailable";
    std::uint32_t capability_mask = 0;
    bool capability_mask_known = false;
    std::string mapping_source;
    std::int64_t query_latency_us = 0;
    SensorTelemetry hotspot;
    SensorTelemetry memory_junction;
};

struct ProviderOptions {
    bool enabled = false;
    std::string pci;
    std::string driver_version;
    // Optional overrides used by diagnostics/tests; empty means auto-detect.
    std::string driver_stack;
    std::string library_path;
};

struct SystemLibraryInspection {
    bool present = false;
    bool trusted = false;
    std::string reason;
};

bool decode_temperature_raw(std::int32_t raw, double& celsius) noexcept;
// Pure driver-stack classification used by runtime detection and tests.
// `kernel_release`/`kernel_version` come from /proc/sys/kernel/osrelease and
// /proc/version; module/version inputs are the observed Linux driver surfaces;
// `has_wsl_interop` reports the WSL binfmt interop registration.
std::string classify_driver_stack(std::string_view kernel_release,
                                  std::string_view kernel_version,
                                  bool has_nvidia_rs_module,
                                  bool has_nvidia_module,
                                  bool has_proc_driver_version,
                                  std::string_view proc_driver_version,
                                  bool has_wsl_interop = false);
std::string detect_driver_stack();
SystemLibraryInspection inspect_system_library();
bool is_qualified_driver_compatibility(std::string_view driver_compatibility) noexcept;
bool is_authoritative_memory_junction(const SensorTelemetry& sensor,
                                      std::string_view driver_compatibility) noexcept;

class AurelThermalProvider {
public:
    explicit AurelThermalProvider(ProviderOptions options);
    ~AurelThermalProvider();

    AurelThermalProvider(const AurelThermalProvider&) = delete;
    AurelThermalProvider& operator=(const AurelThermalProvider&) = delete;

    // Polls at most once for the current cadence. Never throws.
    void poll(std::chrono::steady_clock::time_point now) noexcept;
    ProviderTelemetry telemetry() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

ProviderTelemetry probe_aurel_thermal(const ProviderOptions& options);

} // namespace tst::aurel
