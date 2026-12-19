// SPDX-License-Identifier: GPL-3.0-or-later
#include "tst/stratum.hpp"
#include <algorithm>
#include <chrono>
#include <csignal>
#include <iomanip>
#include <iostream>
#include <thread>

namespace { volatile std::sig_atomic_t interrupted = 0; void signal_handler(int) { interrupted = 1; } }
int main(int argc, char** argv) {
    using namespace tst::stratum;
    try {
        if (argc == 1 || (argc == 2 && std::string_view(argv[1]) == "--help")) {
            std::cout << "OFFLINE localhost Swap protocol simulation client\n"
                "tst-session --run --port N [--duration-ms N] [--max-reconnects N] [--shares N] [--max-graphs N]\n"
                "            [--response-timeout-ms N] [--connect-timeout-ms N] [--login NAME]\n"
                "Literal 127.0.0.1 only. No TLS/public pools/mainnet solving. SIGINT cancels.\n"
                "Defaults: 2000ms duration, 2 reconnects, 1 submission result, 500ms response timeout.\n";
            return 0;
        }
        RunConfig config;
        bool run = false;
        std::vector<std::string_view> seen;
        for (int i=1; i<argc; ++i) {
            const std::string_view key(argv[i]);
            if (std::find(seen.begin(),seen.end(),key) != seen.end()) throw std::invalid_argument("duplicate option");
            seen.push_back(key);
            if (key == "--run") { run = true; continue; }
            if (i+1 == argc) throw std::invalid_argument("missing value");
            if (key == "--login") { config.protocol.credentials.login = argv[++i]; continue; }
            const auto value = tst::c29s::parse_u32(argv[++i]);
            if (key == "--port") { if (value > 65535) throw std::invalid_argument("port overflow"); config.port = static_cast<std::uint16_t>(value); }
            else if (key == "--duration-ms") config.duration_ms = value;
            else if (key == "--max-reconnects") config.max_reconnects = value;
            else if (key == "--shares") config.max_submissions = value;
            else if (key == "--max-graphs") config.max_graphs = value;
            else if (key == "--response-timeout-ms") config.protocol.response_timeout_ms = value;
            else if (key == "--connect-timeout-ms") config.connect_timeout_ms = value;
            else throw std::invalid_argument("unknown option");
        }
        if (!run) throw std::invalid_argument("explicit --run required");
        std::signal(SIGINT,signal_handler); std::signal(SIGTERM,signal_handler);
        std::stop_source source;
        std::jthread signals([&source](std::stop_token token) {
            while (!token.stop_requested() && !interrupted) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            if (interrupted) source.request_stop();
        });
        tst::solver::CpuReferenceSolver solver;
        const auto result = run_local(config,solver,source.get_token());
        const auto& s = result.statistics;
        std::cout << std::setprecision(9) << "{\"offline\":true,\"mainnet_validation\":false,\"reason\":\"" << result.reason
                  << "\",\"elapsed_seconds\":" << result.elapsed_seconds;
#define STAT(name) std::cout << ",\"" #name "\":" << s.name
        STAT(connections); STAT(reconnects); STAT(authentications); STAT(authentication_failures);
        STAT(jobs); STAT(replacements); STAT(duplicate_jobs); STAT(submissions); STAT(accepted); STAT(rejected);
        STAT(remote_stale); STAT(stale_dropped); STAT(late_responses); STAT(lost_submissions); STAT(ignored_responses);
        STAT(timeouts); STAT(protocol_errors); STAT(keepalives); STAT(graphs_started); STAT(graphs_completed);
        STAT(candidates); STAT(workspace_peak_bytes);
#undef STAT
        std::cout << "}\n";
        return result.reason == "submission_limit" ? 0 : result.reason == "cancelled" ? 130 : 3;
    } catch (const std::exception& e) { std::cerr << "configuration/session error: " << e.what() << '\n'; return 2; }
}
