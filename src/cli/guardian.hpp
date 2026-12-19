// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "pool_telemetry.hpp"
#include "tst/stratum.hpp"
#include "tst/supervisor.hpp"
#include <array>
#include <filesystem>
#include <memory>

namespace tst::guardian {
using Clock = std::chrono::steady_clock;
struct Options {
    std::filesystem::path directory;
    std::string pci;
    // Core, hotspot, memory. Zero disables an individual limit.
    std::array<unsigned, 3> limits{};
    unsigned hysteresis = 5;
    unsigned minimum_gps = 0;
    std::optional<unsigned> graph_limit, share_limit;
    bool thermal() const;
    void validate() const;
};

class ThermalGate {
public:
    explicit ThermalGate(Options options);
    supervisor::Gate check(const console::BoardSample&, Clock::time_point now);
private:
    Options options_;
    bool cooling_ = false;
    std::optional<Clock::time_point> missing_since_, cool_since_;
};

struct Snapshot {
    std::uint64_t elapsed_ms = 0, graphs = 0, graphs_started = 0, submissions = 0, accepted = 0, rejected = 0, stale = 0;
    std::uint64_t pool_failures = 0, reconnects = 0, timeouts = 0, lost = 0;
    bool mining = false;
    std::string reason;
    void add(const Snapshot& counters);
};

void checkpoint(const std::filesystem::path&, const stratum::Statistics&, std::uint64_t, bool, std::string_view reason = {}) noexcept;

class Guardian {
public:
    Guardian(const Options&, std::filesystem::path checkpoint,
             std::function<void(std::string_view)> output);
    ~Guardian();
    void attach(supervisor::Policy&);
    void finish(const supervisor::Outcome&);
    const std::filesystem::path& directory() const;
    // Operator pause control shares the existing manual pause marker. Thermal
    // and safety pauses always take precedence over operator resume.
    bool pause();
    bool resume();
    bool operator_paused() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

std::string canonical_pci(std::string_view);
} // namespace tst::guardian
