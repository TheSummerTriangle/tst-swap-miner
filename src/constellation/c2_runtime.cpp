// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/constellation_c2.hpp"

#include <algorithm>
#include <atomic>
#include <limits>
#include <set>
#include <tuple>
#include <utility>

namespace tst::constellation::c2 {
namespace {

std::atomic<std::uint64_t> g_token_seq{1};

std::string make_worker_token(std::string_view device_id, std::uint32_t attempt) {
    const auto seq = g_token_seq.fetch_add(1, std::memory_order_relaxed);
    return std::string(device_id) + "#" + std::to_string(attempt) + "#" + std::to_string(seq);
}

using CanonicalProofKey = std::tuple<std::string, std::uint64_t, std::string>;

} // namespace

struct RuntimeSupervisor::Impl {
    struct ManagedWorker {
        std::string device_id;
        std::string uuid;
        std::uint32_t attempt = 0;
        std::string worker_token;
        WorkerProcess process;
        std::uint64_t start_time_ticks = 0;
        bool launch_pending = false;
        bool handshake_complete = false;
        bool paused_sent = false;
        bool quiesced_by_epoch_end = false;
        bool progress_monitoring = false;
        std::uint64_t assigned_epoch = 0;
        std::uint64_t last_next_nonce = 0;
        std::uint64_t last_progress_graphs = 0;
        std::chrono::steady_clock::time_point last_heartbeat{};
        std::chrono::steady_clock::time_point last_progress{};
    };

    RuntimeConfig config;
    Supervisor c1;
    std::map<std::string, ManagedWorker> managed;
    std::vector<std::uint8_t> pre_pow;
    c29s::Difficulty difficulty{};
    std::set<CanonicalProofKey> seen_canonical_proofs;

    std::function<void(const AcceptedProof&)> on_accepted;
    std::function<void(const Candidate&, CandidateStatus, std::string_view)> on_rejected;
    std::function<void(std::string_view)> on_event;
    bool suppress_persist = false;
    bool shutting_down = false;

    explicit Impl(RuntimeConfig cfg) : config(std::move(cfg)), c1(config.ownership) {}

    void emit(std::string_view msg) const {
        if (on_event) on_event(msg);
    }

    unsigned effective_liveness_interval_ms() const {
        if (config.liveness_interval_ms != 0)
            return std::clamp(config.liveness_interval_ms, 20u, 60000u);
        if (config.heartbeat_timeout_ms == 0) return 5000;
        return std::clamp(config.heartbeat_timeout_ms / 4u, 20u, 5000u);
    }

    unsigned effective_progress_timeout_ms() const {
        return config.progress_timeout_ms != 0 ? config.progress_timeout_ms
                                               : config.heartbeat_timeout_ms;
    }

    bool persist_required(std::string& err) const {
        if (config.state_path.empty() || suppress_persist) return true;
        PersistedState state;
        state.c1_snapshot = c1.snapshot();
        state.pre_pow_hex = c29s::hex(pre_pow);
        state.difficulty_words = difficulty.words;
        for (const auto& [id, w] : managed) {
            const bool running = w.process.running();
            if (!running && !w.launch_pending) continue;
            // A launch_pending row with pid 0 records spawn intent before the
            // process exists. Recovery must fail closed if it observes one,
            // because an unrecorded spawn cannot be verified or signalled.
            state.processes.push_back(PersistedWorkerProc{
                id, running ? w.process.pid() : 0, running ? w.start_time_ticks : 0,
                w.attempt, w.worker_token, config.worker_executable
            });
        }
        for (const auto& [hdr, nonce, digest_hex] : seen_canonical_proofs) {
            state.canonical_proofs.push_back(PersistedCanonicalProof{hdr, nonce, digest_hex});
        }
        if (!save_state_atomic(config.state_path, state, err)) {
            emit("persist_failed:" + err);
            return false;
        }
        return true;
    }

    bool write_checked(ManagedWorker& w, const IpcMessage& msg) {
        if (!w.process.running()) return false;
        if (!w.process.write_line(encode_ipc(msg))) {
            emit("ipc_write_failed:" + w.device_id);
            return false;
        }
        return true;
    }

    bool send_assign(ManagedWorker& w) {
        if (!w.process.running() || !w.handshake_complete) return true;
        if (!c1.execution_permitted(w.device_id)) return true;
        const auto& assign_opt = c1.assignment(w.device_id);
        if (!assign_opt || c1.header().empty()) return true;
        if (w.assigned_epoch == c1.epoch() && w.attempt == assign_opt->attempt) return true;
        const auto& a = *assign_opt;
        IpcMessage msg;
        msg.kind = IpcKind::assign;
        msg.device_id = w.device_id;
        msg.worker_token = w.worker_token;
        msg.header_hash = c1.header();
        msg.pre_pow_hex = pre_pow.empty() ? std::string{} : c29s::hex(pre_pow);
        msg.epoch = c1.epoch();
        msg.job_generation = c1.epoch();
        msg.attempt = a.attempt;
        msg.first = a.nonce.first();
        msg.stride = a.nonce.stride();
        msg.limit = a.nonce.limit();
        msg.next_nonce = a.nonce.next();
        if (!write_checked(w, msg)) return false;
        w.attempt = a.attempt;
        w.assigned_epoch = c1.epoch();
        w.last_next_nonce = a.nonce.next();
        w.last_progress_graphs = 0;
        w.last_progress = std::chrono::steady_clock::now();
        w.progress_monitoring = true;
        return true;
    }

    bool send_pause_if_needed(ManagedWorker& w) {
        if (!w.process.running() || !w.handshake_complete) return true;
        if (w.paused_sent) {
            w.progress_monitoring = false;
            return true;
        }
        IpcMessage pm;
        pm.kind = IpcKind::pause;
        pm.device_id = w.device_id;
        pm.worker_token = w.worker_token;
        if (!write_checked(w, pm)) {
            emit("pause_write_failed:" + w.device_id);
            stop_worker_proc(w, "pause_write_failed");
            return false;
        }
        w.paused_sent = true;
        w.quiesced_by_epoch_end = true;
        w.progress_monitoring = false;
        return true;
    }

    bool sync_worker(ManagedWorker& w) {
        if (!w.process.running() || !w.handshake_complete) return true;
        if (!c1.execution_permitted(w.device_id)) {
            w.progress_monitoring = false;
            return send_pause_if_needed(w);
        }
        if (w.paused_sent) {
            IpcMessage rm;
            rm.kind = IpcKind::resume;
            rm.device_id = w.device_id;
            rm.worker_token = w.worker_token;
            if (!write_checked(w, rm)) {
                emit("resume_write_failed:" + w.device_id);
                return false;
            }
            w.paused_sent = false;
            w.quiesced_by_epoch_end = false;
            w.last_progress = std::chrono::steady_clock::now();
            w.progress_monitoring = true;
        }
        return send_assign(w);
    }

    bool spawn_for(const std::string& device_id, std::uint32_t attempt) {
        if (shutting_down) {
            emit("spawn_rejected:shutdown");
            return false;
        }
        if ((c1.restrictions(device_id) &
             (restriction_bit(Restriction::quarantine) | restriction_bit(Restriction::shutdown))) != 0) {
            emit("spawn_rejected:dominant_restriction");
            return false;
        }
        if (config.verify_proofs && config.state_path.empty()) {
            emit("spawn_rejected:verified_execution_requires_state_path");
            return false;
        }
        const auto* dev = c1.device(device_id);
        if (!dev) return false;
        if (dev->uuid.empty() || dev->pci.empty()) {
            emit("spawn_rejected:unstable_identity:" + device_id);
            return false;
        }
        auto& w = managed[device_id];
        w.device_id = device_id;
        w.uuid = dev->uuid;
        w.attempt = attempt;
        w.worker_token = make_worker_token(device_id, attempt);
        w.launch_pending = false;
        w.handshake_complete = false;
        w.paused_sent = false;
        w.quiesced_by_epoch_end = false;
        w.progress_monitoring = false;
        w.assigned_epoch = 0;
        w.last_next_nonce = 0;
        w.last_progress_graphs = 0;
        w.last_heartbeat = std::chrono::steady_clock::now();
        w.last_progress = w.last_heartbeat;

        ProcessLaunch launch;
        launch.executable = config.worker_executable;
        launch.args = config.worker_base_args;
        launch.args.emplace_back("--device-id");
        launch.args.emplace_back(dev->id);
        launch.args.emplace_back("--device-uuid");
        launch.args.emplace_back(dev->uuid);
        launch.args.emplace_back("--device-pci");
        launch.args.emplace_back(dev->pci);
        launch.args.emplace_back("--attempt");
        launch.args.emplace_back(std::to_string(attempt));
        launch.args.emplace_back("--worker-token");
        launch.args.emplace_back(w.worker_token);
        launch.args.emplace_back("--device-layout");
        launch.args.emplace_back(dev->layout == Layout::standard ? "standard" : "compact");
        launch.args.emplace_back("--liveness-interval-ms");
        launch.args.emplace_back(std::to_string(effective_liveness_interval_ms()));
        launch.env["CUDA_VISIBLE_DEVICES"] = dev->uuid;

        // Record spawn intent durably before the child exists. If the process
        // dies between spawn and the post-spawn record, recovery sees pid 0 and
        // fails closed instead of silently allowing a duplicate GPU worker.
        w.launch_pending = true;
        std::string err;
        if (!persist_required(err)) {
            w.launch_pending = false;
            emit("spawn_blocked_persist_failed:" + device_id);
            return false;
        }
        if (!WorkerProcess::spawn(launch, w.process, err)) {
            w.launch_pending = false;
            w.start_time_ticks = 0;
            emit("spawn_failed:" + device_id + ":" + err);
            (void)persist_required(err);
            return false;
        }
        w.start_time_ticks = WorkerProcess::process_identity(w.process.pid()).start_time_ticks;
        w.launch_pending = false;
        if (!persist_required(err)) {
            // Fail closed: do not allow an unrecorded worker process to run.
            w.process.terminate(config.grace_shutdown_ms);
            w.start_time_ticks = 0;
            emit("spawn_rolled_back_persist_failed:" + device_id);
            // Best effort to clear the durable intent after terminating. If this
            // also fails, the on-disk intent remains and recovery fails closed.
            (void)persist_required(err);
            return false;
        }
        emit("worker_spawned:" + device_id + ":attempt=" + std::to_string(attempt));
        return true;
    }

    void stop_worker_proc(ManagedWorker& w, std::string_view reason) {
        w.launch_pending = false;
        if (w.process.running()) {
            IpcMessage stop_msg;
            stop_msg.kind = IpcKind::stop;
            stop_msg.device_id = w.device_id;
            stop_msg.worker_token = w.worker_token;
            stop_msg.message = std::string(reason);
            (void)w.process.write_line(encode_ipc(stop_msg));
            w.process.terminate(config.grace_shutdown_ms);
        }
        w.handshake_complete = false;
        w.paused_sent = false;
        w.quiesced_by_epoch_end = false;
        w.progress_monitoring = false;
        w.assigned_epoch = 0;
        w.start_time_ticks = 0;
    }

    RestartStatus handle_restart_locked(const std::string& device_id, Authority auth,
                                        std::string_view reason, bool retry_pending = false) {
        if (shutting_down) return RestartStatus::not_active;
        auto status = c1.request_restart(device_id, auth, reason);
        if (status == RestartStatus::coalesced && retry_pending)
            status = c1.retry_failed_restart(device_id, auth, reason);
        if (status == RestartStatus::coalesced || status == RestartStatus::unknown_device ||
            status == RestartStatus::not_active) {
            return status;
        }
        auto it = managed.find(device_id);
        if (it != managed.end()) {
            stop_worker_proc(it->second, reason);
        }
        std::string err;
        if (!persist_required(err)) {
            // Do not dispatch a new attempt whose ownership transition is not durable.
            c1.quarantine_device(device_id);
            emit("restart_blocked_persist_failed:" + device_id);
            return RestartStatus::exhausted;
        }
        if (status == RestartStatus::accepted && !config.worker_executable.empty()) {
            const auto& assign = c1.assignment(device_id);
            const auto next_attempt = assign ? assign->attempt : 0;
            if (!spawn_for(device_id, next_attempt)) {
                c1.quarantine_device(device_id);
                (void)persist_required(err);
                return RestartStatus::exhausted;
            }
        } else if (status == RestartStatus::exhausted) {
            emit("worker_quarantined:" + device_id);
        }
        return status;
    }

    bool handle_message(ManagedWorker& w, const IpcMessage& msg) {
        switch (msg.kind) {
        case IpcKind::hello: {
            if (msg.device_id != w.device_id || msg.uuid != w.uuid ||
                msg.worker_token != w.worker_token || msg.attempt != w.attempt) {
                emit("hello_mismatch:" + w.device_id);
                handle_restart_locked(w.device_id, Authority::watchdog, "hello_identity_mismatch", true);
                return true;
            }
            w.handshake_complete = true;
            w.last_heartbeat = std::chrono::steady_clock::now();
            w.last_progress = w.last_heartbeat;
            c1.complete_restart(w.device_id);
            std::string err;
            if (!persist_required(err)) {
                stop_worker_proc(w, "persist_failed");
                c1.quarantine_device(w.device_id);
                return true;
            }
            emit("worker_ready:" + w.device_id + ":attempt=" + std::to_string(w.attempt));
            if (!sync_worker(w)) {
                if (w.process.running())
                    handle_restart_locked(w.device_id, Authority::watchdog, "hello_sync_write_failed", true);
                return true;
            }
            break;
        }
        case IpcKind::liveness: {
            if (!w.handshake_complete || msg.device_id != w.device_id ||
                msg.worker_token != w.worker_token) {
                emit("liveness_stale_rejected:" + w.device_id);
                return false;
            }
            w.last_heartbeat = std::chrono::steady_clock::now();
            break;
        }
        case IpcKind::heartbeat: {
            if (!w.handshake_complete) {
                emit("heartbeat_stale_rejected:" + w.device_id + ":handshake");
                return false;
            }
            if (msg.device_id != w.device_id) {
                emit("heartbeat_stale_rejected:" + w.device_id + ":identity");
                return false;
            }
            if (msg.worker_token != w.worker_token) {
                emit("heartbeat_stale_rejected:" + w.device_id + ":token");
                return false;
            }
            // Expected late telemetry: identity and token are process-bound and
            // already verified, and every new epoch restarts assignments at
            // attempt 0, so a previous-epoch heartbeat legitimately carries the
            // previous epoch's attempt. Classify it before the attempt check.
            if (msg.epoch < c1.epoch()) {
                emit("heartbeat_late_epoch_ignored:" + w.device_id);
                return false;
            }
            if (msg.epoch > c1.epoch()) {
                emit("heartbeat_stale_rejected:" + w.device_id + ":epoch");
                return false;
            }
            if (msg.attempt != w.attempt) {
                emit("heartbeat_stale_rejected:" + w.device_id + ":attempt");
                return false;
            }
            if (!c1.execution_permitted(w.device_id)) {
                emit("heartbeat_inactive_rejected:" + w.device_id);
                return false;
            }
            const auto now = std::chrono::steady_clock::now();
            bool advanced = false;
            if (msg.next_nonce != 0) {
                if (msg.next_nonce < w.last_next_nonce) {
                    emit("heartbeat_nonce_regression:" + w.device_id);
                    return false;
                }
                if (!c1.sync_progress(w.device_id, msg.epoch, msg.attempt, msg.next_nonce,
                                      msg.graphs_completed, msg.discarded_graphs)) {
                    emit("heartbeat_out_of_class_rejected:" + w.device_id);
                    return false;
                }
                if (msg.next_nonce > w.last_next_nonce) advanced = true;
                if (msg.next_nonce > w.last_next_nonce) w.last_next_nonce = msg.next_nonce;
            }
            if (msg.graphs_completed > w.last_progress_graphs) {
                w.last_progress_graphs = msg.graphs_completed;
                advanced = true;
            }
            if (advanced) {
                w.last_progress = now;
                w.progress_monitoring = true;
            }
            w.last_heartbeat = now;
            c1.set_energy(w.device_id, msg.board_joules, msg.energy_valid);
            break;
        }
        case IpcKind::candidate: {
            Candidate cand;
            cand.device_id = w.device_id;
            cand.header_hash = msg.header_hash;
            cand.epoch = msg.epoch;
            cand.job_generation = msg.job_generation;
            cand.attempt = msg.attempt;
            cand.nonce = msg.nonce;

            if (!w.handshake_complete) {
                emit("candidate_stale_rejected:" + w.device_id + ":handshake");
                if (on_rejected) on_rejected(cand, CandidateStatus::invalid_identity, "handshake_incomplete");
                return false;
            }
            if (!msg.device_id.empty() && msg.device_id != w.device_id) {
                emit("candidate_spoof_rejected:" + w.device_id + ":claimed=" + msg.device_id);
                if (on_rejected) on_rejected(cand, CandidateStatus::invalid_identity, "spoofed_device_id");
                return false;
            }
            if (msg.worker_token != w.worker_token) {
                emit("candidate_stale_rejected:" + w.device_id + ":token");
                if (on_rejected) on_rejected(cand, CandidateStatus::invalid_identity, "stale_worker_token");
                return false;
            }
            if (cand.nonce > std::numeric_limits<std::uint32_t>::max()) {
                emit("candidate_nonce_range_rejected:" + w.device_id);
                if (on_rejected) on_rejected(cand, CandidateStatus::out_of_class, "nonce_exceeds_u32");
                return false;
            }
            if (cand.epoch != c1.epoch()) {
                const auto reason = cand.epoch < c1.epoch() ? "late_epoch" : "epoch_mismatch";
                emit("candidate_stale_rejected:" + w.device_id + ":" + reason);
                if (on_rejected) on_rejected(cand, CandidateStatus::stale, reason);
                return false;
            }
            if (cand.header_hash != c1.header()) {
                emit("candidate_stale_rejected:" + w.device_id + ":stale_header");
                if (on_rejected) on_rejected(cand, CandidateStatus::stale, "stale_header");
                return false;
            }
            if (cand.job_generation != c1.epoch()) {
                emit("candidate_stale_rejected:" + w.device_id + ":stale_job_generation");
                if (on_rejected) on_rejected(cand, CandidateStatus::stale, "stale_job_generation");
                return false;
            }
            if (cand.attempt != w.attempt) {
                emit("candidate_stale_rejected:" + w.device_id + ":stale_attempt");
                if (on_rejected) on_rejected(cand, CandidateStatus::stale, "stale_attempt");
                return false;
            }
            if (!config.verify_proofs && !config.allow_unverified_mock) {
                emit("candidate_verification_bypass_rejected:" + w.device_id);
                if (on_rejected) on_rejected(cand, CandidateStatus::invalid_identity, "verification_bypass_disabled");
                return false;
            }
            if (config.verify_proofs) {
                if (msg.edges.size() != 32 || pre_pow.empty()) {
                    if (on_rejected) on_rejected(cand, CandidateStatus::invalid_identity, "missing_proof_or_pre_pow");
                    return false;
                }
                const auto vres = c29s::verify(pre_pow, static_cast<std::uint32_t>(cand.nonce),
                                               msg.edges, difficulty);
                if (!vres) {
                    if (on_rejected) {
                        on_rejected(cand, CandidateStatus::invalid_identity, c29s::describe(vres.error));
                    }
                    return false;
                }
                const auto canonical_hex = c29s::hex(compute_canonical_proof_digest(cand.nonce, msg.edges));
                const CanonicalProofKey ckey{cand.header_hash, cand.nonce, canonical_hex};
                if (seen_canonical_proofs.contains(ckey)) {
                    if (on_rejected) on_rejected(cand, CandidateStatus::duplicate, "duplicate_canonical_proof");
                    return false;
                }
                cand.proof_hash = compute_canonical_proof_id(cand.nonce, msg.edges);
                const auto res = c1.submit(cand);
                if (res.status == CandidateStatus::accepted) {
                    // Include the canonical proof in the same durable record as
                    // the C1 acceptance, so a crash cannot revert the ledger.
                    seen_canonical_proofs.insert(ckey);
                    std::string err;
                    if (!persist_required(err)) {
                        seen_canonical_proofs.erase(ckey);
                        // The canonical ledger is not durable. Fail closed: stop
                        // this worker and quarantine it rather than reporting an
                        // acceptance that could be lost or duplicated on restart.
                        stop_worker_proc(w, "persist_failed");
                        c1.quarantine_device(w.device_id);
                        if (on_rejected) on_rejected(cand, CandidateStatus::not_active, "persist_failed");
                        return false;
                    }
                    if (on_accepted) on_accepted(AcceptedProof{cand, msg.edges, res.assignment});
                } else {
                    if (on_rejected) on_rejected(cand, res.status, "c1_ownership_rejected");
                }
                return false;
            }

            cand.proof_hash = msg.edges.empty() ? msg.proof_hash
                                                : compute_canonical_proof_id(cand.nonce, msg.edges);
            const auto res = c1.submit(cand);
            if (res.status == CandidateStatus::accepted) {
                std::string err;
                if (!persist_required(err)) {
                    stop_worker_proc(w, "persist_failed");
                    c1.quarantine_device(w.device_id);
                    if (on_rejected) on_rejected(cand, CandidateStatus::not_active, "persist_failed");
                    return false;
                }
                if (on_accepted) on_accepted(AcceptedProof{cand, msg.edges, res.assignment});
            } else {
                if (on_rejected) on_rejected(cand, res.status, "c1_ownership_rejected");
            }
            break;
        }
        case IpcKind::fault: {
            if ((!msg.device_id.empty() && msg.device_id != w.device_id) ||
                msg.worker_token != w.worker_token) {
                emit("worker_fault_stale_rejected:" + w.device_id);
                return false;
            }
            emit("worker_fault:" + w.device_id + ":" + msg.code + ":" + msg.message);
            handle_restart_locked(w.device_id, Authority::watchdog,
                                  msg.code.empty() ? "worker_fault" : msg.code, true);
            return true;
        }
        case IpcKind::exhausted:
            if (!w.handshake_complete || msg.device_id != w.device_id ||
                msg.worker_token != w.worker_token || msg.epoch != c1.epoch() ||
                msg.attempt != w.attempt) {
                emit("worker_exhausted_stale_rejected:" + w.device_id);
                break;
            }
            emit("worker_exhausted:" + w.device_id);
            break;
        case IpcKind::assign:
        case IpcKind::pause:
        case IpcKind::resume:
        case IpcKind::stop:
            break;
        }
        return false;
    }
};

RuntimeSupervisor::RuntimeSupervisor(RuntimeConfig config)
    : impl_(std::make_unique<Impl>(std::move(config))) {}
RuntimeSupervisor::~RuntimeSupervisor() {
    if (impl_) shutdown();
}
RuntimeSupervisor::RuntimeSupervisor(RuntimeSupervisor&&) noexcept = default;
RuntimeSupervisor& RuntimeSupervisor::operator=(RuntimeSupervisor&&) noexcept = default;

AddStatus RuntimeSupervisor::admit_device(const DeviceRecord& device) {
    if (impl_->shutting_down) return AddStatus::invalid;
    const auto status = impl_->c1.add_device(device);
    if (status == AddStatus::added) {
        std::string err;
        if (!impl_->persist_required(err)) {
            (void)impl_->c1.remove_device(device.id);
            return AddStatus::invalid;
        }
        if (!impl_->c1.header().empty() && !impl_->config.worker_executable.empty()) {
            const auto& assign = impl_->c1.assignment(device.id);
            if (!impl_->spawn_for(device.id, assign ? assign->attempt : 0)) {
                (void)impl_->c1.quarantine_device(device.id);
                (void)impl_->persist_required(err);
                impl_->emit("admit_spawn_failed:" + device.id);
                return AddStatus::invalid;
            }
        }
    }
    return status;
}

AddStatus RuntimeSupervisor::readmit_recovered_device(const DeviceRecord& device) {
    if (impl_->shutting_down) return AddStatus::invalid;
    const auto status = impl_->c1.readmit_recovered_device(device);
    if (status != AddStatus::added) return status;
    std::string err;
    if (!impl_->persist_required(err)) {
        (void)impl_->c1.quarantine_device(device.id);
        impl_->emit("readmit_persist_failed:" + device.id);
        return AddStatus::invalid;
    }
    if (!impl_->c1.header().empty() && !impl_->config.worker_executable.empty()) {
        const auto& assign = impl_->c1.assignment(device.id);
        if (!impl_->spawn_for(device.id, assign ? assign->attempt : 0)) {
            (void)impl_->c1.quarantine_device(device.id);
            (void)impl_->persist_required(err);
            impl_->emit("readmit_spawn_failed:" + device.id);
            return AddStatus::invalid;
        }
    }
    return status;
}

AddStatus RuntimeSupervisor::admit_from_driver(cuda::Driver& driver, std::string_view uuid,
                                               DeviceRecord template_record) {
    const auto info = cuda::select_by_uuid(driver, uuid);
    if (!template_record.pci.empty() && template_record.pci != info.pci_bus_id) {
        return AddStatus::invalid;
    }
    template_record.uuid = info.uuid;
    template_record.pci = info.pci_bus_id;
    template_record.model = info.name;
    if (info.compute_major > 0) {
        template_record.compute_capability = static_cast<unsigned>(info.compute_major * 10 + info.compute_minor);
    }
    const auto actual_total_mib = info.total_memory_bytes / (1024ULL * 1024ULL);
    if (actual_total_mib > 0) {
        template_record.total_vram_mib = actual_total_mib;
        if (template_record.usable_vram_mib == 0 || template_record.usable_vram_mib > actual_total_mib) {
            template_record.usable_vram_mib = actual_total_mib;
        }
    }
    const auto decision = Supervisor::layout_for(template_record);
    if (decision == LayoutDecision::refused) return AddStatus::invalid;
    template_record.layout = (decision == LayoutDecision::standard) ? Layout::standard : Layout::compact;
    return admit_device(template_record);
}

bool RuntimeSupervisor::remove_device(std::string_view device_id) {
    if (impl_->shutting_down) return false;
    auto it = impl_->managed.find(std::string(device_id));
    if (it != impl_->managed.end()) {
        impl_->stop_worker_proc(it->second, "removed");
        impl_->managed.erase(it);
    }
    const bool ok = impl_->c1.remove_device(device_id);
    if (ok) {
        std::string err;
        if (!impl_->persist_required(err)) {
            impl_->emit("remove_device_persist_failed:" + std::string(device_id));
            return false;
        }
    }
    return ok;
}

bool RuntimeSupervisor::quarantine_device(std::string_view device_id, std::string_view reason) {
    if (impl_->shutting_down) return false;
    auto it = impl_->managed.find(std::string(device_id));
    if (it != impl_->managed.end()) {
        impl_->stop_worker_proc(it->second, reason);
    }
    const bool ok = impl_->c1.quarantine_device(device_id);
    if (ok) {
        impl_->emit("device_quarantined:" + std::string(device_id) + ":" + std::string(reason));
        std::string err;
        if (!impl_->persist_required(err)) {
            impl_->emit("quarantine_persist_failed:" + std::string(device_id));
            return false;
        }
    }
    return ok;
}

BeginStatus RuntimeSupervisor::start_epoch(std::string header_hash, std::vector<std::uint8_t> pre_pow,
                                           c29s::Difficulty difficulty) {
    if (impl_->shutting_down) {
        impl_->emit("start_epoch_rejected:shutdown");
        return BeginStatus::invalid;
    }
    if (!impl_->config.verify_proofs && !impl_->config.allow_unverified_mock) {
        impl_->emit("start_epoch_rejected:verification_bypass_disabled");
        return BeginStatus::invalid;
    }
    if (impl_->config.verify_proofs && impl_->config.state_path.empty()) {
        impl_->emit("start_epoch_rejected:verified_execution_requires_state_path");
        return BeginStatus::invalid;
    }
    if (impl_->config.verify_proofs) {
        if (pre_pow.empty()) {
            impl_->emit("start_epoch_rejected:empty_pre_pow_in_verified_mode");
            return BeginStatus::invalid;
        }
        const auto expected_hash = c29s::hex(c29s::blake2b256(pre_pow));
        if (header_hash != expected_hash) {
            impl_->emit("start_epoch_rejected:header_hash_mismatch_pre_pow");
            return BeginStatus::invalid;
        }
    }

    const auto status = impl_->c1.begin_header(std::move(header_hash));
    if (status == BeginStatus::existing) {
        if (pre_pow != impl_->pre_pow || difficulty.words != impl_->difficulty.words) {
            impl_->emit("start_epoch_rejected:existing_identity_mismatch");
            return BeginStatus::invalid;
        }
        if (!impl_->config.worker_executable.empty()) {
            for (auto& [id, w] : impl_->managed) {
                (void)id;
                if (!w.process.running() || !w.handshake_complete) continue;
                if (!impl_->sync_worker(w)) {
                    if (w.process.running())
                        impl_->handle_restart_locked(w.device_id, Authority::watchdog,
                                                     "epoch_assign_write_failed");
                }
            }
        }
        return status;
    }
    if (status != BeginStatus::started) return status;

    impl_->pre_pow = std::move(pre_pow);
    impl_->difficulty = difficulty;
    std::string err;
    if (!impl_->persist_required(err)) {
        // Fail closed: stop any workers still running from the prior epoch,
        // retire the just-started epoch, and do not dispatch assignments.
        for (auto& [id, w] : impl_->managed) {
            (void)id;
            impl_->stop_worker_proc(w, "start_epoch_persist_failed");
            w.assigned_epoch = 0;
        }
        impl_->c1.end_header();
        impl_->pre_pow.clear();
        impl_->difficulty = c29s::Difficulty{};
        return BeginStatus::invalid;
    }

    if (!impl_->config.worker_executable.empty()) {
        const auto tel = impl_->c1.telemetry();
        for (const auto& d : tel.devices) {
            if (d.state == DeviceState::removed || d.state == DeviceState::quarantined ||
                d.state == DeviceState::orphaned) {
                continue;
            }
            auto it = impl_->managed.find(d.device_id);
            if (it == impl_->managed.end() || !it->second.process.running()) {
                if (!impl_->spawn_for(d.device_id, d.attempt)) {
                    (void)impl_->c1.quarantine_device(d.device_id);
                    (void)impl_->persist_required(err);
                    impl_->emit("start_epoch_spawn_failed:" + d.device_id);
                }
                continue;
            }
            auto& w = it->second;
            w.assigned_epoch = 0;
            w.last_next_nonce = 0;
            w.last_progress_graphs = 0;
            w.progress_monitoring = false;
            if (!impl_->c1.execution_permitted(d.device_id)) {
                if (w.process.running() && w.handshake_complete)
                    (void)impl_->send_pause_if_needed(w);
                continue;
            }
            if (w.process.running() && w.handshake_complete && !impl_->sync_worker(w)) {
                if (w.process.running())
                    impl_->handle_restart_locked(d.device_id, Authority::watchdog,
                                                 "epoch_assign_write_failed", true);
            }
        }
    }
    return status;
}

void RuntimeSupervisor::end_epoch() {
    if (impl_->shutting_down) return;
    for (auto& [id, w] : impl_->managed) {
        if (w.process.running() && w.handshake_complete) {
            (void)impl_->send_pause_if_needed(w);
        }
        w.assigned_epoch = 0;
        w.progress_monitoring = false;
        (void)id;
    }
    impl_->c1.end_header();
    impl_->pre_pow.clear();
    impl_->difficulty = c29s::Difficulty{};
    std::string err;
    if (!impl_->persist_required(err)) {
        // The epoch retirement is not durable. Quiesce every worker so no
        // unrecorded work continues under a state that cannot be recovered.
        impl_->emit("end_epoch_persist_failed:quiescing_workers");
        for (auto& [id, w] : impl_->managed) {
            (void)id;
            impl_->stop_worker_proc(w, "end_epoch_persist_failed");
            w.assigned_epoch = 0;
        }
    }
}

bool RuntimeSupervisor::restrict_device(std::string_view device_id, Restriction restriction) {
    if (impl_->shutting_down) return false;
    if (restriction == Restriction::none || is_dominant_restriction(restriction)) return false;
    if (!impl_->c1.apply_restriction(device_id, restriction)) return false;
    auto it = impl_->managed.find(std::string(device_id));
    if (it != impl_->managed.end() && it->second.process.running() &&
        it->second.handshake_complete) {
        (void)impl_->send_pause_if_needed(it->second);
    }
    std::string err;
    if (!impl_->persist_required(err)) {
        if (it != impl_->managed.end())
            impl_->stop_worker_proc(it->second, "restrict_persist_failed");
        (void)impl_->c1.quarantine_device(device_id);
        impl_->emit("restriction_persist_failed:" + std::string(device_id));
        return false;
    }
    return true;
}

bool RuntimeSupervisor::release_restriction(std::string_view device_id, Restriction restriction) {
    if (impl_->shutting_down) return false;
    if (restriction == Restriction::none || is_dominant_restriction(restriction)) return false;
    if (!impl_->c1.release_restriction(device_id, restriction)) return false;
    std::string err;
    if (!impl_->persist_required(err)) {
        auto it = impl_->managed.find(std::string(device_id));
        if (it != impl_->managed.end())
            impl_->stop_worker_proc(it->second, "release_persist_failed");
        (void)impl_->c1.quarantine_device(device_id);
        impl_->emit("release_persist_failed:" + std::string(device_id));
        return false;
    }
    auto it = impl_->managed.find(std::string(device_id));
    if (it != impl_->managed.end()) {
        auto& w = it->second;
        if (w.process.running()) {
            if (w.handshake_complete && !impl_->sync_worker(w)) {
                if (w.process.running())
                    impl_->handle_restart_locked(w.device_id, Authority::watchdog,
                                                 "resume_sync_write_failed", true);
            }
        } else if (impl_->c1.execution_permitted(w.device_id) && !impl_->c1.header().empty() &&
                   !impl_->config.worker_executable.empty()) {
            const auto& assign = impl_->c1.assignment(w.device_id);
            if (!impl_->spawn_for(w.device_id, assign ? assign->attempt : 0)) {
                (void)impl_->c1.quarantine_device(w.device_id);
                (void)impl_->persist_required(err);
                impl_->emit("resume_spawn_failed:" + w.device_id);
                return false;
            }
        }
    }
    return true;
}

bool RuntimeSupervisor::restrict_all(Restriction restriction) {
    if (impl_->shutting_down) return false;
    bool ok = true;
    const auto tel = impl_->c1.telemetry();
    for (const auto& d : tel.devices) {
        if (d.state == DeviceState::removed || d.state == DeviceState::quarantined ||
            d.state == DeviceState::orphaned)
            continue;
        ok = restrict_device(d.device_id, restriction) && ok;
    }
    return ok;
}

bool RuntimeSupervisor::release_all(Restriction restriction) {
    if (impl_->shutting_down) return false;
    bool ok = true;
    const auto tel = impl_->c1.telemetry();
    for (const auto& d : tel.devices) {
        if (d.state == DeviceState::removed || d.state == DeviceState::quarantined ||
            d.state == DeviceState::orphaned)
            continue;
        ok = release_restriction(d.device_id, restriction) && ok;
    }
    return ok;
}

bool RuntimeSupervisor::pause_device(std::string_view device_id) {
    return restrict_device(device_id, Restriction::operator_pause);
}

bool RuntimeSupervisor::resume_device(std::string_view device_id) {
    return release_restriction(device_id, Restriction::operator_pause);
}

RestartStatus RuntimeSupervisor::request_restart(std::string_view device_id, Authority authority,
                                                 std::string_view reason) {
    return impl_->handle_restart_locked(std::string(device_id), authority, reason);
}

bool RuntimeSupervisor::apply_guardian_gate(std::string_view device_id, const tst::supervisor::Gate& gate) {
    switch (gate.action) {
    case tst::supervisor::Action::run:
        return release_restriction(device_id, Restriction::guardian_thermal);
    case tst::supervisor::Action::pause:
        return restrict_device(device_id, Restriction::guardian_thermal);
    case tst::supervisor::Action::stop:
        return quarantine_device(device_id, gate.reason);
    }
    return false;
}

void RuntimeSupervisor::poll_once() {
    if (impl_->shutting_down) return;
    std::vector<std::string> restart_ids;
    std::vector<std::string> restart_reasons;
    const auto now = std::chrono::steady_clock::now();

    for (auto& [id, w] : impl_->managed) {
        if (!w.process.running()) continue;
        std::vector<std::string> lines;
        bool eof = false;
        if (!w.process.read_lines(lines, eof)) {
            restart_ids.push_back(id);
            restart_reasons.push_back("ipc_read_error");
            continue;
        }
        bool restarted_in_msg = false;
        for (const auto& line : lines) {
            IpcMessage msg;
            std::string err;
            if (!decode_ipc(line, msg, err)) {
                impl_->emit("ipc_decode_error:" + id + ":" + err);
                continue;
            }
            if (impl_->handle_message(w, msg)) {
                restarted_in_msg = true;
                break;
            }
        }
        if (restarted_in_msg) continue;

        if (const auto exit_code = w.process.poll_exit()) {
            impl_->emit("worker_exited:" + id + ":code=" + std::to_string(*exit_code));
            restart_ids.push_back(id);
            restart_reasons.push_back("worker_exit_" + std::to_string(*exit_code));
            continue;
        }
        if (eof) {
            impl_->emit("worker_ipc_eof:" + id);
            restart_ids.push_back(id);
            restart_reasons.push_back("ipc_eof");
            continue;
        }
        bool queued = false;
        if (impl_->config.heartbeat_timeout_ms > 0) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                now - w.last_heartbeat).count();
            if (elapsed > static_cast<long long>(impl_->config.heartbeat_timeout_ms)) {
                impl_->emit("worker_liveness_timeout:" + id);
                restart_ids.push_back(id);
                restart_reasons.push_back("liveness_timeout");
                queued = true;
            }
        }
        if (queued) continue;
        const auto& assign = impl_->c1.assignment(id);
        const bool active = w.handshake_complete && impl_->c1.execution_permitted(id) &&
            !impl_->c1.header().empty() && w.assigned_epoch == impl_->c1.epoch() && assign &&
            w.attempt == assign->attempt;
        if (!active) {
            w.progress_monitoring = false;
        } else if (!w.progress_monitoring) {
            w.progress_monitoring = true;
            w.last_progress = now;
        } else {
            const auto progress_timeout = impl_->effective_progress_timeout_ms();
            if (progress_timeout > 0) {
                const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                    now - w.last_progress).count();
                if (elapsed > static_cast<long long>(progress_timeout)) {
                    impl_->emit("worker_progress_timeout:" + id);
                    restart_ids.push_back(id);
                    restart_reasons.push_back("progress_timeout");
                }
            }
        }
    }

    for (std::size_t i = 0; i < restart_ids.size(); ++i) {
        const auto tel = impl_->c1.telemetry();
        bool active = false;
        for (const auto& d : tel.devices) {
            if (d.device_id == restart_ids[i] &&
                (d.state == DeviceState::mining || d.state == DeviceState::restarting ||
                 d.state == DeviceState::paused)) {
                active = true;
            }
        }
        if (active) {
            impl_->handle_restart_locked(restart_ids[i], Authority::watchdog, restart_reasons[i], true);
        }
    }
}

void RuntimeSupervisor::shutdown() {
    if (impl_->shutting_down) return;
    impl_->shutting_down = true;
    impl_->c1.engage_shutdown();
    for (auto& [id, w] : impl_->managed) {
        (void)id;
        impl_->stop_worker_proc(w, "shutdown");
    }
    std::string err;
    if (!impl_->persist_required(err))
        impl_->emit("shutdown_persist_failed:" + err);
}

bool RuntimeSupervisor::persist(std::string& error) const {
    if (impl_->config.state_path.empty()) {
        error = "no state_path configured";
        return false;
    }
    return impl_->persist_required(error);
}

bool RuntimeSupervisor::recover(RuntimeConfig config, std::unique_ptr<RuntimeSupervisor>& out,
                                std::size_t& orphaned_count, std::string& error,
                                const std::function<ProcessIdentity(std::int64_t)>& identity_probe,
                                const std::function<bool(std::int64_t, std::uint64_t)>& terminator) {
    PersistedState state;
    if (!load_state_verified(config.state_path, state, error)) return false;

    auto sup = std::make_unique<RuntimeSupervisor>(std::move(config));
    // Until recovery proves terminal cleanup and records it durably, never let
    // destruction or a helper overwrite the on-disk state being recovered.
    sup->impl_->suppress_persist = true;
    if (Supervisor::restore(state.c1_snapshot, sup->impl_->c1, error) != RecoverStatus::recovered) {
        return false;
    }
    std::vector<std::uint8_t> restored_pre_pow;
    if (!state.pre_pow_hex.empty()) {
        try {
            restored_pre_pow = c29s::parse_hex(state.pre_pow_hex);
        } catch (const std::exception&) {
            error = "durable state contains invalid pre_pow hex";
            return false;
        }
    }
    if (sup->impl_->c1.header().empty()) {
        if (!restored_pre_pow.empty()) {
            error = "durable state has pre_pow without an active header";
            return false;
        }
        sup->impl_->difficulty = c29s::Difficulty{};
    } else {
        if (!restored_pre_pow.empty() &&
            c29s::hex(c29s::blake2b256(restored_pre_pow)) != sup->impl_->c1.header()) {
            error = "durable state pre_pow does not match the active header";
            return false;
        }
        // Legacy snapshots without persisted pre_pow/difficulty may be
        // reconciled, but a same-header resume will fail closed in
        // start_epoch() unless the exact pre_pow and difficulty match.
        sup->impl_->difficulty.words = state.difficulty_words;
    }
    sup->impl_->pre_pow = std::move(restored_pre_pow);
    for (const auto& cp : state.canonical_proofs) {
        sup->impl_->seen_canonical_proofs.emplace(cp.header_hash, cp.nonce, cp.digest_hex);
    }
    // The old process's shutdown authority ends only after verified terminal
    // cleanup below; all device-scoped restrictions are preserved.
    sup->impl_->c1.clear_shutdown_for_recovery();

    const auto probe = identity_probe ? identity_probe :
        std::function<ProcessIdentity(std::int64_t)>([](std::int64_t pid) {
            return WorkerProcess::process_identity(pid);
        });
    const auto term = terminator ? terminator :
        std::function<bool(std::int64_t, std::uint64_t)>([](std::int64_t pid, std::uint64_t ticks) {
            return WorkerProcess::terminate_verified(pid, ticks, 1000);
        });

    for (const auto& p : state.processes) {
        if (p.pid <= 0) {
            error = "unverifiable spawn intent for " + p.device_id +
                    "; refusing device reuse until an operator reconciles it";
            return false;
        }
        const auto id = probe(p.pid);
        if (!id.alive) continue;
        if (p.start_time_ticks == 0 || id.start_time_ticks == 0) {
            error = "cannot verify surviving process identity for " + p.device_id;
            return false;
        }
        if (id.start_time_ticks == p.start_time_ticks) {
            if (!term(p.pid, p.start_time_ticks)) {
                error = "failed to terminate surviving worker for " + p.device_id;
                return false;
            }
            const auto after = probe(p.pid);
            if (after.alive && after.start_time_ticks == p.start_time_ticks) {
                error = "termination was not confirmed for " + p.device_id;
                return false;
            }
        }
        // A live PID with different start ticks is a reused PID: the recorded
        // worker is proven dead, but it is not ours to signal. Never kill it.
    }
    orphaned_count = sup->impl_->c1.reconcile_survivors({});

    // Recovered ownership transitions must be durable before reuse is allowed.
    sup->impl_->suppress_persist = false;
    if (!sup->impl_->persist_required(error)) {
        sup->impl_->suppress_persist = true;
        error = "recovery cleanup could not be persisted: " + error;
        return false;
    }
    out = std::move(sup);
    return true;
}

void RuntimeSupervisor::on_accepted(std::function<void(const AcceptedProof&)> cb) {
    impl_->on_accepted = std::move(cb);
}
void RuntimeSupervisor::on_rejected(std::function<void(const Candidate&, CandidateStatus, std::string_view)> cb) {
    impl_->on_rejected = std::move(cb);
}
void RuntimeSupervisor::on_event(std::function<void(std::string_view)> cb) {
    impl_->on_event = std::move(cb);
}

const Supervisor& RuntimeSupervisor::supervisor() const noexcept { return impl_->c1; }
Telemetry RuntimeSupervisor::telemetry() const { return impl_->c1.telemetry(); }
void RuntimeSupervisor::set_energy(std::string_view device_id, std::uint64_t joules, bool valid) {
    impl_->c1.set_energy(device_id, joules, valid);
}

std::optional<WorkerRuntimeStatus> RuntimeSupervisor::worker_status(std::string_view device_id) const {
    const auto it = impl_->managed.find(std::string(device_id));
    if (it == impl_->managed.end()) return std::nullopt;
    const auto& w = it->second;
    return WorkerRuntimeStatus{
        w.device_id, w.process.pid(), w.process.running(), w.handshake_complete,
        w.attempt, w.last_next_nonce, w.last_heartbeat, w.last_progress,
        w.progress_monitoring
    };
}

std::size_t RuntimeSupervisor::running_workers() const {
    std::size_t count = 0;
    for (const auto& [id, w] : impl_->managed) {
        (void)id;
        if (w.process.running()) ++count;
    }
    return count;
}

SingleGpuPassthrough::SingleGpuPassthrough(RuntimeConfig config, cuda::Driver& driver, std::string_view uuid,
                                           DeviceRecord template_record)
    : runtime_(std::move(config)) {
    const auto status = runtime_.admit_from_driver(driver, uuid, template_record);
    if (status != AddStatus::added) {
        throw std::runtime_error("SingleGpuPassthrough failed to admit device by UUID");
    }
    const auto* rec = runtime_.supervisor().device(template_record.id);
    if (rec) device_ = *rec;
}

} // namespace tst::constellation::c2
