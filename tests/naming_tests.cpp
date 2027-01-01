// SPDX-License-Identifier: GPL-3.0-or-later
// BRAND-001: canonical tst-swap-miner directories, safe idempotent migration.
#include "tst/config.hpp"
#include "tst/naming.hpp"
#include <chrono>
#include <barrier>
#include <thread>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace {
namespace fs = std::filesystem;
int checks = 0;
void check(bool ok, const char* why) { ++checks; if (!ok) throw std::runtime_error(why); }
void write_file(const fs::path& file, const std::string& text) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}
std::string read_file(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
}

int main() {
    try {
        const auto root = fs::temp_directory_path() /
            ("tst-naming-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(root);
        using tst::naming::application_directory;
        const fs::path canonical_name = "tst-swap-miner";
        const fs::path legacy_name = "tst-miner";

        // Fresh installation: the canonical name.
        check(tst::naming::fresh_installs_use_new_name, "fresh installs must use the canonical name");
        check(application_directory(root / "fresh") == root / "fresh" / canonical_name, "fresh install not canonical");
        check(application_directory({}).empty(), "empty base must stay empty");

        // Existing legacy directory migrates once to the canonical name.
        const auto legacy_base = root / "legacy";
        write_file(legacy_base / legacy_name / "config.json", "{}\n");
        write_file(legacy_base / legacy_name / "preferences.json", "{\"schema_version\":1}\n");
        fs::create_directories(legacy_base / legacy_name / "nested");
        write_file(legacy_base / legacy_name / "nested" / "child.txt", "child\n");
#ifndef _WIN32
        ::chmod((legacy_base / legacy_name).c_str(), 0700);
        ::chmod((legacy_base / legacy_name / "config.json").c_str(), 0600);
#endif
        check(application_directory(legacy_base) == legacy_base / canonical_name, "legacy directory was not migrated to canonical");
        check(fs::is_directory(legacy_base / legacy_name), "legacy directory was removed");
        check(read_file(legacy_base / canonical_name / "config.json") == "{}\n", "legacy config was not copied");
        check(read_file(legacy_base / canonical_name / "preferences.json") == "{\"schema_version\":1}\n", "legacy preferences were not copied");
        check(read_file(legacy_base / canonical_name / "nested" / "child.txt") == "child\n", "legacy subdirectory was not copied");
#ifndef _WIN32
        check((fs::status(legacy_base / canonical_name).permissions() & fs::perms::all) == fs::perms::owner_all,
              "canonical directory permissions not preserved");
        const auto copied_permissions = fs::status(legacy_base / canonical_name / "config.json").permissions();
        check((copied_permissions & fs::perms::owner_read) != fs::perms::none &&
              (copied_permissions & fs::perms::owner_write) != fs::perms::none &&
              (copied_permissions & (fs::perms::group_all | fs::perms::others_all)) == fs::perms::none,
              "canonical file permissions not preserved");
#endif
        const auto first_content = read_file(legacy_base / canonical_name / "config.json");
        check(application_directory(legacy_base) == legacy_base / canonical_name, "second lookup not canonical");
        check(read_file(legacy_base / canonical_name / "config.json") == first_content, "idempotent migration changed content");

        // Canonical wins on conflict; legacy is untouched and canonical is never overwritten.
        write_file(legacy_base / legacy_name / "config.json", "{\"legacy\":true}\n");
        write_file(legacy_base / canonical_name / "config.json", "{\"canonical\":true}\n");
        check(application_directory(legacy_base) == legacy_base / canonical_name, "canonical directory did not win");
        check(read_file(legacy_base / canonical_name / "config.json") == "{\"canonical\":true}\n", "canonical config was overwritten");
        check(read_file(legacy_base / legacy_name / "config.json") == "{\"legacy\":true}\n", "legacy config was changed");

        // A canonical path that is not a directory is not overwritten or deleted.
        const auto file_conflict = root / "file-conflict";
        fs::create_directories(file_conflict);
        write_file(file_conflict / canonical_name, "not a directory\n");
        write_file(file_conflict / legacy_name / "config.json", "{}\n");
        check(application_directory(file_conflict) == file_conflict / legacy_name,
              "file conflict should fall back to legacy safely");
        check(read_file(file_conflict / canonical_name) == "not a directory\n", "canonical file conflict was overwritten");

        // A crash before publication leaves a non-authoritative staging tree.
        const auto interrupted = root / "interrupted";
        write_file(interrupted / legacy_name / "config.json", "complete config");
        write_file(interrupted / legacy_name / "preferences.json", "complete preferences");
        write_file(interrupted / ".tst-swap-miner-migration-abandoned" / "config.json", "partial");
        check(application_directory(interrupted) == interrupted / canonical_name, "abandoned stage blocked migration");
        check(read_file(interrupted / canonical_name / "preferences.json") == "complete preferences", "partial tree selected");
        check(read_file(interrupted / canonical_name / "config.json") == "complete config", "abandoned content selected");
        // Competing callers may independently stage, but publication must be
        // atomic and must never replace even an empty canonical directory.
        const auto concurrent = root / "concurrent";
        write_file(concurrent / legacy_name / "config.json", "config");
        for (unsigned i = 0; i < 40; ++i)
            write_file(concurrent / legacy_name / "nested" / std::to_string(i), "data");
        std::barrier start(3);
        fs::path chosen[2];
        bool complete[2]{};
        auto migrate = [&](unsigned i) {
            start.arrive_and_wait();
            chosen[i] = application_directory(concurrent);
            complete[i] = read_file(chosen[i] / "nested" / "39") == "data" &&
                read_file(chosen[i] / "config.json") == "config";
        };
        std::jthread first(migrate, 0), second(migrate, 1);
        start.arrive_and_wait();
        first.join(); second.join();
        check(complete[0] && complete[1], "concurrent lookup saw partial migration");
        check(application_directory(concurrent) == concurrent / canonical_name, "concurrent publication missing");
        const auto empty = root / "empty-conflict";
        write_file(empty / legacy_name / "config.json", "legacy");
        fs::create_directory(empty / canonical_name);
        check(!tst::naming::detail::copy_legacy_tree(empty / legacy_name, empty / canonical_name), "empty canonical replaced");
        check(fs::is_empty(empty / canonical_name), "empty canonical modified");
#ifndef _WIN32
        const auto unsupported = root / "unsupported";
        write_file(unsupported / legacy_name / "config.json", "existing");
        check(::mkfifo((unsupported / legacy_name / "unhandled").c_str(), 0600) == 0, "fixture fifo failed");
        check(application_directory(unsupported) == unsupported / legacy_name, "unsupported legacy entry did not preserve legacy");
        check(!fs::exists(unsupported / canonical_name), "failed migration left authoritative partial directory");
        fs::remove(unsupported / legacy_name / "unhandled");
        check(application_directory(unsupported) == unsupported / canonical_name, "retry after failure failed");
        check(read_file(unsupported / canonical_name / "config.json") == "existing", "retry lost config");
#endif
        // Launcher names, with and without the Windows suffix.
        for (const char* name : {"tst-miner", "tst-miner.exe", "tst-swap-miner", "tst-swap-miner.exe"})
            check(tst::naming::is_launcher_name(name), "launcher name not recognized");
        check(!tst::naming::is_launcher_name("tst-miner-12g"), "solver mistaken for the launcher");

        // End to end: an existing profile in the legacy directory is migrated and discovered canonically.
#ifndef _WIN32
        setenv("XDG_CONFIG_HOME", (root / "xdg").c_str(), 1);
        unsetenv("APPDATA");
        unsetenv("TST_MINER_CONFIG");
        // No folder of either name yet: a fresh install uses the canonical one.
        check(tst::config::discovery_config_path() == root / "xdg" / canonical_name / "config.json",
              "fresh config path not canonical");
        write_file(root / "xdg" / legacy_name / "config.json", "{}\n");
        check(tst::config::config_directory() == root / "xdg" / canonical_name, "legacy config directory was not migrated");
        check(tst::config::discovery_config_path() == root / "xdg" / canonical_name / "config.json", "migrated config path not canonical");
        check(fs::is_regular_file(root / "xdg" / legacy_name / "config.json"), "legacy config removed");
        write_file(root / "xdg" / canonical_name / "config.json", "{\"canonical\":true}\n");
        check(tst::config::discovery_config_path() == root / "xdg" / canonical_name / "config.json",
              "new config directory not preferred");
        setenv("XDG_STATE_HOME", (root / "state").c_str(), 1);
        check(tst::config::default_statistics_path() == root / "state" / canonical_name / "statistics.json",
              "fresh statistics path not canonical");
        write_file(root / "state" / legacy_name / "statistics.json", "{}\n");
        check(tst::config::default_statistics_path() == root / "state" / canonical_name / "statistics.json",
              "legacy statistics folder was not migrated");
        check(fs::is_regular_file(root / "state" / canonical_name / "statistics.json"),
              "legacy statistics file was not copied");
#endif
        fs::remove_all(root);
        std::cout << "naming checks passed: " << checks << "\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << "\n";
        return 1;
    }
}
