// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "aurel_thermal.hpp"
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tst::console {

struct SensorInfo {
    std::string source;
    std::string validity = "unsupported";
    std::string qualification = "unavailable";
    std::int64_t driver_timestamp_us = 0;
    std::int64_t latency_us = 0;
    std::int64_t sample_age_ms = -1;
    bool timestamp_known = false;
    bool repeated_cached = false;
    std::string reason;
    int return_code = 0;
    bool has_return_code = false;
    bool display_only = false;
    std::string freshness = "unsupported";
};

struct FanSample {
    unsigned int index = 0;
    std::optional<double> speed_percent;
    std::optional<double> speed_rpm;
    std::optional<double> target_percent;
    std::optional<std::string> control_policy;
    SensorInfo speed_sensor, rpm_sensor, target_sensor, policy_sensor;
};

struct BoardSample {
    std::optional<double> temperature, watts, utilization, core_mhz, memory_mhz;
    std::optional<double> used_gib, total_gib, joules;
    std::optional<double> hotspot_c, memory_c, memory_junction_c;
    std::chrono::steady_clock::time_point sampled_at;
    std::int64_t collection_unix_ms = 0;
    bool device_lost = false;
    bool identity_changed = false;
    bool reacquired = false;
    bool mining_active = true;
    bool estimated_energy = false;
    // "available", "temporarily_unavailable", "device_lost",
    // "unsupported_device", "runtime_unavailable" or "runtime_unsupported".
    std::string availability = "available";

    // Additive telemetry fields. Missing optional values remain null on the API.
    std::string gpu_name, gpu_uuid;
    std::optional<double> hotspot_delta_c;
    // watts/power_usage_w keep the conventional NVML GetPowerUsage reading;
    // its driver semantics are named explicitly in power_usage_semantics.
    std::optional<double> power_usage_w;
    std::string power_usage_semantics = "unknown";
    std::optional<double> power_instantaneous_w;
    std::optional<double> power_driver_average_w;
    std::optional<double> power_integration_w;
    std::string power_integration_source;
    std::optional<double> power_average_w; // R1 compatibility: sampled-power average
    std::optional<double> power_session_average_w;
    std::string power_session_average_source;
    std::optional<double> power_sample_average_w;
    std::optional<double> power_counter_average_w;
    std::optional<double> power_integrated_average_w;
    std::optional<double> power_rolling_average_w;
    std::optional<double> power_p95_w;
    std::uint64_t power_p95_samples = 0;
    std::uint64_t power_valid_samples = 0;
    std::optional<double> power_peak_w;
    std::optional<double> power_limit_w, enforced_power_limit_w;
    std::optional<double> shutdown_threshold_c, slowdown_threshold_c;
    std::optional<double> gpu_max_threshold_c, memory_max_threshold_c;
    // Relative distance to the nearest slowdown threshold (signed delta C),
    // never an absolute temperature reading.
    std::optional<double> thermal_margin_c;
    std::optional<double> thermal_margin_delta_c;
    std::string thermal_margin_unit = "relative_delta_c";
    std::optional<std::uint64_t> throttle_reasons;
    bool thermal_throttle = false;
    bool power_throttle = false;

    // Energy accounting breakdown. joules is the covered session total used by
    // the existing Observatory/tests; the split fields identify the source.
    std::string energy_source;
    std::string energy_counter_source;
    std::string energy_power_source;
    std::optional<double> energy_counter_j;
    std::optional<double> energy_integrated_j;
    std::optional<double> energy_estimated_j;
    std::optional<double> energy_inactive_j;
    std::optional<double> energy_active_j;
    double energy_coverage = 0.0;
    double energy_active_coverage = 0.0;
    std::uint64_t energy_unknown_intervals = 0;
    std::uint64_t energy_counter_discontinuities = 0;
    std::uint64_t energy_counter_source_transitions = 0;
    std::uint64_t energy_power_source_transitions = 0;
    std::uint64_t energy_continuity_breaks = 0;
    std::uint64_t energy_unavailable_observations = 0;
    std::uint64_t energy_power_samples = 0;
    std::uint64_t energy_non_monotonic_timestamps = 0;
    std::uint64_t energy_repeated_timestamps = 0;
    bool telemetry_stale = false;

    SensorInfo core_sensor, hotspot_sensor, memory_sensor, memory_junction_sensor;
    SensorInfo power_sensor, power_usage_sensor;
    SensorInfo power_instantaneous_sensor, power_driver_average_sensor;
    SensorInfo power_integration_sensor, power_limit_sensor, energy_sensor;
    SensorInfo throttle_sensor, thermal_margin_sensor;

    // Read-only NVML fan telemetry. Values are vendor-reported intended speeds;
    // they are not proof of physical rotation or measured tachometer readings.
    std::optional<double> fan_speed_percent;
    std::optional<std::uint64_t> fan_count;
    std::vector<FanSample> fans;
    std::int64_t fan_sampled_unix_ms = 0;
    std::string fan_speed_semantics = "intended";
    SensorInfo fan_speed_sensor, fan_count_sensor;
    aurel::ProviderTelemetry advanced_thermal;
};

class BoardMonitor {
public:
    explicit BoardMonitor(const std::string& pci, bool thermal_only = false,
                          std::chrono::milliseconds interval = std::chrono::seconds(1),
                          bool advanced_thermal = false,
                          std::string driver_stack = {});
    ~BoardMonitor();
    BoardSample read() const;
    // Sets authoritative mining activity from the session/telemetry state.
    void set_active(bool active);
    void set_mining_active(bool active) { set_active(active); }
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct NvmlDeviceSummary {
    std::string name;
    bool core_temp = false;
    bool hotspot_temp = false;
    bool memory_temp = false;
    bool power = false;
    bool power_average = false;
    bool power_instantaneous = false;
    bool power_limit = false;
    bool energy_counter = false;
    bool throttle_reasons = false;
    bool temperature_thresholds = false;
    bool thermal_margin = false;
    bool fan_speed = false;
    bool fan_count = false;
    std::uint64_t fan_count_value = 0;
    bool fan_individual_speed = false;
    bool fan_rpm = false;
    bool fan_target = false;
    bool fan_policy = false;
    std::string fan_status = "unavailable";
};

struct NvmlSummary {
    bool available = false;
    std::string library_path;
    std::string driver_version;
    std::string nvml_version;
    std::string error;
    std::vector<NvmlDeviceSummary> devices;
};

// Read-only, single-shot capability summary for diagnostics. Never starts a
// polling worker and never changes hardware state.
NvmlSummary probe_nvml();

// Single-shot, PCI-addressed NVML readings using Guardian's thermal-only reader.
// A sensor is available only when it currently supplies a usable reading.
struct GuardianThermalCoverage {
    bool core = false;
    bool hotspot = false;
    bool memory = false;
    bool memory_junction = false;
    std::string memory_junction_reason;
    bool any() const { return core || hotspot || memory || memory_junction; }
};

GuardianThermalCoverage probe_guardian_thermal(std::string pci, std::string driver_stack = {});
std::string guardian_limit_text(unsigned limit, bool available);

} // namespace tst::console
