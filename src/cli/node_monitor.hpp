// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace tst::node {

struct Options {
    bool enabled = false;
    std::string endpoint;
    unsigned poll_interval_ms = 10000;
    bool allow_lan = false;
    unsigned confirmation_threshold = 6;
};

bool validate_endpoint(std::string_view endpoint, bool allow_lan, std::string& reason);
std::string disabled_json(std::string_view reason);

// Optional read-only Swap node JSON-RPC monitor. It only calls get_info and
// block header methods; it never submits blocks or mutates node state.
class Monitor {
public:
    using Consumer = std::function<void(std::string_view)>;
    Monitor(Options options, Consumer consumer);
    ~Monitor();
    Monitor(const Monitor&) = delete;
    Monitor& operator=(const Monitor&) = delete;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace tst::node
