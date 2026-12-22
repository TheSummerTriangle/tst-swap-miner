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
    check(gate.vram_protection().state == "fault" &&
          gate.vram_protection().reason == "gpu_lost",
          "lost GPU did not report VRAM fault state");
}

void vram_junction_protection() {
    const auto make_qualified = [](const Clock::time_point& start) {
        tst::console::BoardSample readings;
        readings.sampled_at = start;
        readings.memory_junction_c = 80.0;
        readings.memory_junction_sensor.source = "nvapi:GetThermalSensors[ch9]";
        readings.memory_junction_sensor.validity = "valid";
        readings.memory_junction_sensor.qualification = "reference_physically_correlated";
        readings.memory_junction_sensor.freshness = "collection_time_only";
        readings.memory_junction_sensor.display_only = false;
        readings.advanced_thermal.enabled = true;
        readings.advanced_thermal.state = "available";
        readings.advanced_thermal.driver_stack = "conventional_nvidia";
        readings.advanced_thermal.driver_version = "620.70.10";
        readings.advanced_thermal.driver_compatibility =
            "qualified_linux_conventional_620.70.10";
        readings.advanced_thermal.qualification = "reference_physically_correlated";
        return readings;
    };

    Options config;
    config.directory = "test";
    config.pci = "0000:AB:01.0";
    config.memory_junction_c = 0; // automatic when reliable qualified telemetry is present
    config.validate();
    ThermalGate gate(config);
    const auto start = Clock::now();
    tst::console::BoardSample readings;
    readings.sampled_at = start;
    check(gate.check(readings, start).action == Action::run,
          "unsupported memory junction must not block automatic mode");
    check(gate.vram_protection().state == "unsupported",
          "unsupported memory junction was not reported explicitly");
    check(gate.vram_protection().state != "armed",
          "unsupported memory junction was reported armed");

    readings = make_qualified(start);
    readings.sampled_at = start + 1s;
    check(gate.check(readings, start + 1s).action == Action::run,
          "reliable cool memory junction did not arm automatic protection");
    check(gate.vram_protection().state == "armed" &&
          gate.vram_protection().mode == "auto" &&
          gate.vram_protection().limit_c == 95,
          "automatic VRAM threshold or status mismatch");
    readings.memory_junction_c = 95.0;
    readings.sampled_at = start + 2s;
    auto decision = gate.check(readings, start + 2s);
    check(decision.action == Action::pause && decision.reason == "memory_junction_hot",
          "memory junction threshold did not pause");
    check(gate.vram_protection().state == "cooling" &&
          gate.vram_protection().reason == "memory_junction_hot",
          "hot memory junction did not report cooling protection state");
    readings.memory_junction_c = 90.5;
    readings.sampled_at = start + 3s;
    check(gate.check(readings, start + 3s).reason == "cooling",
          "resumed above memory junction hysteresis");
    check(gate.vram_protection().state == "cooling",
          "cooling memory junction did not keep cooling state");
    readings.memory_junction_c = 90.0;
    readings.sampled_at = start + 4s;
    check(gate.check(readings, start + 4s).action == Action::pause,
          "resumed before three cool seconds");
    readings.sampled_at = start + 7s;
    check(gate.check(readings, start + 7s).action == Action::run,
          "cool memory junction did not resume after hysteresis window");
    check(gate.vram_protection().state == "armed",
          "cooled memory junction did not return to armed state");
    readings.memory_junction_sensor.validity = "stale";
    readings.sampled_at = start + 8s;
    decision = gate.check(readings, start + 8s);
    check(decision.action == Action::pause && decision.reason == "memory_junction_stale",
          "stale armed memory junction did not pause explicitly");
    check(gate.vram_protection().state == "stale",
          "stale VRAM telemetry state not exposed");

    // Explicit threshold on a fresh gate: unsupported/missing telemetry is
    // fail-safe after the normal five-second sensor grace period.
    Options explicit_config = config;
    explicit_config.memory_junction_c = 90;
    explicit_config.validate();
    ThermalGate explicit_gate(explicit_config);
    tst::console::BoardSample missing;
    missing.sampled_at = start;
    check(explicit_gate.check(missing, start).reason == "memory_junction_unavailable",
          "explicit memory junction limit accepted unsupported telemetry");
    missing.sampled_at = start + 5s;
    check(explicit_gate.check(missing, start + 5s).action == Action::stop &&
          explicit_gate.check(missing, start + 5s).reason == "memory_junction_unavailable",
          "persistent missing memory junction did not stop safely");

    // Unqualified driver mappings, display-only readings and invalid
    // qualification combinations must never become safety-authoritative.
    auto unqualified = make_qualified(start);
    unqualified.memory_junction_sensor.qualification =
        "reference_physically_correlated_unqualified_driver";
    unqualified.memory_junction_sensor.display_only = true;
    unqualified.advanced_thermal.driver_compatibility = "unqualified_driver";
    unqualified.advanced_thermal.qualification =
        "reference_physically_correlated_unqualified_driver";
    unqualified.sampled_at = start + 9s;
    {
        ThermalGate unqualified_gate(config);
        check(unqualified_gate.check(unqualified, start + 9s).action == Action::run &&
              unqualified_gate.vram_protection().state == "unsupported",
              "unqualified driver memory junction armed VRAM protection");
    }
    auto display_only = make_qualified(start);
    display_only.memory_junction_sensor.display_only = true;
    display_only.sampled_at = start + 9s;
    {
        ThermalGate display_only_gate(config);
        check(display_only_gate.check(display_only, start + 9s).action == Action::run &&
              display_only_gate.vram_protection().state == "unsupported" &&
              display_only_gate.vram_protection().reason == "memory_junction_display_only",
              "display-only memory junction armed VRAM protection");
    }
    auto unqualified_provider = make_qualified(start);
    unqualified_provider.memory_junction_sensor.display_only = false;
    unqualified_provider.advanced_thermal.driver_compatibility = "unqualified_driver";
    unqualified_provider.advanced_thermal.qualification =
        "reference_physically_correlated_unqualified_driver";
    unqualified_provider.sampled_at = start + 9s;
    {
        ThermalGate provider_gate(config);
        check(provider_gate.check(unqualified_provider, start + 9s).action == Action::run &&
              provider_gate.vram_protection().state == "unsupported",
              "unqualified provider mapping armed VRAM protection");
    }
    {
        ThermalGate explicit_unqualified_gate(explicit_config);
        const auto pause = explicit_unqualified_gate.check(unqualified, start + 9s);
        check(pause.action == Action::pause && pause.reason == "memory_junction_unavailable",
              "explicit limit accepted unqualified memory junction telemetry");
        check(explicit_unqualified_gate.check(unqualified, start + 14s).action == Action::stop,
              "explicit limit did not fail closed on persistent unqualified telemetry");
    }
    {
        auto fault = make_qualified(start);
        fault.device_lost = true;
        fault.availability = "device_lost";
        fault.sampled_at = start + 15s;
        ThermalGate fault_gate(config);
        const auto lost = fault_gate.check(fault, start + 15s);
        check(lost.action == Action::stop && lost.reason == "gpu_lost",
              "device loss did not stop Guardian");
        check(fault_gate.vram_protection().state == "fault" &&
              fault_gate.vram_protection().reason == "gpu_lost",
              "device loss did not report VRAM protection fault");
    }
    // AUDIT-002 T-4: once automatic protection has armed from qualified
    // telemetry, a later downgrade to display-only or unqualified-driver
    // telemetry must fail closed (pause, then stop), never silently disarm.
    const auto downgrade_case = [&](const char* label, auto mutate) {
        ThermalGate armed_gate(config);
        auto sample = make_qualified(start);
        sample.sampled_at = start + 20s;
        check(armed_gate.check(sample, start + 20s).action == Action::run &&
                  armed_gate.vram_protection().state == "armed",
              "downgrade case did not arm from qualified telemetry");
        mutate(sample);
        sample.sampled_at = start + 21s;
        const auto pause = armed_gate.check(sample, start + 21s);
        check(pause.action == Action::pause && pause.reason == "memory_junction_unavailable",
              label);
        check(armed_gate.vram_protection().state == "unsupported" &&
                  armed_gate.vram_protection().limit_c == 95,
              "downgraded armed VRAM protection was not reported with its armed limit");
        sample.sampled_at = start + 26s;
        check(armed_gate.check(sample, start + 26s).action == Action::stop, label);
    };
    downgrade_case("armed protection did not fail closed on display-only downgrade",
                   [](tst::console::BoardSample& sample) {
                       sample.memory_junction_sensor.display_only = true;
                   });
    downgrade_case("armed protection did not fail closed on unqualified-driver downgrade",
                   [](tst::console::BoardSample& sample) {
                       sample.memory_junction_sensor.qualification =
                           "reference_physically_correlated_unqualified_driver";
                       sample.memory_junction_sensor.display_only = true;
                       sample.advanced_thermal.driver_compatibility = "unqualified_driver";
                       sample.advanced_thermal.qualification =
                           "reference_physically_correlated_unqualified_driver";
                   });
    // Defence in depth: a gate constructed with thermal limits but without a
    // PCI address (bypassing Options::validate) must never report "run" on an
    // empty sample.
    {
        Options no_pci;
        no_pci.directory = "test";
        no_pci.limits = {80, 0, 0};
        ThermalGate no_pci_gate(no_pci);
        const auto empty = no_pci_gate.check(tst::console::BoardSample{}, start);
        check(empty.action != Action::run,
              "thermal limits without a PCI address failed open on an empty sample");
        Options no_pci_junction;
        no_pci_junction.directory = "test";
        no_pci_junction.memory_junction_c = 90;
        ThermalGate no_pci_junction_gate(no_pci_junction);
        check(no_pci_junction_gate.check(tst::console::BoardSample{}, start).action != Action::run,
              "explicit VRAM limit without a PCI address failed open on an empty sample");
        Options unconfigured;
        unconfigured.directory = "test";
        ThermalGate unconfigured_gate(unconfigured);
        check(unconfigured_gate.check(tst::console::BoardSample{}, start).action == Action::run &&
                  unconfigured_gate.vram_protection().state == "disabled",
              "Guardian without PCI or limits did not report VRAM protection disabled");
    }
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
    stats.solver_retries = 3;
    stats.solver_fallbacks = 2;
    stats.solver_fault_mask = 2;
    stats.productive_health = {tst::stratum::ProductiveState::degraded,
                               "sustained_solver_fallback", 0.8, 13.7};
    checkpoint(snapshot, stats, 15000, true, "sustained_solver_fallback");
    std::this_thread::sleep_for(260ms);
    policy.gate(true);
    {
        std::ifstream journal(guardian.directory() / "diagnostics.jsonl");
        std::string content((std::istreambuf_iterator<char>(journal)),
                            std::istreambuf_iterator<char>());
        check(content.find("\"event\":\"solver_health\"") != std::string::npos &&
              content.find("\"action\":\"degraded\"") != std::string::npos &&
              content.find("\"solver_retries\":3") != std::string::npos &&
              content.find("\"solver_fault_mask\":2") != std::string::npos,
              "Guardian did not journal solver degradation counters");
    }
    stats.productive_health = {tst::stratum::ProductiveState::mining,
                               "productive_progress", 13.7, 13.7};
    checkpoint(snapshot, stats, 20000, true, "productive_progress");
    std::this_thread::sleep_for(260ms);
    policy.gate(true);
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
        vram_junction_protection();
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
