// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once
#include <array>
#include <cstddef>
#include <string_view>

namespace tst::cli {

inline constexpr std::array<std::string_view, 50> value_options{
    "--output", "--color", "--verbosity", "--coin", "--observatory-state",
    "--guardian-dir", "--guardian-pci", "--guardian-checkpoint", "--watchdog-heartbeat",
    "--watchdog-timeout-ms", "--watchdog-max-restarts", "--pool", "--pool-failover",
    "--login", "--pass", "--cpu-workers", "--workers", "--port", "--duration-ms",
    "--max-reconnects", "--shares", "--max-graphs", "--monitor-port", "--guardian-core-c",
    "--guardian-hotspot-c", "--guardian-memory-c", "--guardian-memory-junction-c", "--guardian-hysteresis-c",
    "--guardian-min-gps", "--guardian-nonce-first", "--guardian-nonce-stride",
    "--report-interval-ms", "--response-timeout-ms", "--connect-timeout-ms", "--mem-mode",
    "--config", "--profile", "--generate-config", "--validate-config",
    "--summary-interval-ms", "--console", "--unicode", "--event-verbosity", "--stats-path",
    "--accepted-notifications", "--job-notifications", "--console-state",
    "--diagnostics-export", "--advanced-thermal-package", "--advanced-thermal-sha256"};

inline constexpr std::array<std::string_view, 18> flag_options{
    "--run", "--selftest", "--telemetry-json", "--persist-stats",
    "--save-preferences", "--profile-pool", "--worker", "--no-watchdog",
    "--force", "--list-devices", "--list-profiles", "--setup",
    "--diagnostics", "--advanced-thermal", "--install-advanced-thermal",
    "--check-advanced-thermal", "--remove-advanced-thermal",
    "--advanced-thermal-run-fallback"};

inline constexpr std::array<std::string_view, 1> launcher_value_passthrough{
    "--timeout-ms"};

inline constexpr std::array<std::string_view, 7> launcher_flag_passthrough{
    "--json", "--serial", "--profile-buckets", "--help", "-h", "--version", "-V"};

inline constexpr std::array<std::string_view, 9> control_commands{
    "--validate-config", "--generate-config", "--list-profiles",
    "--list-devices", "--setup", "--diagnostics", "--install-advanced-thermal",
    "--check-advanced-thermal", "--remove-advanced-thermal"};

template <class Char>
inline bool equals_ascii(std::basic_string_view<Char> token, std::string_view literal) noexcept {
    if (token.size() != literal.size()) return false;
    for (std::size_t i = 0; i < token.size(); ++i) {
        const auto left = static_cast<long long>(token[i]);
        const auto right = static_cast<long long>(
            static_cast<unsigned char>(literal[i]));
        if (left != right) return false;
    }
    return true;
}

template <class Range>
inline bool contains_ascii(const Range& range, std::string_view value) noexcept {
    for (const auto candidate : range)
        if (candidate == value) return true;
    return false;
}

template <class Char>
inline bool takes_value(std::basic_string_view<Char> option) noexcept {
    for (const auto candidate : value_options)
        if (equals_ascii(option, candidate)) return true;
    return false;
}

template <class Char>
inline bool is_flag(std::basic_string_view<Char> option) noexcept {
    for (const auto candidate : flag_options)
        if (equals_ascii(option, candidate)) return true;
    return false;
}

template <class Char>
inline bool takes_value_passthrough(std::basic_string_view<Char> option) noexcept {
    for (const auto candidate : launcher_value_passthrough)
        if (equals_ascii(option, candidate)) return true;
    return false;
}

template <class Char>
inline bool is_flag_passthrough(std::basic_string_view<Char> option) noexcept {
    for (const auto candidate : launcher_flag_passthrough)
        if (equals_ascii(option, candidate)) return true;
    return false;
}

template <class Char>
inline bool is_control_command(std::basic_string_view<Char> option) noexcept {
    for (const auto candidate : control_commands)
        if (equals_ascii(option, candidate)) return true;
    return false;
}

inline bool is_control_command(std::string_view option) noexcept {
    for (const auto candidate : control_commands)
        if (candidate == option) return true;
    return false;
}

} // namespace tst::cli
