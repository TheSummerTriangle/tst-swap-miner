// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once
#include "tst/config.hpp"
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace tst::aurel::installer {
struct Context;
struct Status;
}

namespace tst::wizard {

// One row of a consolidated setup form.
struct FormRow {
    enum class Kind { heading, info, text, choice, action };
    Kind kind = Kind::info;
    std::string label;
    std::string value;                    // text rows: current content
    std::string placeholder;              // text rows: shown when empty
    std::vector<std::string> choices;     // choice rows: all options
    unsigned selected = 0;                // choice rows: current option
    bool masked = false;
    bool enabled = true;                  // action availability
    std::vector<bool> choice_enabled;     // empty means all choices are available
    std::string error;                    // inline validation error
    bool good = false, warn = false;      // info rows: colour hint
};

// One rendered setup screen. Keeping the model separate from terminal I/O lets
// preview generation and fallback tests exercise the exact production renderer.
struct Screen {
    std::string kicker = "TST Swap Miner";
    std::string version = "2.3.0-early-access";
    std::string title;
    std::string step;
    std::vector<std::string> body;
    std::vector<std::pair<std::string, std::string>> fields;
    std::vector<std::string> options;
    unsigned selected = 0;
    std::string input;
    bool masked = false;
    std::string error;
    std::string hint;
    std::string footer = "Enter confirm  ·  Left back  ·  Esc cancel";
    std::string note;
    bool success = false;
    bool cancelled = false;
    // Form rows (MOCHA-006). Editable rows always draw a visible input area,
    // a focus marker and, when empty, a placeholder.
    std::vector<FormRow> form;
    int focus = -1;                 // index into `form`; -1 when no row is focused
    std::string banner;             // prominent result line (connectivity, save)
    bool banner_ok = false;         // green when true, red when false
    std::string badge;              // e.g. "Advanced mode: Enabled"
};

std::string render_screen(const Screen&, unsigned width, bool color, bool unicode, unsigned height = 0);
bool thermal_install_available(const tst::aurel::installer::Context&,
                               const tst::aurel::installer::Status&);
Screen thermal_lookup_consent_screen();
Screen thermal_install_consent_screen(const tst::aurel::installer::Context&,
                                      const tst::aurel::installer::Status&);

// Validation shared by the wizard and its tests.
bool validate_pool(std::string_view endpoint, std::string& error);
bool validate_login(std::string_view login, std::string& error);
bool validate_worker(std::string_view worker, std::string& error);
bool validate_profile_name(std::string_view name, std::string& error);
bool validate_observatory_port(std::string_view port, std::string& error);
bool validate_electricity_rate(std::string_view rate, std::string& error);
std::string startup_command(const std::filesystem::path& config, const std::string& profile);

// Interactive setup. Collects and saves settings; the caller handles a requested
// foreground launch. Existing profiles require explicit replacement.
struct SetupResult {
    int exit_code = 0;
    bool saved = false;
    bool start_requested = false;      // only after selecting "Save and start mining"
    bool compact = true;
    std::filesystem::path config;
    std::string profile;
};
SetupResult run_setup_wizard(const std::filesystem::path& explicit_config, const std::string& cli_profile);
int run_setup(const std::filesystem::path& explicit_config, const std::string& cli_profile);
// Argument vector used to start mining after setup; never passes through a shell.
std::vector<std::string> start_arguments(const std::filesystem::path& config, const std::string& profile,
                                         bool compact);

} // namespace tst::wizard
