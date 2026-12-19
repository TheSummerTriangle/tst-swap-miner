// SPDX-License-Identifier: GPL-3.0-or-later
// BRAND-001: tst-miner -> tst-swap-miner naming transition keeps established installs working.
#include "tst/config.hpp"
#include "tst/naming.hpp"
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
namespace fs = std::filesystem;
int checks = 0;
void check(bool ok, const char* why) { ++checks; if (!ok) throw std::runtime_error(why); }
void touch(const fs::path& file) {
    fs::create_directories(file.parent_path());
    std::ofstream(file) << "{}";
}
} // namespace

int main() {
    try {
        const auto root = fs::temp_directory_path() /
            ("tst-naming-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(root);
        using tst::naming::application_directory;

        // Fresh installation: the canonical name.
        check(tst::naming::fresh_installs_use_new_name, "fresh installs must use the canonical name");
        check(application_directory(root / "fresh") == root / "fresh" / "tst-swap-miner", "fresh install not canonical");
        check(application_directory({}).empty(), "empty base must stay empty");

        // Existing legacy installation keeps its directory.
        fs::create_directories(root / "legacy" / "tst-miner");
        check(application_directory(root / "legacy") == root / "legacy" / "tst-miner", "legacy directory not honored");

        // The new directory wins when present, and the legacy one is left untouched.
        fs::create_directories(root / "both" / "tst-miner");
        fs::create_directories(root / "both" / "tst-swap-miner");
        check(application_directory(root / "both") == root / "both" / "tst-swap-miner", "new directory not preferred");
        check(fs::exists(root / "both" / "tst-miner"), "legacy directory was removed");

        // Launcher names, with and without the Windows suffix.
        for (const char* name : {"tst-miner", "tst-miner.exe", "tst-swap-miner", "tst-swap-miner.exe"})
            check(tst::naming::is_launcher_name(name), "launcher name not recognized");
        check(!tst::naming::is_launcher_name("tst-miner-12g"), "solver mistaken for the launcher");

        // End to end: an existing profile in the legacy directory is still discovered by config.
#ifndef _WIN32
        setenv("XDG_CONFIG_HOME", (root / "xdg").c_str(), 1);
        unsetenv("APPDATA");
        // No folder of either name yet: a fresh install uses the canonical one.
        check(tst::config::discovery_config_path() == root / "xdg" / "tst-swap-miner" / "config.json",
              "fresh config path not canonical");
        touch(root / "xdg" / "tst-miner" / "config.json");
        check(tst::config::config_directory() == root / "xdg" / "tst-miner", "legacy config directory not discovered");
        check(tst::config::discovery_config_path() == root / "xdg" / "tst-miner" / "config.json", "legacy config path changed");
        touch(root / "xdg" / "tst-swap-miner" / "config.json");
        check(tst::config::discovery_config_path() == root / "xdg" / "tst-swap-miner" / "config.json",
              "new config directory not preferred");
        setenv("XDG_STATE_HOME", (root / "state").c_str(), 1);
        check(tst::config::default_statistics_path() == root / "state" / "tst-swap-miner" / "statistics.json",
              "fresh statistics path not canonical");
        // An established installation keeps its statistics where they already are.
        touch(root / "state" / "tst-miner" / "statistics.json");
        fs::remove_all(root / "state" / "tst-swap-miner");
        check(tst::config::default_statistics_path() == root / "state" / "tst-miner" / "statistics.json",
              "legacy statistics folder not honored");
#endif
        fs::remove_all(root);
        std::cout << "naming checks passed: " << checks << "\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << "\n";
        return 1;
    }
}
