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

        auto outcome = run({exe, "recover", path}, path, {}, "--duration-ms", policy);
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
