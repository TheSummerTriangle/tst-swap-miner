// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/constellation.hpp"

#include <algorithm>
#include <deque>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace tst::constellation {
namespace {

constexpr int kSnapshotVersion = 3;

std::uint64_t nonce_limit(const OwnershipConfig& config) {
    return std::uint64_t{1} << config.nonce_bits;
}

void validate_config(const OwnershipConfig& config) {
    if (config.nonce_bits < 1 || config.nonce_bits > 32)
        throw std::invalid_argument("nonce bits must be 1..32");
    const auto limit = nonce_limit(config);
    if (config.class_capacity == 0 || config.class_capacity >= limit ||
        config.class_capacity > std::numeric_limits<std::uint32_t>::max())
        throw std::invalid_argument("class capacity must be a nonempty uint32 residue space below the nonce domain");
    if (config.max_attempts_per_device == 0)
        throw std::invalid_argument("max attempts must be positive");
    if (config.min_nonces_per_class == 0)
        throw std::invalid_argument("minimum nonces per class must be positive");
    const NonceClass first_probe(1, config.class_capacity, limit);
    const NonceClass last_probe(config.class_capacity, config.class_capacity, limit);
    if (!first_probe.valid() || !last_probe.valid() ||
        first_probe.remaining() < config.min_nonces_per_class ||
        last_probe.remaining() < config.min_nonces_per_class)
        throw std::invalid_argument("class capacity leaves too few nonces per class");
}

bool inactive(DeviceState state) {
    return state == DeviceState::removed || state == DeviceState::quarantined ||
        state == DeviceState::orphaned;
}

int yes_no(bool value) { return value ? 1 : 0; }

} // namespace

bool checked_add(std::uint64_t lhs, std::uint64_t rhs, std::uint64_t& result) noexcept {
    if (lhs > std::numeric_limits<std::uint64_t>::max() - rhs) return false;
    result = lhs + rhs;
    return true;
}

bool checked_mul(std::uint64_t lhs, std::uint64_t rhs, std::uint64_t& result) noexcept {
    if (lhs && rhs > std::numeric_limits<std::uint64_t>::max() / lhs) return false;
    result = lhs * rhs;
    return true;
}

NonceClass::NonceClass(std::uint64_t first, std::uint64_t stride, std::uint64_t limit)
    : first_(first), stride_(stride), next_(first), limit_(limit) {}

NonceClass::NonceClass(std::uint64_t first, std::uint64_t stride, std::uint64_t limit,
                       std::uint64_t next)
    : first_(first), stride_(stride), next_(next), limit_(limit) {}

bool NonceClass::valid() const noexcept {
    if (!stride_ || !limit_ || first_ == 0 || first_ >= limit_ || next_ < first_ || next_ > limit_) return false;
    if (next_ == limit_) return true;
    return (next_ - first_) % stride_ == 0;
}

bool NonceClass::exhausted() const noexcept { return !valid() || next_ >= limit_; }

bool NonceClass::contains(std::uint64_t nonce) const noexcept {
    if (!stride_ || first_ >= limit_ || nonce < first_ || nonce >= limit_) return false;
    return (nonce - first_) % stride_ == 0;
}

bool NonceClass::overlaps(const NonceClass& other) const noexcept {
    if (!valid() || !other.valid() || stride_ != other.stride_) return true;
    const auto lo = std::max(first_, other.first_);
    const auto hi = std::min(limit_, other.limit_);
    if (lo >= hi) return false;
    return (lo - first_) % stride_ == (lo - other.first_) % stride_;
}

std::optional<std::uint64_t> NonceClass::take() noexcept {
    if (!valid() || next_ >= limit_) return std::nullopt;
    const auto value = next_;
    if (stride_ > limit_ - value) next_ = limit_;
    else next_ = value + stride_;
    return value;
}

std::uint64_t NonceClass::remaining() const noexcept {
    if (!valid() || next_ >= limit_) return 0;
    return 1 + (limit_ - 1 - next_) / stride_;
}

struct Supervisor::Impl {
    struct Worker {
        DeviceRecord device;
        DeviceState state = DeviceState::admitted;
        std::uint32_t attempt = 0;
        std::optional<Assignment> assignment;
        bool restart_pending = false;
        RestrictionMask restrictions = 0;
        // Cumulative across jobs and attempts. Only accepted current-assignment
        // completions are useful; late drops are tracked separately.
        std::uint64_t graphs = 0, useful_graphs = 0, discarded_graphs = 0;
        // Last reported cumulative counters for the current assignment only.
        std::uint64_t assignment_graphs = 0, assignment_discarded = 0;
        std::uint64_t candidates = 0, shares = 0;
        std::uint64_t board_joules = 0;
        bool energy_valid = false;
        bool orphaned = false;
    };

    OwnershipConfig config;
    std::map<std::string, Worker> workers;
    std::map<std::string, std::uint64_t> retired;
    std::set<std::pair<std::string, std::uint64_t>> seen_nonces;
    std::set<std::pair<std::string, std::uint64_t>> seen_proofs;
    std::deque<std::string> recent_headers;
    std::string current_header;
    std::uint64_t epoch = 0;
    std::uint64_t next_epoch = 1;
    std::uint64_t next_residue = 1;

    explicit Impl(OwnershipConfig cfg) : config(cfg) { validate_config(config); }

    Worker* find(std::string_view id) {
        const auto found = workers.find(std::string(id));
        return found == workers.end() ? nullptr : &found->second;
    }
    const Worker* find(std::string_view id) const {
        const auto found = workers.find(std::string(id));
        return found == workers.end() ? nullptr : &found->second;
    }

    void refresh_state(Worker& worker) const {
        if (worker.state == DeviceState::removed || worker.state == DeviceState::quarantined ||
            worker.state == DeviceState::orphaned) {
            if (worker.state == DeviceState::quarantined)
                worker.restrictions |= restriction_bit(Restriction::quarantine);
            if (worker.assignment) {
                if (worker.state == DeviceState::quarantined)
                    worker.assignment->state = AttemptState::quarantined;
                else if (worker.state == DeviceState::orphaned)
                    worker.assignment->state = AttemptState::orphaned;
                else
                    worker.assignment->state = AttemptState::retired;
            }
            return;
        }
        if (worker.restart_pending) {
            worker.state = DeviceState::restarting;
            return;
        }
        if (!current_header.empty() && worker.assignment) {
            if (worker.restrictions != 0) {
                worker.state = DeviceState::paused;
                if (worker.assignment->state != AttemptState::exhausted)
                    worker.assignment->state = AttemptState::paused;
            } else {
                worker.state = DeviceState::mining;
                if (worker.assignment->state != AttemptState::exhausted)
                    worker.assignment->state = AttemptState::active;
            }
            return;
        }
        if (worker.restrictions != 0) {
            worker.state = DeviceState::paused;
            if (worker.assignment && worker.assignment->state != AttemptState::exhausted)
                worker.assignment->state = AttemptState::paused;
        } else {
            worker.state = worker.state == DeviceState::admitted ? DeviceState::admitted
                                                                 : DeviceState::ready;
        }
    }

    bool worker_execution_permitted(const Worker& worker) const {
        return !inactive(worker.state) && worker.state == DeviceState::mining &&
            !worker.restart_pending && !worker.orphaned && worker.restrictions == 0 &&
            !current_header.empty() && worker.assignment &&
            worker.assignment->state == AttemptState::active;
    }

    bool duplicate_identity(const DeviceRecord& device, std::string_view ignore_id = {}) const {
        for (const auto& [id, worker] : workers) {
            if (!ignore_id.empty() && id == ignore_id) continue;
            if (id == device.id) return true;
            if (!device.uuid.empty() && worker.device.uuid == device.uuid) return true;
            if (!device.pci.empty() && worker.device.pci == device.pci) return true;
        }
        return false;
    }

    bool make_assignment(Worker& worker, std::uint32_t attempt) {
        if (attempt >= config.max_attempts_per_device) return false;
        if (next_residue > config.class_capacity) return false;
        const auto first = next_residue;
        const NonceClass nonce(first, config.class_capacity, nonce_limit(config));
        if (!nonce.valid() || nonce.remaining() < config.min_nonces_per_class) return false;
        Assignment assignment;
        assignment.device_id = worker.device.id;
        assignment.attempt = attempt;
        assignment.residue = static_cast<std::uint32_t>(first);
        assignment.nonce = nonce;
        assignment.state = AttemptState::active;
        worker.assignment = assignment;
        worker.attempt = attempt;
        worker.assignment_graphs = 0;
        worker.assignment_discarded = 0;
        ++next_residue;
        return true;
    }

    void retire_assignment(Worker& worker) {
        if (worker.assignment) worker.assignment->state = AttemptState::retired;
    }

    void retire_current() {
        for (auto& [id, worker] : workers) {
            (void)id;
            retire_assignment(worker);
            worker.assignment_graphs = 0;
            worker.assignment_discarded = 0;
            if (inactive(worker.state)) {
                worker.restart_pending = false;
                continue;
            }
            worker.restrictions |= restriction_bit(Restriction::epoch_transition);
            worker.restrictions &= ~restriction_bit(Restriction::watchdog_recovery);
            if (worker.state == DeviceState::mining || worker.state == DeviceState::restarting ||
                worker.state == DeviceState::ready || worker.state == DeviceState::paused)
                worker.state = DeviceState::ready;
            worker.restart_pending = false;
        }
        if (!current_header.empty()) retired[current_header] = epoch;
        current_header.clear();
        epoch = 0;
        next_residue = 1;
        for (auto& [id, worker] : workers) {
            (void)id;
            if (!inactive(worker.state)) refresh_state(worker);
        }
    }

    void remember_header(const std::string& header) {
        recent_headers.push_back(header);
        const auto capacity = std::max<std::size_t>(1, config.recent_header_capacity);
        while (recent_headers.size() > capacity) recent_headers.pop_front();
    }
};

Supervisor::Supervisor(OwnershipConfig config) : impl_(std::make_unique<Impl>(config)) {}
Supervisor::~Supervisor() = default;
Supervisor::Supervisor(Supervisor&&) noexcept = default;
Supervisor& Supervisor::operator=(Supervisor&&) noexcept = default;
const OwnershipConfig& Supervisor::config() const noexcept { return impl_->config; }

LayoutDecision Supervisor::layout_for(const DeviceRecord& device, const LayoutPolicy& policy) {
    if (device.usable_vram_mib >= policy.standard_min_mib) return LayoutDecision::standard;
    if (device.usable_vram_mib >= policy.compact_min_mib) return LayoutDecision::compact;
    return LayoutDecision::refused;
}

namespace {
bool layout_admitted(const DeviceRecord& device, const LayoutPolicy& policy) {
    if (device.usable_vram_mib < policy.compact_min_mib) return false;
    if (device.layout == Layout::standard)
        return device.usable_vram_mib >= policy.standard_min_mib;
    // An explicitly selected compact layout is valid on any GPU that meets the
    // compact VRAM minimum, including a 12 GB card running the 8G solver.
    return true;
}
} // namespace

AddStatus Supervisor::add_device(const DeviceRecord& device) {
    if (device.id.empty() || (device.uuid.empty() && device.pci.empty())) return AddStatus::invalid;
    if (device.usable_vram_mib == 0 || device.total_vram_mib < device.usable_vram_mib ||
        !device.qualified)
        return AddStatus::invalid;
    if (!layout_admitted(device, LayoutPolicy{})) return AddStatus::invalid;
    const auto existing = impl_->workers.find(device.id);
    if (existing != impl_->workers.end()) {
        if (existing->second.state != DeviceState::removed) return AddStatus::duplicate_identity;
        if (impl_->duplicate_identity(device, device.id)) return AddStatus::duplicate_identity;
        existing->second.device = device;
        existing->second.state = DeviceState::admitted;
        existing->second.assignment.reset();
        existing->second.restart_pending = false;
        existing->second.restrictions = 0;
        existing->second.orphaned = false;
        if (!impl_->current_header.empty()) {
            if (!impl_->make_assignment(existing->second, 0)) {
                existing->second.state = DeviceState::removed;
                return AddStatus::capacity_exhausted;
            }
        }
        impl_->refresh_state(existing->second);
        return AddStatus::added;
    }
    if (impl_->duplicate_identity(device)) return AddStatus::duplicate_identity;

    Impl::Worker worker;
    worker.device = device;
    const auto [it, inserted] = impl_->workers.emplace(device.id, std::move(worker));
    if (!inserted) return AddStatus::duplicate_identity;
    if (!impl_->current_header.empty()) {
        if (!impl_->make_assignment(it->second, 0)) {
            impl_->workers.erase(it);
            return AddStatus::capacity_exhausted;
        }
    }
    impl_->refresh_state(it->second);
    return AddStatus::added;
}

AddStatus Supervisor::readmit_recovered_device(const DeviceRecord& device) {
    if (device.id.empty() || (device.uuid.empty() && device.pci.empty())) return AddStatus::invalid;
    if (device.usable_vram_mib == 0 || device.total_vram_mib < device.usable_vram_mib ||
        !device.qualified)
        return AddStatus::invalid;
    if (!layout_admitted(device, LayoutPolicy{})) return AddStatus::invalid;
    const auto it = impl_->workers.find(device.id);
    if (it == impl_->workers.end()) return AddStatus::invalid;
    auto& worker = it->second;
    if (worker.state == DeviceState::quarantined) return AddStatus::invalid;
    if (worker.state != DeviceState::orphaned && worker.state != DeviceState::removed)
        return AddStatus::duplicate_identity;
    if (impl_->duplicate_identity(device, device.id)) return AddStatus::duplicate_identity;
    worker.device = device;
    worker.orphaned = false;
    worker.restart_pending = false;
    worker.assignment.reset();
    if (worker.state == DeviceState::removed) {
        worker.restrictions = 0;
    } else {
        worker.restrictions &= ~restriction_bit(Restriction::watchdog_recovery);
    }
    worker.state = DeviceState::admitted;
    if (!impl_->current_header.empty()) {
        if (!impl_->make_assignment(worker, 0)) {
            return AddStatus::capacity_exhausted;
        }
    }
    impl_->refresh_state(worker);
    return AddStatus::added;
}

bool Supervisor::remove_device(std::string_view device_id) {
    auto* worker = impl_->find(device_id);
    if (!worker || worker->state == DeviceState::removed) return false;
    impl_->retire_assignment(*worker);
    worker->state = DeviceState::removed;
    worker->orphaned = false;
    worker->restart_pending = false;
    worker->restrictions = 0;
    return true;
}

bool Supervisor::quarantine_device(std::string_view device_id) {
    auto* worker = impl_->find(device_id);
    if (!worker || worker->state == DeviceState::removed || worker->state == DeviceState::quarantined)
        return false;
    impl_->retire_assignment(*worker);
    if (worker->assignment) worker->assignment->state = AttemptState::quarantined;
    worker->state = DeviceState::quarantined;
    worker->orphaned = false;
    worker->restart_pending = false;
    worker->restrictions &= ~restriction_bit(Restriction::watchdog_recovery);
    worker->restrictions |= restriction_bit(Restriction::quarantine);
    return true;
}

bool Supervisor::pause_device(std::string_view device_id) {
    return apply_restriction(device_id, Restriction::operator_pause);
}

bool Supervisor::resume_device(std::string_view device_id) {
    return release_restriction(device_id, Restriction::operator_pause);
}

bool Supervisor::apply_restriction(std::string_view device_id, Restriction restriction) {
    if (restriction == Restriction::none || is_dominant_restriction(restriction)) return false;
    auto* worker = impl_->find(device_id);
    if (!worker || inactive(worker->state)) return false;
    const auto bit = restriction_bit(restriction);
    if ((worker->restrictions & bit) != 0) return true;
    worker->restrictions |= bit;
    impl_->refresh_state(*worker);
    return true;
}

bool Supervisor::release_restriction(std::string_view device_id, Restriction restriction) {
    if (restriction == Restriction::none || is_dominant_restriction(restriction)) return false;
    auto* worker = impl_->find(device_id);
    if (!worker || inactive(worker->state)) return false;
    const auto bit = restriction_bit(restriction);
    if ((worker->restrictions & bit) == 0) return false;
    worker->restrictions &= ~bit;
    impl_->refresh_state(*worker);
    return true;
}

RestrictionMask Supervisor::restrictions(std::string_view device_id) const {
    const auto* worker = impl_->find(device_id);
    return worker ? worker->restrictions : 0;
}

bool Supervisor::execution_permitted(std::string_view device_id) const {
    const auto* worker = impl_->find(device_id);
    return worker && impl_->worker_execution_permitted(*worker);
}

std::optional<DeviceState> Supervisor::device_state(std::string_view device_id) const {
    const auto* worker = impl_->find(device_id);
    if (!worker) return std::nullopt;
    return worker->state;
}

void Supervisor::engage_shutdown() {
    for (auto& [id, worker] : impl_->workers) {
        (void)id;
        if (worker.state == DeviceState::removed) continue;
        worker.restrictions |= restriction_bit(Restriction::shutdown);
        impl_->refresh_state(worker);
    }
}

void Supervisor::clear_shutdown_for_recovery() {
    for (auto& [id, worker] : impl_->workers) {
        (void)id;
        if ((worker.restrictions & restriction_bit(Restriction::shutdown)) == 0) continue;
        worker.restrictions &= ~restriction_bit(Restriction::shutdown);
        if (!inactive(worker.state)) impl_->refresh_state(worker);
    }
}

BeginStatus Supervisor::begin_header(std::string header_hash) {
    if (header_hash.empty()) return BeginStatus::invalid;
    if (impl_->current_header == header_hash) return BeginStatus::existing;
    if (impl_->retired.contains(header_hash)) return BeginStatus::reappeared_retired;

    std::size_t eligible = 0;
    for (const auto& [id, worker] : impl_->workers) {
        (void)id;
        if (!inactive(worker.state)) ++eligible;
    }
    if (!eligible) return BeginStatus::invalid;
    if (eligible > impl_->config.class_capacity) return BeginStatus::capacity_exhausted;

    if (!impl_->current_header.empty()) impl_->retire_current();
    impl_->epoch = impl_->next_epoch++;
    impl_->current_header = header_hash;
    impl_->next_residue = 1;
    impl_->remember_header(header_hash);
    for (auto& [id, worker] : impl_->workers) {
        (void)id;
        worker.assignment_graphs = 0;
        worker.assignment_discarded = 0;
        if (inactive(worker.state)) {
            worker.assignment.reset();
            continue;
        }
        worker.restrictions &= ~restriction_bit(Restriction::epoch_transition);
        worker.assignment.reset();
        worker.restart_pending = false;
        worker.restrictions &= ~restriction_bit(Restriction::watchdog_recovery);
        if (!impl_->make_assignment(worker, 0)) return BeginStatus::capacity_exhausted;
        impl_->refresh_state(worker);
    }
    return BeginStatus::started;
}

void Supervisor::end_header() {
    if (impl_->current_header.empty()) return;
    impl_->retire_current();
}

RestartStatus Supervisor::request_restart(std::string_view device_id, Authority authority,
                                          std::string_view reason) {
    (void)authority;
    (void)reason;
    auto* worker = impl_->find(device_id);
    if (!worker) return RestartStatus::unknown_device;
    if (inactive(worker->state)) return RestartStatus::not_active;
    if (worker->restart_pending) return RestartStatus::coalesced;
    if (impl_->current_header.empty() || !worker->assignment) return RestartStatus::not_active;
    const auto next_attempt = worker->attempt + 1;
    if (next_attempt >= impl_->config.max_attempts_per_device) {
        impl_->retire_assignment(*worker);
        if (worker->assignment) worker->assignment->state = AttemptState::quarantined;
        worker->state = DeviceState::quarantined;
        worker->restrictions |= restriction_bit(Restriction::quarantine);
        worker->restrictions &= ~restriction_bit(Restriction::watchdog_recovery);
        return RestartStatus::exhausted;
    }
    impl_->retire_assignment(*worker);
    if (!impl_->make_assignment(*worker, next_attempt)) {
        worker->state = DeviceState::quarantined;
        worker->restrictions |= restriction_bit(Restriction::quarantine);
        return RestartStatus::exhausted;
    }
    worker->restrictions |= restriction_bit(Restriction::watchdog_recovery);
    worker->restart_pending = true;
    impl_->refresh_state(*worker);
    return RestartStatus::accepted;
}

RestartStatus Supervisor::retry_failed_restart(std::string_view device_id, Authority authority,
                                               std::string_view reason) {
    (void)authority;
    (void)reason;
    auto* worker = impl_->find(device_id);
    if (!worker) return RestartStatus::unknown_device;
    if (inactive(worker->state)) return RestartStatus::not_active;
    if (impl_->current_header.empty() || !worker->assignment) return RestartStatus::not_active;
    const auto next_attempt = worker->attempt + 1;
    if (next_attempt >= impl_->config.max_attempts_per_device) {
        impl_->retire_assignment(*worker);
        if (worker->assignment) worker->assignment->state = AttemptState::quarantined;
        worker->state = DeviceState::quarantined;
        worker->restrictions |= restriction_bit(Restriction::quarantine);
        worker->restrictions &= ~restriction_bit(Restriction::watchdog_recovery);
        worker->restart_pending = false;
        return RestartStatus::exhausted;
    }
    impl_->retire_assignment(*worker);
    if (!impl_->make_assignment(*worker, next_attempt)) {
        worker->state = DeviceState::quarantined;
        worker->restrictions |= restriction_bit(Restriction::quarantine);
        worker->restart_pending = false;
        return RestartStatus::exhausted;
    }
    worker->restrictions |= restriction_bit(Restriction::watchdog_recovery);
    worker->restart_pending = true;
    impl_->refresh_state(*worker);
    return RestartStatus::accepted;
}

bool Supervisor::complete_restart(std::string_view device_id) {
    auto* worker = impl_->find(device_id);
    if (!worker || !worker->restart_pending) return false;
    worker->restart_pending = false;
    worker->restrictions &= ~restriction_bit(Restriction::watchdog_recovery);
    if (worker->assignment) worker->assignment->state = AttemptState::active;
    impl_->refresh_state(*worker);
    return true;
}

CandidateResult Supervisor::submit(const Candidate& candidate) {
    CandidateResult result;
    if (impl_->current_header.empty() || candidate.header_hash != impl_->current_header ||
        candidate.epoch != impl_->epoch || candidate.job_generation != impl_->epoch) {
        result.status = CandidateStatus::stale;
        return result;
    }
    auto* worker = impl_->find(candidate.device_id);
    if (!worker) {
        result.status = CandidateStatus::unknown_device;
        return result;
    }
    if (worker->state == DeviceState::removed || worker->state == DeviceState::quarantined) {
        result.status = CandidateStatus::quarantined;
        return result;
    }
    if (worker->state == DeviceState::orphaned || worker->orphaned) {
        result.status = CandidateStatus::orphaned;
        return result;
    }
    if (worker->state == DeviceState::paused || worker->restrictions != 0) {
        result.status = CandidateStatus::paused;
        return result;
    }
    if (!impl_->worker_execution_permitted(*worker)) {
        result.status = CandidateStatus::not_active;
        return result;
    }
    if (candidate.attempt != worker->attempt || candidate.attempt != worker->assignment->attempt) {
        result.status = CandidateStatus::stale;
        return result;
    }
    if (!worker->assignment->nonce.contains(candidate.nonce)) {
        result.status = CandidateStatus::out_of_class;
        return result;
    }
    // A graph nonce can legitimately produce more than one proof (the golden
    // nonce 217 has two). The proof hash, not the nonce, is the duplicate key.
    const auto nonce_key = std::make_pair(candidate.header_hash, candidate.nonce);
    const auto proof_key = std::make_pair(candidate.header_hash, candidate.proof_hash);
    if (impl_->seen_proofs.contains(proof_key)) {
        result.status = CandidateStatus::duplicate;
        return result;
    }
    impl_->seen_nonces.insert(nonce_key);
    impl_->seen_proofs.insert(proof_key);
    ++worker->candidates;
    ++worker->shares;
    result.status = CandidateStatus::accepted;
    result.assignment = *worker->assignment;
    return result;
}

bool Supervisor::sync_progress(std::string_view device_id, std::uint64_t epoch, std::uint32_t attempt,
                               std::uint64_t next_nonce, std::uint64_t graphs_completed,
                               std::uint64_t discarded_graphs) {
    auto* worker = impl_->find(device_id);
    if (!worker || impl_->current_header.empty() || epoch != impl_->epoch) return false;
    if (!impl_->worker_execution_permitted(*worker)) return false;
    if (attempt != worker->attempt || attempt != worker->assignment->attempt) return false;
    auto& nc = worker->assignment->nonce;
    if (next_nonce < nc.next() || next_nonce > nc.limit()) return false;
    if (next_nonce != nc.limit() && !nc.contains(next_nonce)) return false;
    if (graphs_completed < worker->assignment_graphs ||
        discarded_graphs < worker->assignment_discarded)
        return false;
    const auto graph_delta = graphs_completed - worker->assignment_graphs;
    const auto discarded_delta = discarded_graphs - worker->assignment_discarded;
    if (!checked_add(worker->graphs, graph_delta, worker->graphs) ||
        !checked_add(worker->useful_graphs, graph_delta, worker->useful_graphs) ||
        !checked_add(worker->discarded_graphs, discarded_delta, worker->discarded_graphs))
        return false;
    const NonceClass updated(nc.first(), nc.stride(), nc.limit(), next_nonce);
    if (!updated.valid()) return false;
    nc = updated;
    worker->assignment_graphs = graphs_completed;
    worker->assignment_discarded = discarded_graphs;
    if (nc.exhausted()) worker->assignment->state = AttemptState::exhausted;
    return true;
}

bool Supervisor::simulate_graph(std::string_view device_id) {
    auto* worker = impl_->find(device_id);
    if (!worker || !impl_->worker_execution_permitted(*worker)) return false;
    if (!worker->assignment->nonce.take()) {
        worker->assignment->state = AttemptState::exhausted;
        return false;
    }
    if (worker->graphs == std::numeric_limits<std::uint64_t>::max() ||
        worker->useful_graphs == std::numeric_limits<std::uint64_t>::max())
        return false;
    ++worker->graphs;
    ++worker->useful_graphs;
    return true;
}

void Supervisor::set_energy(std::string_view device_id, std::uint64_t joules, bool valid) {
    auto* worker = impl_->find(device_id);
    if (!worker) return;
    worker->board_joules = joules;
    worker->energy_valid = valid;
}

std::size_t Supervisor::reconcile_survivors(const std::vector<std::string>& live_device_ids) {
    const std::set<std::string> live(live_device_ids.begin(), live_device_ids.end());
    std::size_t orphaned = 0;
    for (auto& [id, worker] : impl_->workers) {
        if (worker.state == DeviceState::removed || worker.state == DeviceState::quarantined ||
            worker.state == DeviceState::orphaned)
            continue;
        if (live.contains(id)) continue;
        impl_->retire_assignment(worker);
        if (worker.assignment) worker.assignment->state = AttemptState::orphaned;
        worker.state = DeviceState::orphaned;
        worker.orphaned = true;
        worker.restart_pending = false;
        worker.restrictions &= ~restriction_bit(Restriction::watchdog_recovery);
        ++orphaned;
    }
    return orphaned;
}

std::optional<std::uint64_t> Supervisor::next_nonce(std::string_view device_id) const {
    const auto* worker = impl_->find(device_id);
    if (!worker || (worker->state != DeviceState::mining && worker->state != DeviceState::paused) ||
        !worker->assignment || worker->assignment->nonce.exhausted())
        return std::nullopt;
    return worker->assignment->nonce.next();
}

const DeviceRecord* Supervisor::device(std::string_view device_id) const {
    const auto* worker = impl_->find(device_id);
    return worker ? &worker->device : nullptr;
}

const std::optional<Assignment>& Supervisor::assignment(std::string_view device_id) const {
    static const std::optional<Assignment> empty;
    const auto* worker = impl_->find(device_id);
    if (!worker) return empty;
    return worker->assignment;
}

const std::string& Supervisor::header() const { return impl_->current_header; }
std::uint64_t Supervisor::epoch() const { return impl_->epoch; }

bool Supervisor::replay_allowed(std::string_view header_hash) const {
    return impl_->current_header != header_hash && !impl_->retired.contains(std::string(header_hash));
}

Telemetry Supervisor::telemetry() const {
    Telemetry telemetry;
    telemetry.header_hash = impl_->current_header;
    telemetry.epoch = impl_->epoch;
    std::size_t mining = 0;
    bool energy_complete = true;
    for (const auto& [id, worker] : impl_->workers) {
        (void)id;
        WorkerTelemetry row;
        row.device_id = worker.device.id;
        row.state = worker.state;
        row.attempt = worker.attempt;
        row.graphs = worker.graphs;
        row.useful_graphs = worker.useful_graphs;
        row.discarded_graphs = worker.discarded_graphs;
        row.candidates = worker.candidates;
        row.shares = worker.shares;
        row.board_joules = worker.board_joules;
        row.energy_valid = worker.energy_valid;
        row.orphaned = worker.orphaned || worker.state == DeviceState::orphaned;
        if (worker.assignment) {
            row.residue = worker.assignment->residue;
            row.first = worker.assignment->nonce.first();
            row.stride = worker.assignment->nonce.stride();
            row.next = worker.assignment->nonce.next();
            row.remaining = worker.assignment->nonce.remaining();
            row.exhausted = worker.assignment->nonce.exhausted();
        }
        if (worker.state == DeviceState::mining) {
            ++mining;
            if (worker.energy_valid) telemetry.aggregate_joules += worker.board_joules;
            else energy_complete = false;
        }
        if (worker.state == DeviceState::paused) ++telemetry.paused;
        if (worker.state == DeviceState::quarantined) ++telemetry.quarantined;
        if (worker.state == DeviceState::removed) ++telemetry.removed;
        if (row.orphaned) ++telemetry.orphaned;
        telemetry.aggregate_graphs += worker.graphs;
        telemetry.aggregate_useful_graphs += worker.useful_graphs;
        telemetry.aggregate_discarded_graphs += worker.discarded_graphs;
        telemetry.aggregate_candidates += worker.candidates;
        telemetry.aggregate_shares += worker.shares;
        telemetry.devices.push_back(std::move(row));
    }
    telemetry.active = mining;
    telemetry.energy_complete = mining != 0 && energy_complete;
    return telemetry;
}

std::string Supervisor::snapshot() const {
    std::ostringstream out;
    out << "TST-CONSTELLATION-C1 " << kSnapshotVersion << '\n';
    out << "config " << impl_->config.nonce_bits << ' ' << impl_->config.class_capacity << ' '
        << impl_->config.max_attempts_per_device << ' ' << impl_->config.recent_header_capacity << ' '
        << impl_->config.min_nonces_per_class << '\n';
    out << "state " << impl_->next_epoch << ' ' << impl_->epoch << ' '
        << std::quoted(impl_->current_header) << ' ' << impl_->next_residue << '\n';
    for (const auto& [id, worker] : impl_->workers) {
        (void)id;
        const auto& device = worker.device;
        const auto has_assignment = worker.assignment.has_value();
        const auto residue = has_assignment ? worker.assignment->residue : 0;
        const auto first = has_assignment ? worker.assignment->nonce.first() : 0;
        const auto stride = has_assignment ? worker.assignment->nonce.stride() : 0;
        const auto next = has_assignment ? worker.assignment->nonce.next() : 0;
        const auto limit = has_assignment ? worker.assignment->nonce.limit() : 0;
        const auto attempt_state = has_assignment ? static_cast<int>(worker.assignment->state) : 0;
        out << "worker " << std::quoted(device.id) << ' ' << static_cast<int>(device.backend) << ' '
            << std::quoted(device.uuid) << ' ' << std::quoted(device.pci) << ' '
            << std::quoted(device.model) << ' ' << std::quoted(device.architecture) << ' '
            << device.compute_capability << ' ' << device.total_vram_mib << ' ' << device.usable_vram_mib
            << ' ' << static_cast<int>(device.layout) << ' ' << yes_no(device.display_attached) << ' '
            << yes_no(device.qualified) << ' ' << device.cpu_workers << ' ' << std::quoted(device.affinity)
            << ' ' << static_cast<int>(worker.state) << ' ' << worker.attempt << ' '
            << yes_no(has_assignment) << ' ' << residue << ' ' << first << ' ' << stride << ' ' << next
            << ' ' << limit << ' ' << attempt_state << ' ' << yes_no(worker.restart_pending) << ' '
            << worker.graphs << ' ' << worker.candidates << ' ' << worker.shares << ' '
            << worker.board_joules << ' ' << yes_no(worker.energy_valid) << ' ' << yes_no(worker.orphaned)
            << '\n';
    }
    for (const auto& [id, worker] : impl_->workers) {
        out << "metric " << std::quoted(id) << ' ' << worker.useful_graphs << ' '
            << worker.discarded_graphs << ' ' << worker.assignment_graphs << ' '
            << worker.assignment_discarded << '\n';
        if (worker.restrictions != 0)
            out << "restriction " << std::quoted(id) << ' ' << worker.restrictions << '\n';
    }
    for (const auto& [header, epoch] : impl_->retired)
        out << "retired " << std::quoted(header) << ' ' << epoch << '\n';
    for (const auto& [header, nonce] : impl_->seen_nonces)
        out << "seen_nonce " << std::quoted(header) << ' ' << nonce << '\n';
    for (const auto& [header, proof] : impl_->seen_proofs)
        out << "seen_proof " << std::quoted(header) << ' ' << proof << '\n';
    out << "end\n";
    return out.str();
}

RecoverStatus Supervisor::restore(std::string_view snapshot, Supervisor& out, std::string& error) {
    try {
        std::istringstream in{std::string(snapshot)};
        std::string line, magic;
        int version = 0;
        if (!std::getline(in, line)) throw std::runtime_error("empty snapshot");
        {
            std::istringstream first(line);
            if (!(first >> magic >> version) || magic != "TST-CONSTELLATION-C1" ||
                (version != 1 && version != 2 && version != kSnapshotVersion))
                throw std::runtime_error("unsupported snapshot header");
        }
        OwnershipConfig config;
        std::map<std::string, Impl::Worker> workers;
        std::map<std::string, RestrictionMask> restriction_rows;
        struct Metrics {
            std::uint64_t useful = 0, discarded = 0, assignment = 0, assignment_discarded = 0;
        };
        std::map<std::string, Metrics> metric_rows;
        std::map<std::string, std::uint64_t> retired;
        std::set<std::pair<std::string, std::uint64_t>> seen_nonces, seen_proofs;
        std::uint64_t next_epoch = 1, epoch = 0, next_residue = 1;
        std::string current_header;
        bool have_config = false, have_state = false, ended = false;
        while (std::getline(in, line)) {
            std::istringstream row(line);
            std::string tag;
            if (!(row >> tag)) continue;
            if (tag == "config") {
                if (!(row >> config.nonce_bits >> config.class_capacity >>
                      config.max_attempts_per_device >> config.recent_header_capacity >>
                      config.min_nonces_per_class))
                    throw std::runtime_error("malformed config");
                have_config = true;
            } else if (tag == "state") {
                if (!(row >> next_epoch >> epoch >> std::quoted(current_header) >> next_residue))
                    throw std::runtime_error("malformed state");
                have_state = true;
            } else if (tag == "worker") {
                Impl::Worker worker;
                int backend = 0, layout = 0, display = 0, qualified = 0, state = 0;
                std::uint32_t attempt = 0, residue = 0;
                int has_assignment = 0, attempt_state = 0, restart_pending = 0;
                int energy_valid = 0, orphaned = 0;
                std::uint64_t first = 0, stride = 0, next = 0, limit = 0;
                if (!(row >> std::quoted(worker.device.id) >> backend >> std::quoted(worker.device.uuid) >>
                      std::quoted(worker.device.pci) >> std::quoted(worker.device.model) >>
                      std::quoted(worker.device.architecture) >> worker.device.compute_capability >>
                      worker.device.total_vram_mib >> worker.device.usable_vram_mib >> layout >>
                      display >> qualified >> worker.device.cpu_workers >> std::quoted(worker.device.affinity) >>
                      state >> attempt >> has_assignment >> residue >> first >> stride >> next >> limit >>
                      attempt_state >> restart_pending >> worker.graphs >> worker.candidates >>
                      worker.shares >> worker.board_joules >> energy_valid >> orphaned))
                    throw std::runtime_error("malformed worker");
                if (backend < static_cast<int>(Backend::cuda) || backend > static_cast<int>(Backend::simulated))
                    throw std::runtime_error("invalid worker backend");
                if (layout < static_cast<int>(Layout::compact) || layout > static_cast<int>(Layout::standard))
                    throw std::runtime_error("invalid worker layout");
                if (state < static_cast<int>(DeviceState::admitted) || state > static_cast<int>(DeviceState::orphaned))
                    throw std::runtime_error("invalid worker state");
                if (has_assignment != 0 &&
                    (attempt_state < static_cast<int>(AttemptState::assigned) ||
                     attempt_state > static_cast<int>(AttemptState::exhausted)))
                    throw std::runtime_error("invalid assignment state");
                worker.device.backend = static_cast<Backend>(backend);
                worker.device.layout = static_cast<Layout>(layout);
                worker.device.display_attached = display != 0;
                worker.device.qualified = qualified != 0;
                worker.state = static_cast<DeviceState>(state);
                worker.attempt = attempt;
                worker.restart_pending = restart_pending != 0;
                worker.energy_valid = energy_valid != 0;
                worker.orphaned = orphaned != 0;
                if (has_assignment != 0) {
                    Assignment assignment;
                    assignment.device_id = worker.device.id;
                    assignment.attempt = worker.attempt;
                    assignment.residue = residue;
                    assignment.nonce = NonceClass(first, stride, limit, next);
                    assignment.state = static_cast<AttemptState>(attempt_state);
                    if (!assignment.nonce.valid() || assignment.nonce.next() != next ||
                        assignment.nonce.stride() != config.class_capacity ||
                        assignment.nonce.limit() != nonce_limit(config))
                        throw std::runtime_error("invalid nonce assignment");
                    worker.assignment = assignment;
                }
                if (workers.contains(worker.device.id)) throw std::runtime_error("duplicate worker");
                workers.emplace(worker.device.id, std::move(worker));
            } else if (tag == "metric") {
                std::string id;
                Metrics metrics;
                if (!(row >> std::quoted(id) >> metrics.useful >> metrics.discarded >>
                      metrics.assignment >> metrics.assignment_discarded) || id.empty() ||
                    !metric_rows.emplace(id, metrics).second)
                    throw std::runtime_error("malformed metric row");
            } else if (tag == "restriction") {
                std::string id;
                std::uint64_t mask = 0;
                if (!(row >> std::quoted(id) >> mask) ||
                    mask > std::numeric_limits<RestrictionMask>::max())
                    throw std::runtime_error("malformed restriction");
                if (id.empty() || !restriction_rows.emplace(id, static_cast<RestrictionMask>(mask)).second)
                    throw std::runtime_error("duplicate restriction row");
            } else if (tag == "retired") {
                std::string header;
                std::uint64_t retired_epoch = 0;
                if (!(row >> std::quoted(header) >> retired_epoch)) throw std::runtime_error("malformed retired");
                retired[header] = retired_epoch;
            } else if (tag == "seen_nonce" || tag == "seen_proof") {
                std::string header;
                std::uint64_t value = 0;
                if (!(row >> std::quoted(header) >> value)) throw std::runtime_error("malformed seen ledger");
                if (tag == "seen_nonce") seen_nonces.emplace(header, value);
                else seen_proofs.emplace(header, value);
            } else if (tag == "end") {
                ended = true;
                break;
            } else {
                throw std::runtime_error("unknown snapshot record");
            }
        }
        if (!have_config || !have_state || !ended) throw std::runtime_error("incomplete snapshot");
        Supervisor restored(config);
        restored.impl_->workers = std::move(workers);
        restored.impl_->retired = std::move(retired);
        restored.impl_->seen_nonces = std::move(seen_nonces);
        restored.impl_->seen_proofs = std::move(seen_proofs);
        restored.impl_->next_epoch = next_epoch;
        restored.impl_->epoch = epoch;
        restored.impl_->current_header = std::move(current_header);
        restored.impl_->next_residue = next_residue;

        auto& impl = *restored.impl_;
        for (auto& [id, worker] : impl.workers) {
            // Older snapshots reset useful at job changes. The graph total
            // only includes accepted current-assignment completions, so it
            // recovers the lost useful count without including discarded work.
            worker.useful_graphs = worker.graphs;
            const auto row = restriction_rows.find(id);
            RestrictionMask mask = row == restriction_rows.end() ? 0 : row->second;
            if ((mask & ~all_restrictions()) != 0)
                throw std::runtime_error("unknown restriction bit in snapshot");
            if (row == restriction_rows.end()) {
                if (worker.state == DeviceState::quarantined)
                    mask |= restriction_bit(Restriction::quarantine);
                if (worker.state == DeviceState::paused)
                    mask |= restriction_bit(Restriction::operator_pause);
                if (worker.state == DeviceState::restarting || worker.restart_pending)
                    mask |= restriction_bit(Restriction::watchdog_recovery);
            }
            if (worker.state == DeviceState::quarantined)
                mask |= restriction_bit(Restriction::quarantine);
            if (has_restriction(mask, Restriction::quarantine) &&
                worker.state != DeviceState::quarantined)
                throw std::runtime_error("quarantine restriction without quarantined state");
            if (worker.state == DeviceState::paused && mask == 0)
                throw std::runtime_error("paused worker without an execution restriction");
            if (worker.state == DeviceState::mining && mask != 0)
                throw std::runtime_error("mining worker with an active execution restriction");
            if (worker.restart_pending)
                mask |= restriction_bit(Restriction::watchdog_recovery);
            worker.restrictions = mask;
        }
        for (const auto& [id, mask] : restriction_rows) {
            (void)mask;
            if (!impl.workers.contains(id))
                throw std::runtime_error("restriction for unknown worker");
        }
        for (const auto& [id, metrics] : metric_rows) {
            auto found = impl.workers.find(id);
            if (found == impl.workers.end())
                throw std::runtime_error("metric for unknown worker");
            auto& worker = found->second;
            if (metrics.useful > worker.graphs ||
                metrics.assignment > metrics.useful ||
                metrics.assignment_discarded > metrics.discarded)
                throw std::runtime_error("inconsistent graph metric counters");
            worker.discarded_graphs = metrics.discarded;
            worker.assignment_graphs = metrics.assignment;
            worker.assignment_discarded = metrics.assignment_discarded;
        }
        if (impl.next_epoch == 0 || impl.next_epoch <= impl.epoch)
            throw std::runtime_error("invalid epoch counters");
        if (impl.epoch == 0) {
            if (!impl.current_header.empty())
                throw std::runtime_error("epochless snapshot has an active header");
            if (impl.next_residue != 1)
                throw std::runtime_error("invalid next-residue counter without an active header");
        } else {
            if (impl.current_header.empty())
                throw std::runtime_error("active epoch has no header");
            if (impl.next_residue == 0 ||
                impl.next_residue > impl.config.class_capacity + 1)
                throw std::runtime_error("next-residue counter outside the class capacity");
        }

        std::set<std::string> identities, uuids, pcis;
        std::map<std::uint64_t, std::string> residue_owners;
        std::vector<NonceClass> classes;
        std::uint64_t max_residue = 0;
        for (const auto& [id, worker] : impl.workers) {
            if (id.empty() || worker.device.id != id)
                throw std::runtime_error("invalid device identity");
            if (!identities.insert(id).second)
                throw std::runtime_error("duplicate device identity");
            if (worker.device.uuid.empty() && worker.device.pci.empty())
                throw std::runtime_error("device has no stable identity");
            if (!worker.device.uuid.empty() && !uuids.insert(worker.device.uuid).second)
                throw std::runtime_error("duplicate device UUID");
            if (!worker.device.pci.empty() && !pcis.insert(worker.device.pci).second)
                throw std::runtime_error("duplicate device PCI identity");
            if (worker.attempt >= impl.config.max_attempts_per_device)
                throw std::runtime_error("worker attempt exceeds the configured budget");
            if (!worker.assignment) continue;
            const auto& assignment = *worker.assignment;
            if (assignment.device_id != id || assignment.attempt != worker.attempt)
                throw std::runtime_error("assignment does not match its worker");
            if (assignment.residue == 0 ||
                assignment.residue > impl.config.class_capacity)
                throw std::runtime_error("assignment residue outside the class capacity");
            if (assignment.attempt >= impl.config.max_attempts_per_device)
                throw std::runtime_error("assignment attempt exceeds the configured budget");
            if (assignment.nonce.first() != assignment.residue ||
                assignment.nonce.stride() != impl.config.class_capacity ||
                assignment.nonce.limit() != nonce_limit(impl.config))
                throw std::runtime_error("assignment class does not match its residue");
            if (!residue_owners.emplace(assignment.residue, id).second)
                throw std::runtime_error("overlapping ownership residues");
            for (const auto& prior : classes) {
                if (assignment.nonce.overlaps(prior))
                    throw std::runtime_error("overlapping nonce classes");
            }
            classes.push_back(assignment.nonce);
            max_residue = std::max(max_residue, static_cast<std::uint64_t>(assignment.residue));
        }
        if (impl.epoch != 0) {
            const auto expected = impl.workers.empty() ? 1 : max_residue + 1;
            if (impl.next_residue != expected)
                throw std::runtime_error("next-residue counter does not follow allocated residues");
        }

        if (!impl.current_header.empty())
            impl.remember_header(impl.current_header);
        out = std::move(restored);
        error.clear();
        return RecoverStatus::recovered;
    } catch (const std::exception& exception) {
        error = exception.what();
        return RecoverStatus::invalid_snapshot;
    }
}

} // namespace tst::constellation
