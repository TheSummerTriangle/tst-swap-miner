// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once
#include <cmath>
#include <cstdint>
#include <mutex>
#include <optional>

namespace tst::telemetry {

enum class EnergySource { unknown, counter, integrated, estimated, mixed };

enum class EnergyPowerSource { unknown, conventional_usage, driver_average, driver_instant };
enum class EnergyCounterSource { unknown, total_energy_consumption, field_energy };

inline const char* power_source_name(EnergyPowerSource source) {
    switch (source) {
    case EnergyPowerSource::conventional_usage: return "nvmlDeviceGetPowerUsage";
    case EnergyPowerSource::driver_average: return "NVML_FI_DEV_POWER_AVERAGE";
    case EnergyPowerSource::driver_instant: return "NVML_FI_DEV_POWER_INSTANT";
    default: return "unknown";
    }
}
inline const char* counter_source_name(EnergyCounterSource source) {
    switch (source) {
    case EnergyCounterSource::total_energy_consumption: return "nvmlDeviceGetTotalEnergyConsumption";
    case EnergyCounterSource::field_energy: return "NVML_FI_DEV_ENERGY";
    default: return "unknown";
    }
}

inline const char* energy_source_name(EnergySource source) {
    switch (source) {
    case EnergySource::counter: return "hardware_counter";
    case EnergySource::integrated: return "integrated_power";
    case EnergySource::estimated: return "estimated";
    case EnergySource::mixed: return "mixed";
    default: return "unknown";
    }
}

struct EnergyTotals {
    double counter_j = 0.0;
    double integrated_j = 0.0;
    double estimated_j = 0.0;
    double inactive_j = 0.0;
    double unknown_seconds = 0.0;
    double covered_seconds = 0.0;
    double total_seconds = 0.0;
    double counter_seconds = 0.0;
    double integrated_seconds = 0.0;
    double inactive_seconds = 0.0;
    double inactive_covered_seconds = 0.0;
    double inactive_unknown_seconds = 0.0;
    double power_integral_j = 0.0;
    double power_seconds = 0.0;
    double peak_power_w = 0.0;
    double last_power_w = 0.0;
    bool has_power = false;
    bool counter_observed = false;
    bool power_observed = false;
    std::uint64_t samples = 0;
    std::uint64_t power_samples = 0;
    std::uint64_t intervals = 0;
    std::uint64_t counter_intervals = 0;
    std::uint64_t integrated_intervals = 0;
    std::uint64_t estimated_intervals = 0;
    std::uint64_t unknown_intervals = 0;
    std::uint64_t counter_discontinuities = 0;
    std::uint64_t counter_source_transitions = 0;
    std::uint64_t power_source_transitions = 0;
    std::uint64_t continuity_breaks = 0;
    std::uint64_t unavailable_observations = 0;
    std::uint64_t non_monotonic_timestamps = 0;
    std::uint64_t repeated_timestamps = 0;

    double session_j() const { return counter_j + integrated_j + estimated_j; }
    double active_j() const { return session_j() > inactive_j ? session_j() - inactive_j : 0.0; }
    double active_seconds() const;
    double coverage_fraction() const;
    double unknown_fraction() const;
    double active_coverage_fraction() const;
    std::optional<double> average_power_w() const;
    std::optional<double> counter_average_power_w() const;
    std::optional<double> integrated_average_power_w() const;
    std::optional<double> session_average_power_w() const;
    EnergySource source() const;
};

// Interval-based energy accounting. Every interval is assigned to exactly one
// source: driver counter when both adjacent samples have a non-decreasing
// counter, otherwise timestamped integration when both power endpoints are
// present and the gap is bounded, otherwise an explicit unknown interval.
// Counter decreases are discontinuities unless a rollover/zero-reset contract
// is established externally; no rollover is inferred from the decrease size.
class EnergyAccounting {
public:
    EnergyAccounting() = default;
    void reset();
    void set_max_integration_gap(double seconds);
    void set_paused(bool paused);

    void on_sample(std::int64_t timestamp_us,
                   std::optional<double> power_w,
                   std::optional<std::uint64_t> energy_counter_mj,
                   bool active = true,
                   EnergyPowerSource power_source = EnergyPowerSource::unknown,
                   EnergyCounterSource counter_source = EnergyCounterSource::unknown);

    // Marks the observation interval unavailable. Preserves accumulated valid
    // energy but clears both anchors and records elapsed time as unknown; a
    // later sample (even with the same UUID/source) starts a new anchor.
    // Timestamps are evaluated against a monotonic high-water mark; backward
    // observations are rejected and never move the accounting clock backwards.
    void on_unavailable(std::int64_t timestamp_us, bool active = true);

    EnergyTotals totals() const;
    std::optional<double> average_power_w() const;

private:
    mutable std::mutex mutex_;
    bool paused_ = false;
    double max_gap_s_ = 3.0;
    bool initialized_ = false;
    // Monotonic high-water mark for accounted observation timestamps.
    std::int64_t last_ts_us_ = 0;
    bool last_active_ = true;
    bool in_unavailable_ = false;
    std::optional<double> last_power_w_;
    std::optional<std::uint64_t> last_counter_mj_;
    EnergyPowerSource last_power_source_ = EnergyPowerSource::unknown;
    EnergyCounterSource last_counter_source_ = EnergyCounterSource::unknown;
    EnergyTotals totals_;
};

struct WindowEfficiency {
    std::optional<double> graphs_per_joule;
    std::optional<double> joules_per_graph;
    std::optional<double> graphs_per_kj;
    std::optional<double> graphs_per_kwh;
    std::optional<double> average_power_w;
    bool matched_window = false;
};

// Matches useful graph completions to energy over the same window. Returns all
// null optional values unless both windows are present, overlap within
// max_window_skew_us, and have positive graph and energy deltas.
WindowEfficiency efficiency_window(
    std::optional<std::uint64_t> graphs_start,
    std::uint64_t graphs_end,
    std::int64_t graph_start_us,
    std::int64_t graph_end_us,
    std::optional<double> energy_start_j,
    std::optional<double> energy_end_j,
    std::int64_t energy_start_us,
    std::int64_t energy_end_us,
    std::int64_t max_window_skew_us = 250'000);

constexpr double joules_from_millijoules(std::uint64_t millijoules) {
    return static_cast<double>(millijoules) / 1000.0;
}
constexpr double watts_from_milliwatts(unsigned int milliwatts) {
    return static_cast<double>(milliwatts) / 1000.0;
}
constexpr double kwh_from_joules(double joules) { return joules / 3'600'000.0; }
constexpr double joules_from_kwh(double kwh) { return kwh * 3'600'000.0; }
constexpr double daily_kwh_from_average_watts(double watts) { return watts * 24.0 / 1000.0; }
inline std::optional<double> electricity_cost(double joules, std::optional<double> rate_per_kwh) {
    if (!rate_per_kwh || !std::isfinite(*rate_per_kwh) || *rate_per_kwh < 0.0 ||
        !std::isfinite(joules) || joules < 0.0) return {};
    return kwh_from_joules(joules) * *rate_per_kwh;
}

} // namespace tst::telemetry
