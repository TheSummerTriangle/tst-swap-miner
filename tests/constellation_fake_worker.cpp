// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/constellation_worker.hpp"
#include "tst/hardware_discovery.hpp"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

int main(int argc, char** argv) {
    auto factory = [](unsigned, std::string_view, bool) {
        return tst::stratum::PoolPipeline([](const tst::stratum::PoolHooks& hooks,
                                              std::optional<unsigned> limit,
                                              std::stop_token stop) {
            std::uint64_t processed = 0;
            std::fprintf(stdout, "diagnostic line that must not corrupt IPC framing\n");
            std::fflush(stdout);
            while (!stop.stop_requested()) {
                tst::solver::Job job;
                try {
                    job = hooks.next();
                } catch (...) {
                    break;
                }
                if (!hooks.is_current(job)) continue;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                if (stop.stop_requested()) break;
                tst::solver::Result result;
                result.statistics.graphs_completed = 1;
                if (hooks.is_current(job) && hooks.publish) hooks.publish(job, result);
                if (limit && ++processed >= *limit) break;
            }
        });
    };
    auto verify = [](std::string_view uuid, std::string_view pci, std::string& error) {
#ifdef _WIN32
        const char* expected_uuid = std::getenv("TST_FAKE_WORKER_EXPECT_UUID");
        const char* expected_pci = std::getenv("TST_FAKE_WORKER_EXPECT_PCI");
        if (!expected_uuid || !*expected_uuid) {
            error = "synthetic worker identity expectation is not configured";
            return false;
        }
        if (uuid != expected_uuid) {
            error = "process-local synthetic GPU UUID does not match assigned worker UUID";
            return false;
        }
        if (expected_pci && *expected_pci && pci != expected_pci) {
            error = "process-local synthetic GPU PCI does not match assigned worker PCI";
            return false;
        }
        const char* visible = std::getenv("CUDA_VISIBLE_DEVICES");
        if (!visible || std::string_view(visible) != uuid) {
            error = "CUDA_VISIBLE_DEVICES isolation did not yield the assigned worker GPU";
            return false;
        }
        return true;
#else
        return tst::hardware::verify_worker_device_identity(uuid, pci, error);
#endif
    };
    return tst::constellation::run_solver_worker(argc, argv, factory, verify);
}
