// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once

#include "tst/constellation.hpp"
#include "tst/cuckaroo29s.hpp"
#include "tst/cuda.hpp"
#include "tst/supervisor.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tst::constellation::c2 {

inline constexpr int kIpcSchemaVersion = 1;
inline constexpr std::size_t kMaxIpcFrameBytes = 16384;
// Native Windows C2 process execution uses CreateProcessW, Job Object
// containment and bounded overlapped named-pipe IPC. Physical Windows
// multi-GPU qualification remains separate from implementation qualification.
inline constexpr bool kWindowsC2ExecutionEnabled = true;

enum class IpcKind {
    hello,
    assign,
    heartbeat,
    liveness,
    candidate,
    exhausted,
    pause,
    resume,
    stop,
    fault
};

struct IpcMessage {
    int schema_version = kIpcSchemaVersion;
    IpcKind kind = IpcKind::heartbeat;
    std::string device_id;
    std::string uuid;
    std::string worker_token;
    std::int64_t pid = 0;

    std::string header_hash;
    std::string pre_pow_hex;
    std::uint64_t epoch = 0;
    std::uint64_t job_generation = 0;
    std::uint32_t attempt = 0;

    std::uint64_t first = 0;
    std::uint64_t stride = 0;
    std::uint64_t limit = 0;
    std::uint64_t next_nonce = 0;
    std::uint64_t nonce = 0;

    std::uint64_t graphs_completed = 0;
    std::uint64_t discarded_graphs = 0;
    std::uint64_t board_joules = 0;
    bool energy_valid = false;

    std::vector<std::uint32_t> edges;
    std::uint64_t proof_hash = 0;

    std::string code;
    std::string message;
};

std::filesystem::path path_from_utf8(std::string_view text);
std::string path_to_utf8(const std::filesystem::path& path);

// Windows: parse GetCommandLineW into UTF-8 tokens including argv[0].
// POSIX: returns an empty vector; callers use their normal argv.
std::vector<std::string> windows_command_line_utf8();

std::string encode_ipc(const IpcMessage& msg);
bool decode_ipc(std::string_view line, IpcMessage& out, std::string& error);
std::uint64_t compute_proof_hash(std::span<const std::uint32_t> edges);
c29s::Hash compute_canonical_proof_digest(std::uint64_t nonce, std::span<const std::uint32_t> edges);
std::uint64_t compute_canonical_proof_id(std::uint64_t nonce, std::span<const std::uint32_t> edges);

struct PersistedWorkerProc {
    std::string device_id;
    std::int64_t pid = 0;
    std::uint64_t start_time_ticks = 0;
    std::uint32_t attempt = 0;
    std::string worker_token;
    std::string executable;
};

struct ProcessIdentity {
    std::int64_t pid = 0;
    std::uint64_t start_time_ticks = 0;
    bool alive = false;
};

struct PersistedCanonicalProof {
    std::string header_hash;
    std::uint64_t nonce = 0;
    std::string digest_hex;
};

struct PersistedState {
    std::string c1_snapshot;
    std::string pre_pow_hex;
    std::array<std::uint32_t, 4> difficulty_words{1, 0, 0, 0};
    std::vector<PersistedWorkerProc> processes;
    std::vector<PersistedCanonicalProof> canonical_proofs;
};

bool save_state_atomic(const std::filesystem::path& path, const PersistedState& state, std::string& error);
bool load_state_verified(const std::filesystem::path& path, PersistedState& out, std::string& error);

struct ProcessLaunch {
    std::string executable;
    std::vector<std::string> args;
    std::map<std::string, std::string> env;
};

class WorkerProcess {
public:
    WorkerProcess();
    ~WorkerProcess();
    WorkerProcess(WorkerProcess&&) noexcept;
    WorkerProcess& operator=(WorkerProcess&&) noexcept;
    WorkerProcess(const WorkerProcess&) = delete;
    WorkerProcess& operator=(const WorkerProcess&) = delete;

    static bool spawn(const ProcessLaunch& launch, WorkerProcess& out, std::string& error);
    static ProcessIdentity process_identity(std::int64_t pid);
    static bool process_alive(std::int64_t pid);
    static bool terminate_verified(std::int64_t pid, std::uint64_t expected_start_ticks, unsigned grace_ms);
    static bool terminate_pid(std::int64_t pid, unsigned grace_ms);

    // Pure helpers exposed for cross-platform unit testing.
    static std::vector<std::pair<std::string, std::string>> merge_env(
        const std::vector<std::pair<std::string, std::string>>& base,
        const std::map<std::string, std::string>& overrides);
    static std::string quote_windows_arg(std::string_view arg);

    bool running() const noexcept;
    std::int64_t pid() const noexcept;
    bool write_line(std::string_view line, unsigned timeout_ms = 100);
    bool read_lines(std::vector<std::string>& out, bool& eof);
    std::optional<int> poll_exit();
    void close_stdin();
    void cancel_io() noexcept;
    void terminate(unsigned grace_ms = 5000);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Worker-side end of the native Windows named-pipe IPC channel. The parent
// WorkerProcess passes inherited client handles through the environment; the
// worker attaches to them before starting the solver pipeline. POSIX workers
// continue to use the existing stdin/stdout framing path.
class WorkerIpcChannel {
public:
    enum class ReadStatus { lines, timeout, cancelled, eof, error };

    WorkerIpcChannel();
    ~WorkerIpcChannel();
    WorkerIpcChannel(WorkerIpcChannel&&) noexcept;
    WorkerIpcChannel& operator=(WorkerIpcChannel&&) noexcept;
    WorkerIpcChannel(const WorkerIpcChannel&) = delete;
    WorkerIpcChannel& operator=(const WorkerIpcChannel&) = delete;

    static bool attach_inherited(WorkerIpcChannel& out, std::string& error);
    bool write_line(std::string_view line, unsigned timeout_ms = 500,
                    const std::function<bool()>& cancelled = {});
    // Raw byte write for bounded transport tests and internal framing.
    bool write_raw(std::string_view bytes, unsigned timeout_ms = 500,
                   const std::function<bool()>& cancelled = {});
    ReadStatus read_lines(std::vector<std::string>& out, unsigned timeout_ms,
                          const std::function<bool()>& cancelled = {});
    void cancel() noexcept;
    void close_input() noexcept;
    void close() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct RuntimeConfig {
    OwnershipConfig ownership{};
    std::filesystem::path state_path;
    std::string worker_executable;
    std::vector<std::string> worker_base_args;
    unsigned heartbeat_timeout_ms = 30000;
    // 0 derives the active-progress timeout from heartbeat_timeout_ms.
    unsigned progress_timeout_ms = 0;
    // 0 derives a bounded liveness interval from heartbeat_timeout_ms.
    unsigned liveness_interval_ms = 0;
    unsigned grace_shutdown_ms = 5000;
    bool verify_proofs = true;
    // Test harness escape hatch only. Production call sites must leave this
    // false: it requires an explicit opt-in and is never wired to live mining.
    bool allow_unverified_mock = false;
};

struct AcceptedProof {
    Candidate candidate;
    std::vector<std::uint32_t> edges;
    Assignment assignment;
};

struct WorkerRuntimeStatus {
    std::string device_id;
    std::int64_t pid = 0;
    bool process_running = false;
    bool handshake_complete = false;
    std::uint32_t attempt = 0;
    std::uint64_t last_next_nonce = 0;
    std::chrono::steady_clock::time_point last_heartbeat{};
    std::chrono::steady_clock::time_point last_progress{};
    bool progress_monitoring = false;
};

class RuntimeSupervisor {
public:
    explicit RuntimeSupervisor(RuntimeConfig config);
    ~RuntimeSupervisor();
    RuntimeSupervisor(RuntimeSupervisor&&) noexcept;
    RuntimeSupervisor& operator=(RuntimeSupervisor&&) noexcept;
    RuntimeSupervisor(const RuntimeSupervisor&) = delete;
    RuntimeSupervisor& operator=(const RuntimeSupervisor&) = delete;

    AddStatus admit_device(const DeviceRecord& device);
    AddStatus admit_from_driver(cuda::Driver& driver, std::string_view uuid, DeviceRecord template_record);
    bool remove_device(std::string_view device_id);

    BeginStatus start_epoch(std::string header_hash, std::vector<std::uint8_t> pre_pow = {},
                            c29s::Difficulty difficulty = {});
    void end_epoch();

    bool pause_device(std::string_view device_id);
    bool resume_device(std::string_view device_id);
    bool restrict_device(std::string_view device_id, Restriction restriction);
    bool release_restriction(std::string_view device_id, Restriction restriction);
    bool restrict_all(Restriction restriction);
    bool release_all(Restriction restriction);
    bool quarantine_device(std::string_view device_id, std::string_view reason);
    RestartStatus request_restart(std::string_view device_id, Authority authority, std::string_view reason);
    bool apply_guardian_gate(std::string_view device_id, const tst::supervisor::Gate& gate);
    AddStatus readmit_recovered_device(const DeviceRecord& device);

    void poll_once();
    void shutdown();

    bool persist(std::string& error) const;
    static bool recover(RuntimeConfig config, std::unique_ptr<RuntimeSupervisor>& out,
                        std::size_t& orphaned_count, std::string& error,
                        const std::function<ProcessIdentity(std::int64_t)>& identity_probe = {},
                        const std::function<bool(std::int64_t, std::uint64_t)>& terminator = {});

    void on_accepted(std::function<void(const AcceptedProof&)> cb);
    void on_rejected(std::function<void(const Candidate&, CandidateStatus, std::string_view reason)> cb);
    void on_event(std::function<void(std::string_view)> cb);

    const Supervisor& supervisor() const noexcept;
    Telemetry telemetry() const;
    void set_energy(std::string_view device_id, std::uint64_t joules, bool valid);
    std::optional<WorkerRuntimeStatus> worker_status(std::string_view device_id) const;
    std::size_t running_workers() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Single-GPU pass-through wrapper: selects one device by stable UUID and runs
// it under RuntimeSupervisor without modifying any qualified solver kernel.
class SingleGpuPassthrough {
public:
    SingleGpuPassthrough(RuntimeConfig config, cuda::Driver& driver, std::string_view uuid,
                         DeviceRecord template_record);
    RuntimeSupervisor& runtime() noexcept { return runtime_; }
    const RuntimeSupervisor& runtime() const noexcept { return runtime_; }
    const DeviceRecord& device() const noexcept { return device_; }

private:
    DeviceRecord device_;
    RuntimeSupervisor runtime_;
};

} // namespace tst::constellation::c2
