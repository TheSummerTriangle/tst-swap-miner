// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once

#include "guardian.hpp"
#include "pool_display.hpp"
#include "tst/config.hpp"
#include "tst/constellation.hpp"
#include "tst/stratum.hpp"

#include <filesystem>
#include <stop_token>
#include <string>
#include <vector>

namespace tst::constellation::session {

struct Options {
    tst::config::Settings settings;
    tst::stratum::RunConfig run;
    tst::console::Options console;
    std::string mem_mode;
    std::string config_path;
    std::filesystem::path preferences_path;
    bool human = true;
    bool advanced_thermal = false;
    unsigned monitor_port = 0;
    bool guardian_requested = false;
    tst::guardian::Options guardian;
    std::string worker_executable;
    std::vector<std::string> worker_base_args;
    std::filesystem::path state_path;
    tst::constellation::OwnershipConfig ownership;
};

struct Result {
    int exit_code = 0;
    std::string reason;
    tst::stratum::Report report;
};

Result run(Options options, std::stop_token stop);

} // namespace tst::constellation::session
