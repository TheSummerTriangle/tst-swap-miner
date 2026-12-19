// SPDX-License-Identifier: GPL-3.0-or-later
#include "guardian.hpp"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <thread>

namespace {
using namespace std::chrono_literals;
using namespace tst::guardian;
using tst::supervisor::Action;
void check(bool result, const char* why) {
    if (!result) throw std::runtime_error(why);
}

void temperatures() {
    Options config;
    config.directory = "test";
    config.pci = "00000000:AB:01.0";
    config.limits = {80, 95, 100};
    config.validate();
    check(canonical_pci(config.pci) == "0000:ab:01.0", "PCI address did not normalize");
    ThermalGate gate(config);
    const auto start = Clock::now();
    tst::console::BoardSample readings;
    const auto read = [&](std::chrono::seconds age) {
        readings.sampled_at = start + age;
        return gate.check(readings, start + age);
    };
    check(read(0s).action == Action::pause, "unknown device sensors allowed startup");
    readings.temperature = 70;
    readings.hotspot_c = 90;
    readings.memory_c = 90;
    check(read(1s).action == Action::run, "cool device did not start");
    readings.hotspot_c = 95;
    check(read(2s).reason == "hotspot_hot", "hotspot threshold did not trip");
    readings.hotspot_c = 90;
    readings.memory_c = 96;
    check(read(3s).reason == "cooling", "recovered above a sensor's hysteresis boundary");
    readings.memory_c = 95;
    check(read(4s).action == Action::pause, "resumed on one cool sample");
    check(read(7s).action == Action::run, "three seconds of cool samples did not resume");
    readings.memory_c.reset();
    check(read(8s).action == Action::pause, "missing configured sensor left mining enabled");
    check(read(13s).reason == "temperature_sensor_unavailable", "persistent missing sensor did not stop");
    readings.device_lost = true;
    check(read(14s).reason == "gpu_lost", "lost GPU was treated as temporary cooling");
}

void fan_display_only() {
    Options config;
    config.directory = "test";
    config.pci = "0000:AB:01.0";
    config.limits = {80, 95, 100};
    config.validate();
    ThermalGate gate(config);
    const auto start = Clock::now();
    tst::console::BoardSample readings;
    readings.sampled_at = start;
    readings.temperature = 70;
    readings.hotspot_c = 80;
    readings.memory_c = 85;
    readings.fan_speed_percent = 100;
    readings.fan_count = 2;
    tst::console::FanSample fan;
    fan.index = 0;
    fan.speed_percent = 100;
    fan.speed_rpm = 4000;
    fan.target_percent = 100;
    fan.control_policy = "manual";
    fan.speed_sensor.display_only = true;
    readings.fans = {fan};
    check(gate.check(readings, start).action == Action::run,
          "fan telemetry does not alter cool Guardian decision");
    readings.temperature = 85;
    readings.fan_speed_percent = 0;
    fan.speed_percent = 0;
    fan.speed_rpm = 0;
    readings.fans = {fan};
    readings.sampled_at = start;
    const auto hot = gate.check(readings, start);
    check(hot.action == Action::pause && hot.reason == "core_hot",
          "fan telemetry does not override hot Guardian authority");
}

void operator_pause_safety() {
    const auto root = std::filesystem::temp_directory_path() / ("tst-guardian-pause-" +
        std::to_string(Clock::now().time_since_epoch().count()));
    Options config;
    config.directory = root;
    config.pci = "0000:AB:01.0";
    config.limits = {80, 0, 0};
    config.validate();
    Guardian guardian(config, root / "snapshot", [](std::string_view) {});
    tst::supervisor::Policy policy;
    guardian.attach(policy);
    const auto thermal = policy.gate(false);
    check(thermal.action == Action::pause && thermal.reason == "waiting_for_temperature",
          "missing thermal sensor must block mining");
    check(guardian.pause() && guardian.operator_paused(), "operator pause marker created");
    std::this_thread::sleep_for(260ms);
    const auto paused = policy.gate(false);
    check(paused.action == Action::pause && paused.reason == "waiting_for_temperature",
          "thermal pause reason retained while operator paused");
    check(guardian.resume() && !guardian.operator_paused(), "operator pause marker removed");
    std::this_thread::sleep_for(260ms);
    const auto still = policy.gate(false);
    check(still.action == Action::pause && still.reason == "waiting_for_temperature",
          "operator resume did not override thermal protection");
    tst::supervisor::Outcome outcome;
    guardian.finish(outcome);
    std::filesystem::remove_all(root);
    std::error_code ignored;
    std::filesystem::remove(root, ignored);
}

void checkpoints_and_recovery() {
    const auto root = std::filesystem::temp_directory_path() / ("tst-guardian-tests-" +
        std::to_string(Clock::now().time_since_epoch().count()));
    Options config;
    config.directory = root;
    config.minimum_gps = 15;
    config.graph_limit = 40;
    const auto snapshot = root / "snapshot";
    std::vector<std::string> events;
    Guardian guardian(config, snapshot, [&](std::string_view event) { events.emplace_back(event); });
    tst::supervisor::Policy policy;
    policy.max_restarts = 2;
    guardian.attach(policy);
    std::vector<std::string> first{"worker", "--max-graphs", "40"};
    policy.prepare(first, 0);
    check(first.back() == "3" && first[first.size()-3] == "1", "first partition wrong");
    tst::stratum::Statistics stats;
    stats.graphs_started = stats.graphs_completed = 16;
    stats.accepted = 2;
    checkpoint(snapshot, stats, 10000, true);
    check(policy.gate(true).action == Action::run, "Guardian blocked healthy worker");
    for (auto elapsed : {30000u, 35000u, 40000u}) {
        std::this_thread::sleep_for(260ms);
        ++stats.graphs_completed;
        ++stats.graphs_started;
        checkpoint(snapshot, stats, elapsed, true);
        policy.gate(true);
    }
    check(std::any_of(events.begin(), events.end(), [](const auto& event) {
        return event.find("performance_degraded") != event.npos;
    }), "three low eligible windows did not warn");
    checkpoint(snapshot, stats, 40001, false, "cancelled");
    policy.worker_stopped(130);
    std::vector<std::string> second{"worker", "--max-graphs", "40"};
    policy.prepare(second, 1);
    check(second[2] == "21" && second[second.size()-3] == "2",
          "restart lost graph budget or reused nonce class");
    std::ofstream(guardian.directory() / "pause").close();
    check(policy.gate(false).reason == "operator_pause", "manual pause marker ignored");
    stats.graphs_started = stats.graphs_completed = 21;
    stats.accepted = 3;
    checkpoint(snapshot, stats, 40000, false, "graph_limit");
    policy.worker_stopped(0);
    const auto limit = policy.gate(false);
    check(limit.action == Action::stop && limit.exit_code == 0 && limit.reason == "graph_limit",
          "cumulative graph limit allowed another attempt");
    // Watchdog events are journaled and rotate without expanding live state.
    for (std::size_t i = 0; i < 18000; ++i)
        policy.log("{\"event\":\"watchdog\",\"action\":\"synthetic_regression\",\"restart\":1}");
    check(std::filesystem::exists(guardian.directory() / "diagnostics.jsonl.2") &&
          !std::filesystem::exists(guardian.directory() / "diagnostics.jsonl.3"),
          "diagnostics did not rotate within the retained file count");

    tst::supervisor::Outcome outcome;
    outcome.reason = "worker_exited";
    outcome.exit_code = 0;
    outcome.restarts = 1;
    guardian.finish(outcome);
    check(events.back().find("\"graphs_completed\":40") != std::string::npos &&
          events.back().find("\"accepted\":5") != std::string::npos &&
          events.back().find("\"reason\":\"graph_limit\"") != std::string::npos,
          "cumulative summary lost counters or exit reason");
    std::filesystem::remove_all(root);
}

void checkpoint_faults() {
    const auto root = std::filesystem::temp_directory_path() / ("tst-guardian-faults-" +
        std::to_string(Clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root);
    tst::stratum::Statistics stats;
    stats.graphs_completed = 7;
    stats.accepted = 1;
    const auto snapshot = root / "snapshot";
    checkpoint(snapshot, stats, 100, true);
    check(std::filesystem::is_regular_file(snapshot), "healthy checkpoint missing");
    // A leftover interrupted write is replaced, not appended or duplicated.
    std::ofstream(snapshot.string() + ".tmp") << "interrupted";
    checkpoint(snapshot, stats, 200, true);
    check(!std::filesystem::exists(snapshot.string() + ".tmp"), "interrupted checkpoint temp survived");
    {
        std::ifstream readable(snapshot);
        std::uint64_t elapsed = 0, graphs = 0;
        readable >> elapsed >> graphs;
        check(elapsed == 200 && graphs == 7, "checkpoint replace loses counters");
    }
    // A directory in place of the target must fail closed without throwing or
    // leaving a temporary file behind.
    const auto blocked = root / "blocked";
    std::filesystem::create_directories(blocked);
    checkpoint(blocked, stats, 300, true);
    check(std::filesystem::is_directory(blocked), "failed checkpoint replaced a directory");
    check(!std::filesystem::exists(blocked.string() + ".tmp"), "failed checkpoint leaked a temp file");
    // An unwritable/missing parent must also fail closed.
    checkpoint(root / "missing" / "nested" / "snapshot", stats, 400, true);
    check(!std::filesystem::exists(root / "missing" / "nested" / "snapshot" / "snapshot.tmp"),
          "missing-parent checkpoint leaked state");
    std::filesystem::remove_all(root);
}
}

int main() {
    try {
        temperatures();
        fan_display_only();
        operator_pause_safety();
        checkpoints_and_recovery();
        checkpoint_faults();
        std::cout << "PASS: Guardian thermal, cooldown, checkpoint, diagnostics and performance cases\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
