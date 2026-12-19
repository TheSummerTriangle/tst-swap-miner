// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once
#include "tst/cli_contract.hpp"
#include "tst/coin_registry.hpp"
#include "tst/config.hpp"
#include "tst/memory_admission.hpp"
#include "tst/stratum.hpp"
#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace tst::launcher {

enum class Action { help, version, route_control, list_devices, run };
enum class Target { mining, selftest, direct };

struct ParsedArguments {
    Action action = Action::help;
    Target target = Target::mining;
    std::vector<std::string> forwarded_base;
    std::string coin;
    bool has_coin = false;
    bool has_run = false;
    bool has_pool = false;
    bool has_selftest = false;
    bool has_config = false;
    bool has_profile = false;
    bool has_mem_mode = false;
    bool has_output = false;
    bool has_login = false;
    bool has_pass = false;
    bool has_worker = false;
    bool has_profile_pool = false;
    bool has_port = false;
    bool has_pool_failover = false;
    bool has_workers_option = false;
    bool has_positional = false;
    bool list_devices = false;
    std::string config_path;
    std::string profile;
    std::string mem_mode;
    std::string output_option;
    std::string login_option;
    std::vector<std::string> pool_values;
    std::vector<std::string> control_names;
};

inline bool is_control_name(std::string_view token) {
    for (const auto candidate : cli::control_commands)
        if (candidate == token) return true;
    return false;
}

inline ParsedArguments parse_arguments(const std::vector<std::string>& args) {
    ParsedArguments parsed;
    const auto validate_coin = [&](const std::string& value) {
        if (parsed.has_coin)
            throw std::invalid_argument("specify --coin once with a value");
        if (!tst::find_coin(std::string_view(value)))
            throw std::invalid_argument("unknown coin");
        parsed.has_coin = true;
        parsed.coin = value;
    };

    std::size_t command_index = 0;
    bool leading_coin = false;
    if (!args.empty() && args.front() == "--coin") {
        if (args.size() < 2)
            throw std::invalid_argument("specify --coin once with a value");
        validate_coin(args[1]);
        leading_coin = true;
        command_index = 2;
    }
    if (command_index >= args.size() || args[command_index] == "--help" ||
        args[command_index] == "-h") {
        parsed.action = Action::help;
        return parsed;
    }
    if (args[command_index] == "--version" || args[command_index] == "-V") {
        parsed.action = Action::version;
        return parsed;
    }

    std::vector<bool> skip(args.size(), false);
    if (leading_coin) {
        skip[0] = true;
        skip[1] = true;
    }
    std::set<std::string> seen;
    for (std::size_t i = leading_coin ? 2 : 0; i < args.size();) {
        const auto& token = args[i];
        if (token == "--coin") {
            if (i + 1 >= args.size())
                throw std::invalid_argument("specify --coin once with a value");
            validate_coin(args[i + 1]);
            skip[i] = true;
            skip[i + 1] = true;
            i += 2;
            continue;
        }
        const bool takes = cli::takes_value(std::string_view(token)) ||
            cli::takes_value_passthrough(std::string_view(token));
        if (takes) {
            if (i + 1 >= args.size())
                throw std::invalid_argument("missing value for " + token);
            if (token != "--pool" && !seen.insert(token).second)
                throw std::invalid_argument("duplicate option");
            const auto& value = args[i + 1];
            if (token == "--config") {
                parsed.has_config = true;
                parsed.config_path = value;
            } else if (token == "--profile") {
                parsed.has_profile = true;
                parsed.profile = value;
            } else if (token == "--mem-mode") {
                parsed.has_mem_mode = true;
                parsed.mem_mode = value;
                (void)memory::parse_layout(value);
                skip[i] = true;
                skip[i + 1] = true;
            } else if (token == "--output") {
                if (value != "auto" && value != "human" && value != "json")
                    throw std::invalid_argument("invalid reporting option");
                parsed.has_output = true;
                parsed.output_option = value;
            } else if (token == "--pool") {
                parsed.has_pool = true;
                parsed.pool_values.push_back(value);
            } else if (token == "--login") {
                parsed.has_login = true;
                parsed.login_option = value;
            } else if (token == "--pass") {
                parsed.has_pass = true;
            } else if (token == "--port") {
                parsed.has_port = true;
            } else if (token == "--pool-failover") {
                parsed.has_pool_failover = true;
            } else if (token == "--cpu-workers" || token == "--workers") {
                parsed.has_workers_option = true;
            }
            if (is_control_name(token)) parsed.control_names.push_back(token);
            i += 2;
            continue;
        }
        if (cli::is_flag(std::string_view(token)) ||
            cli::is_flag_passthrough(std::string_view(token))) {
            if (token == "--help" || token == "-h" || token == "--version" || token == "-V")
                throw std::invalid_argument("option " + token + " must be the first argument");
            if (token != "--force" && !seen.insert(token).second)
                throw std::invalid_argument("duplicate option");
            if (token == "--run") parsed.has_run = true;
            else if (token == "--selftest") parsed.has_selftest = true;
            else if (token == "--worker") parsed.has_worker = true;
            else if (token == "--profile-pool") parsed.has_profile_pool = true;
            else if (token == "--list-devices") {
                parsed.list_devices = true;
                parsed.control_names.push_back(token);
            } else if (is_control_name(token)) {
                parsed.control_names.push_back(token);
            }
            i += 1;
            continue;
        }
        if (!token.empty() && token[0] == '-')
            throw std::invalid_argument("unknown option: " + token);
        parsed.has_positional = true;
        i += 1;
    }

    for (std::size_t i = 0; i < args.size(); ++i)
        if (!skip[i]) parsed.forwarded_base.push_back(args[i]);

    if (!parsed.control_names.empty()) {
        parsed.action = (parsed.list_devices && parsed.control_names.size() == 1 &&
                         parsed.forwarded_base.size() == 1 &&
                         parsed.forwarded_base.front() == "--list-devices")
            ? Action::list_devices : Action::route_control;
        return parsed;
    }
    if (parsed.has_selftest && (parsed.has_run || parsed.has_pool))
        throw std::invalid_argument("--selftest cannot be combined with --run or --pool");
    if (parsed.has_run || parsed.has_pool) {
        if (parsed.has_pool && !parsed.has_run)
            throw std::invalid_argument("explicit --run required");
        parsed.action = Action::run;
        parsed.target = Target::mining;
        return parsed;
    }
    if (parsed.has_selftest) {
        parsed.action = Action::run;
        parsed.target = Target::selftest;
        return parsed;
    }
    if (parsed.has_config || parsed.has_profile)
        throw std::invalid_argument("explicit --run required");
    if (!parsed.has_positional)
        throw std::invalid_argument("explicit --run required");
    parsed.action = Action::run;
    parsed.target = Target::direct;
    return parsed;
}

struct ConfigurationResolution {
    memory::LayoutPreference requested = memory::LayoutPreference::auto_select;
    bool live_pool = false;
    bool human = true;
    bool constellation = false;
    bool multi_gpu = false;
    config::Settings settings;
};

inline std::filesystem::path path_from_utf8(const std::string& value) {
    if (value.empty()) return {};
    const auto* bytes = reinterpret_cast<const char8_t*>(value.data());
    return std::filesystem::path(std::u8string(bytes, value.size()));
}

inline ConfigurationResolution resolve_configuration(const ParsedArguments& parsed,
                                                      bool tty_out, bool tty_error) {
    const std::filesystem::path config_path = parsed.has_config
        ? path_from_utf8(parsed.config_path) : std::filesystem::path{};
    const auto loaded = tst::config::load(config_path,
        parsed.has_profile ? parsed.profile : std::string{});
    ConfigurationResolution result;
    const auto requested_text = parsed.has_mem_mode
        ? std::string_view(parsed.mem_mode)
        : std::string_view(loaded.settings.device.memory_layout);
    result.requested = memory::parse_layout(requested_text);
    result.settings = loaded.settings;
    result.constellation = loaded.settings.multi_gpu.enabled ||
        !loaded.settings.multi_gpu.devices.empty() ||
        (loaded.settings.device.uuid.has_value() && !loaded.settings.device.uuid->empty()) ||
        loaded.settings.device.index > 0;
    result.multi_gpu = loaded.settings.multi_gpu.enabled ||
        !loaded.settings.multi_gpu.devices.empty();
    result.live_pool = parsed.has_pool || !loaded.settings.pool.endpoints.empty();
    for (const auto& endpoint : parsed.pool_values)
        (void)tst::stratum::parse_pool_endpoint(endpoint);
    const auto& login = parsed.has_login ? parsed.login_option : loaded.settings.pool.login;
    if (result.live_pool && (parsed.has_port || login.empty()))
        throw std::invalid_argument("pool mode requires --login and takes its port from --pool HOST:PORT");
    if (!result.live_pool && (parsed.has_pass || parsed.has_profile_pool))
        throw std::invalid_argument("--pass and --profile-pool require --pool");
    if (!result.live_pool && (parsed.has_workers_option || parsed.has_pool_failover))
        throw std::invalid_argument("--cpu-workers and --pool-failover require --pool");
    if (parsed.has_worker && !result.live_pool)
        throw std::invalid_argument("--worker requires --pool");
    const auto output = parsed.has_output ? parsed.output_option : loaded.settings.console.output;
    result.human = output == "json" ? false : output == "human" ? true : (tty_out && tty_error);
    return result;
}

inline std::vector<std::string> forwarded_for_launch(const ParsedArguments& parsed,
                                                      memory::LayoutPreference selected,
                                                      bool include_coin,
                                                      bool explicit_mining_layout) {
    auto forwarded = parsed.forwarded_base;
    if (include_coin && parsed.has_coin) {
        forwarded.push_back("--coin");
        forwarded.push_back(parsed.coin);
    }
    const bool mem8 = selected == memory::LayoutPreference::layout_8g;
    if (explicit_mining_layout || mem8) {
        forwarded.push_back("--mem-mode");
        forwarded.push_back(std::string(memory::layout_name(selected)));
    }
    return forwarded;
}

} // namespace tst::launcher
