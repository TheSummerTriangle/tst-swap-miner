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
// Conservative default for qualified GDDR6X memory-junction telemetry (spec
// limit is typically 110 C). Explicit configuration overrides this value.
inline constexpr unsigned default_memory_junction_c = 95;

struct Options {
    std::filesystem::path directory;
    std::string pci;
    // Core, hotspot, NVML memory. Zero disables an individual limit.
    std::array<unsigned, 3> limits{};
    // Zero enables automatic VRAM-junction protection when reliable qualified
    // telemetry is available; 30..120 configures an explicit threshold.
    unsigned memory_junction_c = 0;
    unsigned hysteresis = 5;
    unsigned minimum_gps = 0;
    // Optional driver-stack override for tests/integration; empty auto-detects.
    std::string driver_stack;
    std::optional<unsigned> graph_limit, share_limit;
    bool thermal() const;
    bool memory_junction_auto() const { return memory_junction_c == 0; }
    void validate() const;
};

struct VramProtectionStatus {
    // checking, armed, cooling, unsupported, unavailable, stale, fault, disabled
    std::string state = "checking";
    std::string mode = "auto";       // auto or configured
    unsigned limit_c = 0;
    std::string sensor;
    std::string qualification;
    std::string reason;
};

class ThermalGate {
public:
    explicit ThermalGate(Options options);
    supervisor::Gate check(const console::BoardSample&, Clock::time_point now);
    const VramProtectionStatus& vram_protection() const { return vram_; }
private:
    Options options_;
    bool cooling_ = false;
    bool junction_armed_ = false;
    bool junction_cooling_ = false;
    std::optional<Clock::time_point> missing_since_, cool_since_;
    VramProtectionStatus vram_;
};

struct Snapshot {
    std::uint64_t elapsed_ms = 0, graphs = 0, graphs_started = 0, submissions = 0, accepted = 0, rejected = 0, stale = 0;
    std::uint64_t pool_failures = 0, reconnects = 0, timeouts = 0, lost = 0;
    std::uint64_t solver_retries = 0, solver_fallbacks = 0;
    unsigned solver_fault_mask = 0;
    std::string productive_state;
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
