// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once
#include "tst/cuda.hpp"
#include "tst/detail/cuda_algorithm.hpp"
#include <functional>

namespace tst::cuda {
struct SolverOptions {
    bool fused_rebucket = false; // fuse next histogram into direct endpoint filter
    bool endpoint_locality = false; // direct 16-bit endpoint plane in exact ID buckets
    bool bucketed_trimming = false; // bounded SM 8.6 prototype; persistent dense control remains default
    bool reuse_resources = true; // set false for per-graph allocation/control
    int ordinal = 0;
    unsigned trim_rounds = 64; // each round trims both partitions
    std::uint32_t survivor_capacity = 262144;
    std::uint32_t chunk_edges = 1u << 20; // bounded launch/stop-check interval
    std::uint64_t reserve_bytes = 512ULL * 1024 * 1024;
    bool v2 = false; // checked bucket-resident endpoint pipeline; V1 remains default
    // Deferred CPU cycle search: solve() returns after the GPU stages and the
    // survivor transfer into solver-owned host buffers; the search runs on a
    // bounded depth-1 worker while the next graph's GPU work proceeds. Exactly
    // one tail is parked per completed solve; harvest it with
    // CudaSolver::take_pending_tail() before two tails accumulate.
    bool pipelined_tail = false;
};
struct MemoryPlan {
    bool v2 = false;
    unsigned local_bits = 0, capacity_a = 0, capacity_b = 0, hash_slots = 0;
    std::uint64_t edge_bytes = 0, alive_bytes = 0;
    bool fused_rebucket = false; // fuse next histogram into direct endpoint filter
    bool endpoint_locality = false;
    std::uint32_t edges = 0, survivor_capacity = 0;
    std::uint32_t buckets = 0; // zero selects dense control; 4096 node IDs per bucket
    std::uint64_t degree_bytes = 0, device_bytes = 0, host_bytes = 0;
    std::uint64_t total_bytes() const { return device_bytes + host_bytes; }
};
MemoryPlan memory_plan(solver::Graph, const solver::Limits&, const SolverOptions&);
struct Workspace { Address edges, alive, degrees, survivors, counter; };
// Operations are context-bound and operate only inside Workspace. Native trimming
// may enqueue a bounded batch on one stream; counter and destruction drain it.
// A CPU test executor is an emulator, never a fallback for native GPU execution.
struct ExecutionTimings {
    double transfer_seconds = 0, synchronization_seconds = 0;
    std::uint64_t transfers = 0, synchronizations = 0;
};
struct Gen2dResult {
    double gen2d_seconds = 0, v2_gen_seconds = 0;
    unsigned long long gen2d_xor_hash = 0, v2_xor_hash = 0;
    std::uint32_t gen2d_total_edges = 0, v2_total_edges = 0;
    std::uint32_t buckets_2d = 0, cap_2d = 0;
    std::uint64_t vram_bytes = 0;
    bool hashes_match = false, counts_match = false, supported = false;
};
class Executor {
public:
    virtual ~Executor() = default;
    // Called on every graph, with no old work allowed to affect new state.
    virtual void begin_graph() {}
    virtual ExecutionTimings timings() const { return {}; }
    virtual void generate(const c29s::Keys&, std::uint32_t begin, std::uint32_t count) = 0;
    virtual void clear_degrees(std::uint32_t begin, std::uint32_t count) = 0;
    virtual void count_degrees(unsigned side, std::uint32_t begin, std::uint32_t count) = 0;
    virtual void filter(unsigned side, std::uint32_t begin, std::uint32_t count) = 0;
    virtual void reset_counter() = 0;
    virtual std::uint32_t counter() = 0;
    virtual void compact(std::uint32_t begin, std::uint32_t count) = 0;
    virtual std::uint64_t compaction_work(std::uint32_t) const { return 0; }
    virtual void trim_round_done(std::uint32_t, std::uint32_t, std::stop_token) {}
    virtual void read(std::span<algorithm::Survivor>) = 0;
    virtual Gen2dResult validate_gen2d(const c29s::Keys&) { return {}; }
    // Called inside session->with_context() after a graph completes. Used by
    // gen2d capture wrapper to run validate_gen2d while the context is current.
    virtual void on_solve_complete() {}
};
using ExecutorFactory = std::function<std::unique_ptr<Executor>(
    const Workspace&, const MemoryPlan&, std::shared_ptr<CleanupStatus>)>;
std::unique_ptr<Executor> native_executor(const Workspace&, const MemoryPlan&, std::shared_ptr<CleanupStatus>);
std::unique_ptr<Executor> v2_executor(const Workspace&, const MemoryPlan&, std::shared_ptr<CleanupStatus>);
bool kernels_built() noexcept;
} // namespace tst::cuda
