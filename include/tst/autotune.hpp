// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "tst/cuckaroo29s.hpp"

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace tst::autotune {

using Clock = std::chrono::steady_clock;
using Deadline = Clock::time_point;

enum class Layout { compact, standard };
enum class Mode { off, automatic, retune };

struct Target {
    std::string os_arch; // Include the OS release and machine architecture.
    std::string gpu_model;
    std::string pci_id;
    unsigned compute_capability = 0; // e.g. 89
    unsigned total_vram_mib = 0;
    std::string driver;
    std::string runtime;

    bool operator==(const Target&) const = default;
};

struct Device {
    Target target;
    std::string uuid;
    // Effective free memory, including operator cap, before the total-memory reserve.
    unsigned free_vram_mib = 0;
    bool exclusive = false;
};

struct Hardware {
    std::string cpu_model;
    // Stable topology/affinity identity. Do not put live utilization here.
    std::string cpu_topology;
    unsigned available_cpus = 0;
    std::vector<Device> devices;
};

struct Artifact {
    Layout layout;
    std::string variant;
    std::string binary_sha256;
    std::string kernel_sha256;
    // Exact qualified targets for this layout and these artifact bytes.
    std::vector<Target> qualified_targets;
};

struct FixtureGraph {
    c29s::Bytes pre_pow;
    std::uint32_t nonce = 0;
    std::vector<c29s::Proof> solutions;
};

struct Fixture {
    std::vector<FixtureGraph> graphs;
};

struct Package {
    // Supply records only for installed artifacts verified against the package receipt.
    std::vector<Artifact> artifacts;
    // Pinned digest of the independently verified, full-size known-answer panel.
    c29s::Hash fixture_digest{};
};

struct DeviceChoice {
    std::string uuid;
    Layout layout = Layout::standard;
    std::string variant;
    std::string binary_sha256;
    std::string kernel_sha256;

    bool operator==(const DeviceChoice&) const = default;
};

struct Profile {
    unsigned workers = 0;
    std::vector<DeviceChoice> devices;

    bool operator==(const Profile&) const = default;
};

class HardwareProvider {
public:
    virtual ~HardwareProvider() = default;
    // Read-only, local probe. Return empty if the data cannot be obtained by the deadline.
    virtual std::optional<Hardware> probe(Deadline) = 0;
};

struct Health {
    bool stable = false; // Qualified clock, temperature and load conditions.
    unsigned faults = 0;
    unsigned retries = 0;
    unsigned fallbacks = 0;
    unsigned truncations = 0;
    unsigned duplicates = 0;
    unsigned solution_limit = 0;
};

struct GraphResult {
    std::uint32_t nonce = 0;
    std::vector<c29s::Proof> solutions;
};

struct FixtureResult {
    Health health;
    std::vector<GraphResult> graphs;
};

struct TimingRequest {
    unsigned graphs = 0;
    unsigned warmup_graphs = 0;
    std::chrono::seconds settle_before{};
};

struct TimingResult {
    Health health;
    // One steady GPU/finisher time in milliseconds per requested timed graph.
    std::vector<double> steady_ms;
};

class BenchmarkProvider {
public:
    virtual ~BenchmarkProvider() = default;
    // Both operations are offline. The provider must cancel and clean up by the deadline,
    // including allocation, settling, graph execution and context teardown.
    virtual std::optional<FixtureResult> check(const Profile&, const Fixture&, Deadline) = 0;
    // Use the same deterministic workload in each block. Exclude warmup and settle time
    // from recorded samples, and account for faults across the entire invocation.
    virtual std::optional<TimingResult> measure(const Profile&, TimingRequest, Deadline) = 0;
};

std::filesystem::path default_cache_directory();

struct Options {
    Mode mode = Mode::off;
    std::optional<unsigned> workers;
    std::optional<Layout> layout;
    std::filesystem::path cache_directory = default_cache_directory();
    std::chrono::milliseconds budget = std::chrono::seconds(110);
};

enum class Source { default_path, manual, cache, tuned, invalid_override };
enum class Reason {
    disabled, unsupported, unsafe_override, invalid_fixture, budget, provider_failure,
    baseline_failed, correctness_failed, measurement_failed, no_clear_gain, cache_hit, confirmed, manual
};

struct Decision {
    Source source = Source::default_path;
    Reason reason = Reason::disabled;
    // An empty profile delegates to the existing launcher defaults. An invalid override
    // is an error for the caller. A populated profile must still use normal miner safeguards.
    std::optional<Profile> profile;
    std::optional<double> confirmed_gain_percent;
    bool persisted = false;
};

c29s::Hash fixture_digest(const Fixture&);
Decision select(const Options&, const Package&, const Fixture&, HardwareProvider&, BenchmarkProvider&);

} // namespace tst::autotune
