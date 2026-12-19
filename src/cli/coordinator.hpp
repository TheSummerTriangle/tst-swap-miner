// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once
#include <string>
#include <string_view>

namespace tst::coordinator {

struct Info {
    std::string host_id;
    std::string platform;
    std::string role = "mining";
    std::string engine_id = "sch1";
    std::string engine_name = "SCH1-64K";
    std::string engine_status = "implemented-qualified-single-GPU";
    std::string profile = "default";
    std::string memory_layout = "auto";
    bool guardian_enabled = false;
    bool watchdog_enabled = false;
    bool node_enabled = false;
    bool history_enabled = false;
    std::string ownership_note;
};

// Stable, non-reversible host identity derived from local host facts unless
// coordinator.host_id overrides it. Never includes the raw hostname.
std::string stable_host_id();

// Read-only, versioned miner-side telemetry contract for the TST GPU
// Control Center (tst-gpu) on Polaris. Consumes the Observatory response
// envelope; no coordinator mutation or lease operation is exposed.
std::string json(std::string_view observatory_json, const Info& info);

} // namespace tst::coordinator
