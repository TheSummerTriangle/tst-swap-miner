// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include <algorithm>
#include <array>
#include <cstdlib>
#include <condition_variable>
#include <cstdio>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tail_pipeline.hpp"
#include "tst/cuda_execution.hpp"
#include "tst/solution_limit.hpp"
#ifdef TST_SESSION_SHIP
#include "tst/stratum.hpp"
#include "pool_display.hpp"
#include "selftest_fixtures.hpp"
#endif
#if X10_K_HANDOFF
#include <string>
#include "keystone_engine.hpp"
#endif
#if X10_ALIAS_TRIM
#include <span>
#include <string_view>
#include "alias_finisher.hpp"
#endif

#ifdef _MSC_VER
#include <cstdlib>
#define __builtin_prefetch(...) ((void)0)
#define PORTABLE_ENDIAN_H__
#define htole32(x) (x)
#define htole64(x) (x)
#define le32toh(x) (x)
#define le64toh(x) (x)
#endif

#ifndef RP044_SQUASH_OUTPUT
#define RP044_SQUASH_OUTPUT 1
#endif
#define SQUASH_OUTPUT RP044_SQUASH_OUTPUT
#define main tari_reference_main
#include "mean_c29.cu"
#undef main

static_assert(PROOFSIZE == 32 && EDGEBITS == 29);
static_assert(!TRIM_CUDA_GRAPH && !ROUND0_DST_HASH_DYNAMIC_BITS);
static_assert(!FUSE_FINAL_TAIL_CURRENT && LATE_ROUND_BPB == 1);
static_assert(TARI_C29_DEFAULT_NTRIMS == 50 || TARI_C29_DEFAULT_NTRIMS == 20);
#if X10_ALIAS_TRIM
static_assert(!X10_K_HANDOFF, "the aliased trim and the K' hand-off are separate candidates");
static_assert(s1::capacity == x10a::kStopEdges && s1::solution_limit == 64,
              "the finisher takes the whole stop residue and keeps the V2 limit of 64");

// The S1 finisher's cycles (endpoint pairs, up to 64), in the shape
// x10_recover_candidates reads: count and edges[s].data() of PROOFSIZE uint2.
struct X10AliasCandidates {
    u32 count = 0;
    std::vector<std::array<uint2, PROOFSIZE>> edges;
};
#endif
#if X10_K_HANDOFF
// K' hands the K20 cut to the host, which completes it to the exact result of the
// 50-half-round D trim (Keystone K20 -> K50) before the unchanged cycle search.
static_assert(TARI_C29_DEFAULT_NTRIMS == 20, "K' hand-off is built on the K20 trim");
constexpr unsigned X10_K_T = 50;
#endif

namespace {
using x10::Clock;
using x10::seconds_since;
using Proof = tst::c29s::Proof;
using FastSolver = std::unique_ptr<SolverCtx, decltype(&destroy_solver_ctx)>;

void check_cuda(cudaError_t status) {
    if (status == cudaSuccess) return;
#ifdef TST_SESSION_SHIP
    const auto native_code = static_cast<int>(status);
    const auto code = tst::cuda::classify_cuda_status(native_code);
    std::string message = cudaGetErrorString(status);
    if (const auto guidance = tst::cuda::cuda_status_guidance(native_code); !guidance.empty()) {
        message += "; ";
        message += guidance;
    }
    throw tst::cuda::Error(code, std::move(message), native_code);
#else
    throw std::runtime_error(cudaGetErrorString(status));
#endif
}

#if X10_MEM8
constexpr std::size_t kMem12GMinFree = 9216ull << 20;
constexpr std::size_t kMem8GMinFree = 7168ull << 20;
constexpr std::size_t kMemReserve = 512ull << 20;
void *vram_ballast = nullptr;

// Test hook: hold free-cap bytes so the context sees the card as a smaller one.
// The allocation lives until process exit; it must outlive the fallback solver.
void apply_vram_ballast() {
    const char *text = std::getenv("TST_VRAM_CAP_MIB");
    if (!text)
        return;
    const auto cap_mib = std::strtoull(text, nullptr, 10);
    if (!cap_mib)
        throw std::invalid_argument("TST_VRAM_CAP_MIB must be a positive MiB count");
    const std::size_t cap = cap_mib << 20;
    std::size_t free_bytes = 0, total_bytes = 0;
    check_cuda(cudaMemGetInfo(&free_bytes, &total_bytes));
    if (free_bytes <= cap)
        return;
    std::size_t bytes = free_bytes - cap;
    // Driver granularity can round the reservation up; keep a small margin so
    // the reported free count does not fall below the requested cap.
    if (bytes > (4ull << 20)) bytes -= 4ull << 20;
    for (unsigned attempt = 0; attempt < 8 && bytes; ++attempt) {
        if (cudaMalloc(&vram_ballast, bytes) == cudaSuccess)
            return;
        cudaGetLastError();
        vram_ballast = nullptr;
        bytes -= bytes / 8 + 1;
        bytes &= ~((std::size_t{1} << 20) - 1);
    }
    throw std::runtime_error("cannot reserve the TST_VRAM_CAP_MIB ballast");
}

std::string_view select_mem_mode(std::string_view requested, bool log = true) {
    std::size_t free_bytes = 0, total_bytes = 0;
    check_cuda(cudaMemGetInfo(&free_bytes, &total_bytes));
    const std::size_t usable = std::min(free_bytes, total_bytes > kMemReserve ? total_bytes - kMemReserve : 0);
    std::string_view mode;
    if (requested == "auto")
        mode = usable >= kMem12GMinFree ? "12g" : usable >= kMem8GMinFree ? "8g" : "refused";
    else if (requested == "12g")
        mode = usable >= kMem12GMinFree ? "12g" : "refused";
    else if (requested == "8g")
        mode = usable >= kMem8GMinFree ? "8g" : "refused";
    else
        throw std::invalid_argument("--mem-mode must be auto, 12g or 8g");
    if (mode == "refused")
        throw std::runtime_error("mem-mode=" + std::string(requested) + " needs " +
                                 std::to_string((requested == "12g" ? kMem12GMinFree : kMem8GMinFree) >> 20) +
                                 " MiB free VRAM, have " + std::to_string(free_bytes >> 20) + " MiB");
#ifdef _MSC_VER
    if (_putenv_s("TST_MEM_MODE", mode == "12g" ? "12g" : "8g") != 0)
        throw std::runtime_error("cannot set TST_MEM_MODE");
#else
    if (setenv("TST_MEM_MODE", mode == "12g" ? "12g" : "8g", 1) != 0)
        throw std::runtime_error("cannot set TST_MEM_MODE");
#endif
    if (log) std::fprintf(stderr, "mem-mode=%s free_mib=%zu total_mib=%zu\n", mode == "12g" ? "12g" : "8g",
                 free_bytes >> 20, total_bytes >> 20);
    return mode;
}
#endif

bool startup_trace() {
    static const bool enabled = std::getenv("X10_STARTUP_TRACE") != nullptr;
    return enabled;
}

FastSolver open_fast_solver(bool profile) {
    const auto solver_start = Clock::now();
#if SEEDA_TRC_S
    // RP-042 diagnostic geometry. 128-thread CTAs launch 32,768 blocks and
    // process two 64-edge blocks per thread so trimparams::blockstpb.blocks
    // (u16) cannot overflow. SeedB remains 512 threads.
    constexpr u32 seed_threads = SEEDA_TRC_TPB;
    constexpr u32 seed_edges_per_block = seed_threads * EDGE_BLOCK_SIZE;
    constexpr u32 seed_blocks = (SEEDA_TRC_TPB == 128)
        ? (NEDGES / seed_edges_per_block) / 2
        : (NEDGES / seed_edges_per_block);
    static_assert(NEDGES % seed_edges_per_block == 0);
#else
    // The SM 8.6 build's 64-register cap lets two 512-thread seed blocks
    // fit in the SM register file. SeedA still covers the full nonce domain.
    constexpr u32 seed_threads = 512;
    constexpr u32 seed_edges_per_block = seed_threads * EDGE_BLOCK_SIZE;
    constexpr u32 seed_blocks = NEDGES / seed_edges_per_block;
    static_assert(NEDGES % seed_edges_per_block == 0);
#endif

    SolverParams params{};
    fill_default_params(&params);
    params.mutate_nonce = false;
    params.genablocks = seed_blocks;
    params.genatpb = seed_threads;
    params.genbtpb = 512;
    FastSolver solver(create_solver_ctx(&params), destroy_solver_ctx);
    if (!solver || !solver->trimmer.initsuccess || !solver->recoverIndexes)
        throw std::runtime_error("unable to allocate standalone workspace");
    solver->trimmer.x10_profile_buckets = profile;
    if (startup_trace())
        std::printf("startup solver %.6f\n", seconds_since(solver_start));
    return solver;
}

struct GraphAttempt {
    tst::solver::Job job;
    siphash_keys keys;
    Clock::time_point start;
    x10::TailTiming timing;
    unsigned fault = 0;
    bool limit_search = true;
    u32 survivors = 0;
    double recovery_seconds = 0;
    double fallback_seconds = 0;
    double copy_wait_seconds = 0;
    cudaEvent_t copy_done = nullptr;
    // Borrowed until CPU search finishes. Recovery inputs are owned here.
    const uint2* edges = nullptr;
    graph<word_t>* search_graph = nullptr;
    X10CycleCandidates cycles;
    std::vector<Proof> proofs;
#ifdef TST_SESSION_SHIP
    bool pool_published = false;
    bool stale = false;
#endif
#if X10_ALIAS_TRIM
    // S2: the stop round, the residue's 2-core and the finisher's cycles.
    // `finisher` is the lane's workspace; null runs the X10 search instead.
    s1::Finisher* finisher = nullptr;
    X10AliasCandidates alias_cycles;
    u32 alias_rounds = 0;
    u32 alias_final_round = 0;
    u32 alias_pass_owners = 0;
    u32 alias_core = 0;
#endif
#if X10_K_HANDOFF
    // K' hand-off. `edges`/`survivors` hold the K20 cut until Batch::search has
    // completed it, then the K50 result in the lane-owned `k50` buffer.
    keystone::Lane* klane = nullptr;
    uint2* k50 = nullptr;
    u32 cut_edges = 0;
    edgetrimmer::KHandoffEvents k_ev{};
    // GPU timeline, ms after the trimmer's reference event (-1 = unavailable):
    // trim begin, trim end (= D2D begin), D2D end, D2H begin, D2H end.
    float k_gpu_ms[5] = {-1.0f, -1.0f, -1.0f, -1.0f, -1.0f};
    x10::Stage k_stage;
    keystone::LaneStats k_stats;
    bool k_ok = false;
#endif
};


// RP-044 diagnostic: commutative survivor-set digest for exact endpoint-pair
// parity. Enabled only by X10_SURVIVOR_DIGEST so it cannot perturb the timed
// performance arms. The digest is order-independent because survivor arrival
// order may differ between the control and the TRC producer.
static inline u64 rp044_mix64(u64 x) {
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
}

static inline void rp044_survivor_digest(const uint2 *edges, u32 n, u64 &s1, u64 &s2) {
    s1 = 0;
    s2 = 0;
    for (u32 i = 0; i < n; ++i) {
        const u64 packed = (static_cast<u64>(edges[i].x) << 32) | edges[i].y;
        const u64 m = rp044_mix64(packed);
        s1 += m;
        s2 ^= rp044_mix64(m + 0x9e3779b97f4a7c15ULL);
    }
}



// RP-046 D1: real-record digest and documented padding/null trace.
static inline void rp046_survivor_trace(const uint2 *edges, u32 n,
                                        u32 &real, u32 &pad, u32 &first_pad,
                                        u64 &s1, u64 &s2) {
    real = pad = 0;
    first_pad = UINT32_MAX;
    s1 = s2 = 0;
    for (u32 i = 0; i < n; ++i) {
        const uint2 e = edges[i];
        if (e.x == UINT32_MAX && e.y == UINT32_MAX) {
            if (first_pad == UINT32_MAX) first_pad = i;
            ++pad;
            continue;
        }
        ++real;
        const u64 packed = (static_cast<u64>(e.x) << 32) | e.y;
        const u64 m = rp044_mix64(packed);
        s1 += m;
        s2 ^= rp044_mix64(m + 0x9e3779b97f4a7c15ULL);
    }
}

void trim_fast(SolverCtx& solver, GraphAttempt& attempt, uint2* edges, unsigned slot) {
    solver.trimmer.sipkeys = attempt.keys;
    solver.trimmer.x10_nonce = attempt.job.nonce;
    const unsigned clear = 0;
    attempt.timing.trim.begin = Clock::now();
    check_cuda(cudaMemcpyToSymbol(x10_trim_fault, &clear, sizeof(clear)));
    const auto trim = solver.trim_copy_to_checked(edges, 0, slot);
    attempt.timing.trim.end = Clock::now();
    check_cuda(trim.cuda_error);
    attempt.fault = solver.trimmer.x10_capacity_fault;
    if (trim.uncapped_nedges > MAXEDGES)
        attempt.fault |= X10_TAIL_CAPACITY;
    if (attempt.fault)
        return;
    if (!trim.nedges) {
        attempt.fault = X10_EMPTY_TAIL;
        return;
    }
    attempt.survivors = trim.nedges;
    attempt.edges = edges;
#if X10_K_HANDOFF
    // K': the cut is still in flight (D2D on the trim stream, then the D2H on
    // copyStream), so nothing reads it here. Batch::search traces it after the
    // copy wait (k20-digest) and traces the completed K50 result (survivor-digest).
    attempt.cut_edges = trim.nedges;
    attempt.k_ev = solver.trimmer.k_events(slot);
#else
    // The tail D2H is asynchronous (pinned host buffer, copyStream); a traced
    // run must not read the edges before it completes. Timing arms set none of
    // these variables and do not wait here.
    if (std::getenv("X10_SURVIVOR_DIGEST") || std::getenv("X10_K_DUMP_DIR") || std::getenv("X10_PADDING_TRACE"))
        check_cuda(cudaEventSynchronize(solver.trimmer.copy_event(slot)));
    if (std::getenv("X10_SURVIVOR_DIGEST")) {
        u64 s1 = 0, s2 = 0;
        rp044_survivor_digest(edges, attempt.survivors, s1, s2);
        std::printf("survivor-digest %u %u %016llx %016llx\n",
                    attempt.job.nonce, attempt.survivors,
                    static_cast<unsigned long long>(s1),
                    static_cast<unsigned long long>(s2));
        std::fflush(stdout);
    }
    if (const char *dump_dir = std::getenv("X10_K_DUMP_DIR")) {
        const char *spec = std::getenv("X10_K_DUMP_NONCES");
        bool selected = false;
        if (spec) {
            const char *p = spec;
            while (*p) {
                char *end = nullptr;
                const unsigned long n = std::strtoul(p, &end, 10);
                if (end == p) break;
                if (n == attempt.job.nonce) { selected = true; break; }
                p = (*end == ',') ? end + 1 : end;
            }
        }
        if (selected) {
            char path[1024];
            std::snprintf(path, sizeof(path), "%s\\handoff_%u_K%u.bin", dump_dir,
                          attempt.job.nonce, (unsigned)solver.trimmer.tp.ntrims);
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            if (out) {
                out.write(reinterpret_cast<const char *>(edges),
                          (std::streamsize)(sizeof(uint2) * (size_t)attempt.survivors));
                out.close();
                std::printf("k-dump %u %u %s\n", attempt.job.nonce,
                            attempt.survivors, path);
                std::fflush(stdout);
            } else {
                std::fprintf(stderr, "k-dump open failed: %s\n", path);
            }
        }
    }
    if (std::getenv("X10_PADDING_TRACE")) {
        u32 real = 0, pad = 0, first_pad = UINT32_MAX;
        u64 s1 = 0, s2 = 0;
        rp046_survivor_trace(edges, attempt.survivors, real, pad, first_pad, s1, s2);
        std::printf("survivor-trace %u all=%u real=%u pad=%u first_pad=%u "
                    "real_s1=%016llx real_s2=%016llx\n",
                    attempt.job.nonce, attempt.survivors, real, pad, first_pad,
                    static_cast<unsigned long long>(s1),
                    static_cast<unsigned long long>(s2));
        std::fflush(stdout);
    }
#endif
    attempt.copy_done = solver.trimmer.copy_event(slot);
    attempt.search_graph = &solver.cg;
#if X10_ALIAS_TRIM
    attempt.alias_rounds = solver.trimmer.alias.status->rounds;
    attempt.alias_final_round = solver.trimmer.alias.status->final_round;
    attempt.alias_pass_owners = solver.trimmer.alias.status->pass_owners;
#endif
}
#if X10_ALIAS_TRIM

// Peel and enumerate the residue on the lane's finisher (tst-research #116).
// More than 64 candidates or the step limit is a fault: the graph takes the
// exact V2 fallback, which itself fails loudly above 64 solutions.
void alias_finish(s1::Finisher& finisher, const uint2* edges, u32 nedges, GraphAttempt& attempt) {
    static_assert(sizeof(uint2) == sizeof(std::uint64_t), "uint2 {u, v} is the finisher's u | v << 32");
    try {
        finisher.run(std::span<const std::uint64_t>(reinterpret_cast<const std::uint64_t*>(edges), nedges));
    } catch (const std::exception& e) {
        std::fprintf(stderr, "alias-finish-fault %u %s\n", attempt.job.nonce, e.what());
        std::fflush(stderr);
        attempt.fault = std::string_view(e.what()) == "endpoint range" ? X10_INVALID_TAIL : X10_TAIL_CAPACITY;
        return;
    }
    attempt.alias_core = finisher.core;
    attempt.alias_cycles.count = static_cast<u32>(finisher.cycles.size());
    attempt.alias_cycles.edges.resize(finisher.cycles.size());
    for (std::size_t c = 0; c < finisher.cycles.size(); ++c)
        for (u32 k = 0; k < PROOFSIZE; ++k) {
            const std::uint64_t e = finisher.cycles[c][k];
            attempt.alias_cycles.edges[c][k] = make_uint2(static_cast<u32>(e), static_cast<u32>(e >> 32));
        }
}
#endif

void recover_fast(SolverCtx& solver, GraphAttempt& attempt) {
    std::vector<u32> recovered;
#if X10_ALIAS_TRIM
    if (attempt.alias_cycles.count)
        check_cuda(static_cast<cudaError_t>(
            solver.x10_recover_candidates(attempt.alias_cycles, attempt.keys, recovered, attempt.fault)));
    else
#endif
    check_cuda(static_cast<cudaError_t>(
        solver.x10_recover_candidates(attempt.cycles, attempt.keys, recovered, attempt.fault)));
    if (attempt.fault)
        return;

    for (std::size_t s = 0; s < recovered.size(); s += PROOFSIZE) {
        Proof proof;
        std::copy_n(recovered.begin() + s, proof.size(), proof.begin());
        if (!tst::c29s::verify(attempt.job.pre_pow, attempt.job.nonce, proof)) {
            attempt.fault = X10_INVALID_PROOF;
            return;
        }
        attempt.proofs.push_back(proof);
    }
    std::sort(attempt.proofs.begin(), attempt.proofs.end());
    if (std::adjacent_find(attempt.proofs.begin(), attempt.proofs.end()) != attempt.proofs.end())
        attempt.fault = X10_INVALID_PROOF;
}

// V2 fallback solution limit: a graph may publish up to this many solutions,
// and the run aborts loudly only when a graph has more (tst/solution_limit.hpp;
// V2 itself halts only above the limit with the v2limit patch). Real graphs
// carry at most a few solutions; the forced tests build with 1 and 2 so that
// real graphs sit exactly at and one above the limit.
#ifndef X10_V2_SOLUTION_LIMIT
#define X10_V2_SOLUTION_LIMIT 64
#endif
static_assert(X10_V2_SOLUTION_LIMIT >= 1 && X10_V2_SOLUTION_LIMIT <= 64, "V2 accepts 1..64 solution slots");

void run_fallback(tst::cuda::CudaSolver& reference, GraphAttempt& attempt, std::stop_token stop) {
    constexpr tst::solver::Limits limits{8589934592ULL, 300000000000ULL, X10_V2_SOLUTION_LIMIT};
    const auto& job = attempt.job;
#if X10_MEM8
    // The V2 fallback allocates its own workspace after the fast solver is
    // released. Under an 8 GB ballast it must fit or stop with the exact sizes.
    const auto need = reference.memory_required(job.graph, limits);
    std::size_t free_bytes = 0, total_bytes = 0;
    check_cuda(cudaMemGetInfo(&free_bytes, &total_bytes));
    const auto reserve = 16ull << 20; // fallback_options() below
    if (need + reserve > free_bytes)
        throw std::runtime_error("V2 fallback needs " + std::to_string((need + reserve) >> 20) +
                                 " MiB (workspace " + std::to_string(need >> 20) + " + reserve " +
                                 std::to_string(reserve >> 20) + ") but only " +
                                 std::to_string(free_bytes >> 20) + " MiB is free in mem-mode " +
                                 (std::getenv("TST_MEM_MODE") ? std::getenv("TST_MEM_MODE") : "auto"));
#endif
    auto result = reference.solve(job, limits, stop);
    reference.release_resources();
    // A requested stop during V2 is an ordinary cancellation, not a failed
    // recovery. An unsolicited cancelled/incomplete result remains a fault.
    if (result.status == tst::solver::Status::cancelled)
        x10::check_cancelled(stop);
    switch (tst::solver::fallback_verdict(result.status, result.candidates.size(), limits.max_solutions)) {
    case tst::solver::FallbackVerdict::over_limit:
        throw std::runtime_error("V2 fallback over the solution limit (solution_limit): more than " +
                                 std::to_string(limits.max_solutions) + " solutions");
    case tst::solver::FallbackVerdict::incomplete:
        throw std::runtime_error(std::string("V2 fallback incomplete: ") + std::string(tst::solver::describe(result.status)));
    case tst::solver::FallbackVerdict::publish:
        break;
    }
    if (result.statistics.graphs_completed != 1)
        throw std::runtime_error("V2 fallback incomplete: graphs_completed != 1");

    attempt.proofs.clear();
    attempt.survivors = static_cast<u32>(result.statistics.survivors);
    for (const auto& candidate : result.candidates) {
        if (candidate.identity != job.identity || candidate.nonce != job.nonce ||
            !tst::c29s::verify(job.pre_pow, job.nonce, candidate.edges))
            throw std::runtime_error("invalid V2 fallback proof or identity");
        attempt.proofs.push_back(candidate.edges);
    }
    std::sort(attempt.proofs.begin(), attempt.proofs.end());
    if (std::adjacent_find(attempt.proofs.begin(), attempt.proofs.end()) != attempt.proofs.end())
        throw std::runtime_error("duplicate V2 fallback proof");
}

tst::cuda::SolverOptions fallback_options() {
    tst::cuda::SolverOptions options;
    options.v2 = true;
#if X10_MEM8
    // V2's 8 GB plan leaves ~250 MiB; a 512 MiB policy reserve would reject it.
    options.reserve_bytes = 16ull << 20;
#endif
    return options;
}

// Default search-relay workers: 3, the count measured for D-ship (68.663 ms,
// tst-research #106). --workers 1 is the bit-for-bit fallback (traced-identical
// to S3 D at W1).
#ifndef X10_DEFAULT_WORKERS
#define X10_DEFAULT_WORKERS 3
#endif

struct RunOptions {
    bool async = true;
    unsigned workers = X10_DEFAULT_WORKERS; // promoted D-ship default; --workers 1 is the fallback
    bool profile = false;
    bool human_output = false;
    u32 timeout_ms = 55000;
#if X10_MEM8
    std::string mem_mode = "auto";
#endif
};

class Batch {
public:
    using Attempt = GraphAttempt;

    Batch(u32 first, RunOptions options, Clock::time_point run_start)
        : first_(first), options_(options), run_start_(run_start), fast_(open_fast_solver(options.profile)) {
        const auto a = Clock::now();
        if (options_.workers < 1 || options_.workers > 3)
            throw std::invalid_argument("workers must be 1, 2 or 3");
        for (unsigned lane = 1; lane < options_.workers; ++lane)
            extra_graphs_[lane - 1] = std::make_unique<graph<word_t>>(MAXEDGES, MAXEDGES, MAXSOLS, IDXSHIFT);
        for (unsigned s = 1; s <= options_.workers; ++s)
            extra_survivors_[s - 1].emplace();
        if (const char* c = std::getenv("X10_SEARCH_CAP"))
            search_cap_ = static_cast<u32>(std::strtoul(c, nullptr, 10));
        // Qualification-only bound: apply the existing stricter search cap
        // to a deterministic prefix of the ordered graph sequence. The normal
        // capacity guard is always enforced, including after the prefix.
        if (const char* c = std::getenv("X10_SEARCH_CAP_GRAPHS")) {
            if (!std::getenv("X10_SEARCH_CAP"))
                throw std::invalid_argument("X10_SEARCH_CAP_GRAPHS requires X10_SEARCH_CAP");
            limited_search_graphs_ = tst::c29s::parse_u32(c);
        }
#if X10_ALIAS_TRIM
        // X10_ALIAS_FINISHER=x10 runs the unchanged X10 search on the residue
        // (a comparison arm); the default is the S1 finisher, one per lane.
        const char* finisher = std::getenv("X10_ALIAS_FINISHER");
        const bool use_s1 = !finisher || std::string_view(finisher) == "s1";
        if (!use_s1 && std::string_view(finisher) != "x10")
            throw std::invalid_argument("X10_ALIAS_FINISHER must be s1 or x10");
        if (use_s1)
            for (unsigned lane = 0; lane < options_.workers; ++lane)
                finishers_[lane] = std::make_unique<s1::Finisher>();
        if (!options_.human_output) std::printf("alias-finisher %s workers=%u\n", use_s1 ? "s1" : "x10", options_.workers);
#endif
#if X10_K_HANDOFF
        k_init_lanes();
#endif
        if (!options_.human_output) {
            std::printf("search-guard graph_cap=%u search_cap=%u tail_copy=%d v2_limit=%u workers=%u\n",
                        graph_cap(fast_solver().cg), search_cap_, fast_solver().trimmer.tail_copy_mode,
                        (unsigned)X10_V2_SOLUTION_LIMIT, options_.workers);
            std::printf("dev_fee=0%%\n");
            std::fflush(stdout);
        }
        if (startup_trace())
            std::printf("startup host_survivors %.6f workers %u\n", seconds_since(a), options_.workers);
    }

    ~Batch() {
        // On an unwind the relay has already joined every lane; quiesce any
        // solver stream before the members (and the solver) are destroyed.
        if (fast_)
            cudaDeviceSynchronize();
    }

    Attempt prepare(std::uint64_t index, std::size_t slot) {
#ifdef TST_SESSION_SHIP
        if (hooks_.next) {
            // The pool can replace the job at any time. A trim that finishes
            // after the replacement is discarded and the same slot is filled
            // with the next nonce of the current job, so the trim stream never
            // drains at a switch.
            for (;;) {
                Attempt attempt = prepare_job(index, slot, hooks_.next());
                if (!attempt.stale)
                    return attempt;
                note_dropped(attempt);
            }
        }
#endif
        auto job = tst::solver::synthetic_job(0, first_ + static_cast<u32>(index), {29});
        job.identity.generation = index;
        return prepare_job(index, slot, std::move(job));
    }

#ifdef TST_SESSION_SHIP
    void set_pool(const tst::stratum::PoolHooks& hooks, double startup_seconds) {
        hooks_ = hooks;
        pool_startup_seconds_ = startup_seconds;
    }

    bool pool_current(const tst::solver::Job& job) const {
        return !hooks_.is_current || hooks_.is_current(job);
    }

    void note_dropped(Attempt& attempt) {
        if (attempt.pool_published)
            return;
        attempt.pool_published = true;
        if (!hooks_.drop)
            return;
        tst::solver::Result result;
        auto& stats = result.statistics;
        stats.trimming_seconds = attempt.timing.trim.seconds();
        stats.cpu_recovery_seconds = attempt.timing.search.seconds();
        stats.recovery_seconds = attempt.timing.recovery.seconds();
        stats.synchronization_seconds = attempt.timing.wait_seconds;
        stats.elapsed_seconds = seconds_since(attempt.start);
        hooks_.drop(attempt.job, result);
    }
#endif

    Attempt prepare_job(std::uint64_t index, std::size_t slot, tst::solver::Job job) {
        Attempt attempt{};
        attempt.start = Clock::now();
        attempt.job = std::move(job);
        attempt.limit_search = !limited_search_graphs_ || index < *limited_search_graphs_;
#ifdef TST_SESSION_SHIP
        if (!pool_current(attempt.job)) {
            attempt.stale = true;
            return attempt;
        }
#endif
        const auto keys = tst::c29s::derive_keys(attempt.job.pre_pow, attempt.job.nonce);
        attempt.keys = {keys[0], keys[1], keys[2], keys[3]};
        auto& solver = fast_solver();
        const auto lane = static_cast<unsigned>(index % options_.workers);
        uint2* buffer = slot == 0 ? solver.edges : extra_survivors_[slot - 1]->data;
        trim_fast(solver, attempt, buffer, (unsigned)slot);
#ifdef TST_SESSION_SHIP
        if (!pool_current(attempt.job)) {
            attempt.stale = true;
            attempt.edges = nullptr;
            attempt.search_graph = nullptr;
            return attempt;
        }
#endif
        attempt.search_graph = lane == 0 ? &solver.cg : extra_graphs_[lane - 1].get();
#if X10_ALIAS_TRIM
        attempt.finisher = finishers_[lane].get();
#endif
#if X10_K_HANDOFF
        attempt.klane = klanes_[lane].get();
        attempt.k50 = k50_[lane].get();
#endif
        return attempt;
    }

    void search(Attempt& attempt, std::stop_token stop) {
#ifdef TST_SESSION_SHIP
        if (!pool_current(attempt.job)) {
            attempt.stale = true;
            attempt.edges = nullptr;
            attempt.search_graph = nullptr;
            return;
        }
#endif
        check_cuda(cudaSetDevice(0));
#if X10_K_HANDOFF
        k_pin_host();
#endif
        if (attempt.copy_done) {
            const auto copy_start = Clock::now();
            check_cuda(cudaEventSynchronize(attempt.copy_done));
            attempt.copy_wait_seconds = seconds_since(copy_start);
        }
#if X10_K_HANDOFF
        if (!k_complete(attempt))
            return;
#endif
        attempt.timing.search.begin = Clock::now();
        std::vector<uint2> forced;
        const uint2* search_edges = attempt.edges;
        u32 search_nedges = attempt.survivors;
        if (const char* force = std::getenv("X10_FORCE_PADDING")) {
            const long requested = std::strtol(force, nullptr, 10);
            if (requested > 0) {
                forced.assign(attempt.edges, attempt.edges + attempt.survivors);
                const u32 count = static_cast<u32>(std::min<long>(requested, MAXEDGES - search_nedges));
                uint2 pad;
                pad.x = UINT32_MAX;
                pad.y = UINT32_MAX;
                forced.insert(forced.end(), count, pad);
                search_edges = forced.data();
                search_nedges += count;
            }
        }
    if (std::getenv("X10_PADDING_TRACE")) {
            u32 first_bad = UINT32_MAX;
            for (u32 i = 0; i < search_nedges; ++i) {
                const uint2 e = search_edges[i];
                if (e.x > EDGEMASK || e.y > EDGEMASK) { first_bad = i; break; }
            }
            std::printf("tail-scan %u nedges=%u real=%u first_bad=%u\n",
                        attempt.job.nonce, search_nedges, attempt.survivors, first_bad);
            std::fflush(stdout);
        }
        // Edge- and node-cap guard (on in every build; supervisor, 2026-12-11).
        // The cycle finder's graph holds MAXEDGES edges (2*MAXEDGES links) and
        // MAXNODES nodes per side, and its compressor 2^(EDGEBITS-IDXSHIFT) nodes
        // per side; add_edge does not bound-check. Distinct nodes per side never
        // exceed the edge count, so capping the edges at the smallest of the
        // three keeps every buffer in bounds. A longer list faults (and takes
        // the exact V2 fallback) instead of being inserted. (D: all three are
        // 2^20; K': 2^23.)
        const u32 search_cap = std::min<u32>(graph_cap(*attempt.search_graph),
            attempt.limit_search ? search_cap_ : MAXEDGES);
        if (search_nedges > search_cap) {
            std::fprintf(stderr, "x10-search-cap %u nedges=%u cap=%u\n", attempt.job.nonce, search_nedges,
                         search_cap);
            std::fflush(stderr);
            attempt.fault = X10_TAIL_CAPACITY;
            attempt.timing.search.end = Clock::now();
            attempt.edges = nullptr;
            attempt.search_graph = nullptr;
            return;
        }
#if X10_ALIAS_TRIM
        if (attempt.finisher) {
            alias_finish(*attempt.finisher, search_edges, search_nedges, attempt);
            attempt.timing.search.end = Clock::now();
            attempt.edges = nullptr;
            attempt.search_graph = nullptr;
            return;
        }
#endif
        attempt.cycles = x10_find_cycle_candidates(*attempt.search_graph, search_edges, search_nedges,
                                                   [stop] { return stop.stop_requested(); });
        attempt.timing.search.end = Clock::now();
        attempt.fault = attempt.cycles.fault;
        attempt.edges = nullptr;
        attempt.search_graph = nullptr;
    }

    void recover(Attempt& attempt) {
#ifdef TST_SESSION_SHIP
        if (attempt.stale || !pool_current(attempt.job)) {
            attempt.stale = true;
            return;
        }
#endif
#if X10_ALIAS_TRIM
        if (!attempt.cycles.count && !attempt.alias_cycles.count)
            return;
#else
        if (!attempt.cycles.count)
            return;
#endif
        check_cuda(cudaSetDevice(0));
        attempt.timing.recovery.begin = Clock::now();
        const auto start = Clock::now();
        recover_fast(fast_solver(), attempt);
        attempt.recovery_seconds = seconds_since(start);
        attempt.timing.recovery.end = Clock::now();
    }

    void retry(Attempt& attempt, std::stop_token stop) {
#ifdef TST_SESSION_SHIP
        if (hooks_.publish) {
            if (attempt.stale || !pool_current(attempt.job)) {
                attempt.stale = true;
                return;
            }
            if (!recovery_budget_.consume())
                throw tst::stratum::ProductiveFault("solver recovery exhausted: eight consecutive graph faults");
        } else
#endif
        {
            // Frozen offline qualification output remains machine-readable.
            std::printf("retry %u %u\n", attempt.job.nonce, attempt.fault);
            std::fflush(stdout);
        }
#ifdef TST_SESSION_SHIP
        if (hooks_.recovery) hooks_.recovery(attempt.fault, false);
#endif
        const auto start = Clock::now();
        check_cuda(cudaDeviceSynchronize());
        fast_.reset();
        check_cuda(cudaGetLastError());
        run_fallback(reference_, attempt, stop);
        attempt.fallback_seconds = seconds_since(start);
#ifdef TST_SESSION_SHIP
        if (hooks_.recovery) hooks_.recovery(attempt.fault, true);
#endif
        ++fallbacks_;
    }

#ifdef TST_SESSION_SHIP
    void publish_ready(Attempt& attempt) {
        if (!hooks_.publish || attempt.pool_published)
            return;
        if (attempt.stale || !pool_current(attempt.job)) {
            attempt.stale = true;
            note_dropped(attempt);
            return;
        }
        tst::solver::Result result;
        auto& stats = result.statistics;
        stats.graphs_completed = 1;
        stats.resources_reused = pool_started_.exchange(true) && !attempt.fault;
        stats.initialization_seconds = pool_startup_seconds_.exchange(0.0);
        stats.trimming_seconds = attempt.timing.trim.seconds();
        stats.cpu_recovery_seconds = attempt.timing.search.seconds();
        stats.recovery_seconds = attempt.timing.recovery.seconds();
        stats.synchronization_seconds = attempt.timing.wait_seconds;
        stats.elapsed_seconds = seconds_since(attempt.start);
        for (const auto& proof : attempt.proofs)
            result.candidates.push_back({attempt.job.identity, attempt.job.nonce, proof});
        hooks_.publish(attempt.job, result);
        attempt.pool_published = true;
    }
#endif

    void publish(Attempt& attempt) {
#ifdef TST_SESSION_SHIP
        if (hooks_.publish) {
            // The ordered caller alone owns the consecutive-recovery budget.
            if (!attempt.fault && !attempt.stale && (attempt.pool_published || pool_current(attempt.job)))
                recovery_budget_.fast_completion();
            return publish_ready(attempt);
        }
#endif
        const auto nonce = attempt.job.nonce;
        if (nonce != first_ + completed_ || attempt.job.identity != tst::solver::Identity{0, completed_})
            throw std::logic_error("X10 graph completion out of order");

        for (const auto& proof : attempt.proofs) {
            std::printf("proof %u", nonce);
            for (auto edge : proof)
                std::printf(" %u", edge);
            std::printf("\n");
            ++proofs_;
        }
        std::printf("graph %u %u %u %zu %.6f %.6f %.6f %.6f %.6f\n",
                    nonce, attempt.fault, attempt.survivors, attempt.proofs.size(), attempt.timing.trim.seconds(),
                    attempt.timing.search.seconds(), attempt.recovery_seconds, attempt.fallback_seconds,
                    seconds_since(attempt.start));
#if X10_K_HANDOFF
        // handoff NONCE CUT K50 COPY_WAIT_MS COMPLETE_MS CORE_MS RENAME_MS PEEL_MS
        //         COMPACT_MS ENGINE_MS GPU_TRIM0 GPU_TRIM1 GPU_D2D1 GPU_D2H0 GPU_D2H1
        std::printf("handoff %u %u %u %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f\n",
                    nonce, attempt.cut_edges, attempt.k_ok ? attempt.k_stats.survivors : 0u,
                    attempt.copy_wait_seconds * 1e3, attempt.k_stage.seconds() * 1e3,
                    attempt.k_stats.core_ms, attempt.k_stats.rename_ms, attempt.k_stats.peel_ms,
                    attempt.k_stats.compact_ms, attempt.k_stats.wall_ms, attempt.k_gpu_ms[0],
                    attempt.k_gpu_ms[1], attempt.k_gpu_ms[2], attempt.k_gpu_ms[3], attempt.k_gpu_ms[4]);
#endif
#if X10_ALIAS_TRIM
        // alias NONCE ROUNDS FINAL_ROUND PASS_OWNERS CORE (fault/fallback graphs print zeros)
        std::printf("alias %u %u %u %u %u\n", nonce, attempt.alias_rounds, attempt.alias_final_round,
                    attempt.alias_pass_owners, attempt.alias_core);
#endif
        if (options_.async) {
            std::printf("tail %u %.6f %.6f\n", nonce, attempt.timing.next_trim_overlap_seconds,
                        attempt.timing.wait_seconds);
        }
        if (std::getenv("X10_RECOVERY_TRACE"))
            std::printf("rec %u %.6f %.6f\n", nonce, attempt.recovery_seconds,
                        attempt.timing.recovery_overlap_seconds);
        if (std::getenv("X10_RECOVERY_TRACE"))
            std::printf("copy %u %.6f\n", nonce, attempt.copy_wait_seconds);
        std::fflush(stdout);
        last_completion_ = Clock::now();
        if (++completed_ == 1) {
            first_completion_ = last_completion_;
            if (startup_trace())
                std::printf("startup first_complete %.6f (trim %.6f search %.6f)\n",
                            seconds_since(run_start_), attempt.timing.trim.seconds(),
                            attempt.timing.search.seconds());
        }
    }

    unsigned completed() const { return completed_; }
    unsigned proofs() const { return proofs_; }
    unsigned fallbacks() const { return fallbacks_; }

    void summary(Clock::time_point start) const {
        const double seconds = seconds_since(start);
        const double steady = std::chrono::duration<double>(last_completion_ - first_completion_).count();
        if (completed_ > 1 && steady > 0)
            std::printf("steady %u %.6f %.3f graphs/s\n", completed_ - 1, steady, (completed_ - 1) / steady);
        std::printf("%u graphs, %u proofs, %u fallbacks, %.6f seconds, %.3f graphs/s\n",
                    completed_, proofs_, fallbacks_, seconds, completed_ / seconds);
    }

    void close() {
        check_cuda(cudaDeviceSynchronize());
        fast_.reset();
        for (auto& survivors : extra_survivors_)
            survivors.reset();
        for (auto& g : extra_graphs_)
            g.reset();
#if X10_ALIAS_TRIM
        for (auto& f : finishers_)
            f.reset();
#endif
#if X10_K_HANDOFF
        for (auto& lane : klanes_)
            lane.reset();
        for (auto& buffer : k50_)
            buffer.reset();
#endif
    }

private:
    SolverCtx& fast_solver() {
        if (!fast_)
            fast_ = open_fast_solver(options_.profile);
        return *fast_;
    }

    u32 first_;
    RunOptions options_;
    Clock::time_point run_start_;
    FastSolver fast_;
    std::array<std::optional<X10HostSurvivors>, 3> extra_survivors_;
    std::array<std::unique_ptr<graph<word_t>>, 2> extra_graphs_;
#if X10_ALIAS_TRIM
    std::array<std::unique_ptr<s1::Finisher>, 3> finishers_;
#endif
    tst::cuda::CudaSolver reference_{fallback_options()};
    unsigned completed_ = 0;
    unsigned proofs_ = 0;
    unsigned fallbacks_ = 0;
#ifdef TST_SESSION_SHIP
    tst::stratum::ConsecutiveRecoveryBudget recovery_budget_;
#endif
    Clock::time_point first_completion_{}, last_completion_{};
    // Edge-cap guard limit; X10_SEARCH_CAP (test hook) lowers it below MAXEDGES.
    u32 search_cap_ = MAXEDGES;
    std::optional<unsigned> limited_search_graphs_;

    // Largest edge list the cycle finder's graph can take without writing past
    // its links (2*MAXEDGES), adjacency (2*MAXNODES) or compressor table.
    static u32 graph_cap(const graph<word_t>& g) {
        u32 cap = std::min<u32>(static_cast<u32>(g.MAXEDGES), static_cast<u32>(g.MAXNODES));
        if (g.compressu)
            cap = std::min<u32>(cap, static_cast<u32>(g.compressu->SIZE));
        if (g.compressv)
            cap = std::min<u32>(cap, static_cast<u32>(g.compressv->SIZE));
        return cap;
    }
#if X10_K_HANDOFF
    // One Keystone completion context and one K50 output buffer per relay lane.
    std::array<std::unique_ptr<keystone::Lane>, 3> klanes_;
    std::array<std::unique_ptr<uint2[]>, 3> k50_;
    std::string host_cpus_;

    // Environment (all optional):
    //   X10_HANDOFF_PINS     per-lane Keystone pin modes, ';'-separated
    //                        (E2f: "cpus:0-7;cpus:8-15;cpus:16-23"); default unpinned
    //   X10_HANDOFF_THREADS  engine threads per lane (default 8)
    //   X10_HANDOFF_RESERVE  edges pre-sized per lane before the first graph (4500000)
    //   X10_HOST_CPUS        CPU list for the GPU thread and the lane search ("24-30")
    //   X10_K_SEARCH_CAP     test hook: lowers the edge-cap guard below MAXEDGES
    //                        (same as X10_SEARCH_CAP; kept for the K' harness)
    void k_init_lanes() {
        const auto setup_start = Clock::now();
        const unsigned K = fast_solver().trimmer.tp.ntrims;
        if (K != TARI_C29_DEFAULT_NTRIMS)
            throw std::runtime_error("K' hand-off: trimmer ntrims differs from the K20 build");
        std::vector<std::string> pins;
        if (const char* spec = std::getenv("X10_HANDOFF_PINS")) {
            const std::string all(spec);
            std::size_t pos = 0;
            for (;;) {
                const std::size_t end = all.find(';', pos);
                pins.push_back(all.substr(pos, end == std::string::npos ? std::string::npos : end - pos));
                if (end == std::string::npos)
                    break;
                pos = end + 1;
            }
        }
        int threads = 8;
        if (const char* t = std::getenv("X10_HANDOFF_THREADS"))
            threads = std::max(1, std::atoi(t));
        u32 reserve = 4500000;
        if (const char* r = std::getenv("X10_HANDOFF_RESERVE"))
            reserve = static_cast<u32>(std::strtoul(r, nullptr, 10));
        reserve = std::min<u32>(reserve, MAXEDGES);
        if (const char* h = std::getenv("X10_HOST_CPUS"))
            host_cpus_ = h;
        if (const char* c = std::getenv("X10_K_SEARCH_CAP"))
            search_cap_ = static_cast<u32>(std::strtoul(c, nullptr, 10));
        if (!host_cpus_.empty() && !keystone::pin_current_thread(host_cpus_.c_str()))
            throw std::runtime_error("K' hand-off: cannot pin the GPU thread to X10_HOST_CPUS");
        for (unsigned lane = 0; lane < options_.workers; ++lane) {
            const std::string pin = lane < pins.size() ? pins[lane] : std::string("none");
            klanes_[lane] = std::make_unique<keystone::Lane>(pin.c_str(), threads, K, X10_K_T);
            if (reserve)
                klanes_[lane]->reserve(reserve);
            k50_[lane] = std::make_unique<uint2[]>(MAXEDGES);
            std::printf("k-handoff lane=%u K=%u T=%u threads=%d pin=%s reserve=%u\n", lane, K, X10_K_T,
                        threads, pin.c_str(), reserve);
        }
        std::printf("k-handoff host_cpus=%s search_cap=%u graph_cap=%u ticks_per_ms=%.1f setup_s=%.6f\n",
                    host_cpus_.empty() ? "none" : host_cpus_.c_str(), search_cap_,
                    graph_cap(fast_solver().cg), keystone::ticks_per_ms(), seconds_since(setup_start));
        std::fflush(stdout);
    }

    void k_pin_host() const {
        if (!host_cpus_.empty())
            keystone::pin_current_thread(host_cpus_.c_str());
    }

    static float k_elapsed(cudaEvent_t ref, cudaEvent_t event) {
        float ms = -1.0f;
        if (!ref || !event || cudaEventElapsedTime(&ms, ref, event) != cudaSuccess) {
            cudaGetLastError();
            ms = -1.0f;
        }
        return ms;
    }

    // Lane thread, after the copy wait: the D2H is complete, and so are the D2D
    // and the trim before it, so this slot's GPU timeline is readable. Completes
    // the K20 cut to the exact K50 result and points the search at it. A failed
    // completion faults the graph (fail loudly; the relay drains and retries V2).
    bool k_complete(Attempt& attempt) {
        const edgetrimmer::KHandoffEvents& ev = attempt.k_ev;
        attempt.k_gpu_ms[0] = k_elapsed(ev.ref, ev.trim_begin);
        attempt.k_gpu_ms[1] = k_elapsed(ev.ref, ev.trim_end);
        attempt.k_gpu_ms[2] = k_elapsed(ev.ref, ev.d2d_end);
        attempt.k_gpu_ms[3] = k_elapsed(ev.ref, ev.d2h_begin);
        attempt.k_gpu_ms[4] = k_elapsed(ev.ref, ev.d2h_end);
        const bool digest = std::getenv("X10_SURVIVOR_DIGEST") != nullptr;
        if (digest) {
            u64 s1 = 0, s2 = 0;
            rp044_survivor_digest(attempt.edges, attempt.survivors, s1, s2);
            std::printf("k20-digest %u %u %016llx %016llx\n", attempt.job.nonce, attempt.survivors,
                        static_cast<unsigned long long>(s1), static_cast<unsigned long long>(s2));
            std::fflush(stdout);
        }
        char err[256] = {0};
        u32 k50 = 0;
        attempt.k_stage.begin = Clock::now();
        attempt.k_ok = attempt.klane->complete(reinterpret_cast<const uint32_t*>(attempt.edges),
                                               attempt.survivors, reinterpret_cast<uint32_t*>(attempt.k50),
                                               MAXEDGES, &k50, &attempt.k_stats, err, sizeof(err));
        attempt.k_stage.end = Clock::now();
        k_pin_host();
        if (!attempt.k_ok) {
            attempt.fault = attempt.k_stats.capacity_fault ? X10_TAIL_CAPACITY : X10_INVALID_TAIL;
            std::fprintf(stderr, "k-handoff-fault %u %u cut=%u %s\n", attempt.job.nonce, attempt.fault,
                         attempt.survivors, err);
            std::fflush(stderr);
            attempt.edges = nullptr;
            attempt.search_graph = nullptr;
            return false;
        }
        attempt.survivors = k50;
        attempt.edges = attempt.k50;
        if (digest) {
            u64 s1 = 0, s2 = 0;
            rp044_survivor_digest(attempt.edges, attempt.survivors, s1, s2);
            std::printf("survivor-digest %u %u %016llx %016llx\n", attempt.job.nonce, attempt.survivors,
                        static_cast<unsigned long long>(s1), static_cast<unsigned long long>(s2));
            std::fflush(stdout);
        }
        if (std::getenv("X10_PADDING_TRACE")) {
            u32 real = 0, pad = 0, first_pad = UINT32_MAX;
            u64 s1 = 0, s2 = 0;
            rp046_survivor_trace(attempt.edges, attempt.survivors, real, pad, first_pad, s1, s2);
            std::printf("survivor-trace %u all=%u real=%u pad=%u first_pad=%u "
                        "real_s1=%016llx real_s2=%016llx\n",
                        attempt.job.nonce, attempt.survivors, real, pad, first_pad,
                        static_cast<unsigned long long>(s1), static_cast<unsigned long long>(s2));
            std::fflush(stdout);
        }
        return true;
    }
#endif
#ifdef TST_SESSION_SHIP
    tst::stratum::PoolHooks hooks_{};
    std::atomic<double> pool_startup_seconds_ = 0;
    std::atomic<bool> pool_started_ = false;
#endif
};

int run(u32 first, u32 count, RunOptions options) {
    if (count == 0 || count > 128 || UINT32_MAX - first < count - 1)
        throw std::invalid_argument("expected 1 to 128 graph attempts within the uint32 nonce range");

    const auto start = Clock::now();
    std::stop_source stop;
    std::jthread deadline([&](std::stop_token timer_stop) {
        std::mutex mutex;
        std::condition_variable_any condition;
        std::unique_lock lock(mutex);
        condition.wait_until(lock, timer_stop, start + std::chrono::milliseconds(options.timeout_ms),
                             [] { return false; });
        if (!timer_stop.stop_requested())
            stop.request_stop();
    });

    check_cuda(cudaSetDevice(0));
#if X10_MEM8
    apply_vram_ballast();
    options.mem_mode = select_mem_mode(options.mem_mode);
#endif
    if (startup_trace())
        std::printf("startup device %.6f\n", seconds_since(start));
    cudaDeviceProp device{};
    check_cuda(cudaGetDeviceProperties(&device, 0));
    if (startup_trace())
        std::printf("startup props %.6f\n", seconds_since(start));
#ifdef TST_SESSION_SHIP
    if (device.major < 8 || (device.major == 8 && device.minor < 6))
        throw std::runtime_error("the SCH1-64K ship build requires CUDA compute capability 8.6 or newer");
#else
    if (device.major != 8 || device.minor != 6)
        throw std::runtime_error("this research build requires an SM 8.6 GPU");
#endif

    x10::check_cancelled(stop.get_token());
    Batch batch(first, options, start);
    if (startup_trace())
        std::printf("startup batch %.6f\n", seconds_since(start));
    x10::RelayOptions relay;
    relay.async = options.async;
    relay.workers = options.workers;
    const auto relay_stats = x10::run_tails(batch, count, relay, stop.get_token());
    batch.close();
    std::printf("relay workers=%u max_in_flight=%u max_active=%u waits=%llu stalls=%llu "
                "recovery_waits=%llu wait_s=%.6f max_wait_s=%.6f "
                "busy=%.6f,%.6f,%.6f search=%.6f,%.6f,%.6f rec_wait=%.6f,%.6f,%.6f\n",
                relay_stats.workers, relay_stats.max_in_flight, relay_stats.max_active,
                static_cast<unsigned long long>(relay_stats.waits),
                static_cast<unsigned long long>(relay_stats.stalls),
                static_cast<unsigned long long>(relay_stats.recovery_waits),
                relay_stats.wait_seconds, relay_stats.max_wait_seconds,
                relay_stats.worker_busy_seconds[0], relay_stats.worker_busy_seconds[1],
                relay_stats.worker_busy_seconds[2],
                relay_stats.worker_search_seconds[0], relay_stats.worker_search_seconds[1],
                relay_stats.worker_search_seconds[2],
                relay_stats.worker_recovery_wait_seconds[0], relay_stats.worker_recovery_wait_seconds[1],
                relay_stats.worker_recovery_wait_seconds[2]);
    std::fflush(stdout);
    check_cuda(cudaGetLastError());
    deadline.request_stop();
    deadline.join();
    batch.summary(start);
    return 0;
}
}

#ifdef TST_SESSION_SHIP
int tst_pool_main(int argc, char** argv);

#if X10_MEM8
tst::stratum::PoolPipeline ship_pool_pipeline(unsigned cpu_workers, std::string_view mem_mode,
                                            std::function<void(tst::console::Device)> display, bool human) {
#else
tst::stratum::PoolPipeline ship_pool_pipeline(unsigned cpu_workers, std::function<void(tst::console::Device)> display, bool human) {
#endif
    if (cpu_workers < 1 || cpu_workers > 3)
        throw std::invalid_argument("cpu workers must be 1, 2 or 3");
#if X10_MEM8
    const std::string mem_mode_copy(mem_mode);
    return [cpu_workers, mem_mode = std::move(mem_mode_copy), human,
            display = std::move(display)](const tst::stratum::PoolHooks& hooks,
                                           std::optional<unsigned> count,
                                           std::stop_token stop) {
#else
    return [cpu_workers, human, display = std::move(display)](const tst::stratum::PoolHooks& hooks, std::optional<unsigned> count, std::stop_token stop) {
#endif
        const auto start = Clock::now();
        check_cuda(cudaSetDevice(0));
#if X10_MEM8
        apply_vram_ballast();
        const auto layout = select_mem_mode(mem_mode, !human);
#else
        constexpr std::string_view layout = "12g";
#endif
        cudaDeviceProp device{};
        check_cuda(cudaGetDeviceProperties(&device, 0));
        if (device.major < 8 || (device.major == 8 && device.minor < 6))
            throw std::runtime_error("the SCH1-64K ship build requires CUDA compute capability 8.6 or newer");
        RunOptions options;
        options.workers = cpu_workers;
        options.human_output = human;
        if (display) {
            char pci[32]{};
            if (cudaDeviceGetPCIBusId(pci, sizeof(pci), 0) != cudaSuccess) pci[0] = 0;
            display({device.name, "sm_" + std::to_string(device.major) + std::to_string(device.minor),
                pci, layout == "8g" ? "8G" : "12G"});
        }
        if (!human) {
            std::printf("cpu_workers=%u (default 3; --workers alias)\n", options.workers);
        }
        Batch batch(0, options, start);
        batch.set_pool(hooks, seconds_since(start));
        try {
            x10::RelayOptions relay{options.workers, options.async};
            x10::run_tails(batch, count, relay, stop);
        } catch (const std::runtime_error& error) {
            if (!stop.stop_requested() || std::string_view(error.what()) != "X10 graph run cancelled")
                throw;
        }
        batch.close();
    };
}
#endif

#ifdef TST_SESSION_SHIP
namespace {
std::array<std::string_view, 7> fixture_fields(std::string_view text) {
    std::array<std::string_view, 7> fields{};
    std::size_t start = 0;
    for (unsigned i = 0; i < fields.size(); ++i) {
        const auto end = text.find('\n', start);
        if (end == std::string_view::npos) return {};
        fields[i] = text.substr(start, end - start);
        start = end + 1;
    }
    return fields;
}
}
int tst_selftest_main(int argc, char** argv) {
    bool json = false;
#if X10_MEM8
    std::string mem_mode = "auto";
#endif
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--selftest") continue;
        if (arg == "--json") { json = true; continue; }
#if X10_MEM8
        if (arg == "--mem-mode" && i + 1 < argc) {
            mem_mode = argv[++i];
            continue;
        }
        std::fprintf(stderr, "usage: tst-session --selftest [--json] [--mem-mode auto|12g|8g]\n");
#else
        std::fprintf(stderr, "usage: tst-session --selftest [--json]\n");
#endif
        return 4;
    }
    unsigned fixture_ok = 0, mutations_ok = 0;
    for (const auto text : tst::selftest::fixture_texts) {
        const auto fields = fixture_fields(text);
        if (fields[0].empty()) return 1;
        try {
            const auto bytes = tst::c29s::parse_hex(std::string(fields[0]));
            const auto nonce = tst::c29s::parse_u32(std::string(fields[1]));
            const auto proof_values = tst::c29s::parse_proof(std::string(fields[2]));
            const auto difficulty = tst::c29s::parse_difficulty(std::string(fields[3]));
            if (proof_values.size() != PROOFSIZE) return 1;
            Proof proof{};
            std::copy(proof_values.begin(), proof_values.end(), proof.begin());
            const auto result = tst::c29s::verify(bytes, nonce, proof, difficulty);
            if (!result || tst::c29s::hex(tst::c29s::node_hash(result.cycle_digest)) != fields[4])
                return 1;
            ++fixture_ok;
            if (!tst::c29s::verify(bytes, nonce ^ 1u, proof, difficulty)) ++mutations_ok;
            auto mutated = proof;
            mutated[0] ^= 1u;
            if (!tst::c29s::verify(bytes, nonce, mutated, difficulty)) ++mutations_ok;
        } catch (const std::exception& error) {
            std::fprintf(stderr, "fixture error: %s\n", error.what());
            return 1;
        }
    }
    cudaDeviceProp device{};
    cudaError_t status = cudaSetDevice(0);
    if (status != cudaSuccess) {
        std::printf("TST-SELFTEST v1 result=FAIL fixtures=%u/3 mutations=%u/6 reason=\"%s\"\n",
                    fixture_ok, mutations_ok, cudaGetErrorString(status));
        return 4;
    }
#if X10_MEM8
    try { apply_vram_ballast(); } catch (const std::exception& error) {
        std::printf("TST-SELFTEST v1 result=FAIL fixtures=%u/3 mutations=%u/6 reason=\"%s\"\n",
                    fixture_ok, mutations_ok, error.what());
        return 4;
    }
#endif
    status = cudaGetDeviceProperties(&device, 0);
    if (status != cudaSuccess) {
        std::printf("TST-SELFTEST v1 result=FAIL fixtures=%u/3 mutations=%u/6 reason=\"%s\"\n",
                    fixture_ok, mutations_ok, cudaGetErrorString(status));
        return 4;
    }
    std::size_t free_bytes = 0, total_bytes = 0;
    status = cudaMemGetInfo(&free_bytes, &total_bytes);
    if (status != cudaSuccess) {
        std::printf("TST-SELFTEST v1 result=FAIL fixtures=%u/3 mutations=%u/6 reason=\"%s\"\n",
                    fixture_ok, mutations_ok, cudaGetErrorString(status));
        return 4;
    }
    constexpr std::size_t reserve = 512ull << 20;
    const auto usable = std::min(free_bytes, total_bytes > reserve ? total_bytes - reserve : 0);
    const auto mib = [](std::size_t bytes) { return static_cast<unsigned long long>(bytes >> 20); };
#if X10_MEM8
    std::string_view selected;
    try { selected = select_mem_mode(mem_mode); } catch (const std::exception& error) {
        std::printf("TST-SELFTEST v1 result=REFUSED gpu=\"%s\" cc=%d.%d vram_mib=%llu free_mib=%llu "
                    "mode=refused fixtures=%u/3 mutations=%u/6 reason=\"%s\"\n",
                    device.name, device.major, device.minor, mib(total_bytes), mib(free_bytes),
                    fixture_ok, mutations_ok, error.what());
        return 2;
    }
    const char* mode = selected == "12g" ? "12G" : "8G";
    const bool refused = false;
#else
    const char* mode = "refused";
    if (usable >= 9216ull * (1ull << 20)) mode = "12G";
    else if (usable >= 7168ull * (1ull << 20)) mode = "8G";
    const bool refused = std::string_view(mode) != "12G";
#endif
    int driver = 0, runtime = 0;
    cudaDriverGetVersion(&driver);
    cudaRuntimeGetVersion(&runtime);
    if (refused) {
        std::printf("TST-SELFTEST v1 result=REFUSED gpu=\"%s\" cc=%d.%d driver=%d vram_mib=%llu free_mib=%llu mode=%s "
                    "fixtures=%u/3 mutations=%u/6 reason=\"12 GB mode required in this release\"\n",
                    device.name, device.major, device.minor, driver, mib(total_bytes), mib(free_bytes), mode,
                    fixture_ok, mutations_ok);
        return 2;
    }
    const auto start = Clock::now();
    std::stop_source stop;
    std::jthread timer([&](std::stop_token token) {
        for (int i = 0; i < 300 && !token.stop_requested(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (!token.stop_requested()) stop.request_stop();
    });
    unsigned graphs = 0, proofs = 0, fallbacks = 0, faults = 0;
    bool timeout = false;
    try {
        check_cuda(cudaSetDevice(0));
        RunOptions options;
        options.async = true;
        options.workers = X10_DEFAULT_WORKERS;
        options.timeout_ms = 30000;
        Batch batch(0, options, start);
        x10::RelayOptions relay{options.workers, options.async};
        const auto stats = x10::run_tails(batch, 4, relay, stop.get_token());
        batch.close();
        graphs = batch.completed();
        proofs = batch.proofs();
        fallbacks = batch.fallbacks();
        faults = static_cast<unsigned>(stats.faults);
        timeout = stop.stop_requested();
    } catch (const std::exception& error) {
        timer.request_stop();
        std::printf("TST-SELFTEST v1 result=FAIL gpu=\"%s\" cc=%d.%d fixtures=%u/3 mutations=%u/6 reason=\"%s\"\n",
                    device.name, device.major, device.minor, fixture_ok, mutations_ok, error.what());
        return 4;
    }
    timer.request_stop();
    timer.join();
    const double seconds = seconds_since(start);
    const bool pass = fixture_ok == 3 && mutations_ok == 6 && graphs == 4 && faults == 0 && !timeout;
    const char* result = timeout ? "FAIL" : pass ? "PASS" : "FAIL";
    if (json)
        std::printf("{\"selftest\":\"v1\",\"result\":\"%s\",\"gpu\":\"%s\",\"cc\":\"%d.%d\",\"driver\":%d,"
                    "\"runtime\":%d,\"vram_mib\":%llu,\"free_mib\":%llu,\"mode\":\"%s\",\"fixtures\":%u,"
                    "\"mutations\":%u,\"graphs\":%u,\"proofs\":%u,\"fallbacks\":%u,\"faults\":%u,\"seconds\":%.6f}\n",
                    result, device.name, device.major, device.minor, driver, runtime, mib(total_bytes), mib(free_bytes),
                    mode, fixture_ok, mutations_ok, graphs, proofs, fallbacks, faults, seconds);
    std::printf("TST-SELFTEST v1 result=%s gpu=\"%s\" cc=%d.%d driver=%d vram_mib=%llu free_mib=%llu mode=%s "
                "fixtures=%u/3 mutations=%u/6 graphs=%u/4 proofs=%u fallbacks=%u faults=%u seconds=%.3f "
                "note=\"algorithm self-test; not mainnet validation\"\n",
                result, device.name, device.major, device.minor, driver, mib(total_bytes), mib(free_bytes), mode,
                fixture_ok, mutations_ok, graphs, proofs, fallbacks, faults, seconds);
    return timeout ? 3 : pass ? 0 : 1;
}
#endif

int main(int argc, char** argv) {
#ifdef TST_SESSION_SHIP
    bool constellation_worker = false;
    for (int i = 1; i < argc; ++i)
        if (std::string_view(argv[i]) == "--constellation-worker") constellation_worker = true;
    if (constellation_worker ||
        (argc > 1 && (std::string_view(argv[1]) == "--run" || std::string_view(argv[1]) == "--pool" ||
                      std::string_view(argv[1]) == "--selftest")))
        return tst_pool_main(argc, argv);
#endif
    if (argc < 3) {
#if X10_MEM8
        std::fprintf(stderr, "usage: tst_x10_swap FIRST_NONCE GRAPH_COUNT [--serial] [--cpu-workers 1|2|3 (default 3)] [--workers N (deprecated alias)] [--profile-buckets] [--timeout-ms MS] [--mem-mode auto|12g|8g]\n");
#else
        std::fprintf(stderr, "usage: tst_x10_swap FIRST_NONCE GRAPH_COUNT [--serial] [--cpu-workers 1|2|3 (default 3)] [--workers N (deprecated alias)] [--profile-buckets] [--timeout-ms MS]\n");
#endif
        return 2;
    }
    try {
        RunOptions options;
        bool workers_given = false;
        for (int i = 3; i < argc; ++i) {
            const std::string_view flag = argv[i];
            if (flag == "--serial") {
                options.async = false;
            } else if ((flag == "--cpu-workers" || flag == "--workers") && i + 1 < argc) {
                options.workers = tst::c29s::parse_u32(argv[++i]);
                if (options.workers < 1 || options.workers > 3)
                    throw std::invalid_argument("cpu workers must be 1, 2 or 3");
                workers_given = true;
#if X10_MEM8
            } else if (flag == "--mem-mode" && i + 1 < argc) {
                options.mem_mode = argv[++i];
                if (options.mem_mode != "auto" && options.mem_mode != "12g" && options.mem_mode != "8g")
                    throw std::invalid_argument("--mem-mode must be auto, 12g or 8g");
#endif
            } else if (flag == "--profile-buckets") {
                options.profile = true;
            } else if (flag == "--timeout-ms" && i + 1 < argc) {
                options.timeout_ms = tst::c29s::parse_u32(argv[++i]);
                if (options.timeout_ms == 0 || options.timeout_ms > 600000)
                    throw std::invalid_argument("timeout must be 1 to 600000 ms");
            } else {
                throw std::invalid_argument("invalid X10 option");
            }
        }
        if (!options.async && !workers_given)
            options.workers = 1;  // --serial keeps its old meaning: one worker, serial path
        return run(tst::c29s::parse_u32(argv[1]), tst::c29s::parse_u32(argv[2]), options);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "X10 graph run failed: %s\n", error.what());
        return 1;
    }
}
