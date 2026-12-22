// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once

#include "guardian.hpp"
#include "pool_display.hpp"
#include "tst/config.hpp"
#include "tst/constellation.hpp"
#include "tst/stratum.hpp"

#include <cstdint>
#include <filesystem>
#include <utility>
#include <stop_token>
#include <string>
#include <vector>

namespace tst::constellation::session {

// Applies a pool job transition when the job generation changes, then performs
// a best-effort drain of worker IPC so telemetry already queued across the
// transition is handled before any further transition in the same receive
// burst. Stale-work rejection never depends on the drain: the runtime checks
// epoch, header, job generation and attempt on every message. Returns true
// when a transition was applied.
template <class Apply, class Drain>
bool apply_job_transition(std::uint64_t generation, std::uint64_t& last_generation,
                          Apply&& apply, Drain&& drain) {
    if (generation == last_generation) return false;
    std::forward<Apply>(apply)();
    last_generation = generation;
    std::forward<Drain>(drain)();
    return true;
}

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
