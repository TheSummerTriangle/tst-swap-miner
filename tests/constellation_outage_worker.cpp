// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
// The real Constellation worker adapter with a CPU pipeline. The liveness
// interval is shortened so that a few seconds of an unread channel amount to a
// long pool outage, and every process start is recorded.
#include "tst/constellation_worker.hpp"
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

int main(int argc, char** argv) {
    if (const char* log = std::getenv("TST_OUTAGE_WORKER_LOG"))
        std::ofstream(log, std::ios::app) << "start\n";
    std::vector<std::string> args(argv, argv + argc);
    args.insert(args.begin() + 1, {"--liveness-interval-ms", "20"});
    std::vector<char*> pointers;
    for (auto& arg : args) pointers.push_back(arg.data());
    auto factory = [](unsigned, std::string_view, bool) -> tst::stratum::PoolPipeline {
        return [](const tst::stratum::PoolHooks& hooks, std::optional<unsigned>, std::stop_token stop) {
            while (!stop.stop_requested()) {
                const auto job = hooks.next();
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                tst::solver::Result result;
                result.statistics.graphs_completed = 1;
                hooks.publish(job, result);
            }
        };
    };
    return tst::constellation::run_solver_worker(static_cast<int>(pointers.size()), pointers.data(), factory,
        [](std::string_view, std::string_view, std::string&) { return true; });
}
