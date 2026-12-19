// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "coordinator.hpp"
#include "yyjson.h"
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace tst::coordinator {
namespace {
using Parsed = std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)>;
struct Json {
    std::unique_ptr<yyjson_mut_doc, decltype(&yyjson_mut_doc_free)> doc{
        yyjson_mut_doc_new(nullptr), yyjson_mut_doc_free};
    yyjson_mut_val* root = yyjson_mut_obj(doc.get());
    Json() {
        if (!root) throw std::bad_alloc();
        yyjson_mut_doc_set_root(doc.get(), root);
    }
    yyjson_mut_val* object(yyjson_mut_val* parent, const char* key) const {
        auto* value = yyjson_mut_obj(doc.get());
        yyjson_mut_obj_add_val(doc.get(), parent, key, value);
        return value;
    }
    void number(yyjson_mut_val* parent, const char* key, std::optional<double> value) const {
        if (value && std::isfinite(*value)) yyjson_mut_obj_add_real(doc.get(), parent, key, *value);
        else yyjson_mut_obj_add_null(doc.get(), parent, key);
    }
    void string(yyjson_mut_val* parent, const char* key, std::string_view value) const {
        if (value.empty()) yyjson_mut_obj_add_null(doc.get(), parent, key);
        else yyjson_mut_obj_add_strncpy(doc.get(), parent, key, value.data(), value.size());
    }
    void boolean(yyjson_mut_val* parent, const char* key, bool value) const {
        yyjson_mut_obj_add_bool(doc.get(), parent, key, value);
    }
    void count(yyjson_mut_val* parent, const char* key, std::uint64_t value) const {
        yyjson_mut_obj_add_uint(doc.get(), parent, key, value);
    }
    std::string finish() const {
        const std::unique_ptr<char, decltype(&std::free)> data(
            yyjson_mut_write(doc.get(), 0, nullptr), std::free);
        if (!data) throw std::bad_alloc();
        return data.get();
    }
};
Parsed parse(std::string_view text) {
    std::string copy(text);
    return Parsed(copy.size() <= 262144 ? yyjson_read(copy.data(), copy.size(), 0) : nullptr,
                  yyjson_doc_free);
}
std::string_view text(yyjson_val* object, const char* key) {
    if (!yyjson_is_obj(object)) return {};
    auto* value = yyjson_obj_get(object, key);
    if (!yyjson_is_str(value)) return {};
    return {yyjson_get_str(value), yyjson_get_len(value)};
}
bool boolean(yyjson_val* object, const char* key, bool fallback = false) {
    if (!yyjson_is_obj(object)) return fallback;
    auto* value = yyjson_obj_get(object, key);
    return yyjson_is_bool(value) ? yyjson_get_bool(value) : fallback;
}
std::uint64_t counter(yyjson_val* object, const char* key) {
    if (!yyjson_is_obj(object)) return 0;
    auto* value = yyjson_obj_get(object, key);
    if (yyjson_is_uint(value)) return yyjson_get_uint(value);
    if (yyjson_is_sint(value) && yyjson_get_sint(value) >= 0)
        return static_cast<std::uint64_t>(yyjson_get_sint(value));
    return 0;
}
std::optional<double> number(yyjson_val* object, const char* key) {
    if (!yyjson_is_obj(object)) return {};
    auto* value = yyjson_obj_get(object, key);
    if (!yyjson_is_num(value)) return {};
    const auto result = yyjson_get_num(value);
    if (!std::isfinite(result)) return {};
    return result;
}
std::optional<std::int64_t> integer(yyjson_val* object, const char* key) {
    if (!yyjson_is_obj(object)) return {};
    auto* value = yyjson_obj_get(object, key);
    if (yyjson_is_sint(value)) return yyjson_get_sint(value);
    if (yyjson_is_uint(value) && yyjson_get_uint(value) <= static_cast<std::uint64_t>(INT64_MAX))
        return static_cast<std::int64_t>(yyjson_get_uint(value));
    return {};
}
std::uint64_t fnv1a(std::string_view data, std::uint64_t hash = 1469598103934665603ULL) {
    for (const unsigned char c : data) {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    return hash;
}
std::string local_host_facts() {
    std::string facts;
#ifdef _WIN32
    if (const auto* name = std::getenv("COMPUTERNAME"); name && *name) facts += name;
#else
    char hostname[256]{};
    if (gethostname(hostname, sizeof(hostname) - 1) == 0) facts += hostname;
    if (auto* file = std::fopen("/etc/machine-id", "rb")) {
        char buffer[128]{};
        const auto read = std::fread(buffer, 1, sizeof(buffer) - 1, file);
        std::fclose(file);
        if (read) facts += ":";
        if (read) facts.append(buffer, read);
    }
#endif
    if (facts.empty()) facts = "tst-miner-host";
    return facts;
}
} // namespace

std::string stable_host_id() {
    const auto hash = fnv1a(local_host_facts());
    char buffer[32]{};
    std::snprintf(buffer, sizeof(buffer), "host-%016llx",
                  static_cast<unsigned long long>(hash));
    return buffer;
}

std::string json(std::string_view observatory_json, const Info& info) {
    const auto doc = parse(observatory_json);
    yyjson_val* root = doc ? yyjson_doc_get_root(doc.get()) : nullptr;
    if (!yyjson_is_obj(root)) root = nullptr;
    yyjson_val* session = root ? yyjson_obj_get(root, "session") : nullptr;
    if (!yyjson_is_obj(session)) session = nullptr;
    yyjson_val* worker = root ? yyjson_obj_get(root, "worker") : nullptr;
    if (!yyjson_is_obj(worker)) worker = nullptr;
    yyjson_val* aggregate = session ? yyjson_obj_get(session, "aggregate") : nullptr;
    if (!yyjson_is_obj(aggregate)) aggregate = nullptr;
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const auto sampled_ms = worker ? integer(worker, "sampled_unix_ms").value_or(0) : 0;
    const auto worker_active = session ? boolean(session, "worker_active") : false;
    const auto worker_fresh = session ? boolean(session, "worker_fresh") :
        (sampled_ms > 0 && sampled_ms <= now_ms && now_ms - sampled_ms <= 3000);
    const auto age_ms = sampled_ms > 0 && sampled_ms <= now_ms ?
        std::optional<std::int64_t>(now_ms - sampled_ms) : std::nullopt;

    Json out;
    out.count(out.root, "schema_version", 1);
    out.string(out.root, "contract", "tst-miner-coordinator-v1");
    out.boolean(out.root, "read_only", true);
    out.count(out.root, "generated_unix_ms", static_cast<std::uint64_t>(now_ms));
    auto* source = out.object(out.root, "source");
    out.string(source, "miner", "tst-miner");
    out.string(source, "observatory", "observatory-v1");
    out.count(source, "observatory_schema_version", 1);

    auto* host = out.object(out.root, "host");
    const auto host_id = !info.host_id.empty() ? info.host_id : stable_host_id();
    out.string(host, "id", host_id);
    out.string(host, "platform", info.platform.empty() ? std::string_view("unknown") : std::string_view(info.platform));
    out.string(host, "role", info.role.empty() ? std::string_view("mining") : std::string_view(info.role));

    auto* capabilities = out.object(out.root, "capabilities");
    out.boolean(capabilities, "stable_host_identity", true);
    out.boolean(capabilities, "stable_device_identity", true);
    out.boolean(capabilities, "telemetry", true);
    out.boolean(capabilities, "device_telemetry", worker != nullptr);
    out.boolean(capabilities, "aggregate_performance", true);
    out.boolean(capabilities, "engine_identity", true);
    out.boolean(capabilities, "engine_qualification", true);
    out.boolean(capabilities, "guardian", true);
    out.boolean(capabilities, "watchdog", true);
    out.boolean(capabilities, "energy", true);
    out.boolean(capabilities, "history", info.history_enabled);
    out.boolean(capabilities, "node_integration", info.node_enabled);
    auto* ownership_caps = out.object(capabilities, "ownership");
    out.boolean(ownership_caps, "mining", true);
    out.string(ownership_caps, "research", "unavailable");
    out.string(ownership_caps, "coordinator_lease", "unavailable");

    auto* unavailable = yyjson_mut_obj_add_arr(out.doc.get(), out.root, "unavailable");
    auto unavailable_add = [&](const char* value) {
        yyjson_mut_arr_append(unavailable, yyjson_mut_strcpy(out.doc.get(), value));
    };
    unavailable_add("research_ownership");
    unavailable_add("coordinator_lease_visibility");
    if (!worker) unavailable_add("telemetry_worker_snapshot");
    if (!info.node_enabled) unavailable_add("node_integration");
    if (!info.history_enabled) unavailable_add("history");

    auto* health = out.object(out.root, "health");
    const auto state = session ? text(session, "state") : std::string_view{};
    out.string(health, "state", state.empty() ? std::string_view("unknown") : state);
    out.boolean(health, "worker_active", worker_active);
    out.boolean(health, "worker_fresh", worker_fresh);
    out.boolean(health, "fresh", worker_active && worker_fresh);
    out.boolean(health, "stale", worker_active && !worker_fresh);
    out.number(health, "age_ms", age_ms ? std::optional<double>(static_cast<double>(*age_ms)) : std::nullopt);
    out.number(health, "session_uptime_seconds", session ? number(session, "uptime_seconds") : std::nullopt);
    out.string(health, "exit_reason", session ? text(session, "exit_reason") : std::string_view{});

    auto* freshness = out.object(out.root, "freshness");
    if (sampled_ms > 0) out.count(freshness, "sampled_unix_ms", static_cast<std::uint64_t>(sampled_ms));
    else yyjson_mut_obj_add_null(out.doc.get(), freshness, "sampled_unix_ms");
    out.number(freshness, "age_ms", age_ms ? std::optional<double>(static_cast<double>(*age_ms)) : std::nullopt);
    out.count(freshness, "threshold_ms", 3000);
    out.boolean(freshness, "fresh", worker_fresh);
    out.boolean(freshness, "stale", sampled_ms > 0 && !worker_fresh);
    out.boolean(freshness, "worker_active", worker_active);

    auto* engine = out.object(out.root, "engine");
    out.string(engine, "id", info.engine_id);
    out.string(engine, "name", info.engine_name);
    out.string(engine, "status", info.engine_status);
    out.string(engine, "profile", info.profile);
    out.string(engine, "memory_layout", info.memory_layout);
    out.boolean(engine, "implemented", info.engine_status.find("not-implemented") == std::string::npos);
    out.string(engine, "qualification", info.engine_status);

    auto* aggregate_out = out.object(out.root, "aggregate");
    const auto useful_gps = aggregate ? number(aggregate, "useful_graphs_per_second") :
        (worker && yyjson_is_obj(yyjson_obj_get(worker, "throughput")) ?
         number(yyjson_obj_get(yyjson_obj_get(worker, "throughput"), "useful"), "rolling_graphs_per_second") : std::nullopt);
    const auto solver_gps = aggregate ? number(aggregate, "solver_graphs_per_second") :
        (worker && yyjson_is_obj(yyjson_obj_get(worker, "throughput")) ?
         number(yyjson_obj_get(yyjson_obj_get(worker, "throughput"), "solver"), "rolling_graphs_per_second") : std::nullopt);
    out.number(aggregate_out, "useful_graphs_per_second", useful_gps);
    out.number(aggregate_out, "solver_graphs_per_second", solver_gps);
    if (aggregate) {
        out.count(aggregate_out, "useful_completed_graphs", counter(aggregate, "useful_completed_graphs"));
        out.count(aggregate_out, "solver_completed_graphs", counter(aggregate, "solver_completed_graphs"));
        out.count(aggregate_out, "accepted", counter(aggregate, "accepted"));
        out.count(aggregate_out, "rejected", counter(aggregate, "rejected"));
        out.count(aggregate_out, "stale", counter(aggregate, "stale"));
        out.count(aggregate_out, "lost", counter(aggregate, "lost"));
        out.count(aggregate_out, "submissions", counter(aggregate, "submissions"));
        out.number(aggregate_out, "energy_joules", number(aggregate, "energy_joules"));
        out.number(aggregate_out, "board_energy_joules", number(aggregate, "board_energy_joules"));
        out.number(aggregate_out, "energy_measured_joules", number(aggregate, "energy_measured_joules"));
        out.number(aggregate_out, "energy_estimated_joules", number(aggregate, "energy_estimated_joules"));
        out.string(aggregate_out, "energy_source", text(aggregate, "energy_source"));
        out.string(aggregate_out, "energy_coverage", text(aggregate, "energy_coverage"));
        out.boolean(aggregate_out, "energy_complete", boolean(aggregate, "energy_complete"));
    } else {
        out.count(aggregate_out, "useful_completed_graphs", 0);
        out.count(aggregate_out, "solver_completed_graphs", 0);
        out.count(aggregate_out, "accepted", 0);
        out.count(aggregate_out, "rejected", 0);
        out.count(aggregate_out, "stale", 0);
        out.count(aggregate_out, "lost", 0);
        out.count(aggregate_out, "submissions", 0);
        out.number(aggregate_out, "energy_joules", std::nullopt);
        out.number(aggregate_out, "board_energy_joules", std::nullopt);
        out.number(aggregate_out, "energy_measured_joules", std::nullopt);
        out.number(aggregate_out, "energy_estimated_joules", std::nullopt);
        out.string(aggregate_out, "energy_source", std::string_view{});
        out.string(aggregate_out, "energy_coverage", "unavailable");
        out.boolean(aggregate_out, "energy_complete", false);
    }
    yyjson_val* boards = worker ? yyjson_obj_get(worker, "boards") : nullptr;
    out.number(aggregate_out, "power_watts", number(boards, "power_watts"));
    out.number(aggregate_out, "efficiency_g_per_joule", number(boards, "rolling_useful_graphs_per_joule"));
    auto* device_array = yyjson_mut_obj_add_arr(out.doc.get(), out.root, "devices");
    std::size_t device_count = 0;
    if (worker) {
        if (auto* devices = yyjson_obj_get(worker, "devices"); yyjson_is_arr(devices)) {
            std::size_t index, max;
            yyjson_val* device;
            yyjson_arr_foreach(devices, index, max, device) {
                if (device_count >= 32 || !yyjson_is_obj(device)) continue;
                ++device_count;
                auto* item = yyjson_mut_obj(out.doc.get());
                yyjson_mut_arr_append(device_array, item);
                auto id = text(device, "id");
                if (id.empty()) id = text(device, "pci");
                if (id.empty()) id = text(device, "name");
                out.string(item, "stable_id", id.empty() ? std::string_view("device-unknown") : id);
                out.string(item, "id", id);
                out.string(item, "uuid", text(device, "uuid"));
                out.string(item, "pci", text(device, "pci"));
                out.string(item, "name", text(device, "name"));
                out.string(item, "backend", text(device, "backend"));
                out.string(item, "architecture", text(device, "architecture"));
                out.string(item, "engine", text(device, "engine"));
                out.string(item, "layout", text(device, "layout"));
                out.string(item, "state", text(device, "state"));
                out.string(item, "guardian_state", text(device, "guardian_state"));
                out.string(item, "guardian_reason", text(device, "guardian_reason"));
                const auto sampled = integer(device, "sampled_unix_ms").value_or(0);
                out.count(item, "sampled_unix_ms", sampled > 0 ? static_cast<std::uint64_t>(sampled) : 0);
                const auto device_state = text(device, "state");
                const bool fresh = device_state != "unavailable" && sampled > 0 &&
                    sampled <= now_ms && now_ms - sampled <= 3000;
                out.boolean(item, "fresh", fresh);
                out.boolean(item, "stale", sampled > 0 && !fresh);
                auto* throughput = out.object(item, "throughput");
                yyjson_val* device_throughput = yyjson_obj_get(device, "throughput");
                yyjson_val* useful = yyjson_is_obj(device_throughput) ? yyjson_obj_get(device_throughput, "useful") : nullptr;
                yyjson_val* solver = yyjson_is_obj(device_throughput) ? yyjson_obj_get(device_throughput, "solver") : nullptr;
                out.number(throughput, "useful_rolling_graphs_per_second", number(useful, "rolling_graphs_per_second"));
                out.number(throughput, "useful_cumulative_graphs_per_second", number(useful, "cumulative_graphs_per_second"));
                out.number(throughput, "solver_rolling_graphs_per_second", number(solver, "rolling_graphs_per_second"));
                out.number(throughput, "solver_cumulative_graphs_per_second", number(solver, "cumulative_graphs_per_second"));
                out.number(item, "power_watts", number(device, "power_watts"));
                out.number(item, "core_temperature_c", number(device, "core_temperature_c"));
                out.number(item, "hotspot_temperature_c", number(device, "hotspot_temperature_c"));
                out.number(item, "memory_temperature_c", number(device, "memory_temperature_c"));
                out.number(item, "utilization_percent", number(device, "utilization_percent"));
                out.number(item, "core_clock_mhz", number(device, "core_clock_mhz"));
                out.number(item, "memory_clock_mhz", number(device, "memory_clock_mhz"));
                out.number(item, "memory_used_gib", number(device, "memory_used_gib"));
                out.number(item, "memory_total_gib", number(device, "memory_total_gib"));
                out.number(item, "efficiency_g_per_joule", number(device, "rolling_useful_graphs_per_joule"));
                auto* shares = yyjson_obj_get(device, "shares");
                if (yyjson_is_obj(shares)) {
                    auto* share_out = out.object(item, "shares");
                    out.count(share_out, "accepted", counter(shares, "accepted"));
                    out.count(share_out, "rejected", counter(shares, "rejected"));
                    out.count(share_out, "stale", counter(shares, "stale"));
                } else {
                    yyjson_mut_obj_add_null(out.doc.get(), item, "shares");
                }
            }
        }
    }
    out.count(aggregate_out, "device_count", device_count);

    auto* guardian_out = out.object(out.root, "guardian");
    yyjson_val* guardian = root ? yyjson_obj_get(root, "guardian") : nullptr;
    out.boolean(guardian_out, "enabled", info.guardian_enabled);
    out.string(guardian_out, "state", text(guardian, "state"));
    out.string(guardian_out, "reason", text(guardian, "reason"));
    out.boolean(guardian_out, "performance_degraded", boolean(guardian, "performance_degraded"));
    auto* watchdog_out = out.object(out.root, "watchdog");
    yyjson_val* watchdog = root ? yyjson_obj_get(root, "watchdog") : nullptr;
    out.boolean(watchdog_out, "enabled", info.watchdog_enabled || boolean(watchdog, "enabled"));
    out.count(watchdog_out, "restarts", counter(watchdog, "restarts"));
    out.count(watchdog_out, "hangs", counter(watchdog, "hangs"));

    auto* ownership = out.object(out.root, "ownership");
    out.string(ownership, "mode", info.role);
    out.boolean(ownership, "mining_active", worker_active);
    yyjson_mut_obj_add_null(out.doc.get(), ownership, "research_active");
    yyjson_mut_obj_add_null(out.doc.get(), ownership, "coordinator_lease");
    out.string(ownership, "visibility", "miner-local");
    out.string(ownership, "note", info.ownership_note.empty()
        ? std::string_view("Coordinator lease and research ownership are not exposed by the existing coordinator interface; no lease is claimed")
        : std::string_view(info.ownership_note));

    yyjson_val* node = root ? yyjson_obj_get(root, "node") : nullptr;
    if (yyjson_is_obj(node))
        yyjson_mut_obj_add_val(out.doc.get(), out.root, "node", yyjson_val_mut_copy(out.doc.get(), node));
    else yyjson_mut_obj_add_null(out.doc.get(), out.root, "node");
    return out.finish();
}

} // namespace tst::coordinator
