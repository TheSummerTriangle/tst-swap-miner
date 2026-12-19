// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace tst::constellation {

enum class Backend { cuda, opencl, simulated };
enum class Layout { compact, standard };
enum class DeviceState { admitted, ready, mining, paused, restarting, quarantined, removed, orphaned };
enum class AttemptState { assigned, active, paused, retired, quarantined, orphaned, exhausted };
enum class Authority { supervisor, guardian, watchdog, operator_request };
enum class Restriction : std::uint32_t {
    none = 0,
    operator_pause = 1u << 0,
    guardian_thermal = 1u << 1,
    pool_disconnect = 1u << 2,
    epoch_transition = 1u << 3,
    watchdog_recovery = 1u << 4,
    quarantine = 1u << 5,
    shutdown = 1u << 6,
};
using RestrictionMask = std::uint32_t;

constexpr RestrictionMask restriction_bit(Restriction restriction) noexcept {
    return static_cast<RestrictionMask>(restriction);
}
constexpr RestrictionMask all_restrictions() noexcept {
    return restriction_bit(Restriction::operator_pause) |
        restriction_bit(Restriction::guardian_thermal) |
        restriction_bit(Restriction::pool_disconnect) |
        restriction_bit(Restriction::epoch_transition) |
        restriction_bit(Restriction::watchdog_recovery) |
        restriction_bit(Restriction::quarantine) |
        restriction_bit(Restriction::shutdown);
}
constexpr RestrictionMask persistent_restrictions() noexcept {
    return all_restrictions() & ~restriction_bit(Restriction::shutdown);
}
inline bool has_restriction(RestrictionMask mask, Restriction restriction) noexcept {
    return (mask & restriction_bit(restriction)) != 0;
}
inline constexpr bool is_dominant_restriction(Restriction restriction) noexcept {
    return restriction == Restriction::quarantine || restriction == Restriction::shutdown;
}
enum class LayoutDecision { compact, standard, refused };
enum class AddStatus { added, duplicate_identity, invalid, capacity_exhausted };
enum class BeginStatus { started, existing, reappeared_retired, invalid, capacity_exhausted };
enum class RestartStatus { accepted, coalesced, exhausted, unknown_device, not_active };
enum class CandidateStatus {
    accepted, duplicate, stale, invalid_identity, out_of_class, paused, quarantined, orphaned, unknown_device, not_active
};
enum class RecoverStatus { recovered, invalid_snapshot };

struct LayoutPolicy {
    std::uint64_t standard_min_mib = 9216;
    std::uint64_t compact_min_mib = 7168;
};

struct DeviceRecord {
    std::string id; // Stable backend-qualified identity. Never an ordinal.
    Backend backend = Backend::simulated;
    std::string uuid;
    std::string pci;
    std::string model;
    std::string architecture;
    unsigned compute_capability = 0;
    std::uint64_t total_vram_mib = 0;
    std::uint64_t usable_vram_mib = 0;
    Layout layout = Layout::standard;
    bool display_attached = false;
    bool qualified = false;
    unsigned cpu_workers = 1;
    std::string affinity;
};

bool checked_add(std::uint64_t lhs, std::uint64_t rhs, std::uint64_t& result) noexcept;
bool checked_mul(std::uint64_t lhs, std::uint64_t rhs, std::uint64_t& result) noexcept;

class NonceClass {
public:
    NonceClass() = default;
    NonceClass(std::uint64_t first, std::uint64_t stride, std::uint64_t limit);
    NonceClass(std::uint64_t first, std::uint64_t stride, std::uint64_t limit, std::uint64_t next);
    bool valid() const noexcept;
    bool exhausted() const noexcept;
    bool contains(std::uint64_t nonce) const noexcept;
    // Conservative overlap test. Same-stride classes are compared exactly;
    // different strides are treated as overlapping because this harness cannot prove disjointness.
    bool overlaps(const NonceClass& other) const noexcept;
    std::optional<std::uint64_t> take() noexcept;
    std::uint64_t remaining() const noexcept;
    std::uint64_t first() const noexcept { return first_; }
    std::uint64_t stride() const noexcept { return stride_; }
    std::uint64_t next() const noexcept { return next_; }
    std::uint64_t limit() const noexcept { return limit_; }
private:
    std::uint64_t first_ = 0, stride_ = 0, next_ = 0, limit_ = 0;
};

struct OwnershipConfig {
    unsigned nonce_bits = 32;
    // Residue/stride space, not a 21-class limit. The epoch reserves this many
    // immutable classes up front; additions/restarts consume unused residues.
    std::uint64_t class_capacity = 4096;
    unsigned max_attempts_per_device = 8;
    std::size_t recent_header_capacity = 64;
    std::uint64_t min_nonces_per_class = 64;
};

struct Assignment {
    std::string device_id;
    std::uint32_t attempt = 0;
    std::uint32_t residue = 0;
    NonceClass nonce;
    AttemptState state = AttemptState::assigned;
};

struct WorkerTelemetry {
    std::string device_id;
    DeviceState state = DeviceState::admitted;
    std::uint32_t attempt = 0;
    std::uint32_t residue = 0;
    std::uint64_t first = 0, stride = 0, next = 0;
    std::uint64_t remaining = 0;
    // Cumulative graph counters across assignments and epochs.
    std::uint64_t graphs = 0, useful_graphs = 0, discarded_graphs = 0;
    std::uint64_t candidates = 0, shares = 0;
    std::uint64_t board_joules = 0;
    bool energy_valid = false;
    bool exhausted = false;
    bool orphaned = false;
};

struct Telemetry {
    std::string header_hash;
    std::uint64_t epoch = 0;
    std::vector<WorkerTelemetry> devices;
    std::uint64_t aggregate_graphs = 0;
    std::uint64_t aggregate_useful_graphs = 0;
    std::uint64_t aggregate_discarded_graphs = 0;
    std::uint64_t aggregate_candidates = 0;
    std::uint64_t aggregate_shares = 0;
    std::uint64_t aggregate_joules = 0;
    bool energy_complete = false;
    std::size_t active = 0, paused = 0, quarantined = 0, removed = 0, orphaned = 0;
};

struct Candidate {
    std::string device_id;
    std::string header_hash;
    std::uint64_t epoch = 0;
    std::uint32_t attempt = 0;
    std::uint64_t nonce = 0;
    std::uint64_t job_generation = 0;
    std::uint64_t proof_hash = 0;
};

struct CandidateResult {
    CandidateStatus status = CandidateStatus::invalid_identity;
    Assignment assignment{};
};

class Supervisor {
public:
    explicit Supervisor(OwnershipConfig config = {});
    ~Supervisor();
    Supervisor(Supervisor&&) noexcept;
    Supervisor& operator=(Supervisor&&) noexcept;
    Supervisor(const Supervisor&) = delete;
    Supervisor& operator=(const Supervisor&) = delete;

    AddStatus add_device(const DeviceRecord& device);
    bool remove_device(std::string_view device_id);
    bool quarantine_device(std::string_view device_id);
    bool pause_device(std::string_view device_id);
    bool resume_device(std::string_view device_id);
    bool apply_restriction(std::string_view device_id, Restriction restriction);
    bool release_restriction(std::string_view device_id, Restriction restriction);
    RestrictionMask restrictions(std::string_view device_id) const;
    bool execution_permitted(std::string_view device_id) const;
    std::optional<DeviceState> device_state(std::string_view device_id) const;
    void engage_shutdown();
    void clear_shutdown_for_recovery();
    AddStatus readmit_recovered_device(const DeviceRecord& device);

    BeginStatus begin_header(std::string header_hash);
    void end_header();

    RestartStatus request_restart(std::string_view device_id, Authority authority, std::string_view reason);
    RestartStatus retry_failed_restart(std::string_view device_id, Authority authority, std::string_view reason);
    bool complete_restart(std::string_view device_id);

    CandidateResult submit(const Candidate& candidate);
    bool sync_progress(std::string_view device_id, std::uint64_t epoch, std::uint32_t attempt,
                       std::uint64_t next_nonce, std::uint64_t graphs_completed,
                       std::uint64_t discarded_graphs = 0);
    bool simulate_graph(std::string_view device_id);
    void set_energy(std::string_view device_id, std::uint64_t joules, bool valid);
    std::size_t reconcile_survivors(const std::vector<std::string>& live_device_ids);

    std::optional<std::uint64_t> next_nonce(std::string_view device_id) const;
    const DeviceRecord* device(std::string_view device_id) const;
    const std::optional<Assignment>& assignment(std::string_view device_id) const;
    const std::string& header() const;
    std::uint64_t epoch() const;
    bool replay_allowed(std::string_view header_hash) const;

    Telemetry telemetry() const;
    std::string snapshot() const;
    static RecoverStatus restore(std::string_view snapshot, Supervisor& out, std::string& error);

    static LayoutDecision layout_for(const DeviceRecord& device, const LayoutPolicy& policy = {});
    const OwnershipConfig& config() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace tst::constellation
