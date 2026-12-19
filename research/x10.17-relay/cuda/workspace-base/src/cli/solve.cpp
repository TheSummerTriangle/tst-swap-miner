// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/solver.hpp"
#include <algorithm>
#include <iomanip>
#include <iostream>
#include <map>
#include <stdexcept>
#if defined(__linux__)
#include <sys/resource.h>
#endif

namespace {
void help() {
    std::cout << "Deterministic OFFLINE reduced-graph Cuckaroo29s development harness\n"
                 "Usage: tst-solve --run [--seed N] [--nonce N] [--graphs N] [--edge-bits N]\n"
                 "                     [--work-steps N] [--memory-bytes N] [--max-solutions N]\n"
                 "Defaults: seed 0, nonce 0, graphs 1, edge-bits 10, work-steps 1000000,\n"
                 "          memory-bytes 8388608, max-solutions 16.\n"
                 "CLI bounds: bits 6..14, graphs 1..64, total edges <=65536, work <=1000000.\n"
                 "No network/mining on launch. Full-size 29-bit execution is refused.\n"
                 "Reduced solutions are NOT mainnet consensus validation.\n"
                 "Exit: 0 complete (possibly no cycles), 2 bad input, 3 bounded partial search.\n";
}
}
int main(int argc, char** argv) {
    using namespace tst::solver;
    try {
        if (argc == 1 || (argc == 2 && std::string_view(argv[1]) == "--help")) { help(); return 0; }
        std::map<std::string_view, std::uint32_t> options;
        bool run = false;
        for (int i = 1; i < argc; ++i) {
            const std::string_view name(argv[i]);
            if (name == "--run") {
                if (run) throw std::invalid_argument("duplicate --run");
                run = true; continue;
            }
            if (name != "--seed" && name != "--nonce" && name != "--graphs" && name != "--edge-bits" &&
                name != "--work-steps" && name != "--memory-bytes" && name != "--max-solutions")
                throw std::invalid_argument("unknown option");
            if (i+1 == argc) throw std::invalid_argument("missing option value");
            const auto value = tst::c29s::parse_u32(argv[++i]);
            if (!options.emplace(name, value).second) throw std::invalid_argument("duplicate option");
        }
        if (!run) throw std::invalid_argument("explicit --run is required");
        const auto get = [&](std::string_view name, std::uint32_t fallback) {
            const auto it = options.find(name); return it == options.end() ? fallback : it->second;
        };
        const auto seed = get("--seed", 0), first = get("--nonce", 0), count = get("--graphs", 1);
        const Graph graph{get("--edge-bits", 10)};
        Limits limits{get("--memory-bytes", 8*1024*1024), get("--work-steps", 1'000'000), get("--max-solutions", 16)};
        if (graph.edge_bits < 6 || graph.edge_bits > 14)
            throw std::invalid_argument("offline CLI accepts only reduced 6..14-bit graphs; 29-bit execution refused");
        if (count == 0 || count > 64 || (std::uint64_t{count} << graph.edge_bits) > 65536)
            throw std::invalid_argument("batch exceeds 64 graphs or 65536 total edges");
        if (std::uint64_t{first}+count > (std::uint64_t{1} << 32)) throw std::invalid_argument("nonce range wraps uint32");
        if (limits.work_steps == 0 || limits.work_steps > 1'000'000 || limits.memory_bytes == 0 || limits.memory_bytes > 8*1024*1024)
            throw std::invalid_argument("offline CLI work/memory limit exceeds safe bounds");
        CpuReferenceSolver solver;
        (void)solver.memory_required(graph, limits); // Validate all parameters before output or work.
        Statistics total{};
        Status status = Status::complete;
        std::vector<Candidate> candidates;
        for (std::uint32_t i = 0; i < count; ++i) {
            auto remaining = limits;
            remaining.work_steps -= total.work_steps;
            if (remaining.work_steps == 0) { status = Status::work_limit; break; }
            auto result = solver.solve(synthetic_job(seed, first+i, graph), remaining);
            total.graphs_started += result.statistics.graphs_started;
            total.graphs_completed += result.statistics.graphs_completed;
            total.edges_generated += result.statistics.edges_generated;
            total.work_steps += result.statistics.work_steps;
            total.workspace_peak_bytes = std::max(total.workspace_peak_bytes, result.statistics.workspace_peak_bytes);
            total.elapsed_seconds += result.statistics.elapsed_seconds;
            candidates.insert(candidates.end(), result.candidates.begin(), result.candidates.end());
            status = result.status;
            if (status != Status::complete) break;
        }
        std::cout << std::setprecision(12)
                  << "{\n  \"backend\": \"" << solver.name() << "\",\n  \"synthetic\": true,\n"
                  << "  \"mainnet_validation\": false,\n  \"edge_bits\": " << graph.edge_bits
                  << ",\n  \"cycle_size\": 32,\n  \"seed\": " << seed << ",\n  \"nonce_begin\": " << first
                  << ",\n  \"graphs_requested\": " << count << ",\n  \"graphs_started\": " << total.graphs_started
                  << ",\n  \"graphs_completed\": " << total.graphs_completed << ",\n  \"edges_generated\": " << total.edges_generated
                  << ",\n  \"work_steps\": " << total.work_steps << ",\n  \"status\": \"" << describe(status)
                  << "\",\n  \"elapsed_seconds\": " << total.elapsed_seconds
                  << ",\n  \"graphs_per_second\": " << (total.elapsed_seconds > 0 ? total.graphs_completed/total.elapsed_seconds : 0)
                  << ",\n  \"workspace_peak_bytes\": " << total.workspace_peak_bytes << ",\n  \"process_peak_rss_bytes\": ";
#if defined(__linux__)
        rusage usage{};
        if (getrusage(RUSAGE_SELF, &usage) == 0) std::cout << std::uint64_t(usage.ru_maxrss)*1024;
        else std::cout << "null";
#else
        std::cout << "null";
#endif
        std::cout << ",\n  \"pre_pow_hex\": \"" << tst::c29s::hex(synthetic_job(seed, first, graph).pre_pow)
                  << "\",\n  \"candidates\": [";
        for (std::size_t i = 0; i < candidates.size(); ++i) {
            if (i) std::cout << ',';
            const auto& candidate = candidates[i];
            std::cout << "\n    {\"job_id\":" << candidate.identity.job_id << ",\"generation\":" << candidate.identity.generation
                      << ",\"nonce\":" << candidate.nonce << ",\"edges\":[";
            for (unsigned j = 0; j < 32; ++j) { if (j) std::cout << ','; std::cout << candidate.edges[j]; }
            std::cout << "]}";
        }
        std::cout << "\n  ]\n}\n";
        return status == Status::complete ? 0 : 3;
    } catch (const std::exception& e) { std::cerr << "input/work error: " << e.what() << '\n'; return 2; }
}
