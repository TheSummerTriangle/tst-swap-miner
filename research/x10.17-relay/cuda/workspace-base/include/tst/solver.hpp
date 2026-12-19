// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once
#include "tst/cuckaroo29s.hpp"
#include <stop_token>

namespace tst::solver {
struct Graph {
    unsigned edge_bits = 10; // reduced development default; actual Swap is 29
    static constexpr unsigned cycle_size = 32;
    bool mainnet_parameters() const noexcept { return edge_bits == 29; }
};
struct Identity {
    std::uint64_t job_id = 0;
    std::uint64_t generation = 0;
    bool operator==(const Identity&) const = default;
};
struct Job {
    Identity identity{};
    c29s::Bytes pre_pow;
    std::uint32_t nonce = 0;
    Graph graph{};
    bool synthetic = true;
};
struct Candidate {
    Identity identity{};
    std::uint32_t nonce = 0;
    c29s::Proof edges{};
    bool operator==(const Candidate&) const = default;
};
struct Limits {
    std::uint64_t memory_bytes = 8 * 1024 * 1024;
    std::uint64_t work_steps = 1'000'000; // generation and DFS visits per graph
    unsigned max_solutions = 16;
};
enum class Status { complete, cancelled, memory_limit, work_limit, solution_limit };
struct Statistics {
    std::uint64_t graphs_started = 0;
    std::uint64_t graphs_completed = 0;
    std::uint64_t edges_generated = 0;
    std::uint64_t work_steps = 0;
    std::uint64_t workspace_peak_bytes = 0; // accounted payload, not RSS
    double elapsed_seconds = 0;
    // CUDA stage wall times include synchronization; payload excludes driver/JIT overhead.
    double context_seconds = 0, allocation_seconds = 0, initialization_seconds = 0, teardown_seconds = 0;
    double transfer_seconds = 0, synchronization_seconds = 0;
    std::uint64_t transfers = 0, synchronizations = 0;
    bool resources_reused = false;
    double generation_seconds = 0, trimming_seconds = 0, recovery_seconds = 0;
    double compaction_seconds = 0; // initial active-list construction, included in trimming
    double cpu_recovery_seconds = 0; // CPU allocation, adjacency construction and cycle search only
    std::uint64_t device_payload_bytes = 0, host_payload_bytes = 0;
    std::uint64_t survivors = 0, trim_passes = 0;
};
struct Result {
    Status status = Status::complete;
    std::vector<Candidate> candidates;
    Statistics statistics{};
};
class Solver {
public:
    virtual ~Solver() = default;
    virtual std::string_view name() const noexcept = 0;
    virtual std::uint64_t memory_required(Graph graph, const Limits& limits) const = 0;
    virtual Result solve(const Job& job, const Limits& limits = {}, std::stop_token stop = {}) const = 0;
};
class CpuReferenceSolver final : public Solver {
public:
    std::string_view name() const noexcept override { return "cpu-reference-dfs"; }
    std::uint64_t memory_required(Graph graph, const Limits& limits) const override;
    Result solve(const Job& job, const Limits& limits = {}, std::stop_token stop = {}) const override;
};

// Does not apply difficulty. For bit-size 29, use c29s::verify with the real target
// after this structural check. Reduced graphs must NEVER go to that submission path.
c29s::Error validate_candidate(const Job& job, const Candidate& candidate);
Job synthetic_job(std::uint64_t seed, std::uint32_t nonce, Graph graph = {});
std::string_view describe(Status status) noexcept;
} // namespace tst::solver
