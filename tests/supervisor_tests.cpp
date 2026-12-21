// SPDX-License-Identifier: GPL-3.0-or-later
#include "tst/supervisor.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace std::chrono_literals;
using namespace tst::supervisor;

void check(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}

int worker(int argc, char** argv) {
    const std::string_view mode(argv[1]);
    const std::string path(argv[2]);
    if (mode == "config") return 2;
    if (mode == "fault") return 4;
    if (mode == "productive_failure") return 7;
    if (mode == "productive_recover_once") {
        if (!std::filesystem::exists(path + ".recovered")) {
            std::ofstream(path + ".recovered").close();
            return 7;
        }
        return 0;
    }
    if (mode == "slow_fallback_heartbeat") {
        for (unsigned i = 0; i < 10; ++i) { heartbeat(path); std::this_thread::sleep_for(100ms); }
        return 0;
    }
    if (mode == "recover") {
        if (!std::filesystem::exists(path + ".hung")) {
            std::ofstream(path + ".hung").close();
            std::this_thread::sleep_for(10s);
            return 4;
        }
        return argc == 3 ? 0 : 2; // An unlimited restart must omit --duration-ms.
    }
    if (mode == "duration") {
        if (argc != 5 || std::string_view(argv[3]) != "--duration-ms") return 2;
        const auto remaining = std::stoul(argv[4]);
        if (!std::filesystem::exists(path + ".budget")) {
            std::ofstream(path + ".budget") << remaining;
            std::this_thread::sleep_for(60ms);
            return 4;
        }
        unsigned original = 0;
        std::ifstream(path + ".budget") >> original;
        return remaining > 0 && remaining < original ? 0 : 2;
    }
    if (mode == "cancel") {
        const auto until = std::chrono::steady_clock::now() + 10s;
        while (std::chrono::steady_clock::now() < until) {
            heartbeat(path);
            if (stop_requested(path)) {
                std::ofstream(path + ".cancelled").close();
                return 130;
            }
            std::this_thread::sleep_for(25ms);
        }
        return 4;
    }
    return 2;
}
}

int main(int argc, char** argv) {
    try {
        if (argc >= 3) return worker(argc, argv);
        const auto root = std::filesystem::temp_directory_path() /
            ("tst-supervisor-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(root);
        const auto path = (root / "heartbeat").string();
        const auto exe = self_executable();
        Policy policy;
        policy.timeout_ms = 1000;
        policy.max_restarts = 2;
        policy.backoff_initial_ms = 10;
        policy.backoff_max_ms = 20;

        policy.timeout_ms = 350;
        auto outcome = run({exe, "slow_fallback_heartbeat", path}, path, {}, "--duration-ms", policy);
        check(outcome.exit_code == 0 && outcome.hangs == 0 && outcome.restarts == 0,
              "regular heartbeat must satisfy legacy liveness watchdog even during degraded work");
        if (argc == 2 && std::string_view(argv[1]) == "--legacy-heartbeat-probe") {
            std::filesystem::remove_all(root);
            std::cout << "PASS: slow fallback heartbeat satisfied watchdog without restart\n";
            return 0;
        }
        // Sustained degradation requests bounded solver reinitialization with
        // a cooldown; repeated failure stops safely without a restart storm.
        policy.max_solver_recoveries = 2;
        policy.solver_recovery_cooldown_initial_ms = 5;
        policy.solver_recovery_cooldown_max_ms = 10;
        std::vector<std::string> recovery_events;
        const auto base_log = policy.log;
        policy.log = [&](std::string_view event) {
            recovery_events.emplace_back(event);
            if (base_log) base_log(event);
        };
        outcome = run({exe, "productive_failure", path}, path, {}, "--duration-ms", policy);
        check(outcome.exit_code == 7 && outcome.reason == "solver_recovery_failed" &&
              outcome.recoveries == 2 && outcome.restarts == 2,
              "sustained solver failure must exhaust bounded recovery and stop");
        std::size_t recovery_logs = 0, failure_logs = 0;
        for (const auto& event : recovery_events) {
            if (event.find("\"action\":\"solver_recovery\"") != std::string::npos) ++recovery_logs;
            if (event.find("\"action\":\"recovery_failed\"") != std::string::npos) ++failure_logs;
        }
        check(recovery_logs == 2 && failure_logs == 1,
              "solver recovery diagnostics missing attempt or terminal event");
        std::error_code ignored_path;
        std::filesystem::remove(path + ".recovered", ignored_path);
        outcome = run({exe, "productive_recover_once", path}, path, {}, "--duration-ms", policy);
        check(outcome.exit_code == 0 && outcome.recoveries == 1 && outcome.restarts == 1,
              "successful solver reinitialization did not preserve the session");
        // Guardian thermal/safety gates still take precedence after a solver
        // recovery request; no replacement worker may spawn while stopped.
        std::filesystem::remove(path + ".recovered", ignored_path);
        unsigned recovery_stops = 0;
        policy.worker_stopped = [&](int code) { if (code == 7) ++recovery_stops; };
        policy.gate = [&](bool running) -> Gate {
            if (!running && recovery_stops) return {Action::stop, "memory_junction_hot", 5};
            return {};
        };
        outcome = run({exe, "productive_recover_once", path}, path, {}, "--duration-ms", policy);
        check(outcome.reason == "memory_junction_hot" && outcome.exit_code == 5 &&
              outcome.recoveries == 1 && outcome.restarts == 0,
              "solver recovery bypassed Guardian thermal stop");
        policy.gate = {};
        policy.worker_stopped = {};
        policy.log = base_log;
        policy.timeout_ms = 1000;
        outcome = run({exe, "recover", path}, path, {}, "--duration-ms", policy);
        check(outcome.exit_code == 0 && outcome.restarts == 1 && outcome.hangs == 1,
              "hung unlimited worker was not restarted without a duration");

        policy.timeout_ms = 5000;
        outcome = run({exe, "duration", path, "--duration-ms", "86400000"}, path, 86400000,
                      "--duration-ms", policy);
        check(outcome.exit_code == 0 && outcome.restarts == 1 && outcome.hangs == 0,
              "explicit duration budget was not reduced after restart");

        outcome = run({exe, "fault", path}, path, {}, "--duration-ms", policy);
        check(outcome.exit_code == 4 && outcome.restarts == 2, "restart cap not enforced");

        outcome = run({exe, "config", path}, path, {}, "--duration-ms", policy);
        check(outcome.exit_code == 2 && outcome.restarts == 0, "configuration error was restarted");

        const auto cancel_at = std::chrono::steady_clock::now() + 200ms;
        outcome = run({exe, "cancel", path}, path, {}, "--duration-ms", policy,
                      [&] { return std::chrono::steady_clock::now() >= cancel_at; });
        check(outcome.cancelled && outcome.exit_code == 130 && outcome.restarts == 0 &&
              std::filesystem::exists(path + ".cancelled") && !std::filesystem::exists(path + ".stop"),
              "supervisor cancellation did not allow graceful worker cleanup");

        const auto guard_start = std::chrono::steady_clock::now();
        unsigned stopped = 0;
        policy.max_restarts = 1;
        policy.gate = [&](bool running) -> Gate {
            const auto elapsed = std::chrono::steady_clock::now() - guard_start;
            if (elapsed < 100ms) return {Action::pause, "preflight"};
            if (running && stopped == 0 && elapsed >= 350ms) return {Action::pause, "operator_pause"};
            if (stopped == 1 && elapsed < 550ms) return {Action::pause, "cooling"};
            if (running && stopped == 1 && elapsed >= 800ms) return {Action::pause, "core_hot"};
            return {};
        };
        policy.worker_stopped = [&](int code) {
            check(code == 130, "pause did not stop the worker gracefully");
            ++stopped;
        };
        outcome = run({exe, "cancel", path}, path, {}, "--duration-ms", policy);
        check(stopped == 2 && outcome.restarts == 1 && outcome.reason == "guardian_restart_limit" &&
              outcome.hangs == 0 && !outcome.cancelled, "Guardian pause, resume or restart budget was not respected");

        std::filesystem::remove_all(root);
        std::cout << "PASS: watchdog supervisor assertions\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
