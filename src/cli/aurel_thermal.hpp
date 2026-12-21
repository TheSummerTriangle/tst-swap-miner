// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
//
// Optional native Aurel thermal provider. Windows uses the NVIDIA system
// nvapi64.dll; Linux uses the official libnvidia-api.so.1 through a trusted
// absolute path. Values are read-only and capability-gated. The provider is
// derived from the physically qualified OBS-003D/L1/L2/L3 research kit;
// Guardian may use reliably qualified memory-junction telemetry for automatic
// VRAM protection while hotspot and unqualified readings stay display-only.
#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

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
std::string detect_driver_stack();
SystemLibraryInspection inspect_system_library();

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
