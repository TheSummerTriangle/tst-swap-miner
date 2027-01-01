// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/config.hpp"
#include "tst/naming.hpp"
#include "tst/coin_registry.hpp"
#include "tst/stratum.hpp"
#include "yyjson.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <thread>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace tst::config {
namespace {
constexpr std::size_t max_config_bytes = 1024 * 1024;
constexpr std::size_t max_profiles = 64;

using Parsed = std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)>;

std::string read_text(const std::filesystem::path& path) {
    std::error_code error;
    const auto status = std::filesystem::symlink_status(path, error);
    if (error || !std::filesystem::is_regular_file(status))
        throw Error("configuration file is not a regular file: " + path.string());
    if (std::filesystem::file_size(path, error) > max_config_bytes || error)
        throw Error("configuration file is too large or unreadable: " + path.string());
    std::ifstream file(path, std::ios::binary);
    if (!file) throw Error("cannot open configuration file: " + path.string());
    std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    if (file.bad() || text.size() > max_config_bytes)
        throw Error("configuration file is too large or unreadable: " + path.string());
    return text;
}

Parsed parse_json(const std::string& text, const std::filesystem::path& path, std::string_view label) {
    yyjson_read_err err{};
    Parsed doc(yyjson_read_opts(const_cast<char*>(text.data()), text.size(), 0, nullptr, &err), yyjson_doc_free);
    if (!doc) {
        std::ostringstream message;
        message << label << " is not valid JSON";
        if (err.msg) message << ": " << err.msg;
        if (text.size()) {
            std::size_t line = 0, column = 0, chr = 0;
            if (yyjson_locate_pos(text.data(), text.size(), err.pos, &line, &column, &chr))
                message << " at line " << line << ", column " << column;
        }
        if (!path.empty()) message << " (" << path.string() << ")";
        throw Error(message.str());
    }
    return doc;
}

std::string_view string_view_of(yyjson_val* value) {
    return {yyjson_get_str(value), yyjson_get_len(value)};
}

[[noreturn]] void fail(const std::string& path, std::string_view message) {
    throw Error("configuration " + path + ": " + std::string(message));
}

void expect_object(yyjson_val* value, const std::string& path) {
    if (!yyjson_is_obj(value)) fail(path, "expected an object");
}

void reject_unknown(yyjson_val* object, const std::string& path,
                    std::initializer_list<std::string_view> allowed) {
    expect_object(object, path);
    std::size_t index, max;
    yyjson_val *key, *value;
    (void)value;
    yyjson_obj_foreach(object, index, max, key, value) {
        const auto name = string_view_of(key);
        if (std::find(allowed.begin(), allowed.end(), name) == allowed.end())
            fail(path + "." + std::string(name), "unknown field");
    }
}

yyjson_val* member(yyjson_val* object, const char* key) { return yyjson_obj_get(object, key); }

std::string text_field(yyjson_val* value, const std::string& path, std::size_t maximum,
                       bool allow_null = false, std::string fallback = {}) {
    if (yyjson_is_null(value) && allow_null) return fallback;
    if (!yyjson_is_str(value)) fail(path, "expected a string");
    const auto text = string_view_of(value);
    if (text.size() > maximum) fail(path, "string is too long");
    if (text.find('\0') != std::string_view::npos) fail(path, "string contains NUL");
    return std::string(text);
}

unsigned uint_field(yyjson_val* value, const std::string& path,
                    unsigned minimum, unsigned maximum) {
    if (!yyjson_is_uint(value)) fail(path, "expected a non-negative integer");
    const auto number = yyjson_get_uint(value);
    if (number < minimum || number > maximum)
        fail(path, "must be between " + std::to_string(minimum) + " and " + std::to_string(maximum));
    return static_cast<unsigned>(number);
}

bool bool_field(yyjson_val* value, const std::string& path) {
    if (!yyjson_is_bool(value)) fail(path, "expected true or false");
    return yyjson_get_bool(value);
}

std::optional<unsigned> optional_uint(yyjson_val* value, const std::string& path,
                                      unsigned minimum, unsigned maximum) {
    if (yyjson_is_null(value)) return {};
    return uint_field(value, path, minimum, maximum);
}

std::optional<double> optional_number(yyjson_val* value, const std::string& path,
                                      double minimum, double maximum) {
    if (yyjson_is_null(value)) return {};
    if (!yyjson_is_num(value)) fail(path, "expected a number or null");
    const auto number = yyjson_get_num(value);
    if (!std::isfinite(number)) fail(path, "expected a finite number");
    if (number < minimum || number > maximum)
        fail(path, "must be between " + std::to_string(minimum) + " and " + std::to_string(maximum));
    return number;
}

bool valid_node_endpoint(std::string_view endpoint, bool allow_lan, std::string& reason) {
    constexpr std::string_view prefix = "http://";
    if (!endpoint.starts_with(prefix)) { reason = "node endpoint must use http://"; return false; }
    endpoint.remove_prefix(prefix.size());
    if (endpoint.empty() || endpoint.find_first_of("@?#") != std::string_view::npos) {
        reason = "node endpoint must not contain credentials, query or fragment";
        return false;
    }
    auto slash = endpoint.find('/');
    auto authority = endpoint;
    if (slash != std::string_view::npos) {
        const auto path = endpoint.substr(slash);
        if (path != "/json_rpc") { reason = "node endpoint path must be /json_rpc"; return false; }
        authority = endpoint.substr(0, slash);
    }
    const auto colon = authority.rfind(':');
    if (colon == std::string_view::npos || colon == 0 || colon + 1 >= authority.size()) {
        reason = "node endpoint must include HOST:PORT";
        return false;
    }
    const auto host = authority.substr(0, colon);
    const auto port_text = authority.substr(colon + 1);
    if (port_text.find_first_not_of("0123456789") != std::string_view::npos ||
        port_text.size() > 5) {
        reason = "node endpoint port is invalid";
        return false;
    }
    const auto port = std::stoul(std::string(port_text));
    if (port < 1024 || port > 65535) { reason = "node endpoint port must be 1024-65535"; return false; }
    if (host == "localhost") return true;
    std::array<unsigned, 4> octets{};
    std::size_t start = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        const auto dot = host.find('.', start);
        if ((i < 3 && dot == std::string_view::npos) || (i == 3 && dot != std::string_view::npos)) {
            reason = "node endpoint host must be localhost or an IPv4 address";
            return false;
        }
        const auto part = host.substr(start, (dot == std::string_view::npos ? host.size() : dot) - start);
        if (part.empty() || part.size() > 3 || part.find_first_not_of("0123456789") != std::string_view::npos) {
            reason = "node endpoint host must be localhost or an IPv4 address";
            return false;
        }
        octets[i] = static_cast<unsigned>(std::stoul(std::string(part)));
        if (octets[i] > 255) { reason = "node endpoint IPv4 octet out of range"; return false; }
        start = dot == std::string_view::npos ? host.size() : dot + 1;
    }
    const bool loopback = octets[0] == 127;
    const bool private_lan = octets[0] == 10 ||
        (octets[0] == 172 && octets[1] >= 16 && octets[1] <= 31) ||
        (octets[0] == 192 && octets[1] == 168);
    if (loopback) return true;
    if (private_lan && allow_lan) return true;
    reason = private_lan ? "private node endpoints require node.allow_lan=true" :
        "node endpoint must be loopback or an explicitly allowed private IPv4 address";
    return false;
}

std::string choice_field(yyjson_val* value, const std::string& path,
                         std::initializer_list<std::string_view> choices) {
    if (!yyjson_is_str(value)) fail(path, "expected a string");
    const auto selected = string_view_of(value);
    for (const auto choice : choices)
        if (selected == choice) return std::string(selected);
    std::string message = "expected one of ";
    bool first = true;
    for (const auto choice : choices) {
        if (!first) message += ", ";
        message += std::string(choice);
        first = false;
    }
    fail(path, message);
}

void apply_pool(yyjson_val* object, PoolSettings& out, const std::string& path) {
    reject_unknown(object, path, {"endpoints", "login", "password", "agent", "failover_after"});
    if (auto* value = member(object, "endpoints")) {
        if (!yyjson_is_arr(value)) fail(path + ".endpoints", "expected an array of HOST:PORT strings");
        if (yyjson_arr_size(value) > 8) fail(path + ".endpoints", "at most eight pools are supported");
        out.endpoints.clear();
        std::size_t index, max;
        yyjson_val* item;
        yyjson_arr_foreach(value, index, max, item) {
            const auto item_path = path + ".endpoints[" + std::to_string(index) + "]";
            auto endpoint = text_field(item, item_path, 300);
            try {
                (void)tst::stratum::parse_pool_endpoint(endpoint);
            } catch (const std::invalid_argument& error) {
                fail(item_path, std::string("invalid pool endpoint: ") + error.what());
            }
            out.endpoints.push_back(std::move(endpoint));
        }
    }
    if (auto* value = member(object, "login"))
        out.login = text_field(value, path + ".login", 128);
    if (auto* value = member(object, "password"))
        out.password = text_field(value, path + ".password", 128);
    if (auto* value = member(object, "agent"))
        out.agent = text_field(value, path + ".agent", 128);
    if (auto* value = member(object, "failover_after"))
        out.failover_after = uint_field(value, path + ".failover_after", 1, 10);
}

void apply_session(yyjson_val* object, SessionSettings& out, const std::string& path) {
    reject_unknown(object, path, {"coin", "duration_ms", "max_graphs", "shares",
                                  "max_reconnects", "connect_timeout_ms", "response_timeout_ms"});
    if (auto* value = member(object, "coin")) {
        const auto coin = text_field(value, path + ".coin", 32);
        if (!tst::find_coin(std::string_view(coin))) {
            std::string ids;
            for (const auto& entry : tst::coin_registry) {
                if (!ids.empty()) ids += ", ";
                ids += std::string(entry.name);
            }
            fail(path + ".coin", "unknown coin '" + coin + "'; supported: " + ids);
        }
        out.coin = coin;
    }
    if (auto* value = member(object, "duration_ms"))
        out.duration_ms = optional_uint(value, path + ".duration_ms", 1, 0xFFFFFFFFu);
    if (auto* value = member(object, "max_graphs"))
        out.max_graphs = optional_uint(value, path + ".max_graphs", 1, 0xFFFFFFFFu);
    if (auto* value = member(object, "shares"))
        out.shares = optional_uint(value, path + ".shares", 1, 0xFFFFFFFFu);
    if (auto* value = member(object, "max_reconnects"))
        out.max_reconnects = optional_uint(value, path + ".max_reconnects", 0, 10);
    if (auto* value = member(object, "connect_timeout_ms"))
        out.connect_timeout_ms = uint_field(value, path + ".connect_timeout_ms", 10, 5000);
    if (auto* value = member(object, "response_timeout_ms"))
        out.response_timeout_ms = uint_field(value, path + ".response_timeout_ms", 10, 60000);
}

void apply_worker(yyjson_val* object, WorkerSettings& out, const std::string& path) {
    reject_unknown(object, path, {"cpu_workers"});
    if (auto* value = member(object, "cpu_workers"))
        out.cpu_workers = uint_field(value, path + ".cpu_workers", 1, 3);
}

void apply_watchdog(yyjson_val* object, WatchdogSettings& out, const std::string& path) {
    reject_unknown(object, path, {"enabled", "timeout_ms", "max_restarts"});
    if (auto* value = member(object, "enabled"))
        out.enabled = bool_field(value, path + ".enabled");
    if (auto* value = member(object, "timeout_ms"))
        out.timeout_ms = uint_field(value, path + ".timeout_ms", 0, 600000);
    if (auto* value = member(object, "max_restarts"))
        out.max_restarts = uint_field(value, path + ".max_restarts", 0, 20);
}

void apply_guardian(yyjson_val* object, GuardianSettings& out, const std::string& path) {
    reject_unknown(object, path, {"directory", "pci", "core_c", "hotspot_c", "memory_c",
                                  "memory_junction_c", "hysteresis", "minimum_gps"});
    if (auto* value = member(object, "directory"))
        out.directory = text_field(value, path + ".directory", 1024, true);
    if (auto* value = member(object, "pci"))
        out.pci = text_field(value, path + ".pci", 32, true);
    if (auto* value = member(object, "core_c"))
        out.core_c = uint_field(value, path + ".core_c", 0, 120);
    if (auto* value = member(object, "hotspot_c"))
        out.hotspot_c = uint_field(value, path + ".hotspot_c", 0, 120);
    if (auto* value = member(object, "memory_c"))
        out.memory_c = uint_field(value, path + ".memory_c", 0, 120);
    if (auto* value = member(object, "memory_junction_c"))
        out.memory_junction_c = uint_field(value, path + ".memory_junction_c", 0, 120);
    if (auto* value = member(object, "hysteresis"))
        out.hysteresis = uint_field(value, path + ".hysteresis", 1, 20);
    if (auto* value = member(object, "minimum_gps"))
        out.minimum_gps = uint_field(value, path + ".minimum_gps", 0, 100000);
}

void apply_observatory(yyjson_val* object, ObservatorySettings& out, const std::string& path) {
    reject_unknown(object, path, {"monitor_port", "telemetry_json", "advanced_thermal"});
    if (auto* value = member(object, "monitor_port"))
        out.monitor_port = optional_uint(value, path + ".monitor_port", 1024, 65535);
    if (auto* value = member(object, "telemetry_json"))
        out.telemetry_json = bool_field(value, path + ".telemetry_json");
    if (auto* value = member(object, "advanced_thermal"))
        out.advanced_thermal = bool_field(value, path + ".advanced_thermal");
}

void apply_console(yyjson_val* object, ConsoleSettings& out, const std::string& path) {
    reject_unknown(object, path, {"output", "color", "unicode", "verbosity", "compact",
                                  "accepted_notifications", "job_notifications",
                                  "report_interval_ms", "summary_interval_ms"});
    if (auto* value = member(object, "output"))
        out.output = choice_field(value, path + ".output", {"auto", "human", "json"});
    if (auto* value = member(object, "color"))
        out.color = choice_field(value, path + ".color", {"auto", "always", "never"});
    if (auto* value = member(object, "unicode"))
        out.unicode = choice_field(value, path + ".unicode", {"auto", "always", "never"});
    if (auto* value = member(object, "verbosity"))
        out.verbosity = choice_field(value, path + ".verbosity", {"quiet", "normal", "verbose"});
    if (auto* value = member(object, "compact"))
        out.compact = bool_field(value, path + ".compact");
    if (auto* value = member(object, "accepted_notifications"))
        out.accepted_notifications = bool_field(value, path + ".accepted_notifications");
    if (auto* value = member(object, "job_notifications"))
        out.job_notifications = bool_field(value, path + ".job_notifications");
    if (auto* value = member(object, "report_interval_ms"))
        out.report_interval_ms = uint_field(value, path + ".report_interval_ms", 1000, 3600000);
    if (auto* value = member(object, "summary_interval_ms"))
        out.summary_interval_ms = uint_field(value, path + ".summary_interval_ms", 1000, 3600000);
}

void apply_logging(yyjson_val* object, LoggingSettings& out, const std::string& path) {
    reject_unknown(object, path, {"event_verbosity"});
    if (auto* value = member(object, "event_verbosity"))
        out.event_verbosity = choice_field(value, path + ".event_verbosity", {"quiet", "normal", "verbose"});
}

void apply_statistics(yyjson_val* object, StatisticsSettings& out, const std::string& path) {
    reject_unknown(object, path, {"persist", "path", "history_enabled", "history_interval_ms",
                                  "history_retention_ms", "history_max_samples",
                                  "electricity_rate_per_kwh", "currency"});
    if (auto* value = member(object, "persist"))
        out.persist = bool_field(value, path + ".persist");
    if (auto* value = member(object, "path")) {
        if (yyjson_is_null(value)) out.path.reset();
        else out.path = text_field(value, path + ".path", 1024);
    }
    if (auto* value = member(object, "history_enabled"))
        out.history_enabled = bool_field(value, path + ".history_enabled");
    if (auto* value = member(object, "history_interval_ms"))
        out.history_interval_ms = uint_field(value, path + ".history_interval_ms", 1000, 600000);
    if (auto* value = member(object, "history_retention_ms"))
        out.history_retention_ms = uint_field(value, path + ".history_retention_ms", 60000, 2592000000u);
    if (auto* value = member(object, "history_max_samples"))
        out.history_max_samples = uint_field(value, path + ".history_max_samples", 16, 4096);
    if (auto* value = member(object, "electricity_rate_per_kwh"))
        out.electricity_rate_per_kwh = optional_number(value, path + ".electricity_rate_per_kwh", 0.0, 1000000.0);
    if (auto* value = member(object, "currency"))
        out.currency = text_field(value, path + ".currency", 8);
}

void apply_node(yyjson_val* object, NodeSettings& out, const std::string& path) {
    reject_unknown(object, path, {"enabled", "endpoint", "poll_interval_ms", "allow_lan",
                                  "confirmation_threshold"});
    if (auto* value = member(object, "enabled"))
        out.enabled = bool_field(value, path + ".enabled");
    if (auto* value = member(object, "endpoint")) {
        if (yyjson_is_null(value)) out.endpoint.clear();
        else out.endpoint = text_field(value, path + ".endpoint", 300);
    }
    if (auto* value = member(object, "poll_interval_ms"))
        out.poll_interval_ms = uint_field(value, path + ".poll_interval_ms", 1000, 300000);
    if (auto* value = member(object, "allow_lan"))
        out.allow_lan = bool_field(value, path + ".allow_lan");
    if (auto* value = member(object, "confirmation_threshold"))
        out.confirmation_threshold = uint_field(value, path + ".confirmation_threshold", 1, 100);
}

void apply_coordinator(yyjson_val* object, CoordinatorSettings& out, const std::string& path) {
    reject_unknown(object, path, {"host_id", "role"});
    if (auto* value = member(object, "host_id")) {
        if (yyjson_is_null(value)) out.host_id.reset();
        else out.host_id = text_field(value, path + ".host_id", 128);
    }
    if (auto* value = member(object, "role"))
        out.role = choice_field(value, path + ".role", {"mining", "research", "mixed"});
}

void apply_device(yyjson_val* object, DeviceSettings& out, const std::string& path) {
    reject_unknown(object, path, {"index", "uuid", "memory_layout"});
    if (auto* value = member(object, "index"))
        out.index = uint_field(value, path + ".index", 0, 255);
    if (auto* value = member(object, "uuid")) {
        if (yyjson_is_null(value)) out.uuid.reset();
        else out.uuid = text_field(value, path + ".uuid", 128);
    }
    if (auto* value = member(object, "memory_layout"))
        out.memory_layout = choice_field(value, path + ".memory_layout", {"auto", "12g", "8g"});
}

void apply_engine(yyjson_val* object, EngineSettings& out, const std::string& path) {
    reject_unknown(object, path, {"id", "fallback"});
    if (auto* value = member(object, "id"))
        out.id = text_field(value, path + ".id", 64);
    if (auto* value = member(object, "fallback"))
        out.fallback = bool_field(value, path + ".fallback");
}

void apply_multi_gpu(yyjson_val* object, MultiGpuSettings& out, const std::string& path) {
    reject_unknown(object, path, {"enabled", "devices"});
    if (auto* value = member(object, "enabled"))
        out.enabled = bool_field(value, path + ".enabled");
    if (auto* value = member(object, "devices")) {
        if (!yyjson_is_arr(value)) fail(path + ".devices", "expected an array of device identifiers");
        if (yyjson_arr_size(value) > 32) fail(path + ".devices", "at most 32 device entries are accepted");
        out.devices.clear();
        std::size_t index, max;
        yyjson_val* item;
        yyjson_arr_foreach(value, index, max, item)
            out.devices.push_back(text_field(item, path + ".devices[" + std::to_string(index) + "]", 128));
    }
}

void apply_autotune(yyjson_val* object, AutotuneSettings& out, const std::string& path) {
    reject_unknown(object, path, {"mode"});
    if (auto* value = member(object, "mode"))
        out.mode = choice_field(value, path + ".mode", {"off", "automatic", "retune"});
}

void apply_section(yyjson_val* root, std::string_view name, Settings& out, const std::string& path) {
    auto* value = member(root, std::string(name).c_str());
    if (!value) return;
    const auto child = path + "." + std::string(name);
    expect_object(value, child);
    if (name == "pool") apply_pool(value, out.pool, child);
    else if (name == "session") apply_session(value, out.session, child);
    else if (name == "worker") apply_worker(value, out.worker, child);
    else if (name == "watchdog") apply_watchdog(value, out.watchdog, child);
    else if (name == "guardian") apply_guardian(value, out.guardian, child);
    else if (name == "observatory") apply_observatory(value, out.observatory, child);
    else if (name == "console") apply_console(value, out.console, child);
    else if (name == "logging") apply_logging(value, out.logging, child);
    else if (name == "statistics") apply_statistics(value, out.statistics, child);
    else if (name == "node") apply_node(value, out.node, child);
    else if (name == "coordinator") apply_coordinator(value, out.coordinator, child);
    else if (name == "device") apply_device(value, out.device, child);
    else if (name == "engine") apply_engine(value, out.engine, child);
    else if (name == "multi_gpu") apply_multi_gpu(value, out.multi_gpu, child);
    else if (name == "autotune") apply_autotune(value, out.autotune, child);
}

void apply_patch(yyjson_val* object, Settings& out, const std::string& path) {
    reject_unknown(object, path, {"pool", "session", "worker", "watchdog", "guardian",
                                  "observatory", "console", "logging", "statistics", "node",
                                  "coordinator", "device", "engine", "multi_gpu", "autotune"});
    for (const auto name : {"pool", "session", "worker", "watchdog", "guardian", "observatory",
                            "console", "logging", "statistics", "node", "coordinator", "device",
                            "engine", "multi_gpu", "autotune"})
        apply_section(object, name, out, path);
}

struct ParsedConfig {
    Settings defaults;
    std::map<std::string, Settings> profiles;
    std::string default_profile = "default";
    std::vector<std::string> order;
};

bool valid_profile_name(std::string_view name) {
    if (name.empty() || name.size() > 64 || name == "." || name == "..") return false;
    return name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") ==
        std::string_view::npos;
}

ParsedConfig parse_config(const std::string& text, const std::filesystem::path& path) {
    const auto doc = parse_json(text, path, "configuration");
    auto* root = yyjson_doc_get_root(doc.get());
    if (!yyjson_is_obj(root)) fail("$", "expected a top-level object");
    reject_unknown(root, "$", {"schema_version", "default_profile", "defaults", "profiles"});
    ParsedConfig result;
    result.defaults = builtin_defaults();
    if (auto* value = member(root, "schema_version")) {
        if (!yyjson_is_uint(value)) fail("$.schema_version", "expected a non-negative integer");
        const auto version = yyjson_get_uint(value);
        if (version > current_schema_version)
            fail("$.schema_version", "version " + std::to_string(version) +
                " is newer than supported version " + std::to_string(current_schema_version));
        // Version 0 and a missing schema_version are treated as the legacy v1 shape.
        if (version == 0) result.defaults.schema_version = current_schema_version;
    }
    if (auto* value = member(root, "default_profile"))
        result.default_profile = text_field(value, "$.default_profile", 64);
    if (!valid_profile_name(result.default_profile))
        fail("$.default_profile", "profile name must use 1-64 letters, digits, '.', '_' or '-'");
    if (auto* value = member(root, "defaults")) apply_patch(value, result.defaults, "$.defaults");
    if (auto* value = member(root, "profiles")) {
        expect_object(value, "$.profiles");
        if (yyjson_obj_size(value) > max_profiles)
            fail("$.profiles", "at most " + std::to_string(max_profiles) + " profiles are supported");
        std::size_t index, max;
        yyjson_val *key, *profile;
        yyjson_obj_foreach(value, index, max, key, profile) {
            const auto name = std::string(string_view_of(key));
            if (!valid_profile_name(name))
                fail("$.profiles", "invalid profile name '" + name + "'");
            const auto profile_path = "$.profiles." + name;
            expect_object(profile, profile_path);
            auto merged = result.defaults;
            apply_patch(profile, merged, profile_path);
            result.profiles.emplace(name, std::move(merged));
            result.order.push_back(name);
        }
    }
    if (result.default_profile != "default" && !result.profiles.contains(result.default_profile))
        fail("$.default_profile", "default profile '" + result.default_profile + "' is not defined");
    result.defaults.profile = result.default_profile;
    return result;
}

struct LoadedAu {
    std::string text;
    bool exists = false;
    std::filesystem::path path;
};

LoadedAu load_config_text(const std::filesystem::path& explicit_config) {
    LoadedAu result;
    if (!explicit_config.empty()) {
        std::error_code error;
        if (!std::filesystem::exists(explicit_config, error))
            throw Error("configuration file not found: " + explicit_config.string());
        result.path = explicit_config;
        result.text = read_text(explicit_config);
        result.exists = true;
        return result;
    }
    if (const auto* env = std::getenv("TST_MINER_CONFIG")) {
        if (*env) {
            const std::filesystem::path configured(env);
            std::error_code error;
            if (!std::filesystem::exists(configured, error))
                throw Error("configuration file from TST_MINER_CONFIG not found: " + configured.string());
            result.path = configured;
            result.text = read_text(configured);
            result.exists = true;
            return result;
        }
    }
    const auto discovered = discovery_config_path();
    std::error_code error;
    if (!discovered.empty() && std::filesystem::is_regular_file(discovered, error) && !error) {
        result.path = discovered;
        result.text = read_text(discovered);
        result.exists = true;
    }
    return result;
}

const Settings& select_profile(const ParsedConfig& parsed, const std::string& name,
                               const std::filesystem::path& path) {
    if (const auto found = parsed.profiles.find(name); found != parsed.profiles.end())
        return found->second;
    if (name != "default")
        throw Error("configuration profile '" + name + "' not found" +
                    (path.empty() ? std::string(" (no configuration file was loaded)") :
                     " in " + path.string()));
    return parsed.defaults;
}

void validate_pci(const std::string& input, const std::string& path) {
    if (input.empty()) return;
    auto value = input;
    if (value.size() == 16 && value.starts_with("0000")) value.erase(0, 4);
    if (value.size() != 12 || value[4] != ':' || value[7] != ':' || value[10] != '.' ||
        value.find_first_not_of("0123456789abcdefABCDEF:.") != std::string::npos)
        fail(path, "PCI address must look like 0000:01:00.0");
}

void validate_guardian(const GuardianSettings& g) {
    const bool thermal = g.core_c || g.hotspot_c || g.memory_c || g.memory_junction_c;
    if (thermal || g.minimum_gps || !g.pci.empty() || !g.directory.empty()) {
        if (g.directory.empty()) fail("$.defaults.guardian.directory", "Guardian requires a directory");
    }
    if (thermal && g.pci.empty())
        fail("$.defaults.guardian.pci", "thermal limits require a PCI address");
    validate_pci(g.pci, "$.defaults.guardian.pci");
    if (g.hysteresis < 1 || g.hysteresis > 20)
        fail("$.defaults.guardian.hysteresis", "must be between 1 and 20");
    const std::array<std::pair<std::string_view, unsigned>, 4> limits{{
        {"core_c", g.core_c}, {"hotspot_c", g.hotspot_c}, {"memory_c", g.memory_c},
        {"memory_junction_c", g.memory_junction_c}}};
    for (const auto& [label, value] : limits) {
        if (value && (value < 30 || value > 120 || value <= g.hysteresis))
            fail("$.defaults.guardian." + std::string(label),
                 "temperature limit must be 30-120 C and above hysteresis");
    }
    if (g.minimum_gps > 100000) fail("$.defaults.guardian.minimum_gps", "must not exceed 100000");
}

bool atomic_write(const std::filesystem::path& path, std::string_view data, std::string& error) {
    try {
        if (path.empty()) { error = "empty output path"; return false; }
        const auto parent = path.parent_path();
        if (!parent.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(parent, ec);
            if (ec) { error = "cannot create directory: " + parent.string(); return false; }
        }
        auto temporary = path;
        temporary += ".tmp";
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file.write(data.data(), static_cast<std::streamsize>(data.size()));
        file.flush();
        file.close();
        if (!file) { error = "cannot write temporary file: " + temporary.string(); return false; }
#ifdef _WIN32
        bool moved = false;
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) { moved = true; break; }
            if (GetLastError() != ERROR_SHARING_VIOLATION) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (!moved) {
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
            error = "cannot replace file: " + path.string();
            return false;
        }
#else
        std::error_code ec;
        std::filesystem::rename(temporary, path, ec);
        if (ec) {
            std::filesystem::remove(temporary, ec);
            error = "cannot replace file: " + path.string();
            return false;
        }
#endif
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

std::filesystem::path user_base(bool config) {
#ifdef _WIN32
    if (config) {
        if (const auto* app = env_path("APPDATA")) return std::filesystem::path(app);
        if (const auto* local = env_path("LOCALAPPDATA")) return std::filesystem::path(local);
    } else if (const auto* local = env_path("LOCALAPPDATA")) return std::filesystem::path(local);
#else
    if (config) {
        if (const auto* xdg = env_path("XDG_CONFIG_HOME")) return std::filesystem::path(xdg);
        if (const auto* home = env_path("HOME")) return std::filesystem::path(home) / ".config";
    } else {
        if (const auto* xdg = env_path("XDG_STATE_HOME")) return std::filesystem::path(xdg);
        if (const auto* home = env_path("HOME")) return std::filesystem::path(home) / ".local" / "state";
    }
#endif
    return {};
}

} // namespace

const std::vector<EngineDescriptor>& known_engines() {
    static const std::vector<EngineDescriptor> engines{
        {"sch1", "SCH1-64K", true, "implemented-qualified-single-GPU"},
        {"supernova", "Supernova", false, "recognized-not-implemented"},
        {"g1b", "G1b", false, "recognized-not-implemented"},
        {"amd-native", "AMD native", false, "recognized-not-implemented"},
        {"cpu-native", "CPU native", false, "recognized-not-implemented"},
    };
    return engines;
}

const char* env_path(const char* name) {
    const auto* value = std::getenv(name);
    if (!value || !*value) return nullptr;
    const std::filesystem::path path(value);
    if (!path.is_absolute()) return nullptr;
    return value;
}

std::string absolute_or_relative(const std::filesystem::path& path) {
    return path.lexically_normal().string();
}

namespace {
std::filesystem::path config_directory_for_preferences(bool migrate) {
    const auto base = user_base(true);
    return tst::naming::application_directory(base, migrate);
}
} // namespace

std::filesystem::path config_directory() {
    return config_directory_for_preferences(true);
}

std::filesystem::path state_directory() {
    const auto base = user_base(false);
    return tst::naming::application_directory(base);
}

std::filesystem::path discovery_config_path() {
    const auto directory = config_directory();
    return directory.empty() ? std::filesystem::path{} : directory / "config.json";
}

std::filesystem::path default_preferences_path() {
    const auto directory = config_directory();
    return directory.empty() ? std::filesystem::path{} : directory / "preferences.json";
}

std::filesystem::path default_statistics_path() {
    const auto directory = state_directory();
    return directory.empty() ? std::filesystem::path{} : directory / "statistics.json";
}

Settings builtin_defaults() {
    Settings settings;
    settings.schema_version = current_schema_version;
    return settings;
}

std::string redact_secret(std::string_view value) {
    return value.empty() ? "<unset>" : "<redacted>";
}

Settings load_file(const std::filesystem::path& path, const std::string& profile) {
    const auto text = read_text(path);
    const auto parsed = parse_config(text, path);
    const auto selected = profile.empty() ?
        (parsed.default_profile.empty() ? std::string("default") : parsed.default_profile) : profile;
    auto settings = select_profile(parsed, selected, path);
    settings.profile = selected;
    validate(settings);
    return settings;
}

std::vector<std::string> profile_names(const std::filesystem::path& explicit_config) {
    std::vector<std::string> names;
    const auto loaded = load_config_text(explicit_config);
    if (loaded.exists) {
        const auto parsed = parse_config(loaded.text, loaded.path);
        names = parsed.order;
    }
    if (std::find(names.begin(), names.end(), "default") == names.end())
        names.insert(names.begin(), "default");
    return names;
}

bool read_preferences(const std::filesystem::path& path, Preferences& out, std::string& warning) {
    out = Preferences{};
    if (path.empty()) return false;
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error) || error) return false;
    const auto backup = [&](std::string_view reason) {
        std::error_code ignored;
        auto corrupt = path;
        corrupt += ".corrupt";
        std::filesystem::remove(corrupt, ignored);
        std::filesystem::rename(path, corrupt, ignored);
        warning = "preferences file ignored (" + std::string(reason) + "); backup: " + corrupt.string();
        return false;
    };
    try {
        std::ifstream file(path, std::ios::binary);
        char buffer[8192 + 1];
        file.read(buffer, sizeof(buffer));
        if (file.bad() || !file.eof()) return backup("file too large or unreadable");
        const std::string text(buffer, static_cast<std::size_t>(file.gcount()));
        const auto doc = parse_json(text, path, "preferences");
        auto* root = yyjson_doc_get_root(doc.get());
        if (!yyjson_is_obj(root)) return backup("expected an object");
        reject_unknown(root, "$", {"schema_version", "profile", "output", "color", "unicode",
                                   "verbosity", "event_verbosity", "compact",
                                   "accepted_notifications", "job_notifications"});
        if (auto* value = member(root, "schema_version")) {
            if (!yyjson_is_uint(value) || yyjson_get_uint(value) > current_schema_version)
                return backup("newer or invalid schema version");
        }
        if (auto* value = member(root, "profile")) {
            out.profile = text_field(value, "$.profile", 64);
            if (!out.profile.empty() && !valid_profile_name(out.profile))
                return backup("invalid profile name");
        }
        if (auto* value = member(root, "output"))
            out.output = choice_field(value, "$.output", {"auto", "human", "json"});
        if (auto* value = member(root, "color"))
            out.color = choice_field(value, "$.color", {"auto", "always", "never"});
        if (auto* value = member(root, "unicode"))
            out.unicode = choice_field(value, "$.unicode", {"auto", "always", "never"});
        if (auto* value = member(root, "verbosity"))
            out.verbosity = choice_field(value, "$.verbosity", {"quiet", "normal", "verbose"});
        if (auto* value = member(root, "event_verbosity"))
            out.event_verbosity = choice_field(value, "$.event_verbosity", {"quiet", "normal", "verbose"});
        if (auto* value = member(root, "compact"))
            out.compact = bool_field(value, "$.compact");
        if (auto* value = member(root, "accepted_notifications"))
            out.accepted_notifications = bool_field(value, "$.accepted_notifications");
        if (auto* value = member(root, "job_notifications"))
            out.job_notifications = bool_field(value, "$.job_notifications");
        return true;
    } catch (const std::exception& exception) {
        return backup(exception.what());
    }
}

bool write_preferences(const std::filesystem::path& path, const Preferences& preferences,
                       std::string& error) {
    error.clear();
    if (path.empty()) { error = "no preferences path is available"; return false; }
    std::ostringstream text;
    text << "{";
    text << "\"schema_version\":" << current_schema_version;
    const auto add = [&](std::string_view key, std::string_view value) {
        if (value.empty()) return;
        text << ",\"" << key << "\":\"";
        for (const char c : value) {
            if (c == '"' || c == '\\') text << '\\';
            if (static_cast<unsigned char>(c) < 32) text << ' ';
            else text << c;
        }
        text << "\"";
    };
    add("profile", preferences.profile);
    add("output", preferences.output);
    add("color", preferences.color);
    add("unicode", preferences.unicode);
    add("verbosity", preferences.verbosity);
    add("event_verbosity", preferences.event_verbosity);
    if (preferences.compact)
        text << ",\"compact\":" << (*preferences.compact ? "true" : "false");
    if (preferences.accepted_notifications)
        text << ",\"accepted_notifications\":" << (*preferences.accepted_notifications ? "true" : "false");
    if (preferences.job_notifications)
        text << ",\"job_notifications\":" << (*preferences.job_notifications ? "true" : "false");
    text << "}\n";
    return atomic_write(path, text.str(), error);
}

std::string template_json(const std::string& default_profile) {
    std::ostringstream text;
    text << "{\n"
         << "  \"schema_version\": " << current_schema_version << ",\n"
         << "  \"default_profile\": \"" << default_profile << "\",\n"
         << "  \"defaults\": {\n"
         << "    \"pool\": {\"endpoints\": [], \"login\": \"\", \"password\": \"\",\n"
         << "             \"agent\": \"TST-Swap-Miner/Swap\", \"failover_after\": 3},\n"
         << "    \"session\": {\"coin\": \"xwp\", \"duration_ms\": null, \"max_graphs\": null,\n"
         << "                \"shares\": null, \"max_reconnects\": null,\n"
         << "                \"connect_timeout_ms\": 3000, \"response_timeout_ms\": 2000},\n"
         << "    \"worker\": {\"cpu_workers\": 3},\n"
         << "    \"watchdog\": {\"enabled\": true, \"timeout_ms\": 30000, \"max_restarts\": 5},\n"
         << "    \"guardian\": {\"directory\": null, \"pci\": null, \"core_c\": 0,\n"
         << "                 \"hotspot_c\": 0, \"memory_c\": 0, \"memory_junction_c\": 0,\n"
         << "                 \"hysteresis\": 5, \"minimum_gps\": 0},\n"
         << "    \"observatory\": {\"monitor_port\": null, \"telemetry_json\": false, \"advanced_thermal\": false},\n"
         << "    \"console\": {\"output\": \"auto\", \"color\": \"auto\", \"unicode\": \"auto\",\n"
         << "                \"verbosity\": \"normal\", \"compact\": true,\n"
         << "                \"accepted_notifications\": false, \"job_notifications\": false,\n"
         << "                \"report_interval_ms\": 10000, \"summary_interval_ms\": 180000},\n"
         << "    \"logging\": {\"event_verbosity\": \"normal\"},\n"
         << "    \"statistics\": {\"persist\": false, \"path\": null, \"history_enabled\": false,\n"
         << "                   \"history_interval_ms\": 10000, \"history_retention_ms\": 86400000,\n"
         << "                   \"history_max_samples\": 512, \"electricity_rate_per_kwh\": null,\n"
         << "                   \"currency\": \"USD\"},\n"
         << "    \"node\": {\"enabled\": false, \"endpoint\": null, \"poll_interval_ms\": 10000,\n"
         << "             \"allow_lan\": false, \"confirmation_threshold\": 6},\n"
         << "    \"coordinator\": {\"host_id\": null, \"role\": \"mining\"},\n"
         << "    \"device\": {\"index\": 0, \"uuid\": null, \"memory_layout\": \"auto\"},\n"
         << "    \"engine\": {\"id\": \"sch1\", \"fallback\": false},\n"
         << "    \"multi_gpu\": {\"enabled\": false, \"devices\": []},\n"
         << "    \"autotune\": {\"mode\": \"off\"}\n"
         << "  },\n"
         << "  \"profiles\": {\n"
         << "    \"default\": {},\n"
         << "    \"quiet\": {\"console\": {\"verbosity\": \"quiet\", \"compact\": true},\n"
         << "              \"logging\": {\"event_verbosity\": \"quiet\"}},\n"
         << "    \"detailed\": {\"console\": {\"compact\": false, \"verbosity\": \"normal\"},\n"
         << "                 \"logging\": {\"event_verbosity\": \"verbose\"}}";
    if (default_profile != "default" && default_profile != "quiet" && default_profile != "detailed")
        text << ",\n    \"" << default_profile << "\": {}";
    text << "\n  }\n"
         << "}\n";
    return text.str();
}

bool write_template(const std::filesystem::path& path, const std::string& default_profile,
                    bool overwrite, std::string& error) {
    error.clear();
    if (!valid_profile_name(default_profile)) {
        error = "profile name must use 1-64 letters, digits, '.', '_' or '-'";
        return false;
    }
    if (!overwrite) {
        std::error_code ec;
        if (std::filesystem::exists(path, ec))
            error = "configuration file already exists: " + path.string();
        if (!error.empty()) return false;
    }
    return atomic_write(path, template_json(default_profile), error);
}

namespace {
std::string json_text(std::string_view value) {
    std::string out;
    out.reserve(value.size() + 2);
    out += '"';
    for (const char c : value) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) < 32) {
                constexpr char digits[] = "0123456789abcdef";
                out += "\\u00";
                out += digits[(static_cast<unsigned char>(c) >> 4) & 0x0f];
                out += digits[static_cast<unsigned char>(c) & 0x0f];
            } else {
                out += c;
            }
        }
    }
    out += '"';
    return out;
}

std::string number(std::optional<unsigned> value) {
    return value ? std::to_string(*value) : "null";
}

std::string number(std::optional<double> value) {
    if (!value) return "null";
    std::ostringstream out;
    out << std::setprecision(12) << *value;
    return out.str();
}

std::string text_or_null(const std::string& value) {
    return value.empty() ? "null" : json_text(value);
}

std::string join_quoted(const std::vector<std::string>& values) {
    std::string out;
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i) out += ", ";
        out += json_text(values[i]);
    }
    return out;
}
} // namespace

std::string settings_json(const Settings& s) {
    std::ostringstream text;
    text << "{\n"
         << "    \"pool\": {\"endpoints\": [" << join_quoted(s.pool.endpoints) << "], \"login\": "
         << json_text(s.pool.login) << ", \"password\": " << json_text(s.pool.password)
         << ",\n             \"agent\": " << json_text(s.pool.agent)
         << ", \"failover_after\": " << s.pool.failover_after << "},\n"
         << "    \"session\": {\"coin\": " << json_text(s.session.coin)
         << ", \"duration_ms\": " << number(s.session.duration_ms)
         << ", \"max_graphs\": " << number(s.session.max_graphs)
         << ",\n                \"shares\": " << number(s.session.shares)
         << ", \"max_reconnects\": " << number(s.session.max_reconnects)
         << ",\n                \"connect_timeout_ms\": " << s.session.connect_timeout_ms
         << ", \"response_timeout_ms\": " << s.session.response_timeout_ms << "},\n"
         << "    \"worker\": {\"cpu_workers\": " << s.worker.cpu_workers << "},\n"
         << "    \"watchdog\": {\"enabled\": " << (s.watchdog.enabled ? "true" : "false")
         << ", \"timeout_ms\": " << s.watchdog.timeout_ms
         << ", \"max_restarts\": " << s.watchdog.max_restarts << "},\n"
         << "    \"guardian\": {\"directory\": " << text_or_null(s.guardian.directory)
         << ", \"pci\": " << text_or_null(s.guardian.pci)
         << ", \"core_c\": " << s.guardian.core_c
         << ",\n                 \"hotspot_c\": " << s.guardian.hotspot_c
         << ", \"memory_c\": " << s.guardian.memory_c
         << ", \"memory_junction_c\": " << s.guardian.memory_junction_c
         << ", \"hysteresis\": " << s.guardian.hysteresis
         << ",\n                 \"minimum_gps\": " << s.guardian.minimum_gps << "},\n"
         << "    \"observatory\": {\"monitor_port\": " << number(s.observatory.monitor_port)
         << ", \"telemetry_json\": " << (s.observatory.telemetry_json ? "true" : "false")
         << ", \"advanced_thermal\": " << (s.observatory.advanced_thermal ? "true" : "false") << "},\n"
         << "    \"console\": {\"output\": " << json_text(s.console.output)
         << ", \"color\": " << json_text(s.console.color)
         << ", \"unicode\": " << json_text(s.console.unicode)
         << ",\n                \"verbosity\": " << json_text(s.console.verbosity)
         << ", \"compact\": " << (s.console.compact ? "true" : "false")
         << ",\n                \"accepted_notifications\": " << (s.console.accepted_notifications ? "true" : "false")
         << ", \"job_notifications\": " << (s.console.job_notifications ? "true" : "false")
         << ",\n                \"report_interval_ms\": " << s.console.report_interval_ms
         << ", \"summary_interval_ms\": " << s.console.summary_interval_ms << "},\n"
         << "    \"logging\": {\"event_verbosity\": " << json_text(s.logging.event_verbosity) << "},\n"
         << "    \"statistics\": {\"persist\": " << (s.statistics.persist ? "true" : "false")
         << ", \"path\": " << text_or_null(s.statistics.path.value_or(""))
         << ", \"history_enabled\": " << (s.statistics.history_enabled ? "true" : "false")
         << ",\n                   \"history_interval_ms\": " << s.statistics.history_interval_ms
         << ", \"history_retention_ms\": " << s.statistics.history_retention_ms
         << ",\n                   \"history_max_samples\": " << s.statistics.history_max_samples
         << ", \"electricity_rate_per_kwh\": " << number(s.statistics.electricity_rate_per_kwh)
         << ",\n                   \"currency\": " << json_text(s.statistics.currency) << "},\n"
         << "    \"node\": {\"enabled\": " << (s.node.enabled ? "true" : "false")
         << ", \"endpoint\": " << text_or_null(s.node.endpoint)
         << ", \"poll_interval_ms\": " << s.node.poll_interval_ms
         << ",\n             \"allow_lan\": " << (s.node.allow_lan ? "true" : "false")
         << ", \"confirmation_threshold\": " << s.node.confirmation_threshold << "},\n"
         << "    \"coordinator\": {\"host_id\": " << text_or_null(s.coordinator.host_id.value_or(""))
         << ", \"role\": " << json_text(s.coordinator.role) << "},\n"
         << "    \"device\": {\"index\": " << s.device.index
         << ", \"uuid\": " << text_or_null(s.device.uuid.value_or(""))
         << ", \"memory_layout\": " << json_text(s.device.memory_layout) << "},\n"
         << "    \"engine\": {\"id\": " << json_text(s.engine.id)
         << ", \"fallback\": " << (s.engine.fallback ? "true" : "false") << "},\n"
         << "    \"multi_gpu\": {\"enabled\": " << (s.multi_gpu.enabled ? "true" : "false")
         << ", \"devices\": [" << join_quoted(s.multi_gpu.devices) << "]},\n"
         << "    \"autotune\": {\"mode\": " << json_text(s.autotune.mode) << "}\n"
         << "  }";
    return text.str();
}

bool write_profile(const std::filesystem::path& path, const std::string& profile,
                   const Settings& settings, bool merge_existing, bool set_default,
                   std::string& error) {
    error.clear();
    try {
        if (!valid_profile_name(profile)) {
            error = "profile name must use 1-64 letters, digits, '.', '_' or '-'";
            return false;
        }
        validate(settings);
        std::map<std::string, Settings> profiles;
        std::vector<std::string> order;
        std::string default_profile = profile;
        std::error_code ec;
        if (merge_existing && std::filesystem::is_regular_file(path, ec) && !ec) {
            const auto parsed = parse_config(read_text(path), path);
            order = parsed.order;
            profiles = parsed.profiles;
            // An implicit "default" profile keeps its previously effective
            // behaviour when the new defaults change.
            if (!profiles.contains(parsed.default_profile))
                profiles[parsed.default_profile] = parsed.defaults;
            if (!set_default) default_profile = parsed.default_profile;
            order.erase(std::remove(order.begin(), order.end(), profile), order.end());
        }
        profiles[profile] = settings;
        order.push_back(profile);

        std::ostringstream text;
        text << "{\n"
             << "  \"schema_version\": " << current_schema_version << ",\n"
             << "  \"default_profile\": " << json_text(default_profile) << ",\n"
             << "  \"defaults\": " << settings_json(settings) << ",\n"
             << "  \"profiles\": {\n";
        for (std::size_t i = 0; i < order.size(); ++i) {
            if (i) text << ",\n";
            text << "    " << json_text(order[i]) << ": " << settings_json(profiles.at(order[i]));
        }
        text << "\n  }\n}\n";
        const auto generated = text.str();
        // Parse the complete document before replacing the destination.
        const auto check = parse_config(generated, path);
        (void)select_profile(check, profile, path);
        return atomic_write(path, generated, error);
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

Loaded load(const std::filesystem::path& explicit_config, const std::string& cli_profile,
            const std::filesystem::path& preferences_override) {
    Loaded loaded;
    auto source = load_config_text(explicit_config);
    ParsedConfig parsed;
    if (source.exists) {
        parsed = parse_config(source.text, source.path);
        loaded.config_path = source.path;
        loaded.used_config = true;
    } else {
        parsed.defaults = builtin_defaults();
    }

    const bool explicit_source = !explicit_config.empty() ||
        (std::getenv("TST_MINER_CONFIG") && *std::getenv("TST_MINER_CONFIG"));
    const auto discovered_preferences = explicit_source
        ? [&] {
            const auto directory = config_directory_for_preferences(false);
            return directory.empty() ? std::filesystem::path{} : directory / "preferences.json";
        }()
        : default_preferences_path();
    loaded.preferences_path = !preferences_override.empty() ? preferences_override :
        (env_path("TST_MINER_PREFERENCES") ? std::filesystem::path(env_path("TST_MINER_PREFERENCES")) :
         discovered_preferences);
    Preferences preferences;
    std::string preference_warning;
    if (read_preferences(loaded.preferences_path, preferences, preference_warning)) {
        loaded.used_preferences = true;
    }
    if (!preference_warning.empty()) loaded.warnings.push_back(preference_warning);

    std::string requested = cli_profile;
    if (requested.empty()) {
        if (const auto* env = std::getenv("TST_MINER_PROFILE"); env && *env)
            requested = env;
    }
    bool from_preferences = false;
    if (requested.empty() && !preferences.profile.empty()) {
        requested = preferences.profile;
        from_preferences = true;
    }
    if (requested.empty()) requested = parsed.default_profile.empty() ? "default" : parsed.default_profile;

    Settings settings;
    try {
        settings = select_profile(parsed, requested, source.path);
    } catch (const Error&) {
        if (from_preferences) {
            loaded.warnings.push_back("preferred profile '" + requested +
                "' no longer exists; using default profile");
            requested = parsed.default_profile.empty() ? "default" : parsed.default_profile;
            settings = select_profile(parsed, requested, source.path);
        } else {
            throw;
        }
    }
    settings.profile = requested;
    if (!preferences.output.empty()) settings.console.output = preferences.output;
    if (!preferences.color.empty()) settings.console.color = preferences.color;
    if (!preferences.unicode.empty()) settings.console.unicode = preferences.unicode;
    if (!preferences.verbosity.empty()) settings.console.verbosity = preferences.verbosity;
    if (!preferences.event_verbosity.empty()) settings.logging.event_verbosity = preferences.event_verbosity;
    if (preferences.compact) settings.console.compact = *preferences.compact;
    if (preferences.accepted_notifications)
        settings.console.accepted_notifications = *preferences.accepted_notifications;
    if (preferences.job_notifications)
        settings.console.job_notifications = *preferences.job_notifications;
    validate(settings);
    loaded.settings = std::move(settings);
    loaded.profile = requested;
    return loaded;
}

void validate(const Settings& s) {
    if (s.schema_version != current_schema_version)
        fail("$.schema_version", "unsupported schema version " + std::to_string(s.schema_version));
    if (s.pool.endpoints.empty()) {
        if (!s.pool.login.empty() || !s.pool.password.empty())
            fail("$.defaults.pool.endpoints", "login/password require at least one pool endpoint");
    } else if (s.pool.login.empty()) {
        fail("$.defaults.pool.login", "pool mode requires a non-empty login");
    }
    for (const auto& endpoint : s.pool.endpoints) {
        try {
            (void)tst::stratum::parse_pool_endpoint(endpoint);
        } catch (const std::invalid_argument& error) {
            fail("$.defaults.pool.endpoints", std::string("invalid pool endpoint: ") + error.what());
        }
    }
    if (s.worker.cpu_workers < 1 || s.worker.cpu_workers > 3)
        fail("$.defaults.worker.cpu_workers", "must be 1, 2 or 3");
    if (!tst::find_coin(std::string_view(s.session.coin)))
        fail("$.defaults.session.coin", "unknown coin");
    if (s.session.duration_ms && !*s.session.duration_ms) fail("$.defaults.session.duration_ms", "must be positive");
    if (s.session.max_graphs && !*s.session.max_graphs) fail("$.defaults.session.max_graphs", "must be positive");
    if (s.session.shares && !*s.session.shares) fail("$.defaults.session.shares", "must be positive");
    if (s.session.max_reconnects && *s.session.max_reconnects > 10)
        fail("$.defaults.session.max_reconnects", "must not exceed 10");
    if (s.session.connect_timeout_ms < 10 || s.session.connect_timeout_ms > 5000)
        fail("$.defaults.session.connect_timeout_ms", "must be 10-5000 ms");
    if (s.session.response_timeout_ms < 10 || s.session.response_timeout_ms > 60000)
        fail("$.defaults.session.response_timeout_ms", "must be 10-60000 ms");
    if (s.watchdog.timeout_ms > 600000)
        fail("$.defaults.watchdog.timeout_ms", "must not exceed 600000 ms");
    if (s.watchdog.max_restarts > 20)
        fail("$.defaults.watchdog.max_restarts", "must not exceed 20");
    validate_guardian(s.guardian);
    if (s.guardian_requested()) {
        if (s.pool.endpoints.empty())
            fail("$.defaults.guardian.directory", "Guardian requires a configured live pool session");
        if (!s.watchdog.enabled)
            fail("$.defaults.guardian.directory", "Guardian requires watchdog supervision");
    }
    if (s.observatory.monitor_port && (*s.observatory.monitor_port < 1024 || *s.observatory.monitor_port > 65535))
        fail("$.defaults.observatory.monitor_port", "must be 1024-65535");
    if (s.console.report_interval_ms < 1000 || s.console.report_interval_ms > 3600000)
        fail("$.defaults.console.report_interval_ms", "must be 1000-3600000");
    if (s.console.summary_interval_ms < 1000 || s.console.summary_interval_ms > 3600000)
        fail("$.defaults.console.summary_interval_ms", "must be 1000-3600000");
    if (s.statistics.path && s.statistics.path->empty())
        fail("$.defaults.statistics.path", "must not be empty");
    if (s.statistics.history_interval_ms < 1000 || s.statistics.history_interval_ms > 600000)
        fail("$.defaults.statistics.history_interval_ms", "must be 1000-600000");
    if (s.statistics.history_retention_ms < 60000 || s.statistics.history_retention_ms > 2592000000u)
        fail("$.defaults.statistics.history_retention_ms", "must be 60000-2592000000");
    if (s.statistics.history_max_samples < 16 || s.statistics.history_max_samples > 4096)
        fail("$.defaults.statistics.history_max_samples", "must be 16-4096");
    if (s.statistics.history_enabled && !s.statistics.persist)
        fail("$.defaults.statistics.history_enabled", "historical telemetry requires statistics.persist=true");
    if (s.statistics.electricity_rate_per_kwh &&
        (!std::isfinite(*s.statistics.electricity_rate_per_kwh) ||
         *s.statistics.electricity_rate_per_kwh < 0.0 || *s.statistics.electricity_rate_per_kwh > 1000000.0))
        fail("$.defaults.statistics.electricity_rate_per_kwh", "must be 0-1000000");
    if (s.statistics.currency.empty() || s.statistics.currency.size() > 8 ||
        s.statistics.currency.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") !=
        std::string::npos)
        fail("$.defaults.statistics.currency", "must use 1-8 letters, digits, '.', '_' or '-'");
    if (s.node.enabled && s.node.endpoint.empty())
        fail("$.defaults.node.endpoint", "node monitoring requires an endpoint");
    if (!s.node.endpoint.empty()) {
        std::string reason;
        if (!valid_node_endpoint(s.node.endpoint, s.node.allow_lan, reason))
            fail("$.defaults.node.endpoint", reason);
    }
    if (s.node.poll_interval_ms < 1000 || s.node.poll_interval_ms > 300000)
        fail("$.defaults.node.poll_interval_ms", "must be 1000-300000");
    if (s.node.confirmation_threshold < 1 || s.node.confirmation_threshold > 100)
        fail("$.defaults.node.confirmation_threshold", "must be 1-100");
    if (s.coordinator.host_id && !s.coordinator.host_id->empty()) {
        const auto& id = *s.coordinator.host_id;
        if (id.size() > 128 ||
            id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") !=
            std::string::npos)
            fail("$.defaults.coordinator.host_id", "must use 1-128 letters, digits, '.', '_' or '-'");
    }
    if (s.coordinator.role != "mining" && s.coordinator.role != "research" && s.coordinator.role != "mixed")
        fail("$.defaults.coordinator.role", "must be mining, research or mixed");
    auto valid_device_identity = [](std::string_view value, std::string& why) {
        if (value.empty() || value.size() > 128) {
            why = "must use 1-128 characters";
            return false;
        }
        for (const unsigned char c : value) {
            if (c <= 32 || c == 127) {
                why = "must not contain spaces or control characters";
                return false;
            }
        }
        return true;
    };
    auto valid_ordinal = [](std::string_view value, unsigned& parsed) {
        if (value.empty() || value.size() > 3) return false;
        unsigned result = 0;
        for (const char c : value) {
            if (c < '0' || c > '9') return false;
            result = result * 10 + static_cast<unsigned>(c - '0');
        }
        if (result > 255) return false;
        parsed = result;
        return true;
    };
    auto all_digits = [](std::string_view value) {
        if (value.empty()) return false;
        for (const char c : value)
            if (c < '0' || c > '9') return false;
        return true;
    };
    if (s.device.index > 255)
        fail("$.defaults.device.index", "ordinal must be between 0 and 255");
    if (s.device.uuid && !s.device.uuid->empty()) {
        std::string why;
        if (!valid_device_identity(*s.device.uuid, why))
            fail("$.defaults.device.uuid", why);
        if (all_digits(*s.device.uuid))
            fail("$.defaults.device.uuid", "must be a stable GPU UUID, not a numeric ordinal");
    }
    if (s.device.uuid && !s.device.uuid->empty() && s.device.index > 0)
        fail("$.defaults.device.index", "device.uuid and a non-zero device.index cannot both select a GPU");
    if (!s.multi_gpu.devices.empty() && !s.multi_gpu.enabled)
        fail("$.defaults.multi_gpu.enabled", "multi_gpu.devices requires multi_gpu.enabled=true");
    if ((s.multi_gpu.enabled || !s.multi_gpu.devices.empty()) &&
        ((s.device.uuid && !s.device.uuid->empty()) || s.device.index > 0))
        fail("$.defaults.device", "single-device selection cannot be combined with multi_gpu");
    if (s.multi_gpu.devices.size() > 32)
        fail("$.defaults.multi_gpu.devices", "at most 32 device entries are accepted");
    std::set<std::string> seen_devices;
    for (std::size_t i = 0; i < s.multi_gpu.devices.size(); ++i) {
        const auto& spec = s.multi_gpu.devices[i];
        std::string why;
        if (!valid_device_identity(spec, why))
            fail("$.defaults.multi_gpu.devices[" + std::to_string(i) + "]", why);
        std::string identity = spec;
        unsigned ordinal = 0;
        if (all_digits(spec)) {
            if (!valid_ordinal(spec, ordinal))
                fail("$.defaults.multi_gpu.devices[" + std::to_string(i) + "]",
                     "must be a GPU ordinal 0-255 or a stable GPU UUID");
            identity = "ordinal:" + std::to_string(ordinal);
        }
        if (!seen_devices.insert(identity).second)
            fail("$.defaults.multi_gpu.devices[" + std::to_string(i) + "]", "duplicate device selection");
    }
    if (s.engine.id == "auto") {
        // Normalize in caller; validation accepts auto as SCH1.
    } else {
        bool known = false;
        for (const auto& engine : known_engines()) {
            if (engine.id != s.engine.id) continue;
            known = true;
            if (!engine.implemented)
                fail("$.defaults.engine.id", "engine '" + engine.id +
                    "' is recognized but not implemented or qualified in this build");
        }
        if (!known) fail("$.defaults.engine.id", "unknown engine '" + s.engine.id + "'");
    }
    if (s.engine.fallback)
        fail("$.defaults.engine.fallback", "automatic fallback to another engine is not supported");
    if (s.autotune.mode != "off")
        fail("$.defaults.autotune.mode",
             "unsupported: automatic tuning lacks a qualified production provider/entry point in this build; only mode 'off' is supported");
}

std::string redacted_banner_summary(const Settings& s, const Loaded* loaded) {
    std::ostringstream out;
    out << "profile: " << s.profile;
    if (loaded) {
        if (loaded->used_config) out << " (" << loaded->config_path.string() << ")";
        else out << " (built-in defaults)";
        if (loaded->used_preferences) out << " + preferences";
    }
    out << " | login=" << redact_secret(s.pool.login)
        << " | password=" << redact_secret(s.pool.password)
        << " | console " << (s.console.compact ? "compact" : "detailed")
        << " | guardian " << (s.guardian_requested() ? "armed" : "off")
        << " | stats " << (s.statistics.persist ? "on" : "off");
    return out.str();
}

std::string redacted_summary(const Settings& s, const Loaded* loaded) {
    std::ostringstream out;
    out << "TST Swap Miner configuration\n";
    const auto row = [&](std::string_view label, const std::string& value) {
        out << "  " << std::left << std::setw(14) << label << ' ' << value << "\n";
    };
    std::string profile = s.profile;
    if (loaded) {
        if (loaded->used_config) profile += "  (" + loaded->config_path.string() + ")";
        else profile += "  (built-in defaults)";
        if (loaded->used_preferences) profile += "  + preferences";
    }
    row("Profile", profile);
    std::string endpoints;
    for (std::size_t i = 0; i < s.pool.endpoints.size(); ++i) {
        if (i) endpoints += ", ";
        endpoints += s.pool.endpoints[i];
    }
    if (endpoints.empty()) endpoints = "none";
    row("Pool", std::to_string(s.pool.endpoints.size()) + " endpoint" +
        (s.pool.endpoints.size() == 1 ? "" : "s") + "  " + endpoints);
    row("Credentials", "login " + redact_secret(s.pool.login) +
        "  password " + redact_secret(s.pool.password));
    row("Session", s.session.coin + "  duration " +
        (s.session.duration_ms ? std::to_string(*s.session.duration_ms) + " ms" : std::string("unlimited")) +
        "  graphs " + (s.session.max_graphs ? std::to_string(*s.session.max_graphs) : std::string("unlimited")) +
        "  shares " + (s.session.shares ? std::to_string(*s.session.shares) : std::string("unlimited")) +
        "  reconnects " + (s.session.max_reconnects ? std::to_string(*s.session.max_reconnects) : std::string("unlimited")));
    std::string selection = "device " + std::to_string(s.device.index);
    if (s.device.uuid && !s.device.uuid->empty()) selection = "device UUID selected";
    if (s.multi_gpu.enabled) selection = "multi_gpu " +
        (s.multi_gpu.devices.empty() ? std::string("all detected devices") :
         std::to_string(s.multi_gpu.devices.size()) + " selected devices");
    row("Worker", std::to_string(s.worker.cpu_workers) + " CPU  " + selection +
        "  layout " + s.device.memory_layout + "  engine " +
        (s.engine.id == "auto" ? std::string("sch1") : s.engine.id));
    row("Watchdog", std::string(s.watchdog.enabled ? "On" : "Off") + "  timeout " +
        std::to_string(s.watchdog.timeout_ms) + " ms  restarts " + std::to_string(s.watchdog.max_restarts));
    if (s.guardian_requested()) {
        std::string guardian = "Armed  hysteresis " + std::to_string(s.guardian.hysteresis) + " C";
        if (!s.guardian.pci.empty()) guardian += "  PCI " + s.guardian.pci;
        if (s.guardian.core_c) guardian += "  core " + std::to_string(s.guardian.core_c) + " C";
        if (s.guardian.hotspot_c) guardian += "  hotspot " + std::to_string(s.guardian.hotspot_c) + " C";
        if (s.guardian.memory_c) guardian += "  memory " + std::to_string(s.guardian.memory_c) + " C";
        guardian += s.guardian.memory_junction_c
            ? "  VRAM junction " + std::to_string(s.guardian.memory_junction_c) + " C"
            : std::string("  VRAM junction auto");
        if (s.guardian.minimum_gps) guardian += "  floor " + std::to_string(s.guardian.minimum_gps) + " g/s";
        row("Guardian", guardian);
    } else {
        row("Guardian", "Off");
    }
    row("Observatory", std::string(s.observatory.monitor_port
        ? "Port " + std::to_string(*s.observatory.monitor_port) + " (loopback)" : "Off") +
        (s.observatory.advanced_thermal ? "  advanced thermal" : ""));
    row("Console", std::string(s.console.compact ? "Compact" : "Detailed") + "  " +
        s.console.output + " output  " + s.console.color + " color  " + s.console.unicode + " unicode  " +
        s.console.verbosity + " verbosity  events " + s.logging.event_verbosity);
    row("Notifications", std::string("accepted ") +
        (s.console.accepted_notifications ? "On" : "Off") + "  jobs " +
        (s.console.job_notifications ? "On" : "Off"));
    row("Timing", "reports " + std::to_string(s.console.report_interval_ms) + " ms  summaries " +
        std::to_string(s.console.summary_interval_ms) + " ms");
    if (s.statistics.persist) {
        std::string stats = "On";
        if (s.statistics.history_enabled)
            stats += "  history " + std::to_string(s.statistics.history_interval_ms) + " ms";
        if (s.statistics.electricity_rate_per_kwh)
            stats += "  " + std::to_string(*s.statistics.electricity_rate_per_kwh) + " " +
                s.statistics.currency + "/kWh";
        row("Statistics", stats);
        if (s.statistics.path) row("Stats path", *s.statistics.path);
    } else {
        row("Statistics", "Off");
    }
    row("Node", s.node.enabled ? "On  " + (s.node.allow_lan ? std::string("LAN") : std::string("loopback")) +
        "  endpoint <configured>  poll " + std::to_string(s.node.poll_interval_ms) + " ms" : std::string("Off"));
    row("Coordinator", (s.coordinator.host_id && !s.coordinator.host_id->empty()
        ? *s.coordinator.host_id : std::string("derived")) + "  role " + s.coordinator.role);
    return out.str();
}

} // namespace tst::config
