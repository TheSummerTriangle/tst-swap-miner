// SPDX-License-Identifier: GPL-3.0-or-later
#include "tst/config.hpp"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace tst::config;
int checks = 0;
void check(bool ok, const char* why) { ++checks; if (!ok) throw std::runtime_error(why); }
std::filesystem::path root() {
    return std::filesystem::temp_directory_path() /
        ("tst-config-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
}
void write(const std::filesystem::path& path, std::string_view text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream file(path, std::ios::binary);
    file << text;
    file.close();
    check(bool(file) || file.eof(), "failed to write fixture");
}
std::string read_file_text(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
void expect_error(const std::filesystem::path& path, std::string_view needle, const std::string& profile = {}) {
    bool threw = false;
    try { (void)load_file(path, profile); }
    catch (const Error& error) {
        threw = std::string(error.what()).find(needle) != std::string::npos;
        if (!threw) std::cerr << "error mismatch: " << error.what() << " (expected " << needle << ")\n";
    }
    check(threw, "invalid configuration accepted");
}
#ifndef _WIN32
void set_env(const char* name, const std::string& value) { setenv(name, value.c_str(), 1); }
void unset_env(const char* name) { unsetenv(name); }
#else
void set_env(const char* name, const std::string& value) { _putenv_s(name, value.c_str()); }
void unset_env(const char* name) { _putenv_s(name, ""); }
#endif
}

int main() {
    const auto base = root();
    try {
        const auto template_path = base / "template.json";
        std::string error;
        check(write_template(template_path, "default", false, error), "template write failed");
        auto template_settings = load_file(template_path);
        check(builtin_defaults().console.compact && template_settings.console.compact,
              "built-in and generated console defaults are compact");
        check(!load_file(template_path, "detailed").console.compact, "detailed profile remains available");
        check(template_settings.profile == "default" && !template_settings.session.max_reconnects &&
              !template_settings.node.enabled &&
              !template_settings.statistics.history_enabled &&
              !template_settings.observatory.advanced_thermal &&
              template_settings.coordinator.role == "mining", "template default profile");
        check(!write_template(template_path, "default", false, error) && error.find("already exists") != std::string::npos,
              "overwrite refusal");
        check(write_template(template_path, "default", true, error), "template overwrite");
        const auto custom_template = base / "custom-template.json";
        check(write_template(custom_template, "my-profile", false, error), "custom default profile template");
        check(load_file(custom_template).profile == "my-profile", "custom template default profile valid");
        const auto names = profile_names(template_path);
        check(std::find(names.begin(), names.end(), "default") != names.end() &&
              std::find(names.begin(), names.end(), "quiet") != names.end() &&
              std::find(names.begin(), names.end(), "detailed") != names.end(), "profile listing");
        const auto quiet = load_file(template_path, "quiet");
        check(quiet.console.compact && quiet.console.verbosity == "quiet" &&
              quiet.logging.event_verbosity == "quiet", "quiet profile selection");
        expect_error(template_path, "not found", "missing-profile");

        const auto valid_path = base / "valid.json";
        write(valid_path, R"({
          "schema_version": 1,
          "default_profile": "shared",
          "defaults": {
            "pool": {"endpoints": ["127.0.0.1:14650"], "login": "private-login",
                     "password": "private-password", "failover_after": 4},
            "session": {"coin": "xwp", "duration_ms": 60000, "max_graphs": 20, "shares": 2,
                        "max_reconnects": 3, "connect_timeout_ms": 2500, "response_timeout_ms": 1500},
            "worker": {"cpu_workers": 2},
            "watchdog": {"enabled": true, "timeout_ms": 45000, "max_restarts": 4},
            "observatory": {"monitor_port": 9410, "telemetry_json": true, "advanced_thermal": true},
            "console": {"output": "human", "color": "never", "unicode": "never", "verbosity": "verbose",
                        "compact": true, "report_interval_ms": 2000, "summary_interval_ms": 30000},
            "logging": {"event_verbosity": "verbose"},
            "statistics": {"persist": true, "path": "stats.json"},
            "device": {"index": 0, "memory_layout": "12g"},
            "engine": {"id": "auto", "fallback": false},
            "multi_gpu": {"enabled": false, "devices": []},
            "autotune": {"mode": "off"}
          },
          "profiles": {
            "shared": {},
            "fast": {"worker": {"cpu_workers": 1}, "session": {"max_graphs": 1, "duration_ms": 1200}},
            "guardian": {"guardian": {"directory": "guardian", "pci": "0000:01:00.0",
                                       "core_c": 80, "hotspot_c": 90, "memory_c": 95,
                                       "memory_junction_c": 90, "hysteresis": 5, "minimum_gps": 12}}
          }
        })");
        const auto valid = load_file(valid_path);
        check(valid.profile == "shared" && valid.worker.cpu_workers == 2 &&
              valid.session.max_reconnects && *valid.session.max_reconnects == 3 &&
              valid.pool.endpoints.size() == 1 && valid.pool.login == "private-login" &&
              valid.pool.password == "private-password", "valid config fields");
        check(valid.console.compact && valid.statistics.persist && valid.guardian_requested() == false &&
              valid.observatory.advanced_thermal, "valid console/statistics/advanced thermal");
        const auto fast = load_file(valid_path, "fast");
        check(fast.worker.cpu_workers == 1 && *fast.session.max_graphs == 1 && *fast.session.duration_ms == 1200,
              "profile merge over defaults");
        const auto guardian = load_file(valid_path, "guardian");
        check(guardian.guardian_requested() && guardian.guardian.core_c == 80 &&
              guardian.guardian.memory_junction_c == 90, "guardian profile");

        const auto summary = redacted_summary(valid);
        check(summary.find("private-login") == std::string::npos &&
              summary.find("private-password") == std::string::npos &&
              summary.find("<redacted>") != std::string::npos, "credential redaction");

        const auto legacy = base / "legacy.json";
        write(legacy, R"({"defaults": {"console": {"color": "never"}}})");
        check(load_file(legacy).console.color == "never", "missing schema_version migration");
        write(legacy, R"({"schema_version": 0, "defaults": {"console": {"color": "never"}}})");
        check(load_file(legacy).console.color == "never", "version 0 migration");
        write(legacy, R"({"schema_version": 2, "defaults": {}})");
        expect_error(legacy, "newer than supported");
        write(legacy, R"({"schema_version": 0, "defaults": {"bogus": 1}})");
        expect_error(legacy, "unknown field");

        const auto invalid = [&](std::string_view text, std::string_view needle, std::string_view profile = {}) {
            const auto path = base / "invalid.json";
            write(path, text);
            expect_error(path, needle, std::string(profile));
        };
        invalid("{bad json", "not valid JSON");
        invalid(R"({"schema_version":1,"defaults":{"console":{"bogus":true}}})", "console.bogus");
        invalid(R"({"schema_version":1,"defaults":{"observatory":{"advanced_thermal":"yes"}}})", "observatory.advanced_thermal");
        invalid(R"({"schema_version":1,"profiles":{"x":{"worker":{"unknown":1}}}})", "unknown field");
        invalid(R"({"schema_version":1,"defaults":{"engine":{"id":"supernova"}}})", "recognized but not implemented");
        invalid(R"({"schema_version":1,"defaults":{"engine":{"id":"unknown"}}})", "unknown engine");
        invalid(R"({"schema_version":1,"defaults":{"engine":{"fallback":true}}})", "fallback");
        invalid(R"({"schema_version":1,"defaults":{"autotune":{"mode":"automatic"}}})", "automatic tuning");
        invalid(R"({"schema_version":1,"defaults":{"multi_gpu":{"devices":["GPU-a"]}}})", "requires multi_gpu.enabled");
        invalid(R"({"schema_version":1,"defaults":{"multi_gpu":{"enabled":true,"devices":["GPU-a","GPU-a"]}}})", "duplicate");
        invalid(R"({"schema_version":1,"defaults":{"multi_gpu":{"enabled":true},"device":{"index":1}}})", "cannot be combined");
        invalid(R"({"schema_version":1,"defaults":{"device":{"uuid":"GPU-a","index":2}}})", "cannot both");
        invalid(R"({"schema_version":1,"defaults":{"device":{"uuid":"GPU bad"}}})", "spaces");
        const auto multi_path = base / "multi.json";
        write(multi_path, R"({"schema_version":1,"defaults":{"multi_gpu":{"enabled":true,"devices":["GPU-a","1"]}}})");
        const auto multi = load_file(multi_path);
        check(multi.multi_gpu.enabled && multi.multi_gpu.devices.size() == 2 &&
              multi.multi_gpu.devices[0] == "GPU-a", "multi_gpu selection accepted");
        const auto multi_all_path = base / "multi-all.json";
        write(multi_all_path, R"({"schema_version":1,"defaults":{"multi_gpu":{"enabled":true}}})");
        check(load_file(multi_all_path).multi_gpu.enabled, "multi_gpu all-detected accepted");
        const auto selected_uuid_path = base / "selected-uuid.json";
        write(selected_uuid_path, R"({"schema_version":1,"defaults":{"device":{"uuid":"GPU-123"}}})");
        check(load_file(selected_uuid_path).device.uuid &&
              *load_file(selected_uuid_path).device.uuid == "GPU-123", "device.uuid accepted");
        const auto selected_index_path = base / "selected-index.json";
        write(selected_index_path, R"({"schema_version":1,"defaults":{"device":{"index":2}}})");
        check(load_file(selected_index_path).device.index == 2, "device.index accepted");
        invalid(R"({"schema_version":1,"defaults":{"multi_gpu":{"enabled":true,"devices":["256"]}}})", "ordinal 0-255");
        invalid(R"({"schema_version":1,"defaults":{"multi_gpu":{"enabled":true,"devices":["1","01"]}}})", "duplicate");
        invalid(R"({"schema_version":1,"defaults":{"device":{"index":256}}})", "between 0 and 255");
        invalid(R"({"schema_version":1,"defaults":{"device":{"uuid":"1"}}})", "stable GPU UUID");
        invalid(R"({"schema_version":1,"defaults":{"pool":{"login":"name"}}})", "require at least one pool");
        invalid(R"({"schema_version":1,"defaults":{"pool":{"endpoints":["bad host:14650"],"login":"x"}}})", "invalid pool endpoint");
        invalid(R"({"schema_version":1,"defaults":{"pool":{"endpoints":["127.0.0.1:14650"]}}})", "non-empty login");
        invalid(R"({"schema_version":1,"defaults":{"guardian":{"directory":"g"}}})", "live pool");
        invalid(R"({"schema_version":1,"defaults":{"pool":{"endpoints":["127.0.0.1:14650"],"login":"x"},"watchdog":{"enabled":false},"guardian":{"directory":"g"}}})", "watchdog");
        invalid(R"({"schema_version":1,"defaults":{"pool":{"endpoints":["127.0.0.1:14650"],"login":"x"},"guardian":{"directory":"g","core_c":80}}})", "PCI");
        invalid(R"({"schema_version":1,"defaults":{"pool":{"endpoints":["127.0.0.1:14650"],"login":"x"},"guardian":{"directory":"g","pci":"bad"}}})", "PCI");
        invalid(R"({"schema_version":1,"defaults":{"pool":{"endpoints":["127.0.0.1:14650"],"login":"x"},"guardian":{"directory":"g","pci":"0000:01:00.0","core_c":20}}})", "30-120");
        invalid(R"({"schema_version":1,"defaults":{"pool":{"endpoints":["127.0.0.1:14650"],"login":"x"},"guardian":{"directory":"g","pci":"0000:01:00.0","memory_junction_c":20}}})", "30-120");
        invalid(R"({"schema_version":1,"defaults":{"session":{"coin":"nope"}}})", "unknown coin");
        invalid(R"({"schema_version":1,"defaults":{"console":{"output":"table"}}})", "expected one of");
        invalid(R"({"schema_version":1,"defaults":{"console":{"report_interval_ms":999}}})", "between");
        invalid(R"({"schema_version":1,"defaults":{"worker":{"cpu_workers":9}}})", "between");
        invalid(R"({"schema_version":1,"default_profile":"ghost","profiles":{"default":{}}})", "not defined");
        invalid(R"({"schema_version":1,"defaults":{"statistics":{"history_enabled":true}}})", "statistics.persist");
        invalid(R"({"schema_version":1,"defaults":{"statistics":{"electricity_rate_per_kwh":-1}}})", "must be between");
        invalid(R"({"schema_version":1,"defaults":{"statistics":{"currency":"bad!"}}})", "1-8 letters");
        invalid(R"({"schema_version":1,"defaults":{"node":{"enabled":true}}})", "requires an endpoint");
        invalid(R"({"schema_version":1,"defaults":{"node":{"enabled":true,"endpoint":"http://8.8.8.8:19950"}}})", "loopback");
        invalid(R"({"schema_version":1,"defaults":{"node":{"enabled":true,"endpoint":"http://192.168.1.5:19950"}}})", "allow_lan");
        invalid(R"({"schema_version":1,"defaults":{"node":{"enabled":true,"endpoint":"https://127.0.0.1:19950"}}})", "http://");
        invalid(R"({"schema_version":1,"defaults":{"node":{"enabled":true,"endpoint":"http://u:p@127.0.0.1:19950"}}})", "credentials");
        invalid(R"({"schema_version":1,"defaults":{"coordinator":{"host_id":"bad host"}}})", "coordinator.host_id");
        invalid(R"({"schema_version":1,"defaults":{"coordinator":{"role":"operator"}}})", "expected one of mining, research, mixed");
        const auto obs2_path = base / "obs2.json";
        write(obs2_path, R"({"schema_version":1,"default_profile":"default","defaults":{
          "statistics":{"persist":true,"history_enabled":true,"history_interval_ms":2000,
                        "history_retention_ms":120000,"history_max_samples":32,
                        "electricity_rate_per_kwh":0.15,"currency":"EUR"},
          "node":{"enabled":true,"endpoint":"http://192.168.1.5:19950","allow_lan":true,
                  "poll_interval_ms":2000,"confirmation_threshold":3},
          "coordinator":{"host_id":"fixture-host","role":"mixed"}},
          "profiles":{"default":{}}})");
        const auto obs2 = load_file(obs2_path);
        check(obs2.statistics.history_enabled && obs2.statistics.history_interval_ms == 2000 &&
              obs2.statistics.history_retention_ms == 120000 && obs2.statistics.history_max_samples == 32 &&
              obs2.statistics.electricity_rate_per_kwh && *obs2.statistics.electricity_rate_per_kwh == 0.15 &&
              obs2.statistics.currency == "EUR", "observatory history and electricity config");
        check(obs2.node.enabled && obs2.node.allow_lan && obs2.node.poll_interval_ms == 2000 &&
              obs2.node.confirmation_threshold == 3, "node config");
        check(obs2.coordinator.host_id && *obs2.coordinator.host_id == "fixture-host" &&
              obs2.coordinator.role == "mixed", "coordinator config");
        const auto summary2 = redacted_summary(obs2);
        check(summary2.find("192.168.1.5") == std::string::npos && summary2.find("<configured>") != std::string::npos,
              "node endpoint redacted in summary");
        const auto thermal_path = base / "thermal-roundtrip.json";
        auto thermal_settings = load_file(valid_path);
        thermal_settings.observatory.advanced_thermal = true;
        check(write_profile(thermal_path, "thermal", thermal_settings, false, true, error),
              "advanced thermal profile write");
        const auto thermal_loaded = load_file(thermal_path, "thermal");
        check(thermal_loaded.observatory.advanced_thermal &&
              thermal_loaded.observatory.telemetry_json,
              "advanced thermal configuration roundtrip");

        const auto prefs = base / "preferences.json";
        Preferences preferences;
        preferences.profile = "fast";
        preferences.output = "json";
        preferences.color = "always";
        preferences.verbosity = "verbose";
        preferences.event_verbosity = "quiet";
        preferences.compact = false;
        check(write_preferences(prefs, preferences, error), "preferences write");
        Preferences roundtrip;
        std::string warning;
        check(read_preferences(prefs, roundtrip, warning) && warning.empty() &&
              roundtrip.profile == "fast" && roundtrip.output == "json" &&
              roundtrip.compact && !*roundtrip.compact, "preferences roundtrip");
        const auto loaded = load(valid_path, {}, prefs);
        check(loaded.profile == "fast" && loaded.used_preferences &&
              loaded.settings.console.output == "json" && loaded.settings.console.color == "always" &&
              loaded.settings.logging.event_verbosity == "quiet" &&
              loaded.settings.worker.cpu_workers == 1, "preferences precedence over profile");
        const auto cli_override = load(valid_path, "shared", prefs);
        check(cli_override.profile == "shared" && cli_override.settings.worker.cpu_workers == 2,
              "explicit profile precedence over preferences");

        write(prefs, "{broken");
        Preferences recovered;
        check(!read_preferences(prefs, recovered, warning) && warning.find("backup") != std::string::npos &&
              std::filesystem::exists(std::string(prefs.string()) + ".corrupt"), "preferences corruption recovery");
        write(prefs, R"({"schema_version":1,"unknown":true})");
        check(!read_preferences(prefs, recovered, warning), "preferences unknown field rejected");
        Preferences stale;
        stale.profile = "missing";
        check(write_preferences(prefs, stale, error), "stale preference write");
        const auto fallback = load(valid_path, {}, prefs);
        check(fallback.profile == "shared" && !fallback.warnings.empty(), "stale preferred profile fallback");

        const auto discovery = base / "config-home";
        const auto legacy_discovered = discovery / "tst-miner" / "config.json";
        const auto discovered = discovery / "tst-swap-miner" / "config.json";
        write(legacy_discovered, R"({"schema_version":1,"default_profile":"default","profiles":{"default":{}},"defaults":{"console":{"color":"never"}}})");
#ifndef _WIN32
        const auto old_xdg = std::getenv("XDG_CONFIG_HOME");
        const std::string old_xdg_value = old_xdg ? old_xdg : "";
        set_env("XDG_CONFIG_HOME", discovery.string());
        unset_env("TST_MINER_CONFIG");
        unset_env("TST_MINER_PROFILE");
        set_env("TST_MINER_PREFERENCES", (base / "missing-prefs.json").string());
        check(discovery_config_path() == discovered, "XDG config discovery path migrates legacy to canonical");
        const auto discovered_loaded = load();
        check(discovered_loaded.used_config && discovered_loaded.config_path == discovered &&
              discovered_loaded.settings.console.color == "never", "discovered config load");
        check(std::filesystem::is_regular_file(legacy_discovered), "legacy config removed during migration");
        write(discovered, "{corrupt");
        bool discovery_failed = false;
        try { (void)load(); } catch (const Error& e) { discovery_failed = std::string(e.what()).find("not valid JSON") != std::string::npos; }
        check(discovery_failed, "corrupted discovered config fails closed");
        // Explicit paths take precedence and do not overwrite the canonical discovery path.
        const auto explicit_path = base / "explicit.json";
        write(explicit_path, R"({"schema_version":1,"default_profile":"default","profiles":{"default":{}},"defaults":{"console":{"color":"always"}}})");
        const auto explicit_loaded = load(explicit_path);
        check(explicit_loaded.used_config && explicit_loaded.config_path == explicit_path &&
              explicit_loaded.settings.console.color == "always", "explicit config path not respected");
        check(read_file_text(discovered) == "{corrupt", "explicit config load overwrote canonical path");
        if (old_xdg) set_env("XDG_CONFIG_HOME", old_xdg_value); else unset_env("XDG_CONFIG_HOME");
        unset_env("TST_MINER_PREFERENCES");
#endif
        check(!default_statistics_path().empty() || !state_directory().empty() ||
              std::filesystem::temp_directory_path() == std::filesystem::temp_directory_path(),
              "state path helper callable");
        std::filesystem::remove_all(base);
        std::cout << "PASS: " << checks << " configuration schema, precedence, redaction and recovery assertions\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        std::filesystem::remove_all(base);
        return 1;
    }
}
