// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once
#include "observatory.hpp"
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tst::stats {

inline constexpr unsigned schema_version = 1;
inline constexpr unsigned history_schema_version = 1;

struct SessionRecord {
    std::string id;
    std::int64_t started_unix_ms = 0;
    std::int64_t ended_unix_ms = 0;
    std::string reason;
    std::uint64_t attempts = 0;
    std::uint64_t graphs_completed = 0, solver_completed = 0;
    std::uint64_t accepted = 0, rejected = 0, stale = 0, lost = 0, submissions = 0;
    std::uint64_t mining_uptime_ms = 0;
    std::optional<double> energy_joules;
    std::optional<double> energy_covered_joules, energy_measured_joules, energy_estimated_joules;
    std::string energy_source;
    std::uint64_t energy_missing_attempts = 0;
    bool energy_complete = false;
};

struct Lifetime {
    std::uint64_t sessions = 0;
    std::uint64_t graphs_completed = 0, solver_completed = 0;
    std::uint64_t accepted = 0, rejected = 0, stale = 0, lost = 0, submissions = 0;
    std::uint64_t mining_uptime_ms = 0;
    std::optional<double> energy_joules;
    std::optional<double> energy_covered_joules, energy_measured_joules, energy_estimated_joules;
    std::string energy_source;
    std::uint64_t energy_missing_sessions = 0;
    bool energy_complete = false;
};

struct HistoryDevice {
    std::string id, name, state;
    std::optional<double> useful_gps, power_watts;
    std::optional<double> core_temperature_c, hotspot_temperature_c, memory_temperature_c;
    std::optional<double> efficiency_g_per_joule;
    std::optional<std::uint64_t> accepted, rejected, stale;
    std::optional<bool> fresh;
};

struct HistorySample {
    std::int64_t t_unix_ms = 0;
    std::string session_id;
    std::uint64_t sample_count = 1;
    bool downsampled = false;
    bool telemetry_available = false;
    std::optional<std::uint64_t> uptime_ms;
    std::optional<double> useful_gps, solver_gps, rolling_seconds;
    std::optional<std::uint64_t> accepted, rejected, stale, lost, submissions;
    std::optional<double> power_watts;
    std::optional<double> core_temperature_c, hotspot_temperature_c, memory_temperature_c;
    std::optional<double> efficiency_g_per_joule, share_latency_ms;
    std::optional<double> energy_joules, energy_delta_joules;
    std::string energy_source;
    bool energy_complete = false;
    std::optional<std::string> pool_state;
    bool worker_active = false, worker_fresh = false;
    std::vector<HistoryDevice> devices;
};

HistorySample parse_history_sample(std::string_view observatory_json,
                                   std::int64_t now_unix_ms,
                                   std::string_view session_id = {});

// Bounded, versioned, atomically written persistent mining statistics.
// Lifetime totals are committed once when a session completes; a crashed open
// session is recovered into history exactly once on the next load.
class Store {
public:
    explicit Store(std::filesystem::path path, std::size_t max_sessions = 32);
    bool load();
    bool begin_session(std::int64_t started_unix_ms, std::string id = {});
    bool record_attempt(std::uint64_t attempt_serial, const observatory::AttemptTotals&);
    bool record_history_sample(const HistorySample&);
    bool finish_session(std::string reason, std::int64_t ended_unix_ms);
    bool save() const;

    void configure_history(unsigned interval_ms, std::uint64_t retention_ms,
                           std::size_t max_samples);
    void set_history_enabled(bool enabled) { history_enabled_ = enabled; }
    void set_electricity(std::optional<double> rate_per_kwh, std::string currency);
    bool history_enabled() const { return history_enabled_; }

    const Lifetime& lifetime() const { return lifetime_; }
    const std::optional<SessionRecord>& open_session() const { return open_; }
    const std::vector<SessionRecord>& sessions() const { return sessions_; }
    const std::vector<HistorySample>& history() const { return history_; }
    bool recovered_corrupt() const { return recovered_corrupt_; }
    const std::filesystem::path& corrupt_backup() const { return corrupt_backup_; }
    const std::filesystem::path& path() const { return path_; }
    const std::string& last_error() const { return last_error_; }
    std::string json() const;
    std::string history_json() const;
    std::string history_csv() const;

private:
    void add_to_lifetime(const SessionRecord&);
    void bounded();
    void bound_history();
    static HistorySample merge_history(const HistorySample&, const HistorySample&);
    std::filesystem::path path_;
    std::size_t max_sessions_;
    Lifetime lifetime_;
    std::vector<SessionRecord> sessions_;
    std::optional<SessionRecord> open_;
    std::optional<std::uint64_t> last_attempt_serial_;
    std::optional<observatory::AttemptTotals> worker_attempt_;
    std::vector<HistorySample> history_;
    unsigned history_interval_ms_ = 10000;
    std::uint64_t history_retention_ms_ = 86400000;
    std::size_t history_max_samples_ = 512;
    bool history_enabled_ = false;
    bool history_downsampled_ = false;
    std::optional<double> electricity_rate_;
    std::string currency_ = "USD";
    bool recovered_corrupt_ = false;
    std::filesystem::path corrupt_backup_;
    mutable std::string last_error_;
};

} // namespace tst::stats
