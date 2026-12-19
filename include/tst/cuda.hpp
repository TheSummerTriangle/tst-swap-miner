// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once
#include "tst/solver.hpp"
#include <atomic>
#include <memory>
#include <functional>
#include <stdexcept>
#include <string>

namespace tst::cuda {
enum class ErrorCode {
    not_built, no_device, invalid_device, driver, invalid_request,
    memory_limit, cancelled, kernels_unavailable
};
class Error final : public std::runtime_error {
public:
    Error(ErrorCode code, std::string message, int native_code = 0);
    ErrorCode code() const noexcept { return code_; }
    int native_code() const noexcept { return native_code_; }
private:
    ErrorCode code_;
    int native_code_;
};
std::string_view describe(ErrorCode) noexcept;
// Maps CUDA Driver/Runtime numeric error codes shared with package mocks.
ErrorCode classify_cuda_status(int native_code) noexcept;
std::string_view cuda_status_guidance(int native_code) noexcept;
struct DeviceInfo {
    int ordinal = 0;
    std::string name, pci_bus_id;
    int compute_major = 0, compute_minor = 0;
    int multiprocessors = 0, warp_size = 0, max_threads_per_block = 0;
    std::uint64_t total_memory_bytes = 0;
    std::string uuid;
};
struct MemoryInfo { std::uint64_t free_bytes = 0, total_bytes = 0; };
using Context = std::uintptr_t;
using Address = std::uint64_t;

// Narrow injectable Driver API boundary. No CUDA headers escape into consumers.
// Throw Error for operational failures; cleanup returns native status, zero = OK.
class Driver {
public:
    virtual ~Driver() = default;
    virtual void initialize() = 0;
    virtual int device_count() = 0;
    virtual DeviceInfo device_info(int ordinal) = 0;
    virtual Context retain_primary(int ordinal) = 0;
    virtual int release_primary(int ordinal) noexcept = 0;
    virtual void push_context(Context) = 0;
    virtual int pop_context() noexcept = 0;
    virtual MemoryInfo memory_info() = 0;
    virtual Address allocate(std::uint64_t bytes) = 0;
    virtual int free(Address) noexcept = 0;
};
bool native_built() noexcept;
std::shared_ptr<Driver> native_driver(); // creation alone does not initialize CUDA
std::vector<DeviceInfo> detect(Driver&, std::stop_token = {});
DeviceInfo select_by_uuid(Driver&, std::string_view uuid, std::stop_token = {});

// Destructors never throw. Retain this record to observe failures after teardown.
struct CleanupStatus {
    std::atomic<unsigned> failures{0};
    std::atomic<int> last_native_error{0};
};
struct AllocationPolicy {
    std::uint64_t budget_bytes = 8 * 1024 * 1024; // total outstanding payload
    std::uint64_t reserve_bytes = 256 * 1024 * 1024; // policy, NOT a solver estimate
};
namespace detail { struct State; }
class Buffer {
public:
    Buffer() = default;
    ~Buffer();
    Buffer(Buffer&&) noexcept;
    Buffer& operator=(Buffer&&) noexcept;
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;
    Address address() const noexcept { return address_; }
    std::uint64_t size() const noexcept { return bytes_; }
    explicit operator bool() const noexcept { return address_ != 0; }
private:
    friend class Session;
    Buffer(std::shared_ptr<detail::State>, Address, std::uint64_t);
    void reset() noexcept;
    std::shared_ptr<detail::State> state_;
    Address address_ = 0;
    std::uint64_t bytes_ = 0;
};
// One worker at a time per session (including its buffers); no background work.
// Buffers retain the context even if the Session object has already gone away.
class Session {
public:
    Session(std::shared_ptr<Driver>, int ordinal, AllocationPolicy = {},
            std::stop_token = {}, std::shared_ptr<CleanupStatus> = std::make_shared<CleanupStatus>());
    const DeviceInfo& device() const noexcept;
    MemoryInfo memory(std::stop_token = {}) const;
    Buffer allocate(std::uint64_t bytes, std::stop_token = {}) const;
    std::shared_ptr<CleanupStatus> cleanup_status() const noexcept;
    void with_context(const std::function<void()>&, std::stop_token = {}) const;
private:
    std::shared_ptr<detail::State> state_;
};
// Execution configuration and test injection are defined in cuda_execution.hpp.
struct SolverOptions;
class Executor;
struct Workspace;
struct MemoryPlan;
// Completion record of one parked pipelined tail: the deferred cycle search for
// exactly one completed graph. Candidate ownership, identity and nonce stay
// bound to the parked job; no tail data is shared between graphs.
struct TailOutcome {
    bool valid = false; // false: no unharvested tail was parked
    solver::Identity identity{};
    std::uint32_t nonce = 0;
    solver::Status status = solver::Status::complete;
    std::vector<solver::Candidate> candidates;
    double cpu_recovery_seconds = 0; // deferred search wall time for its graph
    std::uint64_t work_steps = 0; // tail-only steps; add to the solve() result
    bool driver_error = false; // invalid survivors/failed verification; resources are poisoned
    int native_code = 0;
    std::string message;
};
class CudaSolver final : public solver::Solver {
public:
    CudaSolver();
    explicit CudaSolver(const SolverOptions&);
    CudaSolver(const SolverOptions&, std::shared_ptr<Driver>,
        std::function<std::unique_ptr<Executor>(const Workspace&, const MemoryPlan&, std::shared_ptr<CleanupStatus>)>);
    ~CudaSolver();
    // Drain/free cached resources and report cleanup errors; returns wall seconds.
    double release_resources() const;
    // Blocks until the outstanding pipelined tail completes, then moves its
    // outcome out (FIFO). Returns valid=false when nothing is outstanding.
    // Throws invalid_request when a solve() is executing or when two unharvested
    // outcomes already block the next park.
    TailOutcome take_pending_tail() const;
    std::string_view name() const noexcept override { return "cuda-dense-cuckaroo29s"; }
    std::uint64_t memory_required(solver::Graph, const solver::Limits&) const override;
    solver::Result solve(const solver::Job&, const solver::Limits& = {}, std::stop_token = {}) const override;
private:
    struct Configuration;
    std::shared_ptr<const Configuration> configuration_;
};
} // namespace tst::cuda
