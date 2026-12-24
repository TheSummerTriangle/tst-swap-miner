// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once
#include "pool_display.hpp"
#include <optional>
#include <array>
#include <string>
#include <string_view>

namespace tst::console {
struct PanelContext {
    std::string engine = "sch1";
    std::string profile = "default";
    std::string config_path;
    std::string endpoint;
    std::string worker;
    unsigned cpu_workers = 0;
    std::string memory_layout = "auto";
    bool guardian_enabled = false;
    std::string guardian_directory;
    std::array<unsigned, 3> guardian_limits{};   // configured Guardian core/hotspot/memory limits (C); 0 = unset
    unsigned guardian_memory_junction_limit_c = 0;
    unsigned guardian_hysteresis_c = 5;
    bool watchdog_enabled = true;
    bool interactive = false;
    bool supervised = false;
    bool persistent_stats = false;
    std::string stats_path;
    bool history_enabled = false;
    std::optional<double> electricity_rate_per_kwh;
    std::string currency = "USD";
    unsigned width = 80;
    bool unicode = true;
    bool accepted_notifications = false;
    bool job_notifications = false;
    bool compact = false;
    std::string verbosity = "normal";
};
style::Block render_panel(char key, std::string_view telemetry_json,
                          const PanelContext& context, const Options& options);
std::string render_panel_text(char key, std::string_view telemetry_json,
                              const PanelContext& context, const Options& options);
} // namespace tst::console
