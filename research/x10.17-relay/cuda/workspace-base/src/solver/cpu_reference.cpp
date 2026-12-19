// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
// Incremental adjacency/DFS algorithm adapted from John Tromp's Cuckaroo simple
// solver/graph.hpp, copyright (c) 2013-2020 John Tromp. GPL-2.0-or-later option
// selected; original notices/license and exact source links: third_party/README.md.
#include "tst/solver.hpp"
#include <algorithm>
#include <chrono>
#include <limits>
#include <memory>
#include <stdexcept>

namespace tst::solver {
namespace {
constexpr std::uint32_t nil = std::numeric_limits<std::uint32_t>::max();
struct Link { std::uint32_t next, to; };
void check(Graph graph, const Limits& limits) {
    if (graph.edge_bits < 6 || graph.edge_bits > 29)
        throw std::invalid_argument("Cuckaroo development graph bits must be 6..29");
    if (limits.max_solutions == 0 || limits.max_solutions > 64 || limits.work_steps == 0)
        throw std::invalid_argument("limits require 1..64 solution slots and positive work steps");
}
class Search {
public:
    Search(const Job& job, const Limits& limits, std::stop_token stop, Result& result)
        : job(job), limits(limits), stop(stop), result(result),
          nodes(std::uint32_t{1} << job.graph.edge_bits),
          head(std::make_unique<std::uint32_t[]>(2ULL * nodes)),
          links(std::make_unique<Link[]>(2ULL * nodes)),
          visited(std::make_unique<std::uint8_t[]>(2ULL * nodes)) {
        std::fill_n(head.get(), 2ULL * nodes, nil);
    }
    void run() {
        const auto keys = c29s::derive_keys(job.pre_pow, job.nonce);
        const auto mask = nodes - 1;
        for (std::uint32_t block = 0; block < nodes; block += 64) {
            if (stop.stop_requested()) { result.status = Status::cancelled; return; }
            const auto edges = c29s::sipblock64(keys, block);
            for (unsigned i = 0; i < 64; ++i) {
                if (!step()) return;
                const auto u = static_cast<std::uint32_t>(edges[i]) & mask;
                const auto v = (static_cast<std::uint32_t>(edges[i] >> 32) & mask) + nodes;
                const auto edge = block + i;
                ++result.statistics.edges_generated;
                if (head[u] != nil && head[v] != nil) {
                    path[0] = edge;
                    if (!search(1, u, v)) return;
                }
                // A half-link pair is exactly one original edge; no recovery ambiguity.
                links[2 * edge] = {head[u], v}; head[u] = 2 * edge;
                links[2 * edge + 1] = {head[v], u}; head[v] = 2 * edge + 1;
            }
        }
        result.statistics.graphs_completed = 1;
    }
private:
    bool step() {
        if (stop.stop_requested()) { result.status = Status::cancelled; return false; }
        if (result.statistics.work_steps == limits.work_steps) { result.status = Status::work_limit; return false; }
        ++result.statistics.work_steps;
        return true;
    }
    bool search(unsigned length, std::uint32_t u, std::uint32_t destination) {
        if (!step()) return false;
        if (visited[u]) return true;
        if (u == destination) {
            if (length == Graph::cycle_size) {
                Candidate candidate{job.identity, job.nonce, path};
                std::sort(candidate.edges.begin(), candidate.edges.end());
                if (validate_candidate(job, candidate) != c29s::Error::ok)
                    throw std::logic_error("reference solver produced an invalid cycle");
                result.candidates.push_back(candidate);
                if (result.candidates.size() == limits.max_solutions) {
                    result.status = Status::solution_limit;
                    return false; // Do not call a capped search a complete graph.
                }
            }
            return true;
        }
        if (length == Graph::cycle_size) return true;
        visited[u] = 1;
        bool completed = true;
        for (auto link = head[u]; link != nil; link = links[link].next) {
            path[length] = link / 2;
            if (!search(length + 1, links[link].to, destination)) { completed = false; break; }
        }
        visited[u] = 0;
        return completed;
    }
    const Job& job;
    const Limits& limits;
    std::stop_token stop;
    Result& result;
    std::uint32_t nodes;
    std::unique_ptr<std::uint32_t[]> head;
    std::unique_ptr<Link[]> links;
    std::unique_ptr<std::uint8_t[]> visited;
    c29s::Proof path{};
};
} // namespace

std::uint64_t CpuReferenceSolver::memory_required(Graph graph, const Limits& limits) const {
    check(graph, limits);
    const std::uint64_t nodes = std::uint64_t{1} << graph.edge_bits;
    return 2 * nodes * (sizeof(std::uint32_t) + sizeof(Link) + sizeof(std::uint8_t))
           + limits.max_solutions * sizeof(Candidate);
}
Result CpuReferenceSolver::solve(const Job& job, const Limits& limits, std::stop_token stop) const {
    const auto needed = memory_required(job.graph, limits);
    if (job.pre_pow.size() > c29s::max_pre_pow_bytes) throw std::invalid_argument("pre_pow exceeds verifier bound");
    Result result;
    const auto start = std::chrono::steady_clock::now();
    if (stop.stop_requested()) result.status = Status::cancelled;
    else if (needed > limits.memory_bytes || needed > std::numeric_limits<std::size_t>::max())
        result.status = Status::memory_limit;
    else {
        try {
            result.candidates.reserve(limits.max_solutions);
            const auto actual = needed - limits.max_solutions * sizeof(Candidate)
                                + result.candidates.capacity() * sizeof(Candidate);
            if (actual > limits.memory_bytes) result.status = Status::memory_limit;
            else {
                Search search(job, limits, stop, result);
                result.statistics.workspace_peak_bytes = actual;
                result.statistics.graphs_started = 1;
                search.run();
            }
        } catch (const std::bad_alloc&) { result.status = Status::memory_limit; }
    }
    result.statistics.elapsed_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    return result;
}
c29s::Error validate_candidate(const Job& job, const Candidate& candidate) {
    if (!(candidate.identity == job.identity) || candidate.nonce != job.nonce)
        throw std::invalid_argument("candidate belongs to another job/generation/nonce");
    check(job.graph, {});
    const auto keys = c29s::derive_keys(job.pre_pow, job.nonce);
    if (job.graph.mainnet_parameters()) return c29s::validate_cycle(keys, candidate.edges);
    const auto mask = (std::uint32_t{1} << job.graph.edge_bits) - 1;
    // Independent degree/walk formulation: do not use the solver adjacency lists.
    std::array<std::array<std::uint32_t, 2>, 32> endpoints{};
    for (unsigned i = 0; i < 32; ++i) {
        if (candidate.edges[i] > mask) return c29s::Error::edge_range;
        if (i && candidate.edges[i] <= candidate.edges[i - 1]) return c29s::Error::edge_order;
        const auto value = c29s::sipblock(keys, candidate.edges[i]);
        endpoints[i] = {static_cast<std::uint32_t>(value) & mask, static_cast<std::uint32_t>(value >> 32) & mask};
    }
    for (unsigned side = 0; side < 2; ++side)
        for (unsigned i = 0; i < 32; ++i) {
            unsigned degree = 0;
            for (unsigned j = 0; j < 32; ++j) degree += endpoints[i][side] == endpoints[j][side];
            if (degree > 2) return c29s::Error::branch;
            if (degree < 2) return c29s::Error::dead_end;
        }
    std::array<bool, 32> visited{};
    unsigned current = 0, side = 0;
    for (unsigned count = 0; count < 32; ++count) {
        if (visited[current]) return c29s::Error::short_cycle;
        visited[current] = true;
        for (unsigned next = 0; next < 32; ++next) {
            if (next != current && endpoints[next][side] == endpoints[current][side]) {
                current = next; side ^= 1u; break;
            }
        }
    }
    return current == 0 ? c29s::Error::ok : c29s::Error::short_cycle;
}
Job synthetic_job(std::uint64_t seed, std::uint32_t nonce, Graph graph) {
    check(graph, {});
    constexpr std::string_view domain = "TST Miner synthetic Cuckaroo29s v1";
    Job job{{seed, 0}, c29s::Bytes(domain.begin(), domain.end()), nonce, graph, true};
    for (unsigned i = 0; i < 8; ++i) job.pre_pow.push_back(static_cast<std::uint8_t>(seed >> (8*i)));
    return job;
}
std::string_view describe(Status status) noexcept {
    switch (status) {
    case Status::complete: return "complete";
    case Status::cancelled: return "cancelled";
    case Status::memory_limit: return "memory_limit";
    case Status::work_limit: return "work_limit";
    case Status::solution_limit: return "solution_limit";
    }
    return "unknown";
}
} // namespace tst::solver
