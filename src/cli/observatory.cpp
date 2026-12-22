// SPDX-License-Identifier: GPL-3.0-or-later
#include "observatory.hpp"
#include "energy_accounting.hpp"
#include "yyjson.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace tst::observatory {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr std::size_t max_snapshot = 131072;
struct Json {
    std::unique_ptr<yyjson_mut_doc, decltype(&yyjson_mut_doc_free)> doc{yyjson_mut_doc_new(nullptr), yyjson_mut_doc_free};
    yyjson_mut_val* root = yyjson_mut_obj(doc.get());
    Json() {
        if (!root) throw std::bad_alloc();
        yyjson_mut_doc_set_root(doc.get(), root);
    }
    yyjson_mut_val* object(yyjson_mut_val* object, const char* key) const {
        auto* value = yyjson_mut_obj(doc.get());
        yyjson_mut_obj_add_val(doc.get(), object, key, value);
        return value;
    }
    void number(yyjson_mut_val* object, const char* key, std::optional<double> value) const {
        if (value && std::isfinite(*value)) yyjson_mut_obj_add_real(doc.get(), object, key, *value);
        else yyjson_mut_obj_add_null(doc.get(), object, key);
    }
    void string(yyjson_mut_val* object, const char* key, std::string_view value) const {
        if (value.empty()) yyjson_mut_obj_add_null(doc.get(), object, key);
        else yyjson_mut_obj_add_strncpy(doc.get(), object, key, value.data(), value.size());
    }
    void count(yyjson_mut_val* object, const char* key, std::uint64_t value) const {
        yyjson_mut_obj_add_uint(doc.get(), object, key, value);
    }
    void optional_count(yyjson_mut_val* object, const char* key,
                        const std::optional<std::uint64_t>& value) const {
        if (value) yyjson_mut_obj_add_uint(doc.get(), object, key, *value);
        else yyjson_mut_obj_add_null(doc.get(), object, key);
    }
    void optional_int(yyjson_mut_val* object, const char* key, int value, bool present) const {
        if (present) yyjson_mut_obj_add_sint(doc.get(), object, key, value);
        else yyjson_mut_obj_add_null(doc.get(), object, key);
    }
    std::string finish() const {
        const std::unique_ptr<char, decltype(&std::free)> data(yyjson_mut_write(doc.get(), 0, nullptr), std::free);
        if (!data) throw std::bad_alloc();
        return data.get();
    }
};
using Parsed = std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)>;
Parsed parse(std::string_view text) {
    return Parsed(text.size() <= max_snapshot ? yyjson_read(text.data(), text.size(), 0) : nullptr, yyjson_doc_free);
}
std::string_view field(yyjson_val* root, const char* key) {
    auto* value = yyjson_obj_get(root, key);
    if (!yyjson_is_str(value)) return {};
    return {yyjson_get_str(value), yyjson_get_len(value)};
}
std::string read_snapshot(const std::filesystem::path& path) {
    if (path.empty()) return {};
    std::ifstream file(path, std::ios::binary);
    std::array<char, max_snapshot + 1> buffer{};
    file.read(buffer.data(), buffer.size());
    const auto size = static_cast<std::size_t>(file.gcount());
    return size <= max_snapshot ? std::string(buffer.data(), size) : std::string{};
}
struct Totals {
    std::uint64_t solver = 0, useful = 0, accepted = 0, rejected = 0, stale = 0, lost = 0;
    std::uint64_t submissions = 0, elapsed_ms = 0;
    std::uint64_t energy_attempts = 0, missing_energy_attempts = 0;
    std::optional<double> energy_joules;
    double energy_measured = 0, energy_estimated = 0, energy_covered = 0;
    double energy_integrated = 0;
    double energy_active = 0, energy_inactive = 0;
    std::uint64_t energy_unknown_intervals = 0;
    std::uint64_t energy_counter_source_transitions = 0;
    std::uint64_t energy_power_source_transitions = 0;
    std::uint64_t energy_continuity_breaks = 0;
    bool have_measured = false, have_estimated = false, have_covered = false;
    bool have_integrated = false, have_active = false, have_inactive = false;
    bool active_complete = true, inactive_complete = true;
    bool energy_complete = false, attempts = false;
    void add(yyjson_val* worker) {
        if (!yyjson_is_obj(worker)) return;
        auto* throughput = yyjson_obj_get(worker, "throughput");
        auto* shares = yyjson_obj_get(worker, "shares");
        auto count = [](yyjson_val* object, const char* key) {
            return yyjson_get_uint(yyjson_obj_get(object, key));
        };
        solver += count(yyjson_obj_get(throughput, "solver"), "completed");
        useful += count(yyjson_obj_get(throughput, "useful"), "completed");
        accepted += count(shares, "accepted");
        rejected += count(shares, "rejected");
        stale += count(shares, "stale");
        lost += count(shares, "lost");
        submissions += count(shares, "submitted");
        if (auto* uptime = yyjson_obj_get(worker, "uptime_seconds");
            yyjson_is_num(uptime) && yyjson_get_num(uptime) >= 0)
            elapsed_ms += static_cast<std::uint64_t>(std::llround(yyjson_get_num(uptime) * 1000.0));
        auto* boards = yyjson_obj_get(worker, "boards");
        auto* joules = yyjson_obj_get(boards, "energy_joules");
        const bool measured = yyjson_is_num(joules) && std::isfinite(yyjson_get_num(joules)) &&
            yyjson_get_num(joules) >= 0;
        double measured_energy = 0, estimated_energy = 0, integrated_energy = 0;
        bool attempt_measured = false, attempt_estimated = false, attempt_integrated = false;
        bool all_devices = true;
        std::size_t device_count = 0;
        if (auto* devices = yyjson_obj_get(worker, "devices"); yyjson_is_arr(devices) && yyjson_arr_size(devices)) {
            std::size_t index, max;
            yyjson_val* device;
            yyjson_arr_foreach(devices, index, max, device) {
                ++device_count;
                auto* value = yyjson_obj_get(device, "board_energy_joules");
                if (!yyjson_is_num(value) || !std::isfinite(yyjson_get_num(value)) || yyjson_get_num(value) < 0) {
                    all_devices = false;
                    continue;
                }
                auto* unknown = yyjson_obj_get(device, "energy_unknown_intervals");
                if (yyjson_is_uint(unknown) && yyjson_get_uint(unknown) > 0) all_devices = false;
                auto* coverage = yyjson_obj_get(device, "energy_coverage_pct");
                if (yyjson_is_num(coverage) && yyjson_get_num(coverage) < 99.999) all_devices = false;
                for (const char* key : {"energy_counter_source_transitions", "energy_power_source_transitions",
                                        "energy_continuity_breaks"}) {
                    auto* value = yyjson_obj_get(device, key);
                    if (!yyjson_is_uint(value)) continue;
                    if (std::string_view(key) == "energy_counter_source_transitions")
                        energy_counter_source_transitions += yyjson_get_uint(value);
                    else if (std::string_view(key) == "energy_power_source_transitions")
                        energy_power_source_transitions += yyjson_get_uint(value);
                    else energy_continuity_breaks += yyjson_get_uint(value);
                }
                if (auto* active = yyjson_obj_get(device, "energy_active_joules");
                    yyjson_is_num(active) && yyjson_get_num(active) >= 0) {
                    energy_active += yyjson_get_num(active);
                    have_active = true;
                } else {
                    active_complete = false;
                }
                if (auto* inactive = yyjson_obj_get(device, "energy_inactive_joules");
                    yyjson_is_num(inactive) && yyjson_get_num(inactive) >= 0) {
                    energy_inactive += yyjson_get_num(inactive);
                    have_inactive = true;
                } else {
                    inactive_complete = false;
                }
                const auto source = field(device, "energy_source");
                auto* device_measured = yyjson_obj_get(device, "energy_measured_joules");
                auto* device_integrated = yyjson_obj_get(device, "energy_integrated_joules");
                auto* device_estimated = yyjson_obj_get(device, "energy_estimated_joules");
                const bool has_breakdown = (yyjson_is_num(device_measured) && yyjson_get_num(device_measured) >= 0) ||
                    (yyjson_is_num(device_integrated) && yyjson_get_num(device_integrated) >= 0) ||
                    (yyjson_is_num(device_estimated) && yyjson_get_num(device_estimated) >= 0);
                if (has_breakdown) {
                    if (yyjson_is_num(device_measured) && yyjson_get_num(device_measured) > 0) {
                        measured_energy += yyjson_get_num(device_measured);
                        attempt_measured = true;
                    }
                    if (yyjson_is_num(device_integrated) && yyjson_get_num(device_integrated) > 0) {
                        integrated_energy += yyjson_get_num(device_integrated);
                        estimated_energy += yyjson_get_num(device_integrated);
                        attempt_integrated = true;
                        attempt_estimated = true;
                    }
                    if (yyjson_is_num(device_estimated) && yyjson_get_num(device_estimated) > 0) {
                        estimated_energy += yyjson_get_num(device_estimated);
                        attempt_estimated = true;
                    }
                } else if (source == "integrated_power") {
                    estimated_energy += yyjson_get_num(value);
                    attempt_estimated = true;
                    integrated_energy += yyjson_get_num(value);
                    attempt_integrated = true;
                } else if (source == "hardware_counter") {
                    measured_energy += yyjson_get_num(value);
                    attempt_measured = true;
                } else if (source == "mixed") {
                    measured_energy += yyjson_get_num(value);
                    attempt_measured = true;
                }
            }
        }
        if (device_count == 0) {
            active_complete = false;
            inactive_complete = false;
        }
        const bool complete = measured && all_devices;
        ++energy_attempts;
        if (!complete) ++missing_energy_attempts;
        if (measured) {
            energy_covered += yyjson_get_num(joules);
            have_covered = true;
        }
        if (attempt_measured) {
            energy_measured += measured_energy;
            have_measured = true;
        }
        if (attempt_estimated) {
            energy_estimated += estimated_energy;
            have_estimated = true;
        }
        if (attempt_integrated) {
            energy_integrated += integrated_energy;
            have_integrated = true;
        }
        if (!attempts) {
            attempts = true;
            energy_complete = complete;
            if (measured) energy_joules = yyjson_get_num(joules);
        } else {
            if (complete && measured) {
                if (energy_complete && energy_joules) *energy_joules += yyjson_get_num(joules);
                else if (!energy_complete) energy_complete = false;
            } else {
                energy_complete = false;
            }
        }
    }
};
Rates rates(std::uint64_t count, std::uint64_t elapsed, std::uint64_t previous, std::uint64_t rolling) {
    Rates out;
    if (elapsed) out.cumulative = static_cast<double>(count) * 1000.0 / static_cast<double>(elapsed);
    if (rolling && count >= previous)
        out.rolling = static_cast<double>(count - previous) * 1000.0 / static_cast<double>(rolling);
    return out;
}
std::uint64_t counter(yyjson_val* object, const char* key) {
    auto* value = yyjson_obj_get(object, key);
    return yyjson_is_uint(value) ? yyjson_get_uint(value) : 0;
}
std::string_view text_or_empty(yyjson_val* root, const char* key) {
    auto* value = yyjson_obj_get(root, key);
    if (!yyjson_is_str(value)) return {};
    return {yyjson_get_str(value), yyjson_get_len(value)};
}
std::string coverage_label(bool available, double fraction) {
    if (!available) return "unavailable";
    return fraction >= 0.999999 ? "complete" : "partial";
}
bool sensor_is_stale_or_cached(const console::SensorInfo& sensor) {
    return sensor.repeated_cached || sensor.validity == "stale" ||
        sensor.validity == "cached" || sensor.freshness == "stale" ||
        sensor.freshness == "cached";
}
std::string fan_validity(const console::FanSample& fan) {
    const console::SensorInfo* sensors[] = {
        &fan.speed_sensor, &fan.rpm_sensor, &fan.target_sensor, &fan.policy_sensor};
    bool any_valid = false, any_failure = false, same_failure = true;
    std::string first_failure;
    for (const auto* sensor : sensors) {
        if (sensor->validity == "valid") {
            any_valid = true;
        } else {
            any_failure = true;
            if (first_failure.empty()) first_failure = sensor->validity;
            else if (first_failure != sensor->validity) same_failure = false;
        }
    }
    if (any_valid && !any_failure) return "valid";
    if (any_valid) return "partial";
    if (any_failure && same_failure && !first_failure.empty()) return first_failure;
    return "unavailable";
}
bool observation_usable_for_efficiency(const console::BoardSample& board) {
    if (board.telemetry_stale || board.device_lost || board.identity_changed ||
        board.availability != "available")
        return false;
    if (sensor_is_stale_or_cached(board.energy_sensor) ||
        sensor_is_stale_or_cached(board.power_sensor) ||
        sensor_is_stale_or_cached(board.power_usage_sensor) ||
        sensor_is_stale_or_cached(board.power_instantaneous_sensor) ||
        sensor_is_stale_or_cached(board.power_driver_average_sensor) ||
        sensor_is_stale_or_cached(board.power_integration_sensor))
        return false;
    if (board.energy_source.empty() || !board.joules ||
        !board.energy_active_j || !std::isfinite(*board.energy_active_j) ||
        *board.energy_active_j < 0.0)
        return false;
    return true;
}
}

std::optional<AttemptTotals> attempt_totals(std::string_view worker_json) {
    const auto doc = parse(worker_json);
    if (!doc || !yyjson_is_obj(yyjson_doc_get_root(doc.get()))) return {};
    auto* root = yyjson_doc_get_root(doc.get());
    auto* throughput = yyjson_obj_get(root, "throughput");
    auto* shares = yyjson_obj_get(root, "shares");
    AttemptTotals out;
    out.graphs_completed = counter(yyjson_obj_get(throughput, "useful"), "completed");
    out.solver_completed = counter(yyjson_obj_get(throughput, "solver"), "completed");
    out.accepted = counter(shares, "accepted");
    out.rejected = counter(shares, "rejected");
    out.stale = counter(shares, "stale");
    out.lost = counter(shares, "lost");
    out.submissions = counter(shares, "submitted");
    if (auto* uptime = yyjson_obj_get(root, "uptime_seconds");
        yyjson_is_num(uptime) && yyjson_get_num(uptime) >= 0)
        out.elapsed_ms = static_cast<std::uint64_t>(std::llround(yyjson_get_num(uptime) * 1000.0));
    auto* boards = yyjson_obj_get(root, "boards");
    auto* joules = yyjson_obj_get(boards, "energy_joules");
    const bool boards_energy = yyjson_is_num(joules) && std::isfinite(yyjson_get_num(joules)) &&
        yyjson_get_num(joules) >= 0;
    double measured = 0, estimated = 0, integrated = 0;
    bool have_measured = false, have_estimated = false, have_integrated = false;
    bool all_devices_energy = true;
    std::uint64_t unknown_intervals = 0;
    std::string source;
    if (auto* devices = yyjson_obj_get(root, "devices"); yyjson_is_arr(devices) && yyjson_arr_size(devices)) {
        std::size_t index, max;
        yyjson_val* device;
        yyjson_arr_foreach(devices, index, max, device) {
            auto* value = yyjson_obj_get(device, "board_energy_joules");
            if (!yyjson_is_num(value) || !std::isfinite(yyjson_get_num(value)) || yyjson_get_num(value) < 0) {
                all_devices_energy = false;
                continue;
            }
            auto* unknown = yyjson_obj_get(device, "energy_unknown_intervals");
            if (yyjson_is_uint(unknown)) unknown_intervals += yyjson_get_uint(unknown);
            if (yyjson_is_uint(unknown) && yyjson_get_uint(unknown) > 0) all_devices_energy = false;
            auto* coverage = yyjson_obj_get(device, "energy_coverage_pct");
            if (yyjson_is_num(coverage) && yyjson_get_num(coverage) < 99.999) all_devices_energy = false;
            const auto amount = yyjson_get_num(value);
            const auto device_source = field(device, "energy_source");
            auto* device_measured = yyjson_obj_get(device, "energy_measured_joules");
            auto* device_integrated = yyjson_obj_get(device, "energy_integrated_joules");
            auto* device_estimated = yyjson_obj_get(device, "energy_estimated_joules");
            const bool has_breakdown = (yyjson_is_num(device_measured) && yyjson_get_num(device_measured) >= 0) ||
                (yyjson_is_num(device_integrated) && yyjson_get_num(device_integrated) >= 0) ||
                (yyjson_is_num(device_estimated) && yyjson_get_num(device_estimated) >= 0);
            if (has_breakdown) {
                if (yyjson_is_num(device_measured) && yyjson_get_num(device_measured) > 0) {
                    measured += yyjson_get_num(device_measured);
                    have_measured = true;
                }
                if (yyjson_is_num(device_integrated) && yyjson_get_num(device_integrated) > 0) {
                    integrated += yyjson_get_num(device_integrated);
                    estimated += yyjson_get_num(device_integrated);
                    have_integrated = true;
                    have_estimated = true;
                }
                if (yyjson_is_num(device_estimated) && yyjson_get_num(device_estimated) > 0) {
                    estimated += yyjson_get_num(device_estimated);
                    have_estimated = true;
                }
            } else if (device_source == "integrated_power") {
                estimated += amount;
                integrated += amount;
                have_estimated = true;
                have_integrated = true;
            } else if (device_source == "hardware_counter") {
                measured += amount;
                have_measured = true;
            } else if (device_source == "mixed") {
                measured += amount;
                have_measured = true;
            }
            const bool device_measured_used = has_breakdown
                ? (yyjson_is_num(device_measured) && yyjson_get_num(device_measured) > 0) ||
                  (yyjson_is_num(device_integrated) && yyjson_get_num(device_integrated) > 0)
                : (device_source == "hardware_counter" || device_source == "integrated_power" ||
                   device_source == "mixed");
            if (!device_measured_used && source.empty()) source = "unknown";
            else if (!device_measured_used) {}
            else {
                const bool is_estimated = has_breakdown
                    ? ((yyjson_is_num(device_integrated) && yyjson_get_num(device_integrated) > 0) ||
                       (yyjson_is_num(device_estimated) && yyjson_get_num(device_estimated) > 0))
                    : device_source != "hardware_counter";
                const bool is_measured = has_breakdown
                    ? (yyjson_is_num(device_measured) && yyjson_get_num(device_measured) > 0)
                    : device_source == "hardware_counter";
                if (is_measured && is_estimated) { source = "mixed"; }
                else if (is_estimated && source != "measured") { source = "estimated"; }
                else if (is_measured && source != "estimated") { source = "measured"; }
                else if (source.empty()) { source = is_estimated ? "estimated" : "measured"; }
            }
        }
    }
    if (have_measured) out.energy_measured_joules = measured;
    if (have_estimated) out.energy_estimated_joules = estimated;
    if (have_integrated) out.energy_integrated_joules = integrated;
    out.energy_unknown_intervals = unknown_intervals;
    if (boards_energy) {
        out.energy_joules = yyjson_get_num(joules);
        out.energy_complete = all_devices_energy;
    } else if (have_measured || have_estimated) {
        out.energy_joules = measured + estimated;
        out.energy_complete = all_devices_energy;
    }
    out.energy_source = source.empty() ? (boards_energy ? "unknown" : std::string{}) : source;
    return out;
}

std::string_view pool_state(stratum::PoolState state) {
    using enum stratum::PoolState;
    switch (state) {
    case offline: return "offline";
    case connecting: return "connecting";
    case authenticating: return "authenticating";
    case waiting_for_job: return "waiting_for_job";
    case active: return "active";
    case reconnecting: return "reconnecting";
    case stopped: return "stopped";
    }
    return "unknown";
}

std::string json(const Snapshot& s) {
    Json out;
    const auto& stats = s.mining.statistics;
    out.count(out.root, "sequence", s.sequence);
    yyjson_mut_obj_add_sint(out.doc.get(), out.root, "sampled_unix_ms", s.sampled_unix_ms);
    out.number(out.root, "uptime_seconds", static_cast<double>(s.mining.elapsed_ms) / 1000.0);
    out.string(out.root, "exit_reason", s.exit_reason);

    auto* throughput = out.object(out.root, "throughput");
    out.number(throughput, "rolling_seconds", s.rolling_seconds);
    const auto rate = [&](const char* key, const Rates& r, std::uint64_t completed) {
        auto* obj = out.object(throughput, key);
        out.count(obj, "completed", completed);
        out.number(obj, "rolling_graphs_per_second", r.rolling);
        out.number(obj, "cumulative_graphs_per_second", r.cumulative);
    };
    out.count(throughput, "graphs_started", stats.graphs_started);
    rate("solver", s.solver, stats.solver_graphs_completed);
    rate("useful", s.useful, stats.useful_graphs_completed);
    auto* graph_counts = out.object(out.root, "graph_counts");
    out.count(graph_counts, "started", stats.graphs_started);
    out.count(graph_counts, "completed", stats.graphs_completed);
    out.count(graph_counts, "useful_current_job", stats.useful_graphs_completed);
    out.count(graph_counts, "stale_completed", stats.switched_graphs_completed);
    out.count(graph_counts, "discarded", stats.switched_graphs_dropped);
    auto* health = out.object(out.root, "productive_health");
    out.string(health, "state", stratum::productive_state_name(stats.productive_health.state));
    out.string(health, "reason", stats.productive_health.reason);
    out.count(health, "solver_retries", stats.solver_retries);
    out.count(health, "solver_fallbacks", stats.solver_fallbacks);
    out.count(health, "fault_mask", stats.solver_fault_mask);
    out.number(health, "reference_gps", stats.productive_health.reference_gps);

    auto* lost = out.object(out.root, "job_switch");
    out.count(lost, "replacements", stats.replacements);
    out.count(lost, "dropped_graphs", stats.switched_graphs_dropped);
    out.count(lost, "superseded_completed_graphs", stats.switched_graphs_completed);
    out.number(lost, "trim_seconds", s.mining.job_switch_timings
        ? std::optional(stats.superseded_trim_seconds) : std::nullopt);
    out.number(lost, "search_seconds", s.mining.job_switch_timings
        ? std::optional(stats.superseded_search_seconds) : std::nullopt);
    out.number(lost, "recovery_seconds", s.mining.job_switch_timings
        ? std::optional(stats.superseded_recovery_seconds) : std::nullopt);

    auto* shares = out.object(out.root, "shares");
    out.count(shares, "accepted", stats.accepted);
    out.count(shares, "rejected", stats.rejected);
    out.count(shares, "stale", stats.remote_stale);
    out.count(shares, "stale_dropped", stats.stale_dropped);
    out.count(shares, "lost", stats.lost_submissions);
    out.count(shares, "submitted", stats.submissions);
    out.count(shares, "verified_solutions", stats.solutions);
    out.count(shares, "queue_full", stats.share_queue_full);

    auto* pool = out.object(out.root, "pool");
    out.string(pool, "state", pool_state(s.mining.pool_state));
    if (s.mining.pool_state == stratum::PoolState::offline)
        yyjson_mut_obj_add_null(out.doc.get(), pool, "endpoint_index");
    else out.count(pool, "endpoint_index", s.mining.pool_index);
    out.count(pool, "connections", stats.connections);
    out.count(pool, "reconnects", stats.reconnects);
    out.count(pool, "failovers", stats.pool_switches);
    out.count(pool, "failures", stats.pool_failures);
    out.count(pool, "timeouts", stats.timeouts);
    out.count(pool, "protocol_errors", stats.protocol_errors);
    out.count(pool, "authentication_failures", stats.authentication_failures);
    out.count(pool, "pending_submissions", s.mining.pending_submissions);
    out.number(pool, "last_share_round_trip_ms", stats.share_latency_ms
        ? std::optional(static_cast<double>(*stats.share_latency_ms)) : std::nullopt);
    yyjson_mut_obj_add_bool(out.doc.get(), pool, "connected", s.mining.pool_state == stratum::PoolState::active);

    auto* board = out.object(out.root, "boards");
    const auto all_devices = [&](auto measurement) -> std::optional<double> {
        if (s.devices.empty()) return {};
        double sum = 0;
        for (const auto& device : s.devices) {
            const auto value = device.board.*measurement;
            if (!value) return {};
            sum += *value;
        }
        return sum;
    };
    out.number(board, "power_watts", all_devices(&console::BoardSample::watts));
    out.number(board, "power_usage_w", all_devices(&console::BoardSample::power_usage_w));
    out.number(board, "power_instantaneous_w", all_devices(&console::BoardSample::power_instantaneous_w));
    out.number(board, "power_driver_average_w", all_devices(&console::BoardSample::power_driver_average_w));
    out.number(board, "power_average_w", all_devices(&console::BoardSample::power_average_w));
    out.number(board, "power_sample_average_w", all_devices(&console::BoardSample::power_sample_average_w));
    out.number(board, "power_session_average_w", all_devices(&console::BoardSample::power_session_average_w));
    std::string session_average_source;
    bool session_average_source_mixed = false;
    for (const auto& device : s.devices) {
        if (device.board.power_session_average_source.empty()) continue;
        if (session_average_source.empty())
            session_average_source = device.board.power_session_average_source;
        else if (session_average_source != device.board.power_session_average_source)
            session_average_source_mixed = true;
    }
    out.string(board, "power_session_average_source",
        session_average_source_mixed ? "mixed" : session_average_source);
    out.number(board, "power_rolling_average_w", all_devices(&console::BoardSample::power_rolling_average_w));
    out.number(board, "power_p95_w", all_devices(&console::BoardSample::power_p95_w));
    out.number(board, "power_peak_w", all_devices(&console::BoardSample::power_peak_w));
    out.number(board, "power_limit_w", all_devices(&console::BoardSample::power_limit_w));
    out.number(board, "enforced_power_limit_w", all_devices(&console::BoardSample::enforced_power_limit_w));
    std::string usage_semantics;
    bool semantics_mixed = false;
    for (const auto& device : s.devices) {
        if (device.board.power_usage_semantics.empty()) continue;
        if (usage_semantics.empty()) usage_semantics = device.board.power_usage_semantics;
        else if (usage_semantics != device.board.power_usage_semantics) semantics_mixed = true;
    }
    out.string(board, "power_usage_semantics", semantics_mixed ? "mixed" : usage_semantics);
    out.number(board, "energy_joules", all_devices(&console::BoardSample::joules));
    double measured_energy = 0, estimated_energy = 0, integrated_energy = 0;
    bool have_measured = false, have_estimated = false, have_integrated = false;
    std::uint64_t unknown_intervals = 0;
    bool any_energy_device = false, all_energy_complete = true;
    for (const auto& device : s.devices) {
        const bool has_energy = device.board.joules.has_value() ||
            !device.board.energy_source.empty();
        if (has_energy) {
            any_energy_device = true;
            if (!device.board.joules || device.board.energy_source.empty() ||
                device.board.energy_coverage < 0.999999)
                all_energy_complete = false;
        } else {
            all_energy_complete = false;
        }
        if (!device.board.joules) continue;
        const bool has_counter_breakdown = device.board.energy_counter_j && *device.board.energy_counter_j > 0.0;
        const bool has_integrated_breakdown = device.board.energy_integrated_j && *device.board.energy_integrated_j > 0.0;
        const bool has_estimated_breakdown = device.board.energy_estimated_j && *device.board.energy_estimated_j > 0.0;
        const bool has_breakdown = has_counter_breakdown || has_integrated_breakdown || has_estimated_breakdown;
        if (has_breakdown) {
            if (has_counter_breakdown) {
                measured_energy += *device.board.energy_counter_j;
                have_measured = true;
            }
            if (has_integrated_breakdown) {
                integrated_energy += *device.board.energy_integrated_j;
                estimated_energy += *device.board.energy_integrated_j;
                have_integrated = true;
                have_estimated = true;
            }
            if (has_estimated_breakdown) {
                estimated_energy += *device.board.energy_estimated_j;
                have_estimated = true;
            }
        } else if (device.board.energy_source == "integrated_power" ||
                   device.board.energy_source == "estimated") {
            estimated_energy += *device.board.joules;
            if (device.board.energy_source == "integrated_power") {
                integrated_energy += *device.board.joules;
                have_integrated = true;
            }
            have_estimated = true;
        } else if (device.board.energy_source == "hardware_counter" ||
                   device.board.energy_source == "mixed") {
            measured_energy += *device.board.joules;
            have_measured = true;
        } else if (device.board.estimated_energy) {
            estimated_energy += *device.board.joules;
            have_estimated = true;
        } else {
            measured_energy += *device.board.joules;
            have_measured = true;
        }
        unknown_intervals += device.board.energy_unknown_intervals;
    }
    out.number(board, "energy_measured_joules", have_measured ? std::optional(measured_energy) : std::nullopt);
    out.number(board, "energy_estimated_joules", have_estimated ? std::optional(estimated_energy) : std::nullopt);
    out.number(board, "energy_integrated_joules", have_integrated ? std::optional(integrated_energy) : std::nullopt);
    double active_energy = 0, inactive_energy = 0;
    bool have_active_energy = !s.devices.empty();
    bool have_inactive_energy = !s.devices.empty();
    std::uint64_t source_transitions = 0, power_transitions = 0, continuity_breaks = 0;
    for (const auto& device : s.devices) {
        if (device.board.energy_active_j.has_value())
            active_energy += *device.board.energy_active_j;
        else
            have_active_energy = false;
        if (device.board.energy_inactive_j.has_value())
            inactive_energy += *device.board.energy_inactive_j;
        else
            have_inactive_energy = false;
        source_transitions += device.board.energy_counter_source_transitions;
        power_transitions += device.board.energy_power_source_transitions;
        continuity_breaks += device.board.energy_continuity_breaks;
    }
    out.number(board, "energy_active_joules", have_active_energy ? std::optional(active_energy) : std::nullopt);
    out.number(board, "energy_inactive_joules", have_inactive_energy ? std::optional(inactive_energy) : std::nullopt);
    out.count(board, "energy_counter_source_transitions", source_transitions);
    out.count(board, "energy_power_source_transitions", power_transitions);
    out.count(board, "energy_continuity_breaks", continuity_breaks);
    out.string(board, "energy_source",
        (have_measured && have_estimated) ? "mixed" :
        have_estimated ? "estimated" : have_measured ? "measured" : "");
    out.string(board, "energy_coverage_label",
        any_energy_device ? (all_energy_complete ? "complete" : "partial") : "unavailable");
    std::optional<double> efficiency;
    if (s.devices.size() == 1) {
        efficiency = s.devices.front().useful_graphs_per_joule;
    } else if (s.devices.size() > 1) {
        bool available = true;
        double rate = 0, watts = 0;
        for (const auto& device : s.devices) {
            if (!device.useful.rolling || !device.board.watts || *device.board.watts <= 0) {
                available = false;
                break;
            }
            rate += *device.useful.rolling;
            watts += *device.board.watts;
        }
        if (available && watts > 0) efficiency = rate / watts;
        else if (s.useful.rolling) {
            double total_watts = 0;
            bool have_watts = true;
            for (const auto& device : s.devices) {
                if (!device.board.watts) { have_watts = false; break; }
                total_watts += *device.board.watts;
            }
            if (have_watts && total_watts > 0) efficiency = *s.useful.rolling / total_watts;
        }
    }
    std::optional<double> board_fan_speed;
    std::optional<std::uint64_t> board_fan_count;
    if (s.devices.size() == 1) {
        board_fan_speed = s.devices.front().board.fan_speed_percent;
        board_fan_count = s.devices.front().board.fan_count;
    }
    out.number(board, "fan_speed_percent", board_fan_speed);
    out.optional_count(board, "fan_count", board_fan_count);
    out.string(board, "fan_speed_semantics", "intended");
    out.number(board, "rolling_useful_graphs_per_joule", efficiency);
    out.number(board, "rolling_useful_graphs_per_kwh", efficiency ? std::optional(*efficiency * 3600000.0) : std::nullopt);

    auto* devices = yyjson_mut_obj_add_arr(out.doc.get(), out.root, "devices");
    for (const auto& device : s.devices) {
        auto* item = yyjson_mut_obj(out.doc.get());
        yyjson_mut_arr_append(devices, item);
        const auto& id = device.identity;
        const auto& b = device.board;
        out.string(item, "id", !id.id.empty() ? id.id : id.pci.empty() ? id.backend + ":0" : id.pci);
        out.string(item, "pci", id.pci);
        out.string(item, "uuid", id.uuid);
        out.count(item, "attempt", id.attempt);
        out.count(item, "worker_attempt", id.attempt);
        out.string(item, "backend", id.backend);
        out.string(item, "name", id.name);
        out.string(item, "architecture", id.architecture);
        out.string(item, "layout", id.layout);
        out.string(item, "engine", id.engine);
        out.string(item, "state", device.state.empty() ? id.state : device.state);
        out.string(item, "execution_state", id.state.empty() ? "active" : id.state);
        out.string(item, "availability", b.availability);
        out.string(item, "guardian_state", device.guardian_state);
        out.string(item, "guardian_reason", device.guardian_reason);
        if (!id.vram_protection_state.empty()) {
            auto* vram = out.object(item, "vram_protection");
            out.string(vram, "state", id.vram_protection_state);
            out.string(vram, "mode", id.vram_protection_mode);
            out.count(vram, "limit_c", id.vram_protection_limit_c);
            out.string(vram, "sensor", id.vram_protection_sensor);
            out.string(vram, "qualification", id.vram_protection_qualification);
            out.string(vram, "reason", id.vram_protection_reason);
        }
        yyjson_mut_obj_add_sint(out.doc.get(), item, "sampled_unix_ms", device.sampled_unix_ms);
        out.number(item, "power_watts", b.watts);
        out.number(item, "power_usage_w", b.power_usage_w);
        out.string(item, "power_usage_semantics", b.power_usage_semantics);
        out.number(item, "power_instantaneous_w", b.power_instantaneous_w);
        out.number(item, "power_driver_average_w", b.power_driver_average_w);
        out.number(item, "power_integration_w", b.power_integration_w);
        out.string(item, "power_integration_source", b.power_integration_source);
        out.number(item, "power_average_w", b.power_average_w);
        out.number(item, "power_sample_average_w", b.power_sample_average_w);
        out.number(item, "power_session_average_w", b.power_session_average_w);
        out.string(item, "power_session_average_source", b.power_session_average_source);
        out.number(item, "power_counter_average_w", b.power_counter_average_w);
        out.number(item, "power_integrated_average_w", b.power_integrated_average_w);
        out.number(item, "power_rolling_average_w", b.power_rolling_average_w);
        out.number(item, "power_p95_w", b.power_p95_w);
        out.count(item, "power_p95_samples", b.power_p95_samples);
        out.count(item, "power_valid_samples", b.power_valid_samples);
        out.number(item, "power_peak_w", b.power_peak_w);
        out.number(item, "power_limit_w", b.power_limit_w);
        out.number(item, "enforced_power_limit_w", b.enforced_power_limit_w);
        out.number(item, "core_temperature_c", b.temperature);
        out.number(item, "hotspot_temperature_c", b.hotspot_c);
        out.number(item, "hotspot_delta_c", b.hotspot_delta_c);
        out.number(item, "memory_temperature_c", b.memory_c);
        out.number(item, "memory_junction_temperature_c", b.memory_junction_c);
        out.number(item, "fan_speed_percent", b.fan_speed_percent);
        out.string(item, "fan_speed_semantics", "intended");
        out.optional_count(item, "fan_count", b.fan_count);
        yyjson_mut_obj_add_sint(out.doc.get(), item, "fan_sampled_unix_ms", b.fan_sampled_unix_ms);
        auto* advanced = out.object(item, "advanced_thermal");
        out.string(advanced, "provider", "aurel");
        yyjson_mut_obj_add_bool(out.doc.get(), advanced, "enabled", b.advanced_thermal.enabled);
        out.string(advanced, "state", b.advanced_thermal.state);
        out.string(advanced, "reason", b.advanced_thermal.reason);
        out.string(advanced, "library", b.advanced_thermal.library_source);
        yyjson_mut_obj_add_bool(out.doc.get(), advanced, "library_available",
                                b.advanced_thermal.library_available);
        yyjson_mut_obj_add_bool(out.doc.get(), advanced, "initialized",
                                b.advanced_thermal.initialized);
        out.string(advanced, "driver_stack", b.advanced_thermal.driver_stack);
        out.string(advanced, "driver_version", b.advanced_thermal.driver_version);
        out.string(advanced, "driver_compatibility", b.advanced_thermal.driver_compatibility);
        out.string(advanced, "qualification", b.advanced_thermal.qualification);
        out.optional_count(advanced, "capability_mask",
            b.advanced_thermal.capability_mask_known
                ? std::optional<std::uint64_t>(b.advanced_thermal.capability_mask) : std::nullopt);
        out.string(advanced, "mapping_source", b.advanced_thermal.mapping_source);
        out.number(advanced, "query_latency_us",
            std::optional<double>(static_cast<double>(b.advanced_thermal.query_latency_us)));
        out.string(advanced, "hotspot_source", b.advanced_thermal.hotspot.source);
        out.string(advanced, "memory_junction_source",
            b.advanced_thermal.memory_junction.source);
        out.string(advanced, "hotspot_qualification",
            b.advanced_thermal.hotspot.qualification);
        out.string(advanced, "memory_junction_qualification",
            b.advanced_thermal.memory_junction.qualification);
        out.number(item, "shutdown_temperature_c", b.shutdown_threshold_c);
        out.number(item, "slowdown_temperature_c", b.slowdown_threshold_c);
        out.number(item, "gpu_max_temperature_c", b.gpu_max_threshold_c);
        out.number(item, "memory_max_temperature_c", b.memory_max_threshold_c);
        out.number(item, "thermal_margin_c", b.thermal_margin_c);
        out.number(item, "thermal_margin_delta_c", b.thermal_margin_c ? b.thermal_margin_c : b.thermal_margin_delta_c);
        out.string(item, "thermal_margin_unit", b.thermal_margin_unit);
        yyjson_mut_obj_add_bool(out.doc.get(), item, "thermal_throttle", b.thermal_throttle);
        yyjson_mut_obj_add_bool(out.doc.get(), item, "power_throttle", b.power_throttle);
        out.optional_count(item, "throttle_reason_bits", b.throttle_reasons);
        out.number(item, "utilization_percent", b.utilization);
        out.number(item, "core_clock_mhz", b.core_mhz);
        out.number(item, "memory_clock_mhz", b.memory_mhz);
        out.number(item, "memory_used_gib", b.used_gib);
        out.number(item, "memory_total_gib", b.total_gib);
        out.number(item, "board_energy_joules", b.joules);
        const std::string resolved_source = !b.energy_source.empty() ? b.energy_source
            : b.joules ? (b.estimated_energy ? "integrated_power" : "hardware_counter") : "";
        out.string(item, "energy_source", resolved_source);
        const bool has_energy_breakdown = b.energy_counter_j || b.energy_integrated_j ||
            b.energy_estimated_j || b.energy_inactive_j || b.energy_active_j;
        const std::optional<double> device_measured_j =
            (b.energy_counter_j && (*b.energy_counter_j > 0.0 || b.energy_source == "hardware_counter"))
            ? b.energy_counter_j : std::nullopt;
        const std::optional<double> device_integrated_j =
            (b.energy_integrated_j && *b.energy_integrated_j > 0.0) ? b.energy_integrated_j : std::nullopt;
        const std::optional<double> device_estimated_j =
            (b.energy_estimated_j && *b.energy_estimated_j > 0.0) ? b.energy_estimated_j : std::nullopt;
        out.number(item, "energy_measured_joules", has_energy_breakdown ? device_measured_j : std::nullopt);
        out.number(item, "energy_integrated_joules", has_energy_breakdown ? device_integrated_j : std::nullopt);
        out.number(item, "energy_estimated_joules", has_energy_breakdown ? device_estimated_j : std::nullopt);
        out.number(item, "energy_active_joules", has_energy_breakdown ? b.energy_active_j : std::nullopt);
        out.number(item, "energy_inactive_joules", has_energy_breakdown ? b.energy_inactive_j : std::nullopt);
        out.number(item, "energy_coverage_pct", b.energy_source.empty() ? std::nullopt
            : std::optional(b.energy_coverage * 100.0));
        out.string(item, "energy_coverage_label",
            coverage_label(!resolved_source.empty() || b.joules.has_value(), b.energy_coverage));
        out.count(item, "energy_unknown_intervals", b.energy_unknown_intervals);
        out.count(item, "energy_counter_discontinuities", b.energy_counter_discontinuities);
        out.count(item, "energy_counter_source_transitions", b.energy_counter_source_transitions);
        out.count(item, "energy_power_source_transitions", b.energy_power_source_transitions);
        out.count(item, "energy_continuity_breaks", b.energy_continuity_breaks);
        out.count(item, "energy_unavailable_observations", b.energy_unavailable_observations);
        out.count(item, "energy_power_samples", b.energy_power_samples);
        out.count(item, "energy_non_monotonic_timestamps", b.energy_non_monotonic_timestamps);
        out.count(item, "energy_repeated_timestamps", b.energy_repeated_timestamps);
        out.string(item, "energy_counter_source", b.energy_counter_source);
        out.string(item, "energy_power_source", b.energy_power_source);
        out.number(item, "energy_active_coverage_pct", has_energy_breakdown
            ? std::optional(b.energy_active_coverage * 100.0) : std::nullopt);
        yyjson_mut_obj_add_sint(out.doc.get(), item, "collection_unix_ms", b.collection_unix_ms);
        yyjson_mut_obj_add_bool(out.doc.get(), item, "mining_active", b.mining_active);
        yyjson_mut_obj_add_bool(out.doc.get(), item, "identity_changed", b.identity_changed);
        yyjson_mut_obj_add_bool(out.doc.get(), item, "reacquired", b.reacquired);
        yyjson_mut_obj_add_bool(out.doc.get(), item, "telemetry_stale", b.telemetry_stale);
        auto* sensor_status = out.object(item, "sensor_status");
        const auto add_sensor = [&](yyjson_mut_val* parent, const char* key,
                                    const console::SensorInfo& info) {
            auto* object = out.object(parent, key);
            out.string(object, "source", info.source);
            out.string(object, "validity", info.validity);
            out.string(object, "qualification", info.qualification);
            out.string(object, "freshness", info.freshness);
            out.number(object, "driver_timestamp_us", static_cast<double>(info.driver_timestamp_us));
            out.number(object, "latency_us", static_cast<double>(info.latency_us));
            out.number(object, "sample_age_ms", static_cast<double>(info.sample_age_ms));
            yyjson_mut_obj_add_bool(out.doc.get(), object, "timestamp_known", info.timestamp_known);
            yyjson_mut_obj_add_bool(out.doc.get(), object, "repeated_cached", info.repeated_cached);
            out.string(object, "reason", info.reason);
            out.optional_int(object, "return_code", info.return_code, info.has_return_code);
            yyjson_mut_obj_add_bool(out.doc.get(), object, "display_only", info.display_only);
        };
        add_sensor(sensor_status, "core_temperature", b.core_sensor);
        add_sensor(sensor_status, "hotspot_temperature", b.hotspot_sensor);
        add_sensor(sensor_status, "memory_temperature", b.memory_sensor);
        add_sensor(sensor_status, "memory_junction_temperature", b.memory_junction_sensor);
        add_sensor(sensor_status, "power", b.power_sensor);
        add_sensor(sensor_status, "power_usage", b.power_usage_sensor);
        add_sensor(sensor_status, "power_instantaneous", b.power_instantaneous_sensor);
        add_sensor(sensor_status, "power_driver_average", b.power_driver_average_sensor);
        add_sensor(sensor_status, "power_integration", b.power_integration_sensor);
        add_sensor(sensor_status, "power_limit", b.power_limit_sensor);
        add_sensor(sensor_status, "energy", b.energy_sensor);
        add_sensor(sensor_status, "throttle_reasons", b.throttle_sensor);
        add_sensor(sensor_status, "thermal_margin", b.thermal_margin_sensor);
        add_sensor(sensor_status, "fan_speed", b.fan_speed_sensor);
        add_sensor(sensor_status, "fan_count", b.fan_count_sensor);
        if (!b.fan_count) {
            yyjson_mut_obj_add_null(out.doc.get(), item, "fans");
        } else {
            auto* fans = yyjson_mut_obj_add_arr(out.doc.get(), item, "fans");
            for (const auto& fan : b.fans) {
                auto* fan_item = yyjson_mut_obj(out.doc.get());
                yyjson_mut_arr_append(fans, fan_item);
                out.count(fan_item, "fan_index", fan.index);
                out.number(fan_item, "speed_percent", fan.speed_percent);
                out.number(fan_item, "speed_rpm", fan.speed_rpm);
                out.number(fan_item, "target_percent", fan.target_percent);
                out.string(fan_item, "control_policy",
                    fan.control_policy ? *fan.control_policy : std::string{});
                out.string(fan_item, "speed_semantics", "intended");
                out.string(fan_item, "validity", fan_validity(fan));
                auto* provenance = out.object(fan_item, "provenance");
                out.string(provenance, "speed_percent", fan.speed_sensor.source);
                out.string(provenance, "speed_rpm", fan.rpm_sensor.source);
                out.string(provenance, "target_percent", fan.target_sensor.source);
                out.string(provenance, "control_policy", fan.policy_sensor.source);
                auto* fan_status = out.object(fan_item, "sensor_status");
                add_sensor(fan_status, "speed_percent", fan.speed_sensor);
                add_sensor(fan_status, "speed_rpm", fan.rpm_sensor);
                add_sensor(fan_status, "target_percent", fan.target_sensor);
                add_sensor(fan_status, "control_policy", fan.policy_sensor);
            }
        }
        out.number(item, "rolling_seconds", device.rolling_seconds);
        out.number(item, "rolling_useful_graphs_per_joule", device.useful_graphs_per_joule);
        out.number(item, "rolling_useful_graphs_per_kwh", device.useful_graphs_per_joule
            ? std::optional(*device.useful_graphs_per_joule * 3600000.0) : std::nullopt);
        const bool single = s.devices.size() == 1;
        const Rates& solver_rate = single ? s.solver : device.solver;
        const Rates& useful_rate = single ? s.useful : device.useful;
        const auto solver_done = single ? std::optional<std::uint64_t>(stats.solver_graphs_completed) : device.solver_completed;
        const auto useful_done = single ? std::optional<std::uint64_t>(stats.useful_graphs_completed) : device.useful_completed;
        auto* device_work = out.object(item, "throughput");
        if (single || solver_done || useful_done || solver_rate.rolling || solver_rate.cumulative ||
            useful_rate.rolling || useful_rate.cumulative) {
            auto* solver = out.object(device_work, "solver");
            out.optional_count(solver, "completed", solver_done);
            out.number(solver, "rolling_graphs_per_second", solver_rate.rolling);
            out.number(solver, "cumulative_graphs_per_second", solver_rate.cumulative);
            auto* useful = out.object(device_work, "useful");
            out.optional_count(useful, "completed", useful_done);
            out.number(useful, "rolling_graphs_per_second", useful_rate.rolling);
            out.number(useful, "cumulative_graphs_per_second", useful_rate.cumulative);
        } else {
            yyjson_mut_obj_add_null(out.doc.get(), device_work, "solver");
            yyjson_mut_obj_add_null(out.doc.get(), device_work, "useful");
        }
        auto* device_counts = out.object(item, "graph_counts");
        const std::optional<std::uint64_t> stale_done =
            solver_done && useful_done && *solver_done >= *useful_done
                ? std::optional<std::uint64_t>(*solver_done - *useful_done) : std::nullopt;
        out.optional_count(device_counts, "completed", solver_done);
        out.optional_count(device_counts, "useful_current_job", useful_done);
        out.optional_count(device_counts, "stale_completed", stale_done);
        out.optional_count(device_counts, "discarded", device.discarded_graphs);
        const bool any_shares = device.shares_known || device.accepted || device.rejected ||
            device.stale || device.candidates || device.verified_solutions ||
            device.submitted || device.pending || device.lost || device.shares_discarded;
        if (any_shares) {
            auto* shares = out.object(item, "shares");
            out.optional_count(shares, "accepted", device.accepted);
            out.optional_count(shares, "rejected", device.rejected);
            out.optional_count(shares, "stale", device.stale);
            out.optional_count(shares, "submitted", device.submitted);
            out.optional_count(shares, "pending", device.pending);
            out.optional_count(shares, "lost", device.lost);
            out.optional_count(shares, "discarded", device.shares_discarded);
            out.optional_count(shares, "candidates", device.candidates);
            out.optional_count(shares, "verified_solutions", device.verified_solutions);
        } else {
            yyjson_mut_obj_add_null(out.doc.get(), item, "shares");
        }
    }
    return out.finish();
}

struct Feed::Impl {
    struct Entry {
        stratum::TelemetrySample counters;
        std::string reason;
    };
    struct Point {
        std::uint64_t elapsed, solver, useful;
        std::optional<double> joules;
        std::optional<double> active_joules;
        bool mining_active = false;
        bool efficiency_usable = false;
        std::uint64_t unknown_intervals = 0;
        std::uint64_t counter_discontinuities = 0;
        std::uint64_t counter_source_transitions = 0;
        std::uint64_t power_source_transitions = 0;
        std::uint64_t continuity_breaks = 0;
        std::uint64_t non_monotonic_timestamps = 0;
        std::uint64_t repeated_timestamps = 0;
        Clock::time_point sample_time;
    };
    struct DeviceState {
        Device identity;
        std::unique_ptr<console::BoardMonitor> monitor;
        std::string pci;
    };
    const unsigned report_interval_ms;
    const bool advanced_thermal;
    Consumer consumer;
    std::mutex mutex;
    std::condition_variable changed;
    std::optional<Entry> pending;
    std::vector<Device> identities;
    std::map<std::string, DeviceProgress> progress;
    std::string guardian_state = "disabled", guardian_reason;
    bool closing = false;
    std::thread thread;

    Impl(unsigned interval, Consumer consume, bool advanced)
        : report_interval_ms(interval), advanced_thermal(advanced),
          consumer(std::move(consume)), thread([this] { run(); }) {}
    ~Impl() {
        {
            std::lock_guard lock(mutex);
            closing = true;
        }
        changed.notify_one();
        thread.join();
    }
    static std::string device_key(const Device& device) {
        if (!device.id.empty()) return device.id;
        if (!device.pci.empty()) return device.pci;
        return device.backend + ":" + device.name;
    }
    static bool same_hardware(const Device& a, const Device& b) {
        return a.name == b.name && a.architecture == b.architecture && a.pci == b.pci &&
            a.layout == b.layout && a.backend == b.backend && a.id == b.id &&
            a.engine == b.engine && a.uuid == b.uuid;
    }
    void run() {
        std::deque<Point> history;
        std::deque<Point> efficiency_history;
        std::vector<DeviceState> states;
        std::vector<Device> current_identities;
        std::uint64_t sequence = 0, next_report = report_interval_ms;
        std::optional<bool> previous_active;
        struct CounterRateState { std::uint64_t value = 0, elapsed_ms = 0; bool have = false; };
        struct DeviceRateState { CounterRateState solver, useful; };
        std::map<std::string, DeviceRateState> device_rates;
        const auto board_interval = std::chrono::milliseconds(
            std::clamp<unsigned>(report_interval_ms, 50u, 1000u));
        constexpr std::int64_t efficiency_skew_tolerance_us = 250'000;
        for (;;) {
            Entry entry;
            std::vector<Device> identities;
            std::map<std::string, DeviceProgress> progress_snapshot;
            std::string guardian_state, guardian_reason;
            {
                std::unique_lock lock(mutex);
                changed.wait(lock, [&] { return closing || pending.has_value(); });
                if (!pending) return;
                entry = std::move(*pending);
                pending.reset();
                identities = this->identities;
                progress_snapshot = this->progress;
                guardian_state = this->guardian_state;
                guardian_reason = this->guardian_reason;
            }
            try {
                std::stable_sort(identities.begin(), identities.end(), [](const Device& a, const Device& b) {
                    return device_key(a) < device_key(b);
                });
                const bool mining_active = entry.reason.empty() &&
                    entry.counters.pool_state == stratum::PoolState::active;
                bool hardware_changed = identities.size() != current_identities.size();
                if (!hardware_changed) {
                    for (std::size_t i = 0; i < identities.size(); ++i)
                        if (!same_hardware(identities[i], current_identities[i])) hardware_changed = true;
                }
                if (hardware_changed) {
                    bool pci_changed = identities.size() != current_identities.size();
                    if (!pci_changed) {
                        for (std::size_t i = 0; i < identities.size(); ++i)
                            if (identities[i].pci != current_identities[i].pci) pci_changed = true;
                    }
                    states.clear();
                    for (const auto& identity : identities) {
                        DeviceState state;
                        state.identity = identity;
                        state.pci = identity.pci;
                        if (!state.pci.empty())
                            state.monitor = std::make_unique<console::BoardMonitor>(
                                state.pci, false, board_interval, advanced_thermal);
                        states.push_back(std::move(state));
                    }
                    device_rates.clear();
                    efficiency_history.clear();
                    previous_active.reset();
                    if (pci_changed)
                        for (auto& point : history) point.joules.reset();
                } else {
                    for (std::size_t i = 0; i < states.size(); ++i)
                        states[i].identity = identities[i];
                }
                current_identities = identities;
                const auto now_unix = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count();
                console::BoardSample primary_board;
                std::vector<console::BoardSample> boards;
                boards.reserve(states.size());
                bool any_identity_changed = false;
                for (auto& state : states) {
                    const bool device_active = mining_active &&
                        (state.identity.state.empty() || state.identity.state == "active" ||
                         state.identity.state == "mining");
                    if (state.monitor) state.monitor->set_active(device_active);
                    auto board = state.monitor ? state.monitor->read() : console::BoardSample{};
                    board.mining_active = device_active;
                    if (board.sampled_at == Clock::time_point{} || Clock::now() - board.sampled_at > 3s) {
                        const auto previous = board;
                        board = {};
                        board.sampled_at = previous.sampled_at;
                        board.gpu_name = previous.gpu_name;
                        board.gpu_uuid = previous.gpu_uuid;
                        board.telemetry_stale = true;
                        board.joules = previous.joules;
                        board.energy_source = previous.energy_source;
                        board.energy_counter_source = previous.energy_counter_source;
                        board.energy_power_source = previous.energy_power_source;
                        board.energy_counter_j = previous.energy_counter_j;
                        board.energy_integrated_j = previous.energy_integrated_j;
                        board.energy_estimated_j = previous.energy_estimated_j;
                        board.energy_inactive_j = previous.energy_inactive_j;
                        board.energy_active_j = previous.energy_active_j;
                        board.energy_coverage = previous.energy_coverage;
                        board.energy_active_coverage = previous.energy_active_coverage;
                        board.energy_unknown_intervals = previous.energy_unknown_intervals;
                        board.energy_counter_discontinuities = previous.energy_counter_discontinuities;
                        board.energy_counter_source_transitions = previous.energy_counter_source_transitions;
                        board.energy_power_source_transitions = previous.energy_power_source_transitions;
                        board.energy_continuity_breaks = previous.energy_continuity_breaks;
                        board.energy_unavailable_observations = previous.energy_unavailable_observations;
                        board.energy_power_samples = previous.energy_power_samples;
                        board.energy_non_monotonic_timestamps = previous.energy_non_monotonic_timestamps;
                        board.energy_repeated_timestamps = previous.energy_repeated_timestamps;
                        board.advanced_thermal = previous.advanced_thermal;
                        board.availability = previous.availability.empty()
                            ? "temporarily_unavailable" : previous.availability;
                    }
                    any_identity_changed = any_identity_changed || board.identity_changed;
                    if (boards.empty()) primary_board = board;
                    boards.push_back(board);
                }
                if (any_identity_changed) {
                    history.clear();
                    efficiency_history.clear();
                    previous_active.reset();
                }
                Snapshot s;
                s.mining = entry.counters;
                s.mining.reason = {};
                s.exit_reason = std::move(entry.reason);
                s.sequence = ++sequence;
                s.sampled_unix_ms = now_unix;
                s.guardian_state = guardian_state;
                s.guardian_reason = guardian_reason;
                const auto elapsed = s.mining.elapsed_ms;
                const auto& stats = s.mining.statistics;
                while (history.size() > 1 && elapsed >= history[1].elapsed + 10000) history.pop_front();
                if (history.size() >= 16) history.pop_front();
                const bool current_active = mining_active && primary_board.mining_active;
                if (!previous_active || *previous_active != current_active) {
                    if (previous_active) efficiency_history.clear();
                    previous_active = current_active;
                }
                Point current;
                current.elapsed = elapsed;
                current.solver = stats.solver_graphs_completed;
                current.useful = stats.useful_graphs_completed;
                current.joules = primary_board.joules;
                current.active_joules = primary_board.energy_active_j;
                current.mining_active = current_active;
                current.efficiency_usable = states.size() == 1 && current_active &&
                    observation_usable_for_efficiency(primary_board);
                current.unknown_intervals = primary_board.energy_unknown_intervals;
                current.counter_discontinuities = primary_board.energy_counter_discontinuities;
                current.counter_source_transitions = primary_board.energy_counter_source_transitions;
                current.power_source_transitions = primary_board.energy_power_source_transitions;
                current.continuity_breaks = primary_board.energy_continuity_breaks;
                current.non_monotonic_timestamps = primary_board.energy_non_monotonic_timestamps;
                current.repeated_timestamps = primary_board.energy_repeated_timestamps;
                current.sample_time = primary_board.sampled_at;
                const auto& earlier = history.empty() ? current : history.front();
                const auto span = elapsed - earlier.elapsed;
                if (span) s.rolling_seconds = static_cast<double>(span) / 1000.0;
                s.solver = rates(current.solver, elapsed, earlier.solver, span);
                s.useful = rates(current.useful, elapsed, earlier.useful, span);
                std::optional<double> efficiency;
                auto quality_changed = [](const Point& a, const Point& b) {
                    return a.unknown_intervals != b.unknown_intervals ||
                        a.counter_discontinuities != b.counter_discontinuities ||
                        a.counter_source_transitions != b.counter_source_transitions ||
                        a.power_source_transitions != b.power_source_transitions ||
                        a.continuity_breaks != b.continuity_breaks ||
                        a.non_monotonic_timestamps != b.non_monotonic_timestamps ||
                        a.repeated_timestamps != b.repeated_timestamps;
                };
                if (!current.efficiency_usable) {
                    efficiency_history.clear();
                } else if (efficiency_history.empty()) {
                    efficiency_history.push_back(current);
                } else {
                    const auto& last = efficiency_history.back();
                    const auto& anchor = efficiency_history.front();
                    bool quality_invalid = quality_changed(last, current) ||
                        quality_changed(anchor, current) ||
                        (current.active_joules && last.active_joules &&
                         *current.active_joules < *last.active_joules);
                    if (quality_invalid) {
                        efficiency_history.clear();
                        efficiency_history.push_back(current);
                    } else {
                        const auto& window_start = efficiency_history.front();
                        bool window_ok = window_start.mining_active && current.mining_active &&
                            window_start.elapsed < current.elapsed &&
                            window_start.active_joules && current.active_joules &&
                            *current.active_joules > *window_start.active_joules &&
                            current.useful > window_start.useful &&
                            current.sample_time > window_start.sample_time;
                        bool boundary_mismatch = false;
                        double value = 0.0;
                        if (window_ok) {
                            const auto sampled_us = std::chrono::duration_cast<std::chrono::microseconds>(
                                current.sample_time - window_start.sample_time).count();
                            const auto elapsed_us = static_cast<std::int64_t>(
                                (current.elapsed - window_start.elapsed) * 1000ULL);
                            boundary_mismatch = std::llabs(sampled_us - elapsed_us) >
                                efficiency_skew_tolerance_us;
                            if (!boundary_mismatch) {
                                value = static_cast<double>(current.useful - window_start.useful) /
                                    (*current.active_joules - *window_start.active_joules);
                                if (!(std::isfinite(value) && value > 0.0)) value = 0.0;
                            }
                        }
                        if (boundary_mismatch) {
                            efficiency_history.clear();
                            efficiency_history.push_back(current);
                        } else {
                            if (value > 0.0) efficiency = value;
                            if (current.elapsed >= last.elapsed + 500)
                                efficiency_history.push_back(current);
                            while (efficiency_history.size() > 1 &&
                                   current.elapsed >= efficiency_history[1].elapsed + 10000)
                                efficiency_history.pop_front();
                            if (efficiency_history.size() >= 16)
                                efficiency_history.pop_front();
                        }
                    }
                }
                for (std::size_t index = 0; index < states.size(); ++index) {
                    DeviceSample sample;
                    sample.identity = states[index].identity;
                    sample.board = boards[index];
                    if (!sample.board.gpu_uuid.empty())
                        sample.identity.uuid = sample.board.gpu_uuid;
                    std::int64_t age_ms = 0;
                    if (sample.board.sampled_at != Clock::time_point{}) {
                        age_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            Clock::now() - sample.board.sampled_at).count();
                        if (age_ms < 0) age_ms = 0;
                    }
                    sample.sampled_unix_ms = now_unix - age_ms;
                    sample.state = sample.board.device_lost ? "quarantined" :
                        (!sample.board.availability.empty() &&
                         sample.board.availability != "available")
                            ? sample.board.availability
                            : (sample.identity.state.empty() ? "active" : sample.identity.state);
                    sample.guardian_state = sample.identity.guardian_state.empty()
                        ? s.guardian_state : sample.identity.guardian_state;
                    sample.guardian_reason = sample.identity.guardian_state.empty()
                        ? s.guardian_reason : sample.identity.guardian_reason;
                    const auto progress_key = device_key(states[index].identity);
                    const auto progress_it = progress_snapshot.find(progress_key);
                    if (states.size() == 1) {
                        sample.solver = s.solver;
                        sample.useful = s.useful;
                        sample.rolling_seconds = s.rolling_seconds;
                        sample.useful_graphs_per_joule = efficiency;
                        sample.solver_completed = stats.solver_graphs_completed;
                        sample.useful_completed = stats.useful_graphs_completed;
                        if (progress_it != progress_snapshot.end()) {
                            const auto& progress = progress_it->second;
                            sample.discarded_graphs = progress.discarded_graphs;
                            if (progress.shares_known) {
                                sample.shares_known = true;
                                sample.candidates = progress.candidates;
                                sample.verified_solutions = progress.verified_solutions;
                                sample.submitted = progress.submitted;
                                sample.pending = progress.pending;
                                sample.accepted = progress.accepted;
                                sample.rejected = progress.rejected;
                                sample.stale = progress.stale;
                                sample.lost = progress.lost;
                                sample.shares_discarded = progress.shares_discarded;
                            }
                        }
                    } else if (progress_it != progress_snapshot.end()) {
                        const auto& progress = progress_it->second;
                        auto& rate_state = device_rates[progress_key];
                        auto update = [&](CounterRateState& state, std::uint64_t current) {
                            Rates rates;
                            if (elapsed)
                                rates.cumulative = static_cast<double>(current) * 1000.0 /
                                    static_cast<double>(elapsed);
                            if (state.have && elapsed > state.elapsed_ms && current >= state.value) {
                                rates.rolling = static_cast<double>(current - state.value) /
                                    (static_cast<double>(elapsed - state.elapsed_ms) / 1000.0);
                            }
                            state.value = current;
                            state.elapsed_ms = elapsed;
                            state.have = true;
                            return rates;
                        };
                        sample.solver = update(rate_state.solver, progress.graphs_completed);
                        sample.useful = update(rate_state.useful, progress.useful_graphs_completed);
                        sample.solver_completed = progress.graphs_completed;
                        sample.useful_completed = progress.useful_graphs_completed;
                        sample.discarded_graphs = progress.discarded_graphs;
                        if (progress.shares_known) {
                            sample.shares_known = true;
                            sample.candidates = progress.candidates;
                            sample.verified_solutions = progress.verified_solutions;
                            sample.submitted = progress.submitted;
                            sample.pending = progress.pending;
                            sample.accepted = progress.accepted;
                            sample.rejected = progress.rejected;
                            sample.stale = progress.stale;
                            sample.lost = progress.lost;
                            sample.shares_discarded = progress.shares_discarded;
                        }
                    }
                    s.devices.push_back(std::move(sample));
                }
                if (history.empty() || elapsed >= history.back().elapsed + 500) history.push_back(current);
                const bool periodic = elapsed >= next_report;
                if (periodic) next_report = elapsed + report_interval_ms;
                consumer(s, periodic || !s.exit_reason.empty());
            } catch (const std::exception&) {
                // A missing telemetry publication must not stop mining.
            }
        }
    }
};
Feed::Feed(unsigned interval, Consumer consume, bool advanced_thermal)
    : impl_(std::make_unique<Impl>(interval, std::move(consume), advanced_thermal)) {}
Feed::~Feed() = default;
void Feed::device(Device device) {
    std::lock_guard lock(impl_->mutex);
    impl_->identities.clear();
    if (!device.name.empty() || !device.pci.empty() || !device.id.empty() || !device.backend.empty())
        impl_->identities.push_back(std::move(device));
}
void Feed::devices(std::vector<Device> devices) {
    std::lock_guard lock(impl_->mutex);
    impl_->identities = std::move(devices);
    impl_->progress.clear();
}
void Feed::update_device(Device device) {
    std::lock_guard lock(impl_->mutex);
    const auto key = Impl::device_key(device);
    for (auto& current : impl_->identities) {
        if (Impl::device_key(current) == key) {
            current = std::move(device);
            return;
        }
    }
}
void Feed::device_progress(std::string_view device_id, DeviceProgress progress) {
    std::lock_guard lock(impl_->mutex);
    impl_->progress[std::string(device_id)] = progress;
}
void Feed::guardian(std::string state, std::string reason) {
    std::lock_guard lock(impl_->mutex);
    impl_->guardian_state = std::move(state);
    impl_->guardian_reason = std::move(reason);
}
void Feed::submit(const stratum::TelemetrySample& sample) {
    {
        std::lock_guard lock(impl_->mutex);
        impl_->pending = Impl::Entry{sample, std::string(sample.reason)};
        impl_->pending->counters.reason = {};
    }
    impl_->changed.notify_one();
}
void write_snapshot(const std::filesystem::path& path, std::string_view json) noexcept {
    if (path.empty() || json.size() > max_snapshot) return;
    try {
        auto temporary = path;
        temporary += ".tmp";
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file.write(json.data(), static_cast<std::streamsize>(json.size()));
        file.close();
        if (!file) return;
#ifdef _WIN32
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) break;
            if (GetLastError() != ERROR_SHARING_VIOLATION) break;
            std::this_thread::sleep_for(5ms);
        }
#else
        std::filesystem::rename(temporary, path);
#endif
    } catch (const std::exception&) {}
}

struct Store::Impl {
    struct VramDeviceStatus {
        std::string device_id, pci, uuid;
        std::string state = "checking", mode = "auto";
        unsigned limit_c = 0;
        std::string sensor, qualification, reason;
    };
    explicit Impl(bool watchdog, bool guardian) {
        state.watchdog_enabled = watchdog;
        active = !watchdog;
        state.guardian_state = guardian ? "armed" : "disabled";
        state.vram_state = guardian ? "checking" : "disabled";
        state.vram_reason = guardian ? "waiting_for_telemetry" : "guardian_disabled";
    }
    const Clock::time_point start = Clock::now();
    mutable std::mutex mutex;
    Runtime state;
    std::map<std::string, VramDeviceStatus> vram_devices;
    std::string last;
    std::string node;
    std::string metadata;
    Totals previous;
    std::optional<AttemptTotals> last_attempt;
    bool active = true;
};
Store::Store(bool watchdog, bool guardian) : impl_(std::make_unique<Impl>(watchdog, guardian)) {}
Store::~Store() = default;
void Store::worker(std::string_view frame) {
    std::lock_guard lock(impl_->mutex);
    if (frame.size() <= max_snapshot) impl_->last = frame;
}
void Store::worker_started(unsigned attempt) {
    std::lock_guard lock(impl_->mutex);
    impl_->state.restarts = attempt;
    impl_->state.state = "starting";
    impl_->last.clear();
    impl_->last_attempt.reset();
    impl_->active = true;
}
void Store::worker_stopped(const std::filesystem::path& worker_file) {
    const auto frame = read_snapshot(worker_file);
    std::lock_guard lock(impl_->mutex);
    if (impl_->active) {
        if (!frame.empty()) impl_->last = frame;
        const auto worker = parse(impl_->last);
        if (worker) {
            impl_->previous.add(yyjson_doc_get_root(worker.get()));
            impl_->last_attempt = attempt_totals(impl_->last);
        } else {
            impl_->last_attempt.reset();
        }
        impl_->active = false;
    }
    if (impl_->state.state != "paused") impl_->state.state = "between_workers";
}
std::optional<AttemptTotals> Store::take_last_attempt() {
    std::lock_guard lock(impl_->mutex);
    auto attempt = std::move(impl_->last_attempt);
    impl_->last_attempt.reset();
    return attempt;
}
void Store::event(std::string_view frame) {
    const auto parsed = parse(frame);
    if (!parsed) return;
    auto* root = yyjson_doc_get_root(parsed.get());
    const auto action = field(root, "action");
    const auto event = field(root, "event");
    std::lock_guard lock(impl_->mutex);
    auto& status = impl_->state;
    if (event == "watchdog" && action == "hang") ++status.hangs;
    if (event == "watchdog" && action == "restart") status.state = "backoff";
    if (event == "watchdog" && action == "solver_recovery") status.state = "recovering";
    if (event == "watchdog" && action == "recovery_failed") status.state = "stopped";
    if (event != "guardian") return;
    if (action == "vram_protection") {
        const auto device_id = std::string(field(root, "device_id"));
        const auto state_text = std::string(field(root, "state"));
        const auto mode_text = std::string(field(root, "mode"));
        const auto sensor_text = std::string(field(root, "sensor"));
        const auto qualification_text = std::string(field(root, "qualification"));
        const auto reason_text = std::string(field(root, "reason"));
        auto* limit = yyjson_obj_get(root, "limit_c");
        const unsigned limit_value = yyjson_is_uint(limit)
            ? static_cast<unsigned>(yyjson_get_uint(limit)) : 0u;
        if (device_id.empty()) {
            status.vram_state = state_text;
            status.vram_mode = mode_text;
            status.vram_sensor = sensor_text;
            status.vram_qualification = qualification_text;
            status.vram_reason = reason_text;
            status.vram_limit_c = limit_value;
            return;
        }
        auto& entry = impl_->vram_devices[device_id];
        entry.device_id = device_id;
        entry.pci = std::string(field(root, "pci"));
        entry.uuid = std::string(field(root, "uuid"));
        entry.state = state_text;
        entry.mode = mode_text;
        entry.limit_c = limit_value;
        entry.sensor = sensor_text;
        entry.qualification = qualification_text;
        entry.reason = reason_text;
        const auto rank = [](std::string_view state) {
            // Lost protection first, then active VRAM cooling (an operator-
            // visible pause), then coverage gaps, then healthy protection.
            if (state == "fault") return 7;
            if (state == "unavailable") return 6;
            if (state == "stale") return 5;
            if (state == "cooling") return 4;
            if (state == "unsupported") return 3;
            if (state == "disabled") return 2;
            if (state == "armed") return 1;
            return 0;
        };
        const Impl::VramDeviceStatus* selected = nullptr;
        int selected_rank = -1;
        for (const auto& [id, value] : impl_->vram_devices) {
            (void)id;
            const int value_rank = rank(value.state);
            if (!selected || value_rank > selected_rank) {
                selected = &value;
                selected_rank = value_rank;
            }
        }
        if (selected) {
            status.vram_state = selected->state;
            status.vram_mode = selected->mode;
            status.vram_limit_c = selected->limit_c;
            status.vram_sensor = selected->sensor;
            status.vram_qualification = selected->qualification;
            status.vram_reason = selected->reason;
        }
        return;
    }
    if (action == "performance_degraded") status.performance_degraded = true;
    if (action == "performance_recovered" || action == "worker_exit") status.performance_degraded = false;
    if (action == "pause" || action == "resume" || action == "stop" || action == "exit") {
        status.guardian_state = action == "pause" ? "paused" : action == "resume" ? "armed" : "stopped";
        status.guardian_reason = field(root, "reason");
        if (action == "pause") status.state = "paused";
        if (action == "stop" || action == "exit") status.state = "stopped";
    }
}
void Store::node(std::string_view frame) {
    std::lock_guard lock(impl_->mutex);
    if (frame.size() <= max_snapshot) impl_->node = frame;
}
void Store::metadata(std::string_view frame) {
    std::lock_guard lock(impl_->mutex);
    if (frame.size() <= max_snapshot) impl_->metadata = frame;
}
void Store::stopped(std::string_view reason) {
    std::lock_guard lock(impl_->mutex);
    impl_->state.state = "stopped";
    impl_->state.reason = reason;
}
std::string Store::response(const std::filesystem::path& worker_file) const {
    Runtime state;
    Totals totals;
    std::string frame, node_frame, metadata_frame;
    bool active;
    std::map<std::string, Store::Impl::VramDeviceStatus> vram_devices;
    const auto latest = read_snapshot(worker_file);
    {
        std::lock_guard lock(impl_->mutex);
        state = impl_->state;
        frame = impl_->last;
        node_frame = impl_->node;
        metadata_frame = impl_->metadata;
        active = impl_->active;
        totals = impl_->previous;
        vram_devices = impl_->vram_devices;
        if (active && !latest.empty()) frame = latest;
    }
    const auto worker = parse(frame);
    auto* worker_root = worker ? yyjson_doc_get_root(worker.get()) : nullptr;
    if (active && worker_root) totals.add(worker_root);
    Json out;
    out.count(out.root, "schema_version", 1);
    auto* session = out.object(out.root, "session");
    out.string(session, "state", worker && state.state == "starting" ? "running" : state.state);
    out.string(session, "exit_reason", state.reason);
    const auto uptime = std::chrono::duration<double>(Clock::now() - impl_->start).count();
    out.number(session, "uptime_seconds", uptime);
    const bool running = active && state.state != "stopped";
    yyjson_mut_obj_add_bool(out.doc.get(), session, "worker_active", running);
    const auto sampled_at = yyjson_get_sint(yyjson_obj_get(worker_root, "sampled_unix_ms"));
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    yyjson_mut_obj_add_bool(out.doc.get(), session, "worker_fresh",
        running && sampled_at > 0 && sampled_at <= now && now - sampled_at <= 3000);
    auto* aggregate = out.object(session, "aggregate");
    out.count(aggregate, "solver_completed_graphs", totals.solver);
    out.count(aggregate, "useful_completed_graphs", totals.useful);
    out.number(aggregate, "solver_graphs_per_second", uptime > 0 ? std::optional(static_cast<double>(totals.solver) / uptime) : std::nullopt);
    out.number(aggregate, "useful_graphs_per_second", uptime > 0 ? std::optional(static_cast<double>(totals.useful) / uptime) : std::nullopt);
    out.count(aggregate, "accepted", totals.accepted);
    out.count(aggregate, "rejected", totals.rejected);
    out.count(aggregate, "stale", totals.stale);
    out.count(aggregate, "lost", totals.lost);
    out.count(aggregate, "submissions", totals.submissions);
    const auto covered = totals.have_covered ? std::optional(totals.energy_covered) : std::nullopt;
    out.number(aggregate, "energy_joules", totals.energy_complete ? totals.energy_joules : std::nullopt);
    out.number(aggregate, "board_energy_joules", covered);
    out.number(aggregate, "energy_measured_joules", totals.have_measured ? std::optional(totals.energy_measured) : std::nullopt);
    out.number(aggregate, "energy_estimated_joules", totals.have_estimated ? std::optional(totals.energy_estimated) : std::nullopt);
    out.number(aggregate, "energy_integrated_joules", totals.have_integrated ? std::optional(totals.energy_integrated) : std::nullopt);
    out.number(aggregate, "energy_active_joules",
        totals.have_active && totals.active_complete ? std::optional(totals.energy_active) : std::nullopt);
    out.number(aggregate, "energy_inactive_joules",
        totals.have_inactive && totals.inactive_complete ? std::optional(totals.energy_inactive) : std::nullopt);
    out.count(aggregate, "energy_unknown_intervals", totals.energy_unknown_intervals);
    out.count(aggregate, "energy_counter_source_transitions", totals.energy_counter_source_transitions);
    out.count(aggregate, "energy_power_source_transitions", totals.energy_power_source_transitions);
    out.count(aggregate, "energy_continuity_breaks", totals.energy_continuity_breaks);
    out.count(aggregate, "energy_attempts", totals.energy_attempts);
    out.count(aggregate, "missing_energy_attempts", totals.missing_energy_attempts);
    out.string(aggregate, "energy_source",
        (totals.have_measured && totals.have_estimated) ? "mixed" :
        totals.have_estimated ? "estimated" :
        totals.have_measured ? "measured" : totals.have_covered ? "unknown" : "");
    out.string(aggregate, "energy_coverage",
        totals.energy_attempts == 0 ? "unavailable" :
        totals.energy_complete ? "complete" : covered ? "partial" : "unavailable");
    yyjson_mut_obj_add_bool(out.doc.get(), aggregate, "energy_complete", totals.energy_complete);
    std::optional<double> average_power;
    std::string average_power_source;
    yyjson_val* worker_boards = yyjson_is_obj(worker_root) ? yyjson_obj_get(worker_root, "boards") : nullptr;
    auto optional_board_number = [&](const char* key) -> std::optional<double> {
        auto* value = yyjson_obj_get(worker_boards, key);
        if (!yyjson_is_num(value)) return {};
        const double number = yyjson_get_num(value);
        if (!std::isfinite(number) || number < 0.0) return {};
        return number;
    };
    if (totals.energy_complete && totals.energy_joules && totals.elapsed_ms > 0 &&
        *totals.energy_joules >= 0.0 && std::isfinite(*totals.energy_joules)) {
        average_power = *totals.energy_joules / (static_cast<double>(totals.elapsed_ms) / 1000.0);
        average_power_source = "complete_session_energy";
    } else if (const auto session_average = optional_board_number("power_session_average_w")) {
        average_power = session_average;
        const auto source = field(worker_boards, "power_session_average_source");
        average_power_source = source.empty() ? std::string("sampled_power_partial_coverage")
                                              : std::string(source);
    } else if (const auto sampled_average = optional_board_number("power_average_w")) {
        average_power = sampled_average;
        average_power_source = "sampled_power_partial_coverage";
    }
    out.number(aggregate, "energy_average_power_w", average_power);
    out.string(aggregate, "energy_average_power_source", average_power_source);
    out.number(aggregate, "energy_daily_projection_kwh",
        average_power ? std::optional(telemetry::daily_kwh_from_average_watts(*average_power)) : std::nullopt);
    std::optional<double> session_g_per_j;
    if (totals.energy_complete && totals.energy_joules && *totals.energy_joules > 0.0 && totals.useful > 0) {
        const double value = static_cast<double>(totals.useful) / *totals.energy_joules;
        if (std::isfinite(value) && value > 0.0) session_g_per_j = value;
    }
    out.number(aggregate, "session_graphs_per_joule", session_g_per_j);
    out.number(aggregate, "session_joules_per_graph",
        session_g_per_j ? std::optional(1.0 / *session_g_per_j) : std::nullopt);
    out.number(aggregate, "session_graphs_per_kj",
        session_g_per_j ? std::optional(*session_g_per_j * 1000.0) : std::nullopt);
    out.number(aggregate, "session_graphs_per_kwh",
        session_g_per_j ? std::optional(*session_g_per_j * 3600000.0) : std::nullopt);
    out.string(aggregate, "session_efficiency_scope", "complete_session");
    auto* watchdog = out.object(out.root, "watchdog");
    yyjson_mut_obj_add_bool(out.doc.get(), watchdog, "enabled", state.watchdog_enabled);
    out.count(watchdog, "restarts", state.restarts);
    out.count(watchdog, "hangs", state.hangs);
    auto* guardian = out.object(out.root, "guardian");
    out.string(guardian, "state", state.guardian_state);
    out.string(guardian, "reason", state.guardian_reason);
    yyjson_mut_obj_add_bool(out.doc.get(), guardian, "performance_degraded", state.performance_degraded);
    auto* vram = out.object(guardian, "vram_protection");
    out.string(vram, "state", state.vram_state);
    out.string(vram, "mode", state.vram_mode);
    out.count(vram, "limit_c", state.vram_limit_c);
    out.string(vram, "sensor", state.vram_sensor);
    out.string(vram, "qualification", state.vram_qualification);
    out.string(vram, "reason", state.vram_reason);
    if (!vram_devices.empty()) {
        auto* devices = yyjson_mut_obj_add_arr(out.doc.get(), vram, "devices");
        for (const auto& [id, value] : vram_devices) {
            (void)id;
            auto* entry = yyjson_mut_obj(out.doc.get());
            yyjson_mut_arr_append(devices, entry);
            out.string(entry, "device_id", value.device_id);
            out.string(entry, "pci", value.pci);
            out.string(entry, "uuid", value.uuid);
            out.string(entry, "state", value.state);
            out.string(entry, "mode", value.mode);
            out.count(entry, "limit_c", value.limit_c);
            out.string(entry, "sensor", value.sensor);
            out.string(entry, "qualification", value.qualification);
            out.string(entry, "reason", value.reason);
        }
    }
    if (yyjson_is_obj(worker_root))
        yyjson_mut_obj_add_val(out.doc.get(), out.root, "worker", yyjson_val_mut_copy(out.doc.get(), worker_root));
    else yyjson_mut_obj_add_null(out.doc.get(), out.root, "worker");
    const auto node_doc = parse(node_frame);
    auto* node_root = node_doc ? yyjson_doc_get_root(node_doc.get()) : nullptr;
    if (node_root && yyjson_is_obj(node_root))
        yyjson_mut_obj_add_val(out.doc.get(), out.root, "node", yyjson_val_mut_copy(out.doc.get(), node_root));
    else yyjson_mut_obj_add_null(out.doc.get(), out.root, "node");
    const auto metadata_doc = parse(metadata_frame);
    auto* metadata_root = metadata_doc ? yyjson_doc_get_root(metadata_doc.get()) : nullptr;
    if (metadata_root && yyjson_is_obj(metadata_root))
        yyjson_mut_obj_add_val(out.doc.get(), out.root, "miner", yyjson_val_mut_copy(out.doc.get(), metadata_root));
    else yyjson_mut_obj_add_null(out.doc.get(), out.root, "miner");
    auto* integrations = out.object(out.root, "integrations");
    auto* pool_integration = out.object(integrations, "pool");
    out.string(pool_integration, "source", "miner_pool_connection");
    out.string(pool_integration, "identity", "unavailable");
    out.string(pool_integration, "connected_workers", "unavailable");
    out.string(pool_integration, "pool_wide_performance", "unavailable");
    out.string(pool_integration, "read_only_status_api", "unavailable");
    const auto pool_connected = yyjson_is_obj(worker_root) &&
        std::string_view(field(yyjson_obj_get(worker_root, "pool"), "state")) == "active";
    yyjson_mut_obj_add_bool(out.doc.get(), pool_integration, "connected", pool_connected);
    out.string(pool_integration, "note",
        "MicroPool exposes no read-only status API; only miner-observed connectivity and latency are available");
    auto* blocks = out.object(integrations, "block_semantics");
    out.string(blocks, "locally_discovered_proofs", "worker.shares.verified_solutions");
    out.string(blocks, "pool_accepted_shares", "worker.shares.accepted");
    out.string(blocks, "block_candidates", "unavailable");
    out.string(blocks, "node_accepted_blocks", "node.blocks.observed");
    out.string(blocks, "confirmations", "node.blocks.observed[].confirmations");
    out.string(blocks, "note",
        "An ordinary accepted share is never promoted to a block candidate or node-accepted block");
    return out.finish();
}
} // namespace tst::observatory
