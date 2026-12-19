// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "stats_store.hpp"
#include "yyjson.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <set>
#include <sstream>
#include <thread>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace tst::stats {
namespace {
constexpr std::size_t max_stats_bytes = 4 * 1024 * 1024;
using Parsed = std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)>;

std::uint64_t uint_or(yyjson_val* object, const char* key, std::uint64_t fallback = 0) {
    auto* value = yyjson_obj_get(object, key);
    return yyjson_is_uint(value) ? yyjson_get_uint(value) : fallback;
}
std::int64_t sint_or(yyjson_val* object, const char* key) {
    auto* value = yyjson_obj_get(object, key);
    if (yyjson_is_sint(value)) return yyjson_get_sint(value);
    if (yyjson_is_uint(value)) return static_cast<std::int64_t>(yyjson_get_uint(value));
    return 0;
}
std::string string_or(yyjson_val* object, const char* key) {
    auto* value = yyjson_obj_get(object, key);
    if (!yyjson_is_str(value)) return {};
    return {yyjson_get_str(value), yyjson_get_len(value)};
}
bool bool_or(yyjson_val* object, const char* key) {
    auto* value = yyjson_obj_get(object, key);
    return yyjson_is_bool(value) && yyjson_get_bool(value);
}
std::optional<double> optional_number(yyjson_val* object, const char* key, bool& complete) {
    auto* value = yyjson_obj_get(object, key);
    if (yyjson_is_num(value) && std::isfinite(yyjson_get_num(value)) && yyjson_get_num(value) >= 0) {
        complete = true;
        return yyjson_get_num(value);
    }
    complete = false;
    return {};
}

std::optional<double> covered_number(yyjson_val* object, const char* key) {
    auto* value = yyjson_obj_get(object, key);
    if (yyjson_is_num(value) && std::isfinite(yyjson_get_num(value)) && yyjson_get_num(value) >= 0)
        return yyjson_get_num(value);
    return {};
}
std::string normalize_energy_source(std::string_view source) {
    if (source == "hardware_counter") return "measured";
    if (source == "integrated_power") return "estimated";
    return std::string(source);
}
std::string merge_energy_source(std::string_view a, std::string_view b) {
    if (a.empty()) return std::string(b);
    if (b.empty()) return std::string(a);
    if (a == b) return std::string(a);
    return "mixed";
}
std::string energy_coverage(bool complete, const std::optional<double>& covered) {
    if (complete) return "complete";
    return covered ? "partial" : "unavailable";
}

void write_optional_number(yyjson_mut_doc*, yyjson_mut_val*, const char*, std::optional<double>);

SessionRecord parse_record(yyjson_val* object) {
    SessionRecord record;
    record.id = string_or(object, "id");
    record.started_unix_ms = sint_or(object, "started_unix_ms");
    record.ended_unix_ms = sint_or(object, "ended_unix_ms");
    record.reason = string_or(object, "reason");
    record.attempts = uint_or(object, "attempts");
    record.graphs_completed = uint_or(object, "graphs_completed");
    record.solver_completed = uint_or(object, "solver_completed");
    record.accepted = uint_or(object, "accepted");
    record.rejected = uint_or(object, "rejected");
    record.stale = uint_or(object, "stale");
    record.lost = uint_or(object, "lost");
    record.submissions = uint_or(object, "submissions");
    record.mining_uptime_ms = uint_or(object, "mining_uptime_ms");
    record.energy_joules = optional_number(object, "energy_joules", record.energy_complete);
    record.energy_covered_joules = covered_number(object, "energy_covered_joules");
    record.energy_measured_joules = covered_number(object, "energy_measured_joules");
    record.energy_estimated_joules = covered_number(object, "energy_estimated_joules");
    if (!record.energy_covered_joules) {
        double covered = 0;
        bool any = false;
        if (record.energy_measured_joules) { covered += *record.energy_measured_joules; any = true; }
        if (record.energy_estimated_joules) { covered += *record.energy_estimated_joules; any = true; }
        if (any) record.energy_covered_joules = covered;
        else if (record.energy_joules) record.energy_covered_joules = record.energy_joules;
    }
    record.energy_source = string_or(object, "energy_source");
    if (record.energy_source.empty()) {
        if (record.energy_measured_joules && record.energy_estimated_joules) record.energy_source = "mixed";
        else if (record.energy_estimated_joules) record.energy_source = "estimated";
        else if (record.energy_measured_joules) record.energy_source = "measured";
        else if (record.energy_joules) record.energy_source = "unknown";
    }
    record.energy_missing_attempts = uint_or(object, "energy_missing_attempts");
    return record;
}

void write_record(yyjson_mut_doc* doc, yyjson_mut_val* object, const SessionRecord& r) {
    yyjson_mut_obj_add_strcpy(doc, object, "id", r.id.c_str());
    yyjson_mut_obj_add_sint(doc, object, "started_unix_ms", r.started_unix_ms);
    yyjson_mut_obj_add_sint(doc, object, "ended_unix_ms", r.ended_unix_ms);
    yyjson_mut_obj_add_strcpy(doc, object, "reason", r.reason.c_str());
    yyjson_mut_obj_add_uint(doc, object, "attempts", r.attempts);
    yyjson_mut_obj_add_uint(doc, object, "graphs_completed", r.graphs_completed);
    yyjson_mut_obj_add_uint(doc, object, "solver_completed", r.solver_completed);
    yyjson_mut_obj_add_uint(doc, object, "accepted", r.accepted);
    yyjson_mut_obj_add_uint(doc, object, "rejected", r.rejected);
    yyjson_mut_obj_add_uint(doc, object, "stale", r.stale);
    yyjson_mut_obj_add_uint(doc, object, "lost", r.lost);
    yyjson_mut_obj_add_uint(doc, object, "submissions", r.submissions);
    yyjson_mut_obj_add_uint(doc, object, "mining_uptime_ms", r.mining_uptime_ms);
    if (r.energy_complete && r.energy_joules)
        yyjson_mut_obj_add_real(doc, object, "energy_joules", *r.energy_joules);
    else
        yyjson_mut_obj_add_null(doc, object, "energy_joules");
    write_optional_number(doc, object, "energy_covered_joules", r.energy_covered_joules);
    write_optional_number(doc, object, "energy_measured_joules", r.energy_measured_joules);
    write_optional_number(doc, object, "energy_estimated_joules", r.energy_estimated_joules);
    if (!r.energy_source.empty())
        yyjson_mut_obj_add_strcpy(doc, object, "energy_source", r.energy_source.c_str());
    else
        yyjson_mut_obj_add_null(doc, object, "energy_source");
    yyjson_mut_obj_add_strcpy(doc, object, "energy_coverage",
        energy_coverage(r.energy_complete, r.energy_covered_joules).c_str());
    yyjson_mut_obj_add_uint(doc, object, "energy_missing_attempts", r.energy_missing_attempts);
}

bool atomic_write(const std::filesystem::path& path, std::string_view data, std::string& error) {
    try {
        if (path.empty()) { error = "empty statistics path"; return false; }
        if (!path.parent_path().empty()) {
            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(), ec);
            if (ec) { error = "cannot create statistics directory"; return false; }
        }
        auto temporary = path;
        temporary += ".tmp";
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file.write(data.data(), static_cast<std::streamsize>(data.size()));
        file.flush();
        file.close();
        if (!file) { error = "cannot write statistics temporary file"; return false; }
#ifdef _WIN32
        if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
            error = "cannot replace statistics file";
            return false;
        }
#else
        std::error_code ec;
        std::filesystem::rename(temporary, path, ec);
        if (ec) {
            std::filesystem::remove(temporary, ec);
            error = "cannot replace statistics file";
            return false;
        }
#endif
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

std::optional<double> optional_number_field(yyjson_val* object, const char* key) {
    auto* value = yyjson_obj_get(object, key);
    if (!yyjson_is_num(value)) return {};
    const auto number = yyjson_get_num(value);
    if (!std::isfinite(number) || number < 0) return {};
    return number;
}
std::optional<std::uint64_t> optional_uint_field(yyjson_val* object, const char* key) {
    auto* value = yyjson_obj_get(object, key);
    if (yyjson_is_uint(value)) return yyjson_get_uint(value);
    if (yyjson_is_sint(value) && yyjson_get_sint(value) >= 0)
        return static_cast<std::uint64_t>(yyjson_get_sint(value));
    return {};
}
std::optional<std::string> optional_string_field(yyjson_val* object, const char* key) {
    auto* value = yyjson_obj_get(object, key);
    if (!yyjson_is_str(value)) return {};
    return std::string(yyjson_get_str(value), yyjson_get_len(value));
}
std::optional<bool> optional_bool_field(yyjson_val* object, const char* key) {
    auto* value = yyjson_obj_get(object, key);
    if (!yyjson_is_bool(value)) return {};
    return yyjson_get_bool(value);
}
std::optional<double> average_optional(std::optional<double> a, std::optional<double> b) {
    if (!a || !b) return {};
    return (*a + *b) / 2.0;
}
std::optional<double> sum_optional(std::optional<double> a, std::optional<double> b) {
    if (!a || !b) return {};
    return *a + *b;
}

HistorySample parse_sample(yyjson_val* object) {
    HistorySample sample;
    if (!yyjson_is_obj(object)) return sample;
    sample.t_unix_ms = sint_or(object, "t_unix_ms");
    sample.session_id = string_or(object, "session_id");
    sample.sample_count = std::max<std::uint64_t>(1, uint_or(object, "sample_count", 1));
    sample.downsampled = bool_or(object, "downsampled");
    sample.telemetry_available = true;
    sample.uptime_ms = optional_uint_field(object, "uptime_ms");
    sample.useful_gps = optional_number_field(object, "useful_gps");
    sample.solver_gps = optional_number_field(object, "solver_gps");
    sample.rolling_seconds = optional_number_field(object, "rolling_seconds");
    sample.accepted = optional_uint_field(object, "accepted");
    sample.rejected = optional_uint_field(object, "rejected");
    sample.stale = optional_uint_field(object, "stale");
    sample.lost = optional_uint_field(object, "lost");
    sample.submissions = optional_uint_field(object, "submissions");
    sample.power_watts = optional_number_field(object, "power_watts");
    sample.core_temperature_c = optional_number_field(object, "core_temperature_c");
    sample.hotspot_temperature_c = optional_number_field(object, "hotspot_temperature_c");
    sample.memory_temperature_c = optional_number_field(object, "memory_temperature_c");
    sample.efficiency_g_per_joule = optional_number_field(object, "efficiency_g_per_joule");
    sample.share_latency_ms = optional_number_field(object, "share_latency_ms");
    sample.energy_joules = optional_number_field(object, "energy_joules");
    sample.energy_delta_joules = optional_number_field(object, "energy_delta_joules");
    sample.energy_source = string_or(object, "energy_source");
    sample.energy_complete = bool_or(object, "energy_complete");
    sample.pool_state = optional_string_field(object, "pool_state");
    sample.worker_active = bool_or(object, "worker_active");
    sample.worker_fresh = bool_or(object, "worker_fresh");
    if (auto* devices = yyjson_obj_get(object, "devices"); yyjson_is_arr(devices)) {
        std::size_t index, max;
        yyjson_val* item;
        yyjson_arr_foreach(devices, index, max, item) {
            if (sample.devices.size() >= 32 || !yyjson_is_obj(item)) continue;
            HistoryDevice device;
            device.id = string_or(item, "id");
            device.name = string_or(item, "name");
            device.state = string_or(item, "state");
            device.useful_gps = optional_number_field(item, "useful_gps");
            device.power_watts = optional_number_field(item, "power_watts");
            device.core_temperature_c = optional_number_field(item, "core_temperature_c");
            device.hotspot_temperature_c = optional_number_field(item, "hotspot_temperature_c");
            device.memory_temperature_c = optional_number_field(item, "memory_temperature_c");
            device.efficiency_g_per_joule = optional_number_field(item, "efficiency_g_per_joule");
            device.accepted = optional_uint_field(item, "accepted");
            device.rejected = optional_uint_field(item, "rejected");
            device.stale = optional_uint_field(item, "stale");
            device.fresh = optional_bool_field(item, "fresh");
            sample.devices.push_back(std::move(device));
        }
    }
    return sample;
}

void write_optional_number(yyjson_mut_doc* doc, yyjson_mut_val* object, const char* key,
                           std::optional<double> value) {
    if (value && std::isfinite(*value)) yyjson_mut_obj_add_real(doc, object, key, *value);
    else yyjson_mut_obj_add_null(doc, object, key);
}
void write_optional_uint(yyjson_mut_doc* doc, yyjson_mut_val* object, const char* key,
                         std::optional<std::uint64_t> value) {
    if (value) yyjson_mut_obj_add_uint(doc, object, key, *value);
    else yyjson_mut_obj_add_null(doc, object, key);
}
void write_optional_string(yyjson_mut_doc* doc, yyjson_mut_val* object, const char* key,
                           const std::optional<std::string>& value) {
    if (value && !value->empty())
        yyjson_mut_obj_add_strncpy(doc, object, key, value->data(), value->size());
    else yyjson_mut_obj_add_null(doc, object, key);
}
void write_history_device(yyjson_mut_doc* doc, yyjson_mut_val* object, const HistoryDevice& d) {
    yyjson_mut_obj_add_strcpy(doc, object, "id", d.id.c_str());
    if (!d.name.empty()) yyjson_mut_obj_add_strcpy(doc, object, "name", d.name.c_str());
    else yyjson_mut_obj_add_null(doc, object, "name");
    if (!d.state.empty()) yyjson_mut_obj_add_strcpy(doc, object, "state", d.state.c_str());
    else yyjson_mut_obj_add_null(doc, object, "state");
    write_optional_number(doc, object, "useful_gps", d.useful_gps);
    write_optional_number(doc, object, "power_watts", d.power_watts);
    write_optional_number(doc, object, "core_temperature_c", d.core_temperature_c);
    write_optional_number(doc, object, "hotspot_temperature_c", d.hotspot_temperature_c);
    write_optional_number(doc, object, "memory_temperature_c", d.memory_temperature_c);
    write_optional_number(doc, object, "efficiency_g_per_joule", d.efficiency_g_per_joule);
    write_optional_uint(doc, object, "accepted", d.accepted);
    write_optional_uint(doc, object, "rejected", d.rejected);
    write_optional_uint(doc, object, "stale", d.stale);
    if (d.fresh) yyjson_mut_obj_add_bool(doc, object, "fresh", *d.fresh);
    else yyjson_mut_obj_add_null(doc, object, "fresh");
}
void write_history_sample(yyjson_mut_doc* doc, yyjson_mut_val* object, const HistorySample& sample) {
    yyjson_mut_obj_add_sint(doc, object, "t_unix_ms", sample.t_unix_ms);
    yyjson_mut_obj_add_strcpy(doc, object, "session_id", sample.session_id.c_str());
    yyjson_mut_obj_add_uint(doc, object, "sample_count", sample.sample_count);
    yyjson_mut_obj_add_bool(doc, object, "downsampled", sample.downsampled);
    write_optional_uint(doc, object, "uptime_ms", sample.uptime_ms);
    write_optional_number(doc, object, "useful_gps", sample.useful_gps);
    write_optional_number(doc, object, "solver_gps", sample.solver_gps);
    write_optional_number(doc, object, "rolling_seconds", sample.rolling_seconds);
    write_optional_uint(doc, object, "accepted", sample.accepted);
    write_optional_uint(doc, object, "rejected", sample.rejected);
    write_optional_uint(doc, object, "stale", sample.stale);
    write_optional_uint(doc, object, "lost", sample.lost);
    write_optional_uint(doc, object, "submissions", sample.submissions);
    write_optional_number(doc, object, "power_watts", sample.power_watts);
    write_optional_number(doc, object, "core_temperature_c", sample.core_temperature_c);
    write_optional_number(doc, object, "hotspot_temperature_c", sample.hotspot_temperature_c);
    write_optional_number(doc, object, "memory_temperature_c", sample.memory_temperature_c);
    write_optional_number(doc, object, "efficiency_g_per_joule", sample.efficiency_g_per_joule);
    write_optional_number(doc, object, "share_latency_ms", sample.share_latency_ms);
    write_optional_number(doc, object, "energy_joules", sample.energy_joules);
    write_optional_number(doc, object, "energy_delta_joules", sample.energy_delta_joules);
    if (!sample.energy_source.empty())
        yyjson_mut_obj_add_strcpy(doc, object, "energy_source", sample.energy_source.c_str());
    else yyjson_mut_obj_add_null(doc, object, "energy_source");
    yyjson_mut_obj_add_bool(doc, object, "energy_complete", sample.energy_complete);
    write_optional_string(doc, object, "pool_state", sample.pool_state);
    yyjson_mut_obj_add_bool(doc, object, "worker_active", sample.worker_active);
    yyjson_mut_obj_add_bool(doc, object, "worker_fresh", sample.worker_fresh);
    auto* devices = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, object, "devices", devices);
    for (const auto& device : sample.devices) {
        auto* item = yyjson_mut_obj(doc);
        yyjson_mut_arr_append(devices, item);
        write_history_device(doc, item, device);
    }
}
yyjson_mut_val* build_history_object(yyjson_mut_doc* doc,
                                     const std::vector<HistorySample>& samples,
                                     unsigned interval_ms, std::uint64_t retention_ms,
                                     std::size_t max_samples, bool enabled,
                                     bool downsampled, std::optional<double> rate,
                                     const std::string& currency) {
    auto* history = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_uint(doc, history, "schema_version", history_schema_version);
    yyjson_mut_obj_add_bool(doc, history, "enabled", enabled);
    yyjson_mut_obj_add_uint(doc, history, "sample_interval_ms", interval_ms);
    yyjson_mut_obj_add_uint(doc, history, "retention_ms", retention_ms);
    yyjson_mut_obj_add_uint(doc, history, "max_samples", max_samples);
    yyjson_mut_obj_add_bool(doc, history, "downsampled", downsampled);
    std::uint64_t missing_energy = 0, missing_power = 0, missing_temp = 0;
    std::uint64_t missing_efficiency = 0, missing_rate = 0, gaps = 0, covered_samples = 0;
    std::uint64_t incomplete_energy_samples = 0;
    std::optional<std::int64_t> first_t, last_t;
    std::set<std::string> sessions;
    bool energy_all = !samples.empty();
    double energy_sum = 0, measured_sum = 0, estimated_sum = 0, unattributed_sum = 0;
    bool have_measured = false, have_estimated = false, have_unattributed = false;
    std::string energy_source;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto& sample = samples[i];
        if (!first_t) first_t = sample.t_unix_ms;
        last_t = sample.t_unix_ms;
        if (!sample.session_id.empty()) sessions.insert(sample.session_id);
        if (!sample.energy_complete) { energy_all = false; ++incomplete_energy_samples; }
        if (!sample.energy_delta_joules) {
            ++missing_energy;
            energy_all = false;
        } else {
            ++covered_samples;
            const auto delta = *sample.energy_delta_joules;
            energy_sum += delta;
            const auto source = normalize_energy_source(sample.energy_source);
            energy_source = merge_energy_source(energy_source, source.empty() ? "unknown" : source);
            if (source == "measured") { measured_sum += delta; have_measured = true; }
            else if (source == "estimated") { estimated_sum += delta; have_estimated = true; }
            else { unattributed_sum += delta; have_unattributed = true; }
        }
        if (!sample.power_watts) ++missing_power;
        if (!sample.core_temperature_c && !sample.hotspot_temperature_c && !sample.memory_temperature_c)
            ++missing_temp;
        if (!sample.efficiency_g_per_joule) ++missing_efficiency;
        if (!sample.useful_gps && !sample.solver_gps) ++missing_rate;
        if (i > 0 && interval_ms > 0) {
            const auto delta = sample.t_unix_ms - samples[i - 1].t_unix_ms;
            if (delta > static_cast<std::int64_t>(interval_ms) * 3) ++gaps;
        }
    }
    auto* coverage = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_val(doc, history, "coverage", coverage);
    yyjson_mut_obj_add_uint(doc, coverage, "samples", samples.size());
    if (first_t) yyjson_mut_obj_add_sint(doc, coverage, "first_unix_ms", *first_t);
    else yyjson_mut_obj_add_null(doc, coverage, "first_unix_ms");
    if (last_t) yyjson_mut_obj_add_sint(doc, coverage, "last_unix_ms", *last_t);
    else yyjson_mut_obj_add_null(doc, coverage, "last_unix_ms");
    yyjson_mut_obj_add_bool(doc, coverage, "downsampled", downsampled);
    yyjson_mut_obj_add_uint(doc, coverage, "missing_energy_samples", missing_energy);
    yyjson_mut_obj_add_uint(doc, coverage, "incomplete_energy_samples", incomplete_energy_samples);
    yyjson_mut_obj_add_uint(doc, coverage, "missing_power_samples", missing_power);
    yyjson_mut_obj_add_uint(doc, coverage, "missing_temperature_samples", missing_temp);
    yyjson_mut_obj_add_uint(doc, coverage, "missing_efficiency_samples", missing_efficiency);
    yyjson_mut_obj_add_uint(doc, coverage, "missing_rate_samples", missing_rate);
    yyjson_mut_obj_add_uint(doc, coverage, "gap_count", gaps);
    auto* session_list = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, coverage, "sessions", session_list);
    for (const auto& id : sessions)
        yyjson_mut_arr_append(session_list, yyjson_mut_strncpy(doc, id.data(), id.size()));
    auto* electricity = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_val(doc, history, "electricity", electricity);
    yyjson_mut_obj_add_bool(doc, electricity, "rate_configured", rate.has_value());
    write_optional_number(doc, electricity, "rate_per_kwh", rate);
    yyjson_mut_obj_add_strcpy(doc, electricity, "currency", currency.c_str());
    const bool energy_complete = energy_all && !samples.empty();
    const bool have_covered = covered_samples > 0;
    const auto coverage_state = energy_coverage(energy_complete, have_covered ? std::optional(energy_sum) : std::nullopt);
    const auto covered_kwh = energy_sum / 3600000.0;
    if (energy_complete) {
        yyjson_mut_obj_add_real(doc, electricity, "energy_joules", energy_sum);
        yyjson_mut_obj_add_real(doc, electricity, "energy_kwh", covered_kwh);
    } else {
        yyjson_mut_obj_add_null(doc, electricity, "energy_joules");
        yyjson_mut_obj_add_null(doc, electricity, "energy_kwh");
    }
    yyjson_mut_obj_add_bool(doc, electricity, "energy_complete", energy_complete);
    yyjson_mut_obj_add_strcpy(doc, electricity, "energy_coverage", coverage_state.c_str());
    yyjson_mut_obj_add_strcpy(doc, electricity, "energy_source",
        energy_source.empty() ? "unavailable" : energy_source.c_str());
    if (have_covered) {
        yyjson_mut_obj_add_real(doc, electricity, "board_energy_joules", energy_sum);
        yyjson_mut_obj_add_real(doc, electricity, "board_energy_kwh", covered_kwh);
    } else {
        yyjson_mut_obj_add_null(doc, electricity, "board_energy_joules");
        yyjson_mut_obj_add_null(doc, electricity, "board_energy_kwh");
    }
    write_optional_number(doc, electricity, "energy_measured_joules", have_measured ? std::optional(measured_sum) : std::nullopt);
    write_optional_number(doc, electricity, "energy_estimated_joules", have_estimated ? std::optional(estimated_sum) : std::nullopt);
    write_optional_number(doc, electricity, "energy_unattributed_joules", have_unattributed ? std::optional(unattributed_sum) : std::nullopt);
    yyjson_mut_obj_add_uint(doc, electricity, "covered_samples", covered_samples);
    yyjson_mut_obj_add_uint(doc, electricity, "total_samples", samples.size());
    yyjson_mut_obj_add_strcpy(doc, electricity, "cost_coverage", coverage_state.c_str());
    yyjson_mut_obj_add_bool(doc, electricity, "cost_is_estimate", true);
    yyjson_mut_obj_add_null(doc, electricity, "system_energy_joules");
    yyjson_mut_obj_add_strcpy(doc, electricity, "note",
        "Board energy only; total system electricity is not measured. Partial cost covers retained valid samples.");
    if (have_covered && rate) yyjson_mut_obj_add_real(doc, electricity, "estimated_cost", covered_kwh * *rate);
    else yyjson_mut_obj_add_null(doc, electricity, "estimated_cost");
    auto* samples_array = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, history, "samples", samples_array);
    for (const auto& sample : samples) {
        auto* item = yyjson_mut_obj(doc);
        yyjson_mut_arr_append(samples_array, item);
        write_history_sample(doc, item, sample);
    }
    return history;
}
std::string csv_cell(std::string_view value) {
    if (value.find_first_of(",\"\r\n") == std::string_view::npos) return std::string(value);
    std::string out = "\"";
    for (const char c : value) {
        if (c == '"') out += "\"\"";
        else out += c;
    }
    out += "\"";
    return out;
}
std::string csv_number(const std::optional<double>& value) {
    if (!value || !std::isfinite(*value)) return {};
    std::ostringstream out;
    out << std::setprecision(9) << *value;
    return out.str();
}
std::string csv_uint(const std::optional<std::uint64_t>& value) {
    return value ? std::to_string(*value) : std::string{};
}

} // namespace

Store::Store(std::filesystem::path path, std::size_t max_sessions)
    : path_(std::move(path)), max_sessions_(max_sessions ? max_sessions : 1) {}

void Store::configure_history(unsigned interval_ms, std::uint64_t retention_ms,
                              std::size_t max_samples) {
    history_interval_ms_ = interval_ms;
    history_retention_ms_ = retention_ms;
    history_max_samples_ = max_samples ? max_samples : 1;
    bound_history();
}
void Store::set_electricity(std::optional<double> rate_per_kwh, std::string currency) {
    electricity_rate_ = rate_per_kwh;
    currency_ = currency.empty() ? "USD" : std::move(currency);
}

HistorySample parse_history_sample(std::string_view observatory_json,
                                   std::int64_t now_unix_ms,
                                   std::string_view session_id) {
    HistorySample sample;
    sample.t_unix_ms = now_unix_ms;
    sample.session_id = std::string(session_id);
    std::string copy(observatory_json);
    yyjson_read_err err{};
    Parsed doc(yyjson_read_opts(copy.data(), copy.size(), 0, nullptr, &err), yyjson_doc_free);
    if (!doc) return sample;
    auto* root = yyjson_doc_get_root(doc.get());
    if (!yyjson_is_obj(root)) return sample;
    yyjson_val* worker = nullptr;
    yyjson_val* session = nullptr;
    if (auto* value = yyjson_obj_get(root, "worker"); yyjson_is_obj(value)) {
        worker = value;
        session = yyjson_obj_get(root, "session");
        if (!yyjson_is_obj(session)) session = nullptr;
    } else if (yyjson_obj_get(root, "throughput") || yyjson_obj_get(root, "shares") ||
               yyjson_obj_get(root, "devices")) {
        worker = root;
    }
    if (!worker) return sample;
    sample.telemetry_available = true;
    if (session) {
        if (auto active = optional_bool_field(session, "worker_active")) sample.worker_active = *active;
        else sample.worker_active = true;
        if (auto fresh = optional_bool_field(session, "worker_fresh")) sample.worker_fresh = *fresh;
        if (auto seconds = optional_number_field(session, "uptime_seconds"))
            sample.uptime_ms = static_cast<std::uint64_t>(std::llround(*seconds * 1000.0));
    } else {
        sample.worker_active = true;
    }
    if (!sample.uptime_ms) {
        if (auto seconds = optional_number_field(worker, "uptime_seconds"))
            sample.uptime_ms = static_cast<std::uint64_t>(std::llround(*seconds * 1000.0));
    }
    if (!session) {
        auto* sampled = yyjson_obj_get(worker, "sampled_unix_ms");
        std::int64_t sampled_at = 0;
        if (yyjson_is_sint(sampled)) sampled_at = yyjson_get_sint(sampled);
        else if (yyjson_is_uint(sampled)) sampled_at = static_cast<std::int64_t>(yyjson_get_uint(sampled));
        sample.worker_fresh = sampled_at > 0 && sampled_at <= now_unix_ms &&
            now_unix_ms - sampled_at <= 3000;
    }
    if (auto* throughput = yyjson_obj_get(worker, "throughput"); yyjson_is_obj(throughput)) {
        sample.rolling_seconds = optional_number_field(throughput, "rolling_seconds");
        if (auto* useful = yyjson_obj_get(throughput, "useful"); yyjson_is_obj(useful))
            sample.useful_gps = optional_number_field(useful, "rolling_graphs_per_second");
        if (auto* solver = yyjson_obj_get(throughput, "solver"); yyjson_is_obj(solver))
            sample.solver_gps = optional_number_field(solver, "rolling_graphs_per_second");
    }
    auto* aggregate = session ? yyjson_obj_get(session, "aggregate") : nullptr;
    if (yyjson_is_obj(aggregate)) {
        sample.accepted = optional_uint_field(aggregate, "accepted");
        sample.rejected = optional_uint_field(aggregate, "rejected");
        sample.stale = optional_uint_field(aggregate, "stale");
        sample.lost = optional_uint_field(aggregate, "lost");
        sample.submissions = optional_uint_field(aggregate, "submissions");
        sample.energy_joules = optional_number_field(aggregate, "board_energy_joules");
        if (!sample.energy_joules)
            sample.energy_joules = optional_number_field(aggregate, "energy_joules");
        sample.energy_source = normalize_energy_source(string_or(aggregate, "energy_source"));
        if (auto complete = optional_bool_field(aggregate, "energy_complete"))
            sample.energy_complete = *complete;
        else
            sample.energy_complete = sample.energy_joules.has_value();
        if (!sample.useful_gps) sample.useful_gps = optional_number_field(aggregate, "useful_graphs_per_second");
        if (!sample.solver_gps) sample.solver_gps = optional_number_field(aggregate, "solver_graphs_per_second");
    }
    if (auto* shares = yyjson_obj_get(worker, "shares"); yyjson_is_obj(shares)) {
        if (!sample.accepted) sample.accepted = optional_uint_field(shares, "accepted");
        if (!sample.rejected) sample.rejected = optional_uint_field(shares, "rejected");
        if (!sample.stale) sample.stale = optional_uint_field(shares, "stale");
        if (!sample.lost) sample.lost = optional_uint_field(shares, "lost");
        if (!sample.submissions) sample.submissions = optional_uint_field(shares, "submitted");
    }
    if (auto* pool = yyjson_obj_get(worker, "pool"); yyjson_is_obj(pool)) {
        sample.pool_state = optional_string_field(pool, "state");
        sample.share_latency_ms = optional_number_field(pool, "last_share_round_trip_ms");
    }
    if (auto* boards = yyjson_obj_get(worker, "boards"); yyjson_is_obj(boards)) {
        sample.power_watts = optional_number_field(boards, "power_watts");
        sample.efficiency_g_per_joule = optional_number_field(boards, "rolling_useful_graphs_per_joule");
        if (!sample.energy_joules) {
            sample.energy_joules = optional_number_field(boards, "energy_joules");
            if (sample.energy_joules) sample.energy_complete = true;
        }
        if (sample.energy_source.empty())
            sample.energy_source = normalize_energy_source(string_or(boards, "energy_source"));
    }
    std::string device_energy_source;
    if (auto* devices = yyjson_obj_get(worker, "devices"); yyjson_is_arr(devices)) {
        std::size_t index, max;
        yyjson_val* item;
        yyjson_arr_foreach(devices, index, max, item) {
            if (sample.devices.size() >= 32 || !yyjson_is_obj(item)) continue;
            HistoryDevice device;
            device.id = string_or(item, "id");
            device.name = string_or(item, "name");
            device.state = string_or(item, "state");
            if (auto* throughput = yyjson_obj_get(item, "throughput"); yyjson_is_obj(throughput)) {
                if (auto* useful = yyjson_obj_get(throughput, "useful"); yyjson_is_obj(useful))
                    device.useful_gps = optional_number_field(useful, "rolling_graphs_per_second");
            }
            device.power_watts = optional_number_field(item, "power_watts");
            device.core_temperature_c = optional_number_field(item, "core_temperature_c");
            device.hotspot_temperature_c = optional_number_field(item, "hotspot_temperature_c");
            device.memory_temperature_c = optional_number_field(item, "memory_temperature_c");
            device.efficiency_g_per_joule = optional_number_field(item, "rolling_useful_graphs_per_joule");
            if (optional_number_field(item, "board_energy_joules"))
                device_energy_source = merge_energy_source(device_energy_source,
                    normalize_energy_source(string_or(item, "energy_source")));
            if (auto* shares = yyjson_obj_get(item, "shares"); yyjson_is_obj(shares)) {
                device.accepted = optional_uint_field(shares, "accepted");
                device.rejected = optional_uint_field(shares, "rejected");
                device.stale = optional_uint_field(shares, "stale");
            }
            auto* sampled = yyjson_obj_get(item, "sampled_unix_ms");
            std::int64_t sampled_at = 0;
            if (yyjson_is_sint(sampled)) sampled_at = yyjson_get_sint(sampled);
            else if (yyjson_is_uint(sampled)) sampled_at = static_cast<std::int64_t>(yyjson_get_uint(sampled));
            if (device.state == "unavailable") device.fresh = false;
            else if (sampled_at > 0) device.fresh = sampled_at <= now_unix_ms && now_unix_ms - sampled_at <= 3000;
            sample.devices.push_back(std::move(device));
        }
    }
    if (sample.energy_source.empty())
        sample.energy_source = device_energy_source;
    if (!sample.power_watts && !sample.devices.empty()) {
        double sum = 0;
        bool complete = true;
        for (const auto& device : sample.devices) {
            if (!device.power_watts) { complete = false; break; }
            sum += *device.power_watts;
        }
        if (complete) sample.power_watts = sum;
    }
    for (const auto& device : sample.devices) {
        auto merge_max = [](std::optional<double>& target, const std::optional<double>& value) {
            if (value && (!target || *value > *target)) target = value;
        };
        merge_max(sample.core_temperature_c, device.core_temperature_c);
        merge_max(sample.hotspot_temperature_c, device.hotspot_temperature_c);
        merge_max(sample.memory_temperature_c, device.memory_temperature_c);
    }
    return sample;
}

void Store::bounded() {
    while (sessions_.size() > max_sessions_) sessions_.erase(sessions_.begin());
}

void Store::add_to_lifetime(const SessionRecord& record) {
    ++lifetime_.sessions;
    lifetime_.graphs_completed += record.graphs_completed;
    lifetime_.solver_completed += record.solver_completed;
    lifetime_.accepted += record.accepted;
    lifetime_.rejected += record.rejected;
    lifetime_.stale += record.stale;
    lifetime_.lost += record.lost;
    lifetime_.submissions += record.submissions;
    lifetime_.mining_uptime_ms += record.mining_uptime_ms;
    if (lifetime_.sessions == 1) {
        lifetime_.energy_complete = record.energy_complete;
        if (record.energy_complete && record.energy_joules)
            lifetime_.energy_joules = record.energy_joules;
    } else if (lifetime_.energy_complete) {
        if (record.energy_complete && record.energy_joules)
            *lifetime_.energy_joules += *record.energy_joules;
        else {
            lifetime_.energy_complete = false;
            lifetime_.energy_joules.reset();
        }
    }
    if (!record.energy_complete) ++lifetime_.energy_missing_sessions;
    if (record.energy_measured_joules) {
        lifetime_.energy_measured_joules = lifetime_.energy_measured_joules.value_or(0) + *record.energy_measured_joules;
        lifetime_.energy_source = merge_energy_source(lifetime_.energy_source, "measured");
    }
    if (record.energy_estimated_joules) {
        lifetime_.energy_estimated_joules = lifetime_.energy_estimated_joules.value_or(0) + *record.energy_estimated_joules;
        lifetime_.energy_source = merge_energy_source(lifetime_.energy_source, "estimated");
    }
    if (record.energy_covered_joules) {
        lifetime_.energy_covered_joules = lifetime_.energy_covered_joules.value_or(0) + *record.energy_covered_joules;
        if (lifetime_.energy_source.empty()) lifetime_.energy_source = record.energy_source;
    }
}

bool Store::load() {
    sessions_.clear();
    open_.reset();
    last_attempt_serial_.reset();
    worker_attempt_.reset();
    lifetime_ = Lifetime{};
    history_.clear();
    history_downsampled_ = false;
    history_enabled_ = false;
    recovered_corrupt_ = false;
    corrupt_backup_.clear();
    last_error_.clear();
    if (path_.empty()) return false;
    std::error_code error;
    if (!std::filesystem::is_regular_file(path_, error) || error) return false;
    const auto backup = [&](std::string_view reason) {
        auto corrupt = path_;
        corrupt += ".corrupt";
        std::error_code ignored;
        std::filesystem::remove(corrupt, ignored);
        std::filesystem::rename(path_, corrupt, ignored);
        corrupt_backup_ = corrupt;
        recovered_corrupt_ = true;
        last_error_ = std::string(reason) + "; backup: " + corrupt.string();
        return false;
    };
    try {
        if (std::filesystem::file_size(path_, error) > max_stats_bytes || error)
            return backup("statistics file too large or unreadable");
        std::string text;
        {
            std::ifstream file(path_, std::ios::binary);
            if (!file) return backup("cannot open statistics file");
            text.assign((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
            if (file.bad()) {
                file.close();
                return backup("cannot read statistics file");
            }
        }
        yyjson_read_err err{};
        Parsed doc(yyjson_read_opts(const_cast<char*>(text.data()), text.size(), 0, nullptr, &err), yyjson_doc_free);
        if (!doc) return backup("invalid statistics JSON");
        auto* root = yyjson_doc_get_root(doc.get());
        if (!yyjson_is_obj(root)) return backup("statistics root is not an object");
        auto* version = yyjson_obj_get(root, "schema_version");
        if (yyjson_is_uint(version) && yyjson_get_uint(version) > schema_version)
            return backup("newer statistics schema version");
        if (auto* lifetime = yyjson_obj_get(root, "lifetime"); yyjson_is_obj(lifetime)) {
            lifetime_.sessions = uint_or(lifetime, "sessions");
            lifetime_.graphs_completed = uint_or(lifetime, "graphs_completed");
            lifetime_.solver_completed = uint_or(lifetime, "solver_completed");
            lifetime_.accepted = uint_or(lifetime, "accepted");
            lifetime_.rejected = uint_or(lifetime, "rejected");
            lifetime_.stale = uint_or(lifetime, "stale");
            lifetime_.lost = uint_or(lifetime, "lost");
            lifetime_.submissions = uint_or(lifetime, "submissions");
            lifetime_.mining_uptime_ms = uint_or(lifetime, "mining_uptime_ms");
            lifetime_.energy_joules = optional_number(lifetime, "energy_joules", lifetime_.energy_complete);
            lifetime_.energy_covered_joules = covered_number(lifetime, "energy_covered_joules");
            lifetime_.energy_measured_joules = covered_number(lifetime, "energy_measured_joules");
            lifetime_.energy_estimated_joules = covered_number(lifetime, "energy_estimated_joules");
            lifetime_.energy_source = string_or(lifetime, "energy_source");
            lifetime_.energy_missing_sessions = uint_or(lifetime, "energy_missing_sessions");
            if (!lifetime_.energy_covered_joules) {
                double covered = 0;
                bool any = false;
                if (lifetime_.energy_measured_joules) { covered += *lifetime_.energy_measured_joules; any = true; }
                if (lifetime_.energy_estimated_joules) { covered += *lifetime_.energy_estimated_joules; any = true; }
                if (any) lifetime_.energy_covered_joules = covered;
                else if (lifetime_.energy_joules) lifetime_.energy_covered_joules = lifetime_.energy_joules;
            }
            if (lifetime_.energy_source.empty()) {
                if (lifetime_.energy_measured_joules && lifetime_.energy_estimated_joules) lifetime_.energy_source = "mixed";
                else if (lifetime_.energy_estimated_joules) lifetime_.energy_source = "estimated";
                else if (lifetime_.energy_measured_joules) lifetime_.energy_source = "measured";
                else if (lifetime_.energy_joules) lifetime_.energy_source = "unknown";
            }
        }
        if (auto* sessions = yyjson_obj_get(root, "sessions"); yyjson_is_arr(sessions)) {
            std::size_t index, max;
            yyjson_val* item;
            yyjson_arr_foreach(sessions, index, max, item)
                if (yyjson_is_obj(item)) sessions_.push_back(parse_record(item));
            bounded();
        }
        if (auto* history = yyjson_obj_get(root, "history"); history) {
            if (!yyjson_is_obj(history)) return backup("invalid history object");
            auto* version = yyjson_obj_get(history, "schema_version");
            if (yyjson_is_uint(version) && yyjson_get_uint(version) > history_schema_version)
                return backup("newer history schema version");
            history_interval_ms_ = static_cast<unsigned>(uint_or(history, "sample_interval_ms", history_interval_ms_));
            history_retention_ms_ = uint_or(history, "retention_ms", history_retention_ms_);
            history_max_samples_ = static_cast<std::size_t>(uint_or(history, "max_samples", history_max_samples_));
            if (history_max_samples_ < 1) history_max_samples_ = 1;
            history_downsampled_ = bool_or(history, "downsampled");
            if (auto* samples = yyjson_obj_get(history, "samples"); yyjson_is_arr(samples)) {
                std::size_t index, max;
                yyjson_val* item;
                yyjson_arr_foreach(samples, index, max, item)
                    if (yyjson_is_obj(item)) history_.push_back(parse_sample(item));
                bound_history();
            }
            if (!history_.empty()) history_enabled_ = true;
        }
        if (auto* open = yyjson_obj_get(root, "open_session"); yyjson_is_obj(open)) {
            auto record = parse_record(open);
            record.reason = "recovered_incomplete";
            if (!record.ended_unix_ms) record.ended_unix_ms = record.started_unix_ms;
            sessions_.push_back(record);
            bounded();
            add_to_lifetime(record);
            last_attempt_serial_ = uint_or(open, "last_attempt_serial");
            (void)save();
        }
        return true;
    } catch (const std::exception& exception) {
        return backup(exception.what());
    }
}

bool Store::begin_session(std::int64_t started_unix_ms, std::string id) {
    if (id.empty()) id = "session-" + std::to_string(started_unix_ms);
    SessionRecord record;
    record.id = std::move(id);
    record.started_unix_ms = started_unix_ms;
    record.reason = "active";
    open_ = std::move(record);
    last_attempt_serial_.reset();
    worker_attempt_.reset();
    return save();
}

bool Store::record_attempt(std::uint64_t attempt_serial, const observatory::AttemptTotals& attempt) {
    if (!open_) return false;
    if (last_attempt_serial_ && attempt_serial <= *last_attempt_serial_) return true;
    last_attempt_serial_ = attempt_serial;
    worker_attempt_ = attempt;
    open_->attempts++;
    open_->graphs_completed += attempt.graphs_completed;
    open_->solver_completed += attempt.solver_completed;
    open_->accepted += attempt.accepted;
    open_->rejected += attempt.rejected;
    open_->stale += attempt.stale;
    open_->lost += attempt.lost;
    open_->submissions += attempt.submissions;
    open_->mining_uptime_ms += attempt.elapsed_ms;
    if (open_->attempts == 1) {
        open_->energy_complete = attempt.energy_complete;
        if (attempt.energy_complete && attempt.energy_joules)
            open_->energy_joules = attempt.energy_joules;
    } else if (open_->energy_complete) {
        if (attempt.energy_complete && attempt.energy_joules)
            *open_->energy_joules += *attempt.energy_joules;
        else {
            open_->energy_complete = false;
            open_->energy_joules.reset();
        }
    }
    if (!attempt.energy_complete) ++open_->energy_missing_attempts;
    if (attempt.energy_measured_joules) {
        open_->energy_measured_joules = open_->energy_measured_joules.value_or(0) + *attempt.energy_measured_joules;
        open_->energy_source = merge_energy_source(open_->energy_source, "measured");
    }
    if (attempt.energy_estimated_joules) {
        open_->energy_estimated_joules = open_->energy_estimated_joules.value_or(0) + *attempt.energy_estimated_joules;
        open_->energy_source = merge_energy_source(open_->energy_source, "estimated");
    }
    if (attempt.energy_joules) {
        open_->energy_covered_joules = open_->energy_covered_joules.value_or(0) + *attempt.energy_joules;
        if (open_->energy_source.empty()) open_->energy_source = attempt.energy_source;
    }
    return true;
}


HistorySample Store::merge_history(const HistorySample& a, const HistorySample& b) {
    HistorySample out;
    out.t_unix_ms = b.t_unix_ms;
    out.session_id = b.session_id;
    out.sample_count = a.sample_count + b.sample_count;
    out.downsampled = true;
    out.telemetry_available = a.telemetry_available || b.telemetry_available;
    out.uptime_ms = b.uptime_ms ? b.uptime_ms : a.uptime_ms;
    out.useful_gps = average_optional(a.useful_gps, b.useful_gps);
    out.solver_gps = average_optional(a.solver_gps, b.solver_gps);
    out.rolling_seconds = average_optional(a.rolling_seconds, b.rolling_seconds);
    out.accepted = b.accepted ? b.accepted : a.accepted;
    out.rejected = b.rejected ? b.rejected : a.rejected;
    out.stale = b.stale ? b.stale : a.stale;
    out.lost = b.lost ? b.lost : a.lost;
    out.submissions = b.submissions ? b.submissions : a.submissions;
    out.power_watts = average_optional(a.power_watts, b.power_watts);
    out.core_temperature_c = average_optional(a.core_temperature_c, b.core_temperature_c);
    out.hotspot_temperature_c = average_optional(a.hotspot_temperature_c, b.hotspot_temperature_c);
    out.memory_temperature_c = average_optional(a.memory_temperature_c, b.memory_temperature_c);
    out.efficiency_g_per_joule = average_optional(a.efficiency_g_per_joule, b.efficiency_g_per_joule);
    out.share_latency_ms = average_optional(a.share_latency_ms, b.share_latency_ms);
    out.energy_joules = b.energy_joules ? b.energy_joules : a.energy_joules;
    out.energy_delta_joules = sum_optional(a.energy_delta_joules, b.energy_delta_joules);
    out.energy_source = merge_energy_source(a.energy_source, b.energy_source);
    out.energy_complete = a.energy_complete && b.energy_complete && out.energy_delta_joules.has_value();
    out.pool_state = b.pool_state ? b.pool_state : a.pool_state;
    out.worker_active = b.worker_active;
    out.worker_fresh = b.worker_fresh;
    for (const auto& device : a.devices) {
        HistoryDevice copy = device;
        copy.accepted.reset(); copy.rejected.reset(); copy.stale.reset();
        out.devices.push_back(std::move(copy));
    }
    for (const auto& device : b.devices) {
        auto found = std::find_if(out.devices.begin(), out.devices.end(), [&](const HistoryDevice& candidate) {
            return candidate.id == device.id;
        });
        if (found == out.devices.end()) {
            out.devices.push_back(device);
            continue;
        }
        found->name = device.name.empty() ? found->name : device.name;
        found->state = device.state.empty() ? found->state : device.state;
        found->useful_gps = average_optional(found->useful_gps, device.useful_gps);
        found->power_watts = average_optional(found->power_watts, device.power_watts);
        found->core_temperature_c = average_optional(found->core_temperature_c, device.core_temperature_c);
        found->hotspot_temperature_c = average_optional(found->hotspot_temperature_c, device.hotspot_temperature_c);
        found->memory_temperature_c = average_optional(found->memory_temperature_c, device.memory_temperature_c);
        found->efficiency_g_per_joule = average_optional(found->efficiency_g_per_joule, device.efficiency_g_per_joule);
        found->accepted = device.accepted ? device.accepted : found->accepted;
        found->rejected = device.rejected ? device.rejected : found->rejected;
        found->stale = device.stale ? device.stale : found->stale;
        if (found->fresh && device.fresh) found->fresh = *found->fresh && *device.fresh;
        else found->fresh.reset();
    }
    return out;
}

void Store::bound_history() {
    if (history_.empty()) return;
    const auto newest = history_.back().t_unix_ms;
    while (history_.size() > 1 &&
           newest - history_.front().t_unix_ms > static_cast<std::int64_t>(history_retention_ms_))
        history_.erase(history_.begin());
    while (history_.size() > history_max_samples_) {
        if (history_.size() >= 2 && history_[0].session_id == history_[1].session_id) {
            auto merged = merge_history(history_[0], history_[1]);
            history_.erase(history_.begin(), history_.begin() + 2);
            history_.insert(history_.begin(), std::move(merged));
            history_downsampled_ = true;
        } else {
            history_.erase(history_.begin());
        }
    }
}

bool Store::record_history_sample(const HistorySample& input) {
    HistorySample sample = input;
    if (!sample.telemetry_available) return false;
    if (sample.t_unix_ms <= 0) {
        sample.t_unix_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
    }
    if (sample.session_id.empty())
        sample.session_id = open_ ? open_->id : std::string("unknown");
    const HistorySample* previous = nullptr;
    if (!history_.empty() && history_.back().session_id == sample.session_id)
        previous = &history_.back();
    if (sample.energy_joules) {
        if (previous) {
            if (previous->energy_joules && *sample.energy_joules >= *previous->energy_joules)
                sample.energy_delta_joules = *sample.energy_joules - *previous->energy_joules;
            else
                sample.energy_delta_joules.reset();
        } else {
            sample.energy_delta_joules = *sample.energy_joules;
        }
    } else {
        sample.energy_delta_joules.reset();
    }
    history_.push_back(std::move(sample));
    bound_history();
    return true;
}

std::string Store::history_json() const {
    std::unique_ptr<yyjson_mut_doc, decltype(&yyjson_mut_doc_free)> doc(
        yyjson_mut_doc_new(nullptr), yyjson_mut_doc_free);
    if (!doc) throw std::bad_alloc();
    auto* root = build_history_object(doc.get(), history_, history_interval_ms_,
        history_retention_ms_, history_max_samples_, history_enabled_, history_downsampled_,
        electricity_rate_, currency_);
    yyjson_mut_doc_set_root(doc.get(), root);
    const std::unique_ptr<char, decltype(&std::free)> data(yyjson_mut_write(doc.get(), 0, nullptr), std::free);
    if (!data) throw std::bad_alloc();
    return data.get();
}

std::string Store::history_csv() const {
    std::ostringstream out;
    out << "t_unix_ms,session_id,sample_count,downsampled,uptime_ms,useful_gps,solver_gps,"
           "rolling_seconds,accepted,rejected,stale,lost,submissions,power_watts,"
           "core_temperature_c,hotspot_temperature_c,memory_temperature_c,"
           "efficiency_g_per_joule,share_latency_ms,energy_joules,energy_delta_joules,"
           "energy_complete,pool_state,worker_active,worker_fresh,device_count\n";
    for (const auto& sample : history_) {
        out << sample.t_unix_ms << ',' << csv_cell(sample.session_id) << ','
            << sample.sample_count << ',' << (sample.downsampled ? "true" : "false") << ','
            << csv_uint(sample.uptime_ms) << ',' << csv_number(sample.useful_gps) << ','
            << csv_number(sample.solver_gps) << ',' << csv_number(sample.rolling_seconds) << ','
            << csv_uint(sample.accepted) << ',' << csv_uint(sample.rejected) << ','
            << csv_uint(sample.stale) << ',' << csv_uint(sample.lost) << ','
            << csv_uint(sample.submissions) << ',' << csv_number(sample.power_watts) << ','
            << csv_number(sample.core_temperature_c) << ',' << csv_number(sample.hotspot_temperature_c) << ','
            << csv_number(sample.memory_temperature_c) << ',' << csv_number(sample.efficiency_g_per_joule) << ','
            << csv_number(sample.share_latency_ms) << ',' << csv_number(sample.energy_joules) << ','
            << csv_number(sample.energy_delta_joules) << ',' << (sample.energy_complete ? "true" : "false") << ','
            << csv_cell(sample.pool_state.value_or("")) << ',' << (sample.worker_active ? "true" : "false") << ','
            << (sample.worker_fresh ? "true" : "false") << ',' << sample.devices.size() << '\n';
    }
    return out.str();
}

bool Store::finish_session(std::string reason, std::int64_t ended_unix_ms) {
    if (!open_) return false;
    open_->reason = std::move(reason);
    open_->ended_unix_ms = ended_unix_ms;
    sessions_.push_back(*open_);
    bounded();
    add_to_lifetime(*open_);
    open_.reset();
    last_attempt_serial_.reset();
    worker_attempt_.reset();
    return save();
}

std::string Store::json() const {
    std::unique_ptr<yyjson_mut_doc, decltype(&yyjson_mut_doc_free)> doc(
        yyjson_mut_doc_new(nullptr), yyjson_mut_doc_free);
    if (!doc) throw std::bad_alloc();
    auto* root = yyjson_mut_obj(doc.get());
    yyjson_mut_doc_set_root(doc.get(), root);
    yyjson_mut_obj_add_uint(doc.get(), root, "schema_version", schema_version);
    auto* lifetime = yyjson_mut_obj(doc.get());
    yyjson_mut_obj_add_val(doc.get(), root, "lifetime", lifetime);
    yyjson_mut_obj_add_uint(doc.get(), lifetime, "sessions", lifetime_.sessions);
    yyjson_mut_obj_add_uint(doc.get(), lifetime, "graphs_completed", lifetime_.graphs_completed);
    yyjson_mut_obj_add_uint(doc.get(), lifetime, "solver_completed", lifetime_.solver_completed);
    yyjson_mut_obj_add_uint(doc.get(), lifetime, "accepted", lifetime_.accepted);
    yyjson_mut_obj_add_uint(doc.get(), lifetime, "rejected", lifetime_.rejected);
    yyjson_mut_obj_add_uint(doc.get(), lifetime, "stale", lifetime_.stale);
    yyjson_mut_obj_add_uint(doc.get(), lifetime, "lost", lifetime_.lost);
    yyjson_mut_obj_add_uint(doc.get(), lifetime, "submissions", lifetime_.submissions);
    yyjson_mut_obj_add_uint(doc.get(), lifetime, "mining_uptime_ms", lifetime_.mining_uptime_ms);
    if (lifetime_.energy_complete && lifetime_.energy_joules)
        yyjson_mut_obj_add_real(doc.get(), lifetime, "energy_joules", *lifetime_.energy_joules);
    else yyjson_mut_obj_add_null(doc.get(), lifetime, "energy_joules");
    yyjson_mut_obj_add_bool(doc.get(), lifetime, "energy_complete", lifetime_.energy_complete);
    write_optional_number(doc.get(), lifetime, "energy_covered_joules", lifetime_.energy_covered_joules);
    write_optional_number(doc.get(), lifetime, "energy_measured_joules", lifetime_.energy_measured_joules);
    write_optional_number(doc.get(), lifetime, "energy_estimated_joules", lifetime_.energy_estimated_joules);
    yyjson_mut_obj_add_strcpy(doc.get(), lifetime, "energy_source", lifetime_.energy_source.c_str());
    yyjson_mut_obj_add_strcpy(doc.get(), lifetime, "energy_coverage",
        energy_coverage(lifetime_.energy_complete, lifetime_.energy_covered_joules).c_str());
    yyjson_mut_obj_add_uint(doc.get(), lifetime, "energy_missing_sessions", lifetime_.energy_missing_sessions);
    if (open_) {
        auto* open = yyjson_mut_obj(doc.get());
        yyjson_mut_obj_add_val(doc.get(), root, "open_session", open);
        write_record(doc.get(), open, *open_);
        if (last_attempt_serial_)
            yyjson_mut_obj_add_uint(doc.get(), open, "last_attempt_serial", *last_attempt_serial_);
        else yyjson_mut_obj_add_null(doc.get(), open, "last_attempt_serial");
    } else {
        yyjson_mut_obj_add_null(doc.get(), root, "open_session");
    }
    if (worker_attempt_ && last_attempt_serial_) {
        auto* attempt = yyjson_mut_obj(doc.get());
        yyjson_mut_obj_add_val(doc.get(), root, "worker_attempt", attempt);
        yyjson_mut_obj_add_uint(doc.get(), attempt, "serial", *last_attempt_serial_);
        yyjson_mut_obj_add_uint(doc.get(), attempt, "graphs_completed", worker_attempt_->graphs_completed);
        yyjson_mut_obj_add_uint(doc.get(), attempt, "solver_completed", worker_attempt_->solver_completed);
        yyjson_mut_obj_add_uint(doc.get(), attempt, "accepted", worker_attempt_->accepted);
        yyjson_mut_obj_add_uint(doc.get(), attempt, "rejected", worker_attempt_->rejected);
        yyjson_mut_obj_add_uint(doc.get(), attempt, "stale", worker_attempt_->stale);
        yyjson_mut_obj_add_uint(doc.get(), attempt, "lost", worker_attempt_->lost);
        yyjson_mut_obj_add_uint(doc.get(), attempt, "submissions", worker_attempt_->submissions);
        yyjson_mut_obj_add_uint(doc.get(), attempt, "mining_uptime_ms", worker_attempt_->elapsed_ms);
        if (worker_attempt_->energy_complete && worker_attempt_->energy_joules)
            yyjson_mut_obj_add_real(doc.get(), attempt, "energy_joules", *worker_attempt_->energy_joules);
        else yyjson_mut_obj_add_null(doc.get(), attempt, "energy_joules");
        yyjson_mut_obj_add_bool(doc.get(), attempt, "energy_complete", worker_attempt_->energy_complete);
        write_optional_number(doc.get(), attempt, "energy_covered_joules", worker_attempt_->energy_joules);
        write_optional_number(doc.get(), attempt, "energy_measured_joules", worker_attempt_->energy_measured_joules);
        write_optional_number(doc.get(), attempt, "energy_estimated_joules", worker_attempt_->energy_estimated_joules);
        yyjson_mut_obj_add_strcpy(doc.get(), attempt, "energy_source", worker_attempt_->energy_source.c_str());
    } else {
        yyjson_mut_obj_add_null(doc.get(), root, "worker_attempt");
    }
    auto* sessions = yyjson_mut_arr(doc.get());
    yyjson_mut_obj_add_val(doc.get(), root, "sessions", sessions);
    for (const auto& record : sessions_) {
        auto* item = yyjson_mut_obj(doc.get());
        yyjson_mut_arr_append(sessions, item);
        write_record(doc.get(), item, record);
    }
    auto* history = build_history_object(doc.get(), history_, history_interval_ms_,
        history_retention_ms_, history_max_samples_, history_enabled_, history_downsampled_,
        electricity_rate_, currency_);
    yyjson_mut_obj_add_val(doc.get(), root, "history", history);
    const std::unique_ptr<char, decltype(&std::free)> data(yyjson_mut_write(doc.get(), 0, nullptr), std::free);
    if (!data) throw std::bad_alloc();
    return data.get();
}

bool Store::save() const {
    last_error_.clear();
    if (path_.empty()) { last_error_ = "empty statistics path"; return false; }
    return atomic_write(path_, json() + "\n", last_error_);
}

} // namespace tst::stats
