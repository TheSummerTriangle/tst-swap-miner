// SPDX-License-Identifier: GPL-3.0-or-later
#include "pool_display.hpp"
#include "tst/productive_health.hpp"
#include "tst/stratum.hpp"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>
#include <string_view>

int tst_pool_main(int argc, char** argv);
int main(int argc, char** argv) { return tst_pool_main(argc, argv); }
int tst_selftest_main(int, char**) { return 2; }

tst::stratum::PoolPipeline standin_pipeline(std::function<void(tst::console::Device)> display) {
    return [display = std::move(display)](const tst::stratum::PoolHooks& hooks,
                                         std::optional<unsigned> limit, std::stop_token stop) {
        const char* pci = std::getenv("TST_DISPLAY_PCI");
        const char* device_name = std::getenv("TST_DISPLAY_DEVICE_NAME");
        if (display) display({device_name && *device_name ? device_name : "Fixture RTX 3080",
                              "sm_86", pci ? pci : "", "12G"});
        const auto* override_fixture = std::getenv("TST_STANDIN_FIXTURE");
        std::ifstream fixture(override_fixture && *override_fixture
                                  ? override_fixture : TST_DISPLAY_FIXTURE);
        std::string header, nonce, proof;
        std::getline(fixture, header);
        std::getline(fixture, nonce);
        std::getline(fixture, proof);
        const auto edges = tst::c29s::parse_proof(proof);
        tst::solver::Candidate candidate;
        candidate.nonce = tst::c29s::parse_u32(nonce);
        if (edges.size() != candidate.edges.size()) throw std::runtime_error("display fixture has wrong proof size");
        std::copy(edges.begin(), edges.end(), candidate.edges.begin());
        const auto started = std::chrono::steady_clock::now();
        const auto* fault_path = std::getenv("TST_STANDIN_FAULT_ONCE");
        const auto* exhaust = std::getenv("TST_STANDIN_EXHAUST");
        for (std::uint64_t i = 0; !stop.stop_requested() && (!limit || i < *limit); ++i) {
            const auto job = hooks.next();
            // Every graph faults and falls back until the worker's consecutive
            // fault budget is spent, as the CUDA relay does under X10_SEARCH_CAP.
            if (exhaust && *exhaust) {
                tst::stratum::ConsecutiveRecoveryBudget budget;
                while (budget.consume()) {
                    hooks.recovery(32, false);
                    hooks.recovery(32, true);
                    tst::solver::Result fallback;
                    fallback.statistics.graphs_completed = 1;
                    hooks.publish(job, fallback);
                }
                throw tst::stratum::ProductiveFault("synthetic recovery exhaustion fixture");
            }
            // A device call that never returns or honors cancellation. Once per
            // marker file, so that the watchdog's replacement attempt is healthy.
            if (const auto* hang = std::getenv("TST_STANDIN_HANG");
                hang && *hang && !std::filesystem::exists(hang)) {
                std::ofstream(hang).close();
                for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));
            }
            tst::solver::Result result;
            result.statistics.graphs_completed = 1;
            if (!i) {
                candidate.identity = job.identity;
                result.candidates.push_back(candidate);
            }
            hooks.publish(job, result);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            if (fault_path && *fault_path && !std::filesystem::exists(fault_path) &&
                std::chrono::steady_clock::now() - started > std::chrono::milliseconds(1150)) {
                std::ofstream(fault_path).close();
                throw tst::stratum::SolverFault("synthetic restart fixture");
            }
        }
    };
}

#if X10_MEM8
tst::stratum::PoolPipeline ship_pool_pipeline(unsigned, std::string_view mem_mode,
                                              std::function<void(tst::console::Device)> display, bool) {
    if (const auto* path = std::getenv("TST_TEST_CHILD_MODE"); path && *path) {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output << mem_mode;
    }
    return standin_pipeline(std::move(display));
}
#else
tst::stratum::PoolPipeline ship_pool_pipeline(unsigned, std::function<void(tst::console::Device)> display, bool) {
    return standin_pipeline(std::move(display));
}
#endif
