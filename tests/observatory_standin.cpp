// SPDX-License-Identifier: GPL-3.0-or-later
#include "coordinator.hpp"
#include "monitor_api.hpp"
#include "node_monitor.hpp"
#include "observatory.hpp"
#include "stats_store.hpp"
#include <atomic>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace {
std::atomic<bool> stop_requested{false};
void signal_handler(int) { stop_requested.store(true); }
std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}
tst::observatory::Snapshot make_snapshot(unsigned devices, const std::string& mode) {
    tst::observatory::Snapshot snapshot;
    const auto now = now_ms();
    const bool stale = mode == "stale";
    const bool missing = mode == "missing";
    snapshot.sampled_unix_ms = stale ? now - 10000 : now;
    snapshot.mining.elapsed_ms = 60000;
    snapshot.mining.statistics.useful_graphs_completed = 500;
    snapshot.mining.statistics.solver_graphs_completed = 540;
    snapshot.mining.statistics.accepted = 3;
    snapshot.mining.statistics.rejected = 1;
    snapshot.mining.statistics.remote_stale = 1;
    snapshot.mining.statistics.lost_submissions = 1;
    snapshot.mining.statistics.submissions = 6;
    snapshot.mining.statistics.solutions = 7;
    snapshot.mining.statistics.share_latency_ms = 37;
    snapshot.mining.pool_state = tst::stratum::PoolState::active;
    snapshot.rolling_seconds = 10.0;
    snapshot.useful.rolling = 100.0;
    snapshot.useful.cumulative = 50.0;
    snapshot.guardian_state = "armed";
    snapshot.guardian_reason = "thermal_ok";
    for (unsigned i = 0; i < devices; ++i) {
        tst::observatory::DeviceSample device;
        device.identity.id = "gpu-" + std::to_string(i);
        device.identity.uuid = "GPU-FIXTURE-" + std::to_string(i);
        device.identity.pci = "0000:0" + std::to_string(i + 1) + ":00.0";
        device.identity.name = "Fixture Board " + std::to_string(i);
        device.identity.architecture = "sm_86";
        device.identity.engine = "sch1-64k";
        device.identity.layout = "12G";
        device.state = missing && i + 1 == devices ? "unavailable" : "active";
        device.guardian_state = device.state == "active" ? "armed" : "paused";
        device.guardian_reason = device.state == "active" ? "" : "sensor_unavailable";
        device.sampled_unix_ms = stale && i == 1 ? now - 20000 : snapshot.sampled_unix_ms;
        if (!missing) {
            device.board.watts = 200.0 + i;
            device.board.temperature = 65.0 + i;
            device.board.hotspot_c = 72.0 + i;
            device.board.memory_c = 68.0 + i;
            device.board.utilization = 91.0;
            device.board.core_mhz = 1900.0;
            device.board.memory_mhz = 9500.0;
            device.board.used_gib = 2.0 + i * 0.1;
            device.board.total_gib = 12.0;
            device.board.joules = 36000.0;
            device.board.fan_speed_percent = 70.0 + static_cast<double>(i);
            device.board.fan_count = 1;
            device.board.fan_sampled_unix_ms = now;
            auto fan_sensor = [](std::string source) {
                tst::console::SensorInfo info;
                info.source = std::move(source);
                info.validity = "valid";
                info.qualification = "vendor_reported";
                info.freshness = "collection_time_only";
                info.display_only = true;
                return info;
            };
            device.board.fan_speed_sensor = fan_sensor("nvmlDeviceGetFanSpeed");
            device.board.fan_count_sensor = fan_sensor("nvmlDeviceGetNumFans");
            tst::console::FanSample fan;
            fan.index = 0;
            fan.speed_percent = device.board.fan_speed_percent;
            fan.speed_rpm = 2000.0 + static_cast<double>(i) * 10.0;
            fan.target_percent = 70.0;
            fan.control_policy = "automatic";
            fan.speed_sensor = fan_sensor("nvmlDeviceGetFanSpeed_v2");
            fan.rpm_sensor = fan_sensor("nvmlDeviceGetFanSpeedRPM");
            fan.target_sensor = fan_sensor("nvmlDeviceGetTargetFanSpeed");
            fan.policy_sensor = fan_sensor("nvmlDeviceGetFanControlPolicy_v2");
            device.board.fans = {fan};
            device.useful_graphs_per_joule = 0.125;
        }
        device.rolling_seconds = 10.0;
        device.useful.rolling = 100.0 / devices;
        device.useful.cumulative = 50.0 / devices;
        device.solver.rolling = 110.0 / devices;
        device.useful_completed = 100 + i;
        device.solver_completed = 110 + i;
        device.accepted = i + 1;
        device.rejected = i % 2;
        device.stale = i % 3;
        snapshot.devices.push_back(device);
    }
    return snapshot;
}
std::string synthetic_node() {
    return R"({
      "schema_version":1,"enabled":true,"source":"swap_node_json_rpc","read_only":true,
      "available":true,"reachable":true,"fresh":true,"stale":false,"state":"synced",
      "poll_interval_ms":10000,"confirmation_threshold":6,
      "network":{"nettype":"mainnet","version":"3.4.1","offline":false,"top_block_hash":"fixture-top"},
      "height":12346,"target_height":12346,"synchronized":true,"difficulty":"0x2",
      "difficulty_top64":0,"tx_count":10,"tx_pool_size":0,"alt_blocks_count":0,
      "peers":{"outgoing":4,"incoming":2},
      "blocks":{"candidates":{"status":"unavailable","count":null,
          "reason":"MicroPool and Swap node read-only interfaces do not report per-share block candidate status; ordinary accepted shares are never promoted to candidates"},
        "node_accepted":{"status":"observed_chain_blocks","source":"node_read_only","attribution":"unavailable","observed_total":2,"reorgs":0},
        "observed":[
          {"height":12344,"hash":"fixture-block-a","timestamp":"1","difficulty":"0x2","difficulty_top64":"0","pow_hash":"","orphan_status":false,"accepted_by_node":true,"source":"node_read_only","attribution":"unavailable","confirmations":2,"confirmed":false},
          {"height":12345,"hash":"fixture-block-b","timestamp":"2","difficulty":"0x2","difficulty_top64":"0","pow_hash":"","orphan_status":false,"accepted_by_node":true,"source":"node_read_only","attribution":"unavailable","confirmations":1,"confirmed":false}
        ]},
      "pool_integration":{"status":"unavailable","reason":"MicroPool exposes no read-only status, connected-worker or pool-wide performance API"},
      "unavailable":["pool_worker_statistics","pool_wide_performance","block_candidate_status","miner_block_attribution"]
    })";
}
}

int main(int argc, char** argv) {
    try {
        unsigned port = 0, devices = 4, history_samples = 24, duration_ms = 0;
        std::string mode = "fresh";
        std::filesystem::path stats_path;
        double electricity = 0.25;
        std::string currency = "USD";
        bool node_enabled = false;
        for (int i = 1; i < argc; ++i) {
            const std::string_view key(argv[i]);
            if (key == "--node") { node_enabled = true; continue; }
            if (i + 1 >= argc) throw std::invalid_argument("missing value for " + std::string(key));
            const std::string value(argv[++i]);
            if (key == "--port") port = static_cast<unsigned>(std::stoul(value));
            else if (key == "--devices") devices = static_cast<unsigned>(std::stoul(value));
            else if (key == "--mode") mode = value;
            else if (key == "--stats") stats_path = value;
            else if (key == "--electricity") electricity = std::stod(value);
            else if (key == "--currency") currency = value;
            else if (key == "--history-samples") history_samples = static_cast<unsigned>(std::stoul(value));
            else if (key == "--duration-ms") duration_ms = static_cast<unsigned>(std::stoul(value));
            else throw std::invalid_argument("unknown option " + std::string(key));
        }
        if (port < 1024 || port > 65535) throw std::invalid_argument("invalid port");
        if (devices < 1 || devices > 8) throw std::invalid_argument("devices must be 1-8");
        if (stats_path.empty()) {
            stats_path = std::filesystem::temp_directory_path() /
                ("tst-observatory-standin-" + std::to_string(now_ms()) + ".json");
        }
        std::signal(SIGINT, signal_handler);
        std::signal(SIGTERM, signal_handler);
        auto stats_store = std::make_unique<tst::stats::Store>(stats_path);
        stats_store->load();
        stats_store->configure_history(1000, 60000, 64);
        stats_store->set_electricity(electricity, currency);
        stats_store->set_history_enabled(true);
        const auto now = now_ms();
        tst::observatory::AttemptTotals attempt;
        attempt.graphs_completed = 100;
        attempt.solver_completed = 110;
        attempt.accepted = 2;
        attempt.submissions = 2;
        attempt.elapsed_ms = 60000;
        stats_store->begin_session(now - 120000, "session-standin-a");
        stats_store->record_attempt(0, attempt);
        stats_store->finish_session("duration_limit", now - 60000);
        stats_store->begin_session(now - 50000, "session-standin-b");
        for (unsigned i = 0; i < history_samples; ++i) {
            tst::stats::HistorySample sample;
            sample.t_unix_ms = now - static_cast<std::int64_t>(history_samples - i) * 1000;
            sample.session_id = "session-standin-b";
            sample.telemetry_available = true;
            sample.uptime_ms = 50000 + i * 1000;
            sample.useful_gps = 90.0 + (i % 5);
            sample.solver_gps = 100.0 + (i % 4);
            sample.rolling_seconds = 10.0;
            sample.accepted = i / 2;
            sample.rejected = i % 3 == 0 ? 1 : 0;
            sample.stale = i % 5 == 0 ? 1 : 0;
            sample.lost = 0;
            sample.submissions = sample.accepted.value() + sample.rejected.value() + sample.stale.value();
            sample.power_watts = 410.0 + (i % 3) * 2;
            sample.core_temperature_c = 66.0 + (i % 4);
            sample.hotspot_temperature_c = 73.0 + (i % 3);
            sample.memory_temperature_c = 69.0 + (i % 2);
            sample.efficiency_g_per_joule = 0.21;
            sample.share_latency_ms = 35 + (i % 7);
            sample.energy_joules = static_cast<double>(i + 1) * 36000.0;
            sample.energy_complete = true;
            sample.pool_state = "active";
            sample.worker_active = true;
            sample.worker_fresh = true;
            tst::stats::HistoryDevice device;
            device.id = "gpu-0";
            device.name = "Fixture Board 0";
            device.state = "active";
            device.useful_gps = sample.useful_gps;
            device.power_watts = sample.power_watts;
            device.core_temperature_c = sample.core_temperature_c;
            device.hotspot_temperature_c = sample.hotspot_temperature_c;
            device.memory_temperature_c = sample.memory_temperature_c;
            device.efficiency_g_per_joule = sample.efficiency_g_per_joule;
            device.accepted = sample.accepted;
            device.fresh = true;
            sample.devices.push_back(device);
            stats_store->record_history_sample(sample);
        }
        stats_store->save();

        auto store = std::make_unique<tst::observatory::Store>(true, true);
        store->metadata(R"({"profile":"fixture-profile","engine":"sch1","memory_layout":"12g","mode":"supervised","history_enabled":true})");
        if (node_enabled) store->node(synthetic_node());
        else store->node(tst::node::disabled_json("node monitoring disabled by configuration"));
        if (mode != "empty") {
            store->worker_started(0);
            store->worker(tst::observatory::json(make_snapshot(devices, mode)));
        }
        tst::coordinator::Info info;
        info.host_id = "fixture-host-01";
        info.platform = "linux";
        info.role = "mining";
        info.engine_id = "sch1";
        info.engine_name = "SCH1-64K";
        info.engine_status = "implemented-qualified-single-GPU";
        info.profile = "fixture-profile";
        info.memory_layout = "12g";
        info.guardian_enabled = true;
        info.watchdog_enabled = true;
        info.node_enabled = node_enabled;
        info.history_enabled = true;
        std::mutex stats_mutex;
        tst::observatory::ApiOptions options;
        options.electricity_rate_per_kwh = electricity;
        options.currency = currency;
        options.history_json = [&]() -> std::string {
            std::lock_guard lock(stats_mutex);
            return stats_store->history_json();
        };
        options.history_csv = [&]() -> std::string {
            std::lock_guard lock(stats_mutex);
            return stats_store->history_csv();
        };
        options.statistics_json = [&]() -> std::string {
            std::lock_guard lock(stats_mutex);
            return stats_store->json();
        };
        options.coordinator_json = [&]() -> std::string {
            return tst::coordinator::json(store->response(), info);
        };
        tst::observatory::MonitorApi monitor(port, *store, {}, std::move(options));
        const auto started = std::chrono::steady_clock::now();
        auto last_refresh = started;
        while (!stop_requested.load()) {
            if (duration_ms && std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(duration_ms))
                break;
            if (mode == "fresh" && std::chrono::steady_clock::now() - last_refresh >= std::chrono::milliseconds(500)) {
                store->worker(tst::observatory::json(make_snapshot(devices, mode)));
                last_refresh = std::chrono::steady_clock::now();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "observatory standin: " << error.what() << '\n';
        return 2;
    }
}
