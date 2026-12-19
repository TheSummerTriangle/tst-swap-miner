// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace tst::diagnostics {

struct Item {
    std::string label;
    std::string value;
    // ok | info | warn | error
    std::string state = "info";
};

struct Group {
    std::string title;
    std::vector<Item> items;
};

struct Report {
    std::string version;
    std::string build;
    std::string platform;
    std::string package_mode;
    bool driver_available = false;
    std::vector<Group> groups;
    std::vector<std::string> recommendations;
    std::vector<std::string> redactions;
    bool has_error = false;
};

Report collect(const std::filesystem::path& explicit_config, const std::string& profile);
std::string render_human(const Report&, unsigned width, bool color, bool unicode);
std::string to_json(const Report&);

// Human summary first, then an explained and redacted JSON preview/export when
// `export_path` is set. Never starts mining or modifies hardware.
int run_diagnostics(const std::filesystem::path& explicit_config, const std::string& profile,
                    const std::filesystem::path& export_path);

} // namespace tst::diagnostics
