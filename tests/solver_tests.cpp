// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/solver.hpp"
#include "oracle.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>

extern "C" int tst_reduced_verify10(const std::uint8_t*, std::size_t, std::uint32_t, const std::uint32_t*);
extern "C" int tst_reduced_verify12(const std::uint8_t*, std::size_t, std::uint32_t, const std::uint32_t*);
using namespace tst::solver;
using namespace tst::c29s;
namespace {
unsigned checks = 0;
void check(bool value, const char* message) { ++checks; if (!value) throw std::runtime_error(message); }
template<class F> void rejects(F f) {
    bool threw = false; try { f(); } catch (const std::invalid_argument&) { threw = true; }
    check(threw, "invalid solver input accepted");
}
void generator() {
    const auto job = synthetic_job(0, 0x01020304, {10});
    const auto keys = derive_keys(job.pre_pow, job.nonce);
    check(keys == oracle::keys(job.pre_pow, job.nonce), "synthetic nonce/key mismatch against unmodified Swap");
    for (auto block : {0u, 64u, edge_mask & ~63u}) {
        const auto values = sipblock64(keys, block);
        for (unsigned i = 0; i < 64; ++i)
            check(values[i] == oracle::edge(keys, block+i), "block generator mismatch against unmodified Swap");
    }
    rejects([&] { sipblock64(keys, 1); });
    check(synthetic_job(0, 0).pre_pow == synthetic_job(0, 1).pre_pow, "nonce leaked into pre_pow");
    check(synthetic_job(0, 0).pre_pow != synthetic_job(1, 0).pre_pow, "seed not encoded");
}
void bounded() {
    CpuReferenceSolver solver;
    auto job = synthetic_job(0, 0, {29}); // PRE-FLIGHT ONLY, never allocate/generate a full graph.
    const auto mainnet = solver.solve(job);
    check(mainnet.status == Status::memory_limit && mainnet.statistics.graphs_started == 0 &&
          mainnet.statistics.edges_generated == 0, "full-size default preflight allocated/worked");
    check(solver.memory_required({29}, {}) > 8ULL*1024*1024*1024, "full graph memory estimate understated");
    job = synthetic_job(0, 0);
    std::stop_source stopped; stopped.request_stop();
    auto r = solver.solve(job, {}, stopped.get_token());
    check(r.status == Status::cancelled && r.statistics.graphs_started == 0, "pre-cancellation ignored");
    Limits limit{}; limit.memory_bytes = solver.memory_required(job.graph, limit)-1;
    r = solver.solve(job, limit);
    check(r.status == Status::memory_limit && r.statistics.edges_generated == 0, "memory cap ignored");
    limit = {}; limit.work_steps = 10;
    r = solver.solve(job, limit);
    check(r.status == Status::work_limit && r.statistics.work_steps == 10 && r.statistics.graphs_completed == 0,
          "partial graph counted complete or work cap ignored");
    rejects([&] { solver.memory_required({30}, {}); });
    rejects([&] { solver.memory_required({5}, {}); });
    limit = {}; limit.max_solutions = 0; rejects([&] { solver.solve(job, limit); });
    limit = {}; limit.max_solutions = 65; rejects([&] { solver.solve(job, limit); });
    limit = {}; limit.work_steps = 0; rejects([&] { solver.solve(job, limit); });
    job.pre_pow.resize(252); rejects([&] { solver.solve(job); });
}
void generated() {
    // This file contains an actually generated REDUCED proof, never a mainnet vector.
    std::ifstream in(TST_REDUCED_FIXTURE);
    std::string seed_text, nonce_text, proof_text;
    if (!std::getline(in, seed_text) || !std::getline(in, nonce_text) || !std::getline(in, proof_text))
        throw std::runtime_error("missing reduced synthetic fixture");
    const auto job = synthetic_job(parse_u32(seed_text), parse_u32(nonce_text), {10});
    Candidate fixture{job.identity, job.nonce, {}};
    const auto proof = parse_proof(proof_text); check(proof.size() == 32, "reduced fixture length");
    std::copy(proof.begin(), proof.end(), fixture.edges.begin());
    CpuReferenceSolver solver;
    const auto a = solver.solve(job), b = solver.solve(job);
    check(a.status == Status::complete && a.statistics.graphs_started == 1 && a.statistics.graphs_completed == 1,
          "reduced graph not completed");
    check(a.statistics.edges_generated == 1024 && a.statistics.elapsed_seconds > 0, "bad graph/timing counter");
    check(a.statistics.workspace_peak_bytes == solver.memory_required(job.graph, {}), "workspace accounting mismatch");
    check(a.candidates == b.candidates && a.statistics.work_steps == b.statistics.work_steps, "solver nondeterminism");
    check(std::find(a.candidates.begin(), a.candidates.end(), fixture) != a.candidates.end(), "golden reduced cycle missed");
    for (const auto& candidate : a.candidates) {
        check(validate_candidate(job, candidate) == Error::ok, "generated reduced proof invalid");
        check(tst_reduced_verify10(job.pre_pow.data(), job.pre_pow.size(), job.nonce, candidate.edges.data()) == 0,
              "reduced 10-bit official-algorithm oracle rejected cycle");
        Hash raw{};
        check(oracle::verify(job.pre_pow, job.nonce, candidate.edges, raw) != 0,
              "reduced fixture unexpectedly accepted as mainnet; inspect rather than relabel");
    }
    auto duplicate = fixture; duplicate.edges[1] = duplicate.edges[0];
    check(validate_candidate(job, duplicate) == Error::edge_order, "duplicate cycle accepted");
    check(tst_reduced_verify10(job.pre_pow.data(), job.pre_pow.size(), job.nonce, duplicate.edges.data()) != 0,
          "reduced oracle accepted duplicate");
    auto range = fixture; range.edges[31] = 1024;
    check(validate_candidate(job, range) == Error::edge_range, "out-of-range reduced edge accepted");
    auto bad_nonce = job; bad_nonce.nonce ^= 1; auto mutated = fixture; mutated.nonce = bad_nonce.nonce;
    check(validate_candidate(bad_nonce, mutated) != Error::ok, "wrong nonce accepted in reduced graph");
    check(tst_reduced_verify10(bad_nonce.pre_pow.data(), bad_nonce.pre_pow.size(), bad_nonce.nonce, mutated.edges.data()) != 0,
          "reduced oracle accepted wrong nonce");
    auto owner = fixture; ++owner.identity.generation;
    rejects([&] { validate_candidate(job, owner); });
    owner = fixture; ++owner.identity.job_id; rejects([&] { validate_candidate(job, owner); });
    owner = fixture; ++owner.nonce; rejects([&] { validate_candidate(job, owner); });
    // Solution limit (supervisor, 2026-12-11): a graph publishes up to max_solutions
    // solutions; only a graph with more halts with solution_limit.
    Limits capped{}; capped.max_solutions = 1;
    const auto exact = solver.solve(job, capped); // this reduced graph has exactly 1 solution
    check(exact.status == Status::complete && exact.candidates.size() == 1 &&
          exact.statistics.graphs_completed == 1, "graph with exactly max_solutions solutions did not publish");
    const auto two = synthetic_job(0, 80, {10}); // reduced graph with exactly 2 solutions
    const auto limited = solver.solve(two, capped);
    check(limited.status == Status::solution_limit && limited.candidates.size() == 2 &&
          limited.statistics.graphs_completed == 0, "solution limit presented as full search");
    capped.max_solutions = 2;
    const auto both = solver.solve(two, capped);
    check(both.status == Status::complete && both.candidates.size() == 2 && both.statistics.graphs_completed == 1,
          "graph at the solution limit did not publish");
    // A second graph size checks the parameterized path, even when no cycles exist.
    const auto twelve = synthetic_job(0, 0, {12});
    const auto r = solver.solve(twelve);
    check(r.status == Status::complete && r.statistics.edges_generated == 4096, "12-bit solve failed");
    for (const auto& candidate : r.candidates)
        check(tst_reduced_verify12(twelve.pre_pow.data(), twelve.pre_pow.size(), twelve.nonce, candidate.edges.data()) == 0,
              "reduced 12-bit official-algorithm oracle rejected cycle");
    check(tst_reduced_verify12(job.pre_pow.data(), job.pre_pow.size(), job.nonce, fixture.edges.data()) != 0,
          "10-bit fixture accepted under 12-bit parameters");
}
}
int main() {
    try { generator(); bounded(); generated(); std::cout << "PASS: " << checks << " solver assertions; reduced graphs only, no mainnet validation\n"; return 0; }
    catch (const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
