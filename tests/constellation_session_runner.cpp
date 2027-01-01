// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "constellation_session.hpp"
#include "tst/constellation_c2.hpp"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <stdexcept>
#include <string>
#include <syncstream>

namespace {
std::string test_env(const char* name, const char* fallback = "") {
    const char* value = std::getenv(name);
    return value && *value ? value : fallback;
}
bool test_flag(const char* name) {
    return test_env(name) == "1";
}
tst::console::Verbosity test_verbosity(const char* name) {
    const auto value = test_env(name, "normal");
    if (value == "quiet") return tst::console::Verbosity::quiet;
    if (value == "verbose") return tst::console::Verbosity::verbose;
    return tst::console::Verbosity::normal;
}
}

int main(int argc, char** argv) {
    try {
        if (argc != 7 && argc != 8) {
            std::cerr << "usage: constellation_session_runner MOCK_WORKER FIXTURE PORT STATE_DIR RESULT_JSON MODE [SECOND_FIXTURE]\n";
            return 2;
        }
        const std::string mock_worker = argv[1];
        const std::string fixture = argv[2];
        const unsigned port = static_cast<unsigned>(std::stoul(argv[3]));
        const std::filesystem::path state_dir = argv[4];
        const std::filesystem::path result_path = argv[5];
        const std::string mode = argv[6];
        std::string second_fixture;
        if (argc == 8) second_fixture = argv[7];
        if (second_fixture.empty()) {
            const auto sibling = std::filesystem::path(fixture).parent_path() /
                "swap-mainnet-16276122.txt";
            if (std::filesystem::exists(sibling)) second_fixture = sibling.string();
        }
        if (mode != "multi" && mode != "duplicate" && mode != "uuid" && mode != "uuid8g" &&
            mode != "index" && mode != "observatory" && mode != "guardian" &&
            mode != "guardian-reconnect" && mode != "recover-restricted" &&
            mode != "same-header-difficulty" && mode != "attribution" &&
            mode != "stale-telemetry" && mode != "resume-pause" &&
            mode != "resume-stale" && mode != "resume-outage") {
            std::cerr << "unknown mode\n";
            return 2;
        }

        tst::config::Settings settings;
        settings.profile = "constellation-test";
        settings.pool.endpoints = {"127.0.0.1:" + std::to_string(port)};
        settings.pool.login = "fixture";
        settings.pool.password = "x";
        settings.device.memory_layout = "auto";
        const bool force_single = test_env("TST_CONSTELLATION_TEST_SINGLE_DEVICE") == "1";
        if (!force_single && (mode == "multi" || mode == "duplicate" || mode == "observatory" ||
            mode == "guardian" || mode == "guardian-reconnect" || mode == "recover-restricted" ||
            mode == "same-header-difficulty" || mode == "attribution" ||
            mode == "stale-telemetry" || mode == "resume-pause" ||
            mode == "resume-stale" || mode == "resume-outage")) {
            settings.multi_gpu.enabled = true;
        } else if (force_single) {
            settings.device.index = 0;
        } else if (mode == "uuid") {
            settings.device.uuid = "GPU-47505502-0000-0000-0000-000000000000";
        } else if (mode == "uuid8g") {
            settings.device.uuid = "GPU-47505502-0000-0000-0000-000000000000";
            settings.device.memory_layout = "8g";
        } else {
            settings.device.index = 1;
        }

        tst::constellation::session::Options options;
        options.settings = settings;
        options.mem_mode = mode == "uuid8g" ? "8g" : "auto";
        options.config_path = "fixture-config.json";
        options.human = false;
        options.advanced_thermal = false;
        options.monitor_port = 0;
        if (const char* port_text = std::getenv("TST_CONSTELLATION_TEST_MONITOR_PORT");
            port_text && *port_text)
            options.monitor_port = static_cast<unsigned>(std::stoul(port_text));
        options.guardian_requested = mode == "guardian" || mode == "guardian-reconnect" ||
            mode == "stale-telemetry";
        if (options.guardian_requested) {
            options.guardian.directory = state_dir / "guardian";
            options.guardian.limits = (mode == "guardian" || mode == "guardian-reconnect")
                ? std::array<unsigned, 3>{80, 0, 0} : std::array<unsigned, 3>{0, 0, 0};
            options.guardian.hysteresis = 5;
            if (const auto value = test_env("TST_CONSTELLATION_TEST_GUARDIAN_CORE_C"); !value.empty())
                options.guardian.limits[0] = static_cast<unsigned>(std::stoul(value));
        }
        options.worker_executable = mock_worker;
        const std::string worker_mode = mode == "duplicate" ? "duplicate" :
            (mode == "same-header-difficulty" ? "stalled" :
             (mode == "stale-telemetry" ? "previous-epoch-candidate" : "normal"));
        options.worker_base_args = {"--mode", test_env("TST_CONSTELLATION_TEST_WORKER_MODE", worker_mode.c_str()),
                                    "--proof-file", fixture};
        options.state_path = state_dir / "constellation.state";
        options.ownership.class_capacity =
            (mode == "multi" || mode == "duplicate" || mode == "observatory" ||
             mode == "guardian" || mode == "guardian-reconnect" || mode == "recover-restricted" ||
             mode == "same-header-difficulty" || mode == "attribution" ||
             mode == "resume-pause" || mode == "resume-stale" || mode == "resume-outage") ? 5 : 2;
        options.ownership.min_nonces_per_class = 16;
        options.run.pools = {{"127.0.0.1", static_cast<std::uint16_t>(port)}};
        if (const auto value = test_env("TST_CONSTELLATION_TEST_BACKUP_PORT"); !value.empty())
            options.run.pools.push_back({"127.0.0.1", static_cast<std::uint16_t>(std::stoul(value))});
        options.run.protocol.credentials.login = "fixture";
        options.run.protocol.credentials.password = "x";
        options.run.protocol.credentials.agent = "TST-Constellation-Test";
        options.run.protocol.response_timeout_ms = 1000;
        options.run.protocol.keepalive_ms = 500;
        options.run.connect_timeout_ms = 500;
        if (mode == "resume-outage") options.run.max_reconnects.reset();
        else options.run.max_reconnects = mode == "guardian-reconnect" ? 3 :
            (mode == "same-header-difficulty" ? 2 : 0);
        options.run.failover_after = test_env("TST_CONSTELLATION_TEST_BACKUP_PORT").empty() ? 1 : 3;
        options.run.duration_ms = (mode == "guardian" || mode == "guardian-reconnect" ||
                                   mode == "recover-restricted") ? 2000 :
            (mode == "attribution" ? 3000 :
             (mode == "same-header-difficulty" ? 1800 :
              (mode == "resume-outage" ? 5000 : 2500)));
        if (mode != "observatory" && mode != "guardian" &&
            mode != "guardian-reconnect" && mode != "recover-restricted" &&
            mode != "same-header-difficulty" && mode != "attribution" &&
            mode != "resume-stale")
            options.run.max_submissions = 1;
        options.run.report_interval_ms = 200;
        options.run.cpu_workers = 1;

        const auto test_output = test_env("TST_CONSTELLATION_TEST_OUTPUT", "json");
        options.human = test_output == "human";
        options.console.output = test_output;
        options.console.color = test_env("TST_CONSTELLATION_TEST_COLOR", "never");
        options.console.unicode = test_env("TST_CONSTELLATION_TEST_UNICODE", "never");
        options.console.verbosity = test_verbosity("TST_CONSTELLATION_TEST_VERBOSITY");
        options.console.event_verbosity = options.console.verbosity;
        options.console.compact = test_flag("TST_CONSTELLATION_TEST_COMPACT");
        options.console.accepted_notifications = test_flag("TST_CONSTELLATION_TEST_ACCEPTED");
        options.console.job_notifications = test_flag("TST_CONSTELLATION_TEST_JOBS");
        if (const auto path = test_env("TST_CONSTELLATION_TEST_PREFERENCES"); !path.empty())
            options.preferences_path = path;
        if (test_flag("TST_CONSTELLATION_TEST_LEGACY_RAW_LOG"))
            options.run.protocol.log = [](std::string_view event) {
                std::osyncstream(std::cerr) << event << '\n';
            };
        if (const auto value = test_env("TST_CONSTELLATION_TEST_DURATION_MS"); !value.empty())
            options.run.duration_ms = static_cast<unsigned>(std::stoul(value));
        if (const auto value = test_env("TST_CONSTELLATION_TEST_MAX_RECONNECTS"); !value.empty())
            options.run.max_reconnects = static_cast<unsigned>(std::stoul(value));
        if (const auto value = test_env("TST_CONSTELLATION_TEST_MAX_SUBMISSIONS"); !value.empty())
            options.run.max_submissions = static_cast<unsigned>(std::stoul(value));
        if (const auto value = test_env("TST_CONSTELLATION_TEST_REPORT_INTERVAL_MS"); !value.empty())
            options.run.report_interval_ms = static_cast<unsigned>(std::stoul(value));
        if (const auto value = test_env("TST_CONSTELLATION_TEST_SUMMARY_INTERVAL_MS"); !value.empty())
            options.console.summary_interval_ms = static_cast<unsigned>(std::stoul(value));
        if (const auto value = test_env("TST_CONSTELLATION_TEST_CPU_WORKERS"); !value.empty())
            options.run.cpu_workers = static_cast<unsigned>(std::stoul(value));

        if (mode == "recover-restricted") {
            tst::constellation::c2::RuntimeConfig cfg;
            cfg.ownership = options.ownership;
            cfg.state_path = options.state_path;
            cfg.verify_proofs = false;
            cfg.allow_unverified_mock = true;
            tst::constellation::c2::RuntimeSupervisor prime(std::move(cfg));
            const std::vector<std::pair<std::string, std::string>> ids{
                {"cuda:GPU-47505501-0000-0000-0000-000000000000",
                 "GPU-47505501-0000-0000-0000-000000000000"},
                {"cuda:GPU-47505502-0000-0000-0000-000000000000",
                 "GPU-47505502-0000-0000-0000-000000000000"}
            };
            for (const auto& [id, uuid] : ids) {
                tst::constellation::DeviceRecord record;
                record.id = id;
                record.backend = tst::constellation::Backend::cuda;
                record.uuid = uuid;
                record.model = "Synthetic GPU";
                record.architecture = "sm_86";
                record.compute_capability = 86;
                record.total_vram_mib = 12288;
                record.usable_vram_mib = 12000;
                record.layout = tst::constellation::Layout::standard;
                record.qualified = true;
                record.cpu_workers = options.run.cpu_workers;
                if (prime.admit_device(record) != tst::constellation::AddStatus::added)
                    throw std::runtime_error("could not prime recovered restriction state");
                if (!prime.restrict_device(id, tst::constellation::Restriction::operator_pause) ||
                    !prime.restrict_device(id, tst::constellation::Restriction::guardian_thermal))
                    throw std::runtime_error("could not prime recovered restrictions");
            }
            prime.shutdown();
        }
        const auto result = tst::constellation::session::run(std::move(options), {});
        std::ofstream file(result_path, std::ios::binary | std::ios::trunc);
        file << std::setprecision(9) << "{\"exit_code\":" << result.exit_code
             << ",\"reason\":\"" << result.reason
             << "\",\"accepted\":" << result.report.statistics.accepted
             << ",\"rejected\":" << result.report.statistics.rejected
             << ",\"submissions\":" << result.report.statistics.submissions
             << ",\"graphs_completed\":" << result.report.statistics.graphs_completed
             << ",\"useful_graphs_completed\":" << result.report.statistics.useful_graphs_completed
             << ",\"stale_graphs\":" << result.report.statistics.switched_graphs_completed
             << ",\"discarded_graphs\":" << result.report.statistics.switched_graphs_dropped
             << ",\"pool_stale\":" << result.report.statistics.remote_stale
             << ",\"jobs\":" << result.report.statistics.jobs
             << ",\"connections\":" << result.report.statistics.connections
             << ",\"reconnects\":" << result.report.statistics.reconnects
             << ",\"authentication_failures\":" << result.report.statistics.authentication_failures
             << ",\"pool_switches\":" << result.report.statistics.pool_switches
             << ",\"elapsed_seconds\":" << result.report.elapsed_seconds
             << ",\"solutions\":" << result.report.statistics.solutions << "}\n";
        return result.exit_code;
    } catch (const std::exception& error) {
        std::cerr << "constellation-session-test: " << error.what() << '\n';
        return 1;
    }
}
