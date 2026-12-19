// SPDX-License-Identifier: GPL-3.0-or-later
#include "coordinator.hpp"
#include "observatory.hpp"
#include "yyjson.h"
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace tst::observatory;
namespace {
int checks = 0;
void check(bool ok, const char* why) { ++checks; if (!ok) throw std::runtime_error(why); }
using Parsed = std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)>;
Parsed parse(const std::string& text) {
    Parsed doc(yyjson_read(text.data(), text.size(), 0), yyjson_doc_free);
    check(bool(doc), "coordinator JSON is invalid");
    return doc;
}
std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}
std::string envelope(unsigned device_count, bool stale = false, bool missing = false) {
    Snapshot snapshot;
    const auto now = now_ms();
    snapshot.sampled_unix_ms = stale ? now - 10000 : now;
    snapshot.mining.elapsed_ms = 60000;
    snapshot.mining.statistics.useful_graphs_completed = 500;
    snapshot.mining.statistics.solver_graphs_completed = 520;
    snapshot.mining.statistics.accepted = 3;
    snapshot.mining.statistics.rejected = 1;
    snapshot.mining.statistics.remote_stale = 1;
    snapshot.mining.statistics.lost_submissions = 1;
    snapshot.mining.statistics.submissions = 6;
    snapshot.mining.pool_state = tst::stratum::PoolState::active;
    snapshot.useful.rolling = 100.0;
    snapshot.useful.cumulative = 50.0;
    snapshot.guardian_state = "armed";
    snapshot.guardian_reason = "thermal_ok";
    for (unsigned i = 0; i < device_count; ++i) {
        DeviceSample device;
        device.identity.id = "gpu-" + std::to_string(i);
        device.identity.uuid = "GPU-UUID-" + std::to_string(i);
        device.identity.pci = "0000:0" + std::to_string(i + 1) + ":00.0";
        device.identity.name = "Fixture Board " + std::to_string(i);
        device.identity.architecture = "sm_86";
        device.identity.engine = "sch1-64k";
        device.identity.layout = "12G";
        device.state = "active";
        device.guardian_state = "armed";
        device.sampled_unix_ms = stale ? now - 10000 : now;
        device.board.watts = missing ? std::nullopt : std::optional<double>(200.0 + i);
        device.board.temperature = missing ? std::nullopt : std::optional<double>(65.0 + i);
        device.board.joules = missing ? std::nullopt : std::optional<double>(36000.0);
        device.useful.rolling = 100.0 / device_count;
        device.useful.cumulative = 50.0 / device_count;
        device.solver.rolling = 110.0 / device_count;
        device.useful_graphs_per_joule = missing ? std::nullopt : std::optional<double>(0.125);
        device.useful_completed = 100 + i;
        device.solver_completed = 110 + i;
        device.accepted = 2;
        snapshot.devices.push_back(device);
    }
    Store store(true, true);
    store.worker_started(0);
    store.metadata(R"({"profile":"fixture-profile","engine":"sch1","memory_layout":"12g","mode":"supervised","history_enabled":true})");
    store.node(R"({"schema_version":1,"enabled":false,"state":"disabled","available":false})");
    store.worker(json(snapshot));
    return store.response();
}
}

int main() {
    try {
        tst::coordinator::Info info;
        info.platform = "linux";
        info.engine_id = "sch1";
        info.engine_name = "SCH1-64K";
        info.engine_status = "implemented-qualified-single-GPU";
        info.profile = "fixture-profile";
        info.memory_layout = "12g";
        info.guardian_enabled = true;
        info.watchdog_enabled = true;
        info.history_enabled = true;
        const auto host_a = tst::coordinator::stable_host_id();
        const auto host_b = tst::coordinator::stable_host_id();
        check(!host_a.empty() && host_a == host_b && host_a.starts_with("host-"),
              "stable host identity");

        for (const unsigned count : {1u, 2u, 4u, 8u}) {
            const auto document = tst::coordinator::json(envelope(count), info);
            auto parsed = parse(document);
            auto* root = yyjson_doc_get_root(parsed.get());
            check(yyjson_get_uint(yyjson_obj_get(root, "schema_version")) == 1 &&
                  std::string_view(yyjson_get_str(yyjson_obj_get(root, "contract"))) == "tst-miner-coordinator-v1" &&
                  yyjson_is_true(yyjson_obj_get(root, "read_only")), "coordinator contract header");
            auto* host = yyjson_obj_get(root, "host");
            check(std::string_view(yyjson_get_str(yyjson_obj_get(host, "id"))) == host_a,
                  "coordinator host identity stable");
            auto* caps = yyjson_obj_get(root, "capabilities");
            check(yyjson_is_true(yyjson_obj_get(caps, "telemetry")) &&
                  yyjson_is_true(yyjson_obj_get(caps, "device_telemetry")) &&
                  yyjson_is_true(yyjson_obj_get(caps, "engine_identity")) &&
                  yyjson_is_true(yyjson_obj_get(caps, "engine_qualification")) &&
                  yyjson_is_true(yyjson_obj_get(caps, "guardian")) &&
                  yyjson_is_true(yyjson_obj_get(caps, "watchdog")) &&
                  yyjson_is_true(yyjson_obj_get(caps, "history")), "coordinator capabilities");
            auto* ownership_caps = yyjson_obj_get(caps, "ownership");
            check(std::string_view(yyjson_get_str(yyjson_obj_get(ownership_caps, "research"))) == "unavailable" &&
                  std::string_view(yyjson_get_str(yyjson_obj_get(ownership_caps, "coordinator_lease"))) == "unavailable",
                  "coordinator ownership capability visibility");
            auto* devices = yyjson_obj_get(root, "devices");
            check(yyjson_arr_size(devices) == count, "coordinator device count");
            auto* first = yyjson_arr_get(devices, 0);
            check(std::string_view(yyjson_get_str(yyjson_obj_get(first, "stable_id"))) == "gpu-0" &&
                  std::string_view(yyjson_get_str(yyjson_obj_get(first, "uuid"))) == "GPU-UUID-0" &&
                  std::string_view(yyjson_get_str(yyjson_obj_get(first, "engine"))) == "sch1-64k" &&
                  std::string_view(yyjson_get_str(yyjson_obj_get(first, "architecture"))) == "sm_86",
                  "coordinator stable device identity and engine");
            auto* aggregate = yyjson_obj_get(root, "aggregate");
            check(yyjson_get_uint(yyjson_obj_get(aggregate, "device_count")) == count &&
                  yyjson_get_uint(yyjson_obj_get(aggregate, "accepted")) == 3 &&
                  yyjson_get_uint(yyjson_obj_get(aggregate, "rejected")) == 1 &&
                  yyjson_get_uint(yyjson_obj_get(aggregate, "stale")) == 1 &&
                  yyjson_get_uint(yyjson_obj_get(aggregate, "lost")) == 1,
                  "coordinator aggregate counters");
            auto* health = yyjson_obj_get(root, "health");
            auto* freshness = yyjson_obj_get(root, "freshness");
            check(yyjson_is_true(yyjson_obj_get(health, "fresh")) &&
                  yyjson_is_true(yyjson_obj_get(freshness, "fresh")) &&
                  yyjson_is_false(yyjson_obj_get(freshness, "stale")), "coordinator fresh state");
            auto* engine = yyjson_obj_get(root, "engine");
            check(std::string_view(yyjson_get_str(yyjson_obj_get(engine, "name"))) == "SCH1-64K" &&
                  std::string_view(yyjson_get_str(yyjson_obj_get(engine, "qualification"))) == "implemented-qualified-single-GPU",
                  "coordinator engine qualification");
            auto* guardian = yyjson_obj_get(root, "guardian");
            auto* watchdog = yyjson_obj_get(root, "watchdog");
            check(std::string_view(yyjson_get_str(yyjson_obj_get(guardian, "state"))) == "armed" &&
                  yyjson_is_true(yyjson_obj_get(watchdog, "enabled")), "coordinator guardian/watchdog");
            auto* ownership = yyjson_obj_get(root, "ownership");
            check(yyjson_is_true(yyjson_obj_get(ownership, "mining_active")) &&
                  yyjson_is_null(yyjson_obj_get(ownership, "research_active")) &&
                  yyjson_is_null(yyjson_obj_get(ownership, "coordinator_lease")),
                  "coordinator ownership does not fabricate research or lease state");
            auto* unavailable = yyjson_obj_get(root, "unavailable");
            bool has_research = false;
            std::size_t index, max;
            yyjson_val* item;
            yyjson_arr_foreach(unavailable, index, max, item)
                if (std::string_view(yyjson_get_str(item)) == "research_ownership") has_research = true;
            check(has_research, "coordinator unavailable list");
        }

        const auto stale_doc = parse(tst::coordinator::json(envelope(2, true), info));
        auto* stale_root = yyjson_doc_get_root(stale_doc.get());
        check(yyjson_is_false(yyjson_obj_get(yyjson_obj_get(stale_root, "health"), "fresh")) &&
              yyjson_is_true(yyjson_obj_get(yyjson_obj_get(stale_root, "freshness"), "stale")) &&
              yyjson_is_false(yyjson_obj_get(yyjson_arr_get(yyjson_obj_get(stale_root, "devices"), 0), "fresh")),
              "coordinator stale telemetry marked");
        const auto missing_doc = parse(tst::coordinator::json(envelope(2, false, true), info));
        auto* missing_device = yyjson_arr_get(yyjson_obj_get(yyjson_doc_get_root(missing_doc.get()), "devices"), 0);
        check(yyjson_is_null(yyjson_obj_get(missing_device, "power_watts")) &&
              yyjson_is_null(yyjson_obj_get(missing_device, "core_temperature_c")) &&
              yyjson_is_null(yyjson_obj_get(missing_device, "efficiency_g_per_joule")),
              "coordinator missing measurements stay null");
        auto* unavailable_device = yyjson_arr_get(yyjson_obj_get(yyjson_doc_get_root(missing_doc.get()), "devices"), 0);
        check(unavailable_device != nullptr, "device serialized");
        const auto no_worker = tst::coordinator::json(R"({"schema_version":1,"session":{"worker_active":false,"worker_fresh":false},"worker":null})", info);
        auto no_worker_doc = parse(no_worker);
        auto* no_worker_root = yyjson_doc_get_root(no_worker_doc.get());
        check(yyjson_arr_size(yyjson_obj_get(no_worker_root, "devices")) == 0 &&
              yyjson_is_false(yyjson_obj_get(yyjson_obj_get(no_worker_root, "health"), "worker_active")),
              "coordinator missing worker handled");
        auto* no_worker_unavailable = yyjson_obj_get(no_worker_root, "unavailable");
        bool worker_unavailable = false;
        std::size_t index, max;
        yyjson_val* item;
        yyjson_arr_foreach(no_worker_unavailable, index, max, item)
            if (std::string_view(yyjson_get_str(item)) == "telemetry_worker_snapshot") worker_unavailable = true;
        check(worker_unavailable, "missing worker capability listed");
        info.host_id = "custom-host-01";
        auto override_doc = parse(tst::coordinator::json(envelope(1), info));
        check(std::string_view(yyjson_get_str(yyjson_obj_get(yyjson_obj_get(yyjson_doc_get_root(override_doc.get()), "host"), "id"))) == "custom-host-01",
              "coordinator host id override");
        std::cout << "PASS: " << checks << " coordinator contract, simulated devices and freshness assertions\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
