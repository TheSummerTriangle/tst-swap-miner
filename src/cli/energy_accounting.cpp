// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "energy_accounting.hpp"
#include <algorithm>
#include <cstdlib>
#include <limits>

namespace tst::telemetry {
namespace {
bool valid_power(double value) { return std::isfinite(value) && value >= 0.0 && value <= 100000.0; }
double trapezoid(double previous_w, double current_w, double seconds) {
    return (previous_w + current_w) * 0.5 * seconds;
}
}

double EnergyTotals::active_seconds() const {
    return total_seconds > inactive_seconds ? total_seconds - inactive_seconds : 0.0;
}

double EnergyTotals::coverage_fraction() const {
    if (!(total_seconds > 0.0)) return 0.0;
    return std::clamp(covered_seconds / total_seconds, 0.0, 1.0);
}

double EnergyTotals::unknown_fraction() const {
    if (!(total_seconds > 0.0)) return 0.0;
    return std::clamp(unknown_seconds / total_seconds, 0.0, 1.0);
}

double EnergyTotals::active_coverage_fraction() const {
    const auto active_s = active_seconds();
    if (!(active_s > 0.0)) return 0.0;
    const auto active_covered = covered_seconds > inactive_covered_seconds
        ? covered_seconds - inactive_covered_seconds : 0.0;
    return std::clamp(active_covered / active_s, 0.0, 1.0);
}

std::optional<double> EnergyTotals::average_power_w() const {
    if (!(power_seconds > 0.0) || !std::isfinite(power_integral_j)) return {};
    const auto value = power_integral_j / power_seconds;
    return valid_power(value) ? std::optional<double>(value) : std::nullopt;
}

std::optional<double> EnergyTotals::counter_average_power_w() const {
    if (!(counter_seconds > 0.0) || !std::isfinite(counter_j)) return {};
    const auto value = counter_j / counter_seconds;
    return valid_power(value) ? std::optional<double>(value) : std::nullopt;
}

std::optional<double> EnergyTotals::integrated_average_power_w() const {
    if (!(integrated_seconds > 0.0) || !std::isfinite(integrated_j)) return {};
    const auto value = integrated_j / integrated_seconds;
    return valid_power(value) ? std::optional<double>(value) : std::nullopt;
}

std::optional<double> EnergyTotals::session_average_power_w() const {
    if (total_seconds > 0.0 && covered_seconds >= total_seconds - 1e-9) {
        const auto value = session_j() / total_seconds;
        if (valid_power(value)) return value;
    }
    return average_power_w();
}

EnergySource EnergyTotals::source() const {
    const bool counter = counter_intervals > 0 || counter_j > 0.0 ||
        (counter_observed && integrated_intervals == 0 && estimated_intervals == 0 &&
         counter_discontinuities == 0);
    const bool integrated = integrated_intervals > 0 || integrated_j > 0.0;
    const bool estimated = estimated_intervals > 0 || estimated_j > 0.0;
    if (counter && !integrated && !estimated) return EnergySource::counter;
    if (!counter && integrated && !estimated) return EnergySource::integrated;
    if (!counter && !integrated && estimated) return EnergySource::estimated;
    if ((counter || integrated) && estimated) return EnergySource::mixed;
    if (counter && integrated) return EnergySource::mixed;
    if (counter_discontinuities > 0 && counter_intervals == 0 && integrated_intervals == 0)
        return EnergySource::unknown;
    if (power_observed && !counter_observed) return EnergySource::integrated;
    return EnergySource::unknown;
}

void EnergyAccounting::reset() {
    std::lock_guard lock(mutex_);
    paused_ = false;
    initialized_ = false;
    last_ts_us_ = 0;
    last_active_ = true;
    in_unavailable_ = false;
    last_power_w_.reset();
    last_counter_mj_.reset();
    last_power_source_ = EnergyPowerSource::unknown;
    last_counter_source_ = EnergyCounterSource::unknown;
    totals_ = {};
}

void EnergyAccounting::set_max_integration_gap(double seconds) {
    std::lock_guard lock(mutex_);
    if (std::isfinite(seconds) && seconds > 0.0) max_gap_s_ = seconds;
}

void EnergyAccounting::set_paused(bool paused) {
    std::lock_guard lock(mutex_);
    paused_ = paused;
}

void EnergyAccounting::on_sample(std::int64_t timestamp_us,
                                 std::optional<double> power_w,
                                 std::optional<std::uint64_t> energy_counter_mj,
                                 bool active,
                                 EnergyPowerSource power_source,
                                 EnergyCounterSource counter_source) {
    std::lock_guard lock(mutex_);
    if (power_w && !valid_power(*power_w)) power_w.reset();
    ++totals_.samples;
    if (power_w) {
        ++totals_.power_samples;
        totals_.power_observed = true;
        totals_.has_power = true;
        totals_.last_power_w = *power_w;
        totals_.peak_power_w = std::max(totals_.peak_power_w, *power_w);
    }
    if (energy_counter_mj) totals_.counter_observed = true;

    if (!initialized_) {
        initialized_ = true;
        in_unavailable_ = false;
        last_ts_us_ = timestamp_us;
        last_active_ = active;
        last_power_w_ = power_w;
        last_counter_mj_ = energy_counter_mj;
        last_power_source_ = power_w ? power_source : EnergyPowerSource::unknown;
        last_counter_source_ = energy_counter_mj ? counter_source : EnergyCounterSource::unknown;
        return;
    }

    const auto dt_us = timestamp_us - last_ts_us_;
    if (dt_us < 0) {
        ++totals_.non_monotonic_timestamps;
        // Reject an out-of-order observation without moving the monotonic
        // high-water mark or its anchors. A later monotonic sample continues
        // from the high-water mark; an already accounted interval is never
        // revisited or counted twice.
        return;
    }
    if (dt_us == 0) {
        if (!in_unavailable_) ++totals_.repeated_timestamps;
        // Zero elapsed time cannot carry an energy interval. Update the
        // anchors (including cleared missing endpoints) so the next monotonic
        // sample starts exactly at this repeated observation.
        if (last_counter_mj_ && energy_counter_mj && *energy_counter_mj < *last_counter_mj_)
            ++totals_.counter_discontinuities;
        last_power_w_ = power_w;
        last_power_source_ = power_w ? power_source : EnergyPowerSource::unknown;
        last_counter_mj_ = energy_counter_mj;
        last_counter_source_ = energy_counter_mj ? counter_source : EnergyCounterSource::unknown;
        last_active_ = active;
        in_unavailable_ = false;
        return;
    }

    const double dt_s = static_cast<double>(dt_us) / 1'000'000.0;
    const bool interval_active = active && last_active_ && !paused_;
    bool power_pair = last_power_w_ && power_w && dt_s <= max_gap_s_;
    if (power_pair && last_power_source_ != EnergyPowerSource::unknown &&
        power_source != EnergyPowerSource::unknown && power_source != last_power_source_) {
        ++totals_.power_source_transitions;
        power_pair = false;
    }
    const bool counter_pair = last_counter_mj_ && energy_counter_mj;
    bool counter_usable = counter_pair;
    if (counter_usable && last_counter_source_ != EnergyCounterSource::unknown &&
        counter_source != EnergyCounterSource::unknown && counter_source != last_counter_source_) {
        ++totals_.counter_source_transitions;
        counter_usable = false;
    }
    bool assigned = false;
    double interval_j = 0.0;

    if (counter_usable) {
        if (*energy_counter_mj >= *last_counter_mj_) {
            interval_j = joules_from_millijoules(*energy_counter_mj - *last_counter_mj_);
            totals_.counter_j += interval_j;
            totals_.counter_seconds += dt_s;
            ++totals_.counter_intervals;
            assigned = true;
        } else {
            // Unexpected decrease: discontinuity, never inferred rollover.
            ++totals_.counter_discontinuities;
        }
    }

    if (!assigned && power_pair) {
        interval_j = trapezoid(*last_power_w_, *power_w, dt_s);
        if (std::isfinite(interval_j) && interval_j >= 0.0) {
            totals_.integrated_j += interval_j;
            totals_.integrated_seconds += dt_s;
            ++totals_.integrated_intervals;
            assigned = true;
        }
    }

    if (assigned) {
        totals_.covered_seconds += dt_s;
        if (!interval_active) {
            totals_.inactive_j += interval_j;
            totals_.inactive_covered_seconds += dt_s;
        }
    } else {
        totals_.unknown_seconds += dt_s;
        ++totals_.unknown_intervals;
        if (!interval_active) totals_.inactive_unknown_seconds += dt_s;
    }
    totals_.total_seconds += dt_s;
    ++totals_.intervals;
    if (!interval_active) totals_.inactive_seconds += dt_s;
    if (power_pair) {
        totals_.power_integral_j += trapezoid(*last_power_w_, *power_w, dt_s);
        totals_.power_seconds += dt_s;
    }

    last_ts_us_ = timestamp_us;
    last_active_ = active;
    in_unavailable_ = false;
    // Missing endpoints are retained as missing so a following sample cannot
    // bridge a gap or double-count an already integrated interval.
    last_power_w_ = power_w;
    last_counter_mj_ = energy_counter_mj;
    last_power_source_ = power_w ? power_source : EnergyPowerSource::unknown;
    last_counter_source_ = energy_counter_mj ? counter_source : EnergyCounterSource::unknown;
}

void EnergyAccounting::on_unavailable(std::int64_t timestamp_us, bool active) {
    std::lock_guard lock(mutex_);
    ++totals_.unavailable_observations;
    if (initialized_ && timestamp_us < last_ts_us_) {
        // An out-of-order outage observation cannot rewind the high-water mark
        // or invalidate a newer anchor.
        ++totals_.non_monotonic_timestamps;
        return;
    }
    if (!in_unavailable_) ++totals_.continuity_breaks;
    in_unavailable_ = true;
    last_power_w_.reset();
    last_counter_mj_.reset();
    last_power_source_ = EnergyPowerSource::unknown;
    last_counter_source_ = EnergyCounterSource::unknown;
    if (!initialized_) {
        initialized_ = true;
        last_ts_us_ = timestamp_us;
        last_active_ = active;
        return;
    }
    const auto dt_us = timestamp_us - last_ts_us_;
    if (dt_us > 0) {
        const double dt_s = static_cast<double>(dt_us) / 1'000'000.0;
        const bool interval_active = active && last_active_ && !paused_;
        totals_.unknown_seconds += dt_s;
        ++totals_.unknown_intervals;
        totals_.total_seconds += dt_s;
        ++totals_.intervals;
        if (!interval_active) {
            totals_.inactive_seconds += dt_s;
            totals_.inactive_unknown_seconds += dt_s;
        }
        last_ts_us_ = timestamp_us;
    } else if (dt_us < 0) {
        // Keep the high-water mark; never rewind across a backward outage
        // timestamp or count an already elapsed interval again.
        ++totals_.non_monotonic_timestamps;
        return;
    } else {
        ++totals_.repeated_timestamps;
    }
    last_active_ = active;
}

EnergyTotals EnergyAccounting::totals() const {
    std::lock_guard lock(mutex_);
    return totals_;
}

std::optional<double> EnergyAccounting::average_power_w() const {
    std::lock_guard lock(mutex_);
    return totals_.average_power_w();
}

WindowEfficiency efficiency_window(
    std::optional<std::uint64_t> graphs_start,
    std::uint64_t graphs_end,
    std::int64_t graph_start_us,
    std::int64_t graph_end_us,
    std::optional<double> energy_start_j,
    std::optional<double> energy_end_j,
    std::int64_t energy_start_us,
    std::int64_t energy_end_us,
    std::int64_t max_window_skew_us) {
    WindowEfficiency result;
    if (!graphs_start || !energy_start_j || !energy_end_j) return result;
    if (!std::isfinite(*energy_start_j) || !std::isfinite(*energy_end_j) ||
        *energy_start_j < 0.0 || *energy_end_j < 0.0) return result;
    if (graph_end_us <= graph_start_us || energy_end_us <= energy_start_us) return result;
    const auto graph_span = graph_end_us - graph_start_us;
    const auto energy_span = energy_end_us - energy_start_us;
    if (std::llabs(graph_span - energy_span) > max_window_skew_us) return result;
    if (std::llabs(graph_start_us - energy_start_us) > max_window_skew_us) return result;
    if (std::llabs(graph_end_us - energy_end_us) > max_window_skew_us) return result;
    if (graphs_end <= *graphs_start) return result;
    const double graphs_delta = static_cast<double>(graphs_end - *graphs_start);
    const double energy_delta = *energy_end_j - *energy_start_j;
    if (!std::isfinite(energy_delta) || !(energy_delta > 0.0)) return result;
    const double seconds = static_cast<double>(energy_span) / 1'000'000.0;
    if (!(seconds > 0.0) || !std::isfinite(seconds)) return result;
    result.matched_window = true;
    result.graphs_per_joule = graphs_delta / energy_delta;
    result.joules_per_graph = energy_delta / graphs_delta;
    result.graphs_per_kj = *result.graphs_per_joule * 1000.0;
    result.graphs_per_kwh = *result.graphs_per_joule * 3'600'000.0;
    result.average_power_w = energy_delta / seconds;
    return result;
}

} // namespace tst::telemetry
