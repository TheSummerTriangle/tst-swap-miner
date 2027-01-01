// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace tst::config {

inline constexpr unsigned current_schema_version = 1;

struct Error : std::runtime_error { using std::runtime_error::runtime_error; };

struct PoolSettings {
    std::vector<std::string> endpoints;
    std::string login;
    std::string password;
    std::string agent = "TST-Swap-Miner/Swap";
    unsigned failover_after = 3;
};

struct SessionSettings {
    std::string coin = "xwp";
    std::optional<unsigned> duration_ms;
    std::optional<unsigned> max_graphs;
    std::optional<unsigned> shares;
    std::optional<unsigned> max_reconnects;
    unsigned connect_timeout_ms = 3000;
    unsigned response_timeout_ms = 2000;
};

struct WorkerSettings { unsigned cpu_workers = 3; };

struct WatchdogSettings {
    bool enabled = true;
    unsigned timeout_ms = 30000;
    unsigned max_restarts = 5;
};

struct GuardianSettings {
    std::string directory;
    std::string pci;
    unsigned core_c = 0, hotspot_c = 0, memory_c = 0;
    unsigned memory_junction_c = 0; // 0 = auto when reliable telemetry is detected
    unsigned hysteresis = 5;
    unsigned minimum_gps = 0;
};

struct ObservatorySettings {
    std::optional<unsigned> monitor_port;
    bool telemetry_json = false;
    bool advanced_thermal = false;
};

struct ConsoleSettings {
    std::string output = "auto";
    std::string color = "auto";
    std::string unicode = "auto";
    std::string verbosity = "normal";
    bool compact = true;
    bool accepted_notifications = false;
    bool job_notifications = false;
    unsigned report_interval_ms = 10000;
    unsigned summary_interval_ms = 180000;
};

struct LoggingSettings { std::string event_verbosity = "normal"; };

struct StatisticsSettings {
    bool persist = false;
    std::optional<std::string> path;
    bool history_enabled = false;
    unsigned history_interval_ms = 10000;
    unsigned history_retention_ms = 86400000;
    unsigned history_max_samples = 512;
    std::optional<double> electricity_rate_per_kwh;
    std::string currency = "USD";
};

struct NodeSettings {
    bool enabled = false;
    std::string endpoint;
    unsigned poll_interval_ms = 10000;
    bool allow_lan = false;
    unsigned confirmation_threshold = 6;
};

struct CoordinatorSettings {
    std::optional<std::string> host_id;
    std::string role = "mining";
};

struct DeviceSettings {
    unsigned index = 0;
    std::optional<std::string> uuid;
    std::string memory_layout = "auto";
};

struct EngineSettings {
    std::string id = "sch1";
    bool fallback = false;
};

struct MultiGpuSettings {
    bool enabled = false;
    std::vector<std::string> devices;
};

struct AutotuneSettings { std::string mode = "off"; };

struct Settings {
    unsigned schema_version = current_schema_version;
    std::string profile = "default";
    PoolSettings pool;
    SessionSettings session;
    WorkerSettings worker;
    WatchdogSettings watchdog;
    GuardianSettings guardian;
    ObservatorySettings observatory;
    ConsoleSettings console;
    LoggingSettings logging;
    StatisticsSettings statistics;
    NodeSettings node;
    CoordinatorSettings coordinator;
    DeviceSettings device;
    EngineSettings engine;
    MultiGpuSettings multi_gpu;
    AutotuneSettings autotune;

    bool guardian_requested() const {
        return !guardian.directory.empty() || !guardian.pci.empty() ||
            guardian.core_c || guardian.hotspot_c || guardian.memory_c ||
            guardian.memory_junction_c || guardian.minimum_gps;
    }
};

struct Preferences {
    unsigned schema_version = current_schema_version;
    std::string profile;
    std::string output, color, unicode, verbosity, event_verbosity;
    std::optional<bool> compact;
    std::optional<bool> accepted_notifications;
    std::optional<bool> job_notifications;
};

struct Loaded {
    Settings settings;
    std::string profile;
    std::filesystem::path config_path;
    std::filesystem::path preferences_path;
    std::vector<std::string> warnings;
    bool used_config = false;
    bool used_preferences = false;
};

struct EngineDescriptor {
    std::string id;
    std::string name;
    bool implemented;
    std::string status;
};

const std::vector<EngineDescriptor>& known_engines();

std::filesystem::path config_directory();
std::filesystem::path state_directory();
std::filesystem::path discovery_config_path();
std::filesystem::path default_preferences_path();
std::filesystem::path default_statistics_path();

const char* env_path(const char* name);
std::string absolute_or_relative(const std::filesystem::path&);

Settings builtin_defaults();

// Loads the effective configuration. Precedence is built-in defaults <
// configuration file defaults < selected profile < persistent preferences.
// CLI overrides are applied by the caller after this call.
Loaded load(const std::filesystem::path& explicit_config = {},
            const std::string& cli_profile = {},
            const std::filesystem::path& preferences_override = {});

// Parses and validates an explicit file without discovery or preferences.
// Applies the selected profile (empty selects the file default or "default").
Settings load_file(const std::filesystem::path& path, const std::string& profile = {});

std::vector<std::string> profile_names(const std::filesystem::path& explicit_config = {});

std::string redacted_summary(const Settings&, const Loaded* = nullptr);
// Compact, single-line banner form. Endpoints are counted, never printed.
std::string redacted_banner_summary(const Settings&, const Loaded* = nullptr);
std::string redact_secret(std::string_view);

bool read_preferences(const std::filesystem::path&, Preferences&, std::string& warning);
bool write_preferences(const std::filesystem::path&, const Preferences&, std::string& error);
bool write_template(const std::filesystem::path&, const std::string& default_profile,
                    bool overwrite, std::string& error);
std::string template_json(const std::string& default_profile = "default");

// Serializes a complete, validated settings object as a schema-v1 JSON object.
// Used by the interactive setup wizard; no secrets are ever logged by callers.
std::string settings_json(const Settings&);

// Writes one named profile atomically. When `merge_existing` is true and the
// file exists, other profiles keep their effective behavior. The target profile
// is replaced with the supplied settings. `set_default` selects whether the new
// profile becomes the file default. Returns false with a human-readable error.
bool write_profile(const std::filesystem::path&, const std::string& profile,
                   const Settings&, bool merge_existing, bool set_default,
                   std::string& error);

void validate(const Settings&);
} // namespace tst::config
