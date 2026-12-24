// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "pool_telemetry.hpp"
#include "tst/stratum.hpp"
#include <filesystem>

namespace tst::observatory {

struct Device {
    std::string name, architecture, pci, layout;
    std::string backend = "cuda";
    std::string id;
    std::string engine = "sch1-64k";
    std::string state = "active";
    std::string uuid;
    std::string guardian_state;
    std::string guardian_reason;
    // Per-device VRAM protection status for multi-GPU/Constellation reporting.
    // Empty state means the device does not carry a per-device status and the
    // global Guardian status is authoritative.
    std::string vram_protection_state;
    std::string vram_protection_mode;
    unsigned vram_protection_limit_c = 0;
    std::string vram_protection_sensor;
    std::string vram_protection_qualification;
    std::string vram_protection_reason;
    std::uint32_t attempt = 0;

    bool operator==(const Device&) const = default;
};
struct Rates {
    std::optional<double> rolling, cumulative;
};
struct DeviceSample {
    Device identity;
    console::BoardSample board;
    std::optional<double> useful_graphs_per_joule;
    Rates solver, useful;
    std::optional<std::uint64_t> solver_completed, useful_completed, discarded_graphs;
    std::optional<double> rolling_seconds;
    std::string state = "active", guardian_state, guardian_reason;
    std::int64_t sampled_unix_ms = 0;
    std::optional<std::uint64_t> accepted, rejected, stale;
    std::optional<std::uint64_t> candidates, verified_solutions;
    std::optional<std::uint64_t> submitted, pending, lost, shares_discarded;
    bool shares_known = false;
};
struct Snapshot {
    stratum::TelemetrySample mining;
    // Own the reason string as snapshots cross thread boundaries.
    std::string exit_reason;
    Rates solver, useful;
    std::optional<double> rolling_seconds;
    std::vector<DeviceSample> devices;
    std::uint64_t sequence = 0;
    std::int64_t sampled_unix_ms = 0;
    std::string guardian_state = "disabled", guardian_reason;
    // Presentation only: false when a telemetry JSON payload carried no uptime,
    // so the overview shows N/A rather than 00:00:00.
    bool uptime_known = true;
};
struct AttemptTotals {
    std::uint64_t graphs_completed = 0, solver_completed = 0;
    std::uint64_t accepted = 0, rejected = 0, stale = 0, lost = 0, submissions = 0;
    std::uint64_t elapsed_ms = 0;
    std::optional<double> energy_joules;
    // Covered board energy split by source. These remain useful when a sibling
    // attempt or device has no energy counter; energy_complete stays conservative.
    std::optional<double> energy_measured_joules, energy_estimated_joules;
    std::optional<double> energy_integrated_joules;
    std::uint64_t energy_unknown_intervals = 0;
    std::string energy_source;
    bool energy_complete = false;
};
std::optional<AttemptTotals> attempt_totals(std::string_view worker_json);
std::string json(const Snapshot& snapshot);

// One latest-value mailbox and one reporting thread. Producers hand over
// counters only. Sampling, JSON encoding, reporting and IPC run off-thread.
class Feed {
public:
    using Consumer = std::function<void(const Snapshot&, bool report)>;
    Feed(unsigned report_interval_ms, Consumer consume, bool advanced_thermal = false);
    ~Feed();
    void device(Device);
    void devices(std::vector<Device>);
    void update_device(Device);
    struct DeviceProgress {
        std::uint64_t graphs_completed = 0;
        std::uint64_t useful_graphs_completed = 0;
        std::uint64_t discarded_graphs = 0;
        std::uint64_t candidates = 0, verified_solutions = 0;
        std::uint64_t submitted = 0, pending = 0;
        std::uint64_t accepted = 0, rejected = 0, stale = 0, lost = 0, shares_discarded = 0;
        bool shares_known = false;
    };
    void device_progress(std::string_view device_id, DeviceProgress progress);
    void guardian(std::string state, std::string reason = {});
    void submit(const stratum::TelemetrySample&);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

void write_snapshot(const std::filesystem::path&, std::string_view) noexcept;

struct Runtime {
    std::string state = "starting", guardian_state = "disabled", guardian_reason, reason;
    bool watchdog_enabled = false, performance_degraded = false;
    unsigned restarts = 0, hangs = 0;
    std::string vram_state = "checking", vram_mode = "auto", vram_sensor, vram_qualification, vram_reason;
    unsigned vram_limit_c = 0;
};
class Store {
public:
    explicit Store(bool watchdog, bool guardian);
    ~Store();
    void worker(std::string_view json);
    void worker_started(unsigned attempt);
    void worker_stopped(const std::filesystem::path& worker_file = {});
    void event(std::string_view);
    void node(std::string_view json);
    void metadata(std::string_view json);
    void stopped(std::string_view);
    std::string response(const std::filesystem::path& worker_file = {}) const;
    // Returns and clears the just-finished worker attempt exactly once.
    std::optional<AttemptTotals> take_last_attempt();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

std::string_view pool_state(stratum::PoolState);
} // namespace tst::observatory
