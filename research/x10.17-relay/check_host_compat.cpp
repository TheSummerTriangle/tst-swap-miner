// SPDX-License-Identifier: GPL-3.0-or-later
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <latch>
#include <stdexcept>
#include <vector>

#include "tail_pipeline.hpp"

using u32 = std::uint32_t;
using word_t = u32;
#define EDGEBITS 29
#define PROOFSIZE 32
#define GRAPH_UNION_SKIP 1
#define SQUASH_OUTPUT 1
#ifdef _MSC_VER
#define __builtin_prefetch(...) ((void)0)
#endif
#include "graph.hpp"

struct uint2 { u32 x, y; };
constexpr u32 EDGEMASK = (1u << EDGEBITS) - 1;
constexpr u32 MAXSOLS = 4;
#include "x10_cycle_search.hpp"

namespace {
void expect(bool valid, const char* message) {
    if (!valid)
        throw std::runtime_error(message);
}

void check_compressor() {
    compressor<word_t> nodes(29, 9);
    nodes.reset();
    for (u32 slot = 0; slot < 8; ++slot)
        nodes.compress((slot << 9) | 1);
    // These endpoints used to compare equal once zero's probe crossed slot 8.
    const auto far = nodes.compress(4096);
    const auto zero = nodes.compress(0);
    expect(far != zero && nodes.compress(0) == zero && nodes.compress(4096) == far,
           "compressor aliased distinct endpoint keys");
    nodes.reset_sparse();
    expect(nodes.compress(0) == 0 && nodes.compress(4096) == 1, "sparse reset retained stale keys");

    compressor<word_t> small(5, 3);
    small.reset();
    for (u32 u = 0; u < 4; ++u)
        expect(small.compress(u) == u, "unexpected compressor capacity failure");
    expect(small.compress(4) == UINT32_MAX && small.overflows == 1,
           "compressor overflow returned an existing vertex");

    nodes.reset();
    for (u32 u = 0; u < 256; ++u)
        expect(nodes.compress(u) == u, "unexpected probe budget failure");
    expect(nodes.compress(256) == UINT32_MAX && nodes.nnodes == 256,
           "compressor exceeded its probe bound");
}

void check_parallel_cycle() {
    graph<word_t> ring(64, 64, 4, 23);
    ring.reset();
    for (u32 u = 0; u < PROOFSIZE / 2; ++u) {
        ring.add_compress_edge(u, u);
        ring.add_compress_edge((u + 1) % (PROOFSIZE / 2), u);
    }
    expect(ring.nsols == 1 && ring.sols[0][0] == 0, "zero endpoint pair lost from 32-cycle");
    ring.add_compress_edge(0, 0);
    expect(ring.nsols == 2 && ring.sols[1][0] == 1 && ring.sols[1][31] == 32,
           "parallel edge did not create a distinct proof ordinal");

    ring.steps_left = 0;
    ring.add_compress_edge(0, 0);
    expect(ring.search_limited, "bounded DFS failed to flag incomplete search");
}

void check_detached_cycles() {
    graph<word_t> ring(64, 64, MAXSOLS, 23);
    std::array<uint2, PROOFSIZE + 1> edges{};
    for (u32 u = 0; u < PROOFSIZE / 2; ++u) {
        edges[2 * u] = {u, u};
        edges[2 * u + 1] = {(u + 1) % (PROOFSIZE / 2), u};
    }
    auto keep_going = [] { return false; };
    const auto found = x10_find_cycle_candidates(ring, edges.data(), PROOFSIZE, keep_going);
    expect(found.count == 1 && !found.fault, "detached search lost the 32-cycle");
    edges[1] = {EDGEMASK, EDGEMASK};
    expect(found.edges[0][0].x == 0 && found.edges[0][0].y == 0 && found.edges[0][1].x == 1,
           "recovery endpoints changed when the survivor slot was reused");
    edges[1] = {1, 0};
    edges[PROOFSIZE] = {EDGEMASK + 1, 0};
    const auto invalid = x10_find_cycle_candidates(ring, edges.data(), edges.size(), keep_going);
    expect(!invalid.count && invalid.fault == X10_INVALID_TAIL, "invalid tail returned partial cycles");
    unsigned polls = 0;
    const auto cancelled = x10_find_cycle_candidates(ring, edges.data(), PROOFSIZE,
                                                     [&] { return ++polls == 2; });
    expect(!cancelled.count && !cancelled.fault && polls == 2, "cycle search ignored cancellation");
    expect(x10_find_cycle_candidates(ring, edges.data(), PROOFSIZE, keep_going).count == 1,
           "search after cancellation retained stale graph state");
}

struct TestBatch {
    struct Attempt {
        x10::TailTiming timing;
        unsigned index = 0;
        unsigned nonce = 0;
        unsigned key = 0;
        unsigned fault = 0;
        const unsigned* survivor = nullptr;
        unsigned cycle = 0;
    };

    static constexpr unsigned first = 72;
    static constexpr unsigned count = 6;
    std::array<unsigned, 4> buffers{};
    std::array<bool, count> searched{};
    std::vector<unsigned> completed;
    std::vector<unsigned> retried;
    std::latch first_search{1}, second_trim{1}, first_done{1};
    std::stop_source stop;
    unsigned latest = 0;
    bool overlap = false;
    bool cancel = false;
    bool fail_trim = false;
    bool fail_search = false;
    bool failed_retry = false;

    Attempt prepare(unsigned index, std::size_t slot) {
        const unsigned nonce = first + index;
        Attempt attempt{};
        attempt.index = index;
        attempt.nonce = nonce;
        attempt.key = nonce * 3;
        attempt.timing.trim.begin = x10::Clock::now();
        latest = index;
        buffers[slot] = nonce;
        attempt.survivor = &buffers[slot];
        if (index == 1 && overlap) {
            first_search.wait();
            if (cancel)
                stop.request_stop();
            second_trim.count_down();
            if (fail_trim)
                throw std::runtime_error("injected CUDA runtime failure");
            first_done.wait();
        }
        if (nonce == 75)
            attempt.fault = X10_SEEDA_BUCKET;
        attempt.timing.trim.end = x10::Clock::now();
        return attempt;
    }

    void search(Attempt& attempt, std::stop_token token) {
        attempt.timing.search.begin = x10::Clock::now();
        const bool first_async = attempt.index == 0 && overlap;
        if (first_async) {
            first_search.count_down();
            second_trim.wait();
        }
        const bool owns_survivor = *attempt.survivor == attempt.nonce;
        attempt.cycle = token.stop_requested() ? 0 : *attempt.survivor;
        if (attempt.index == 1)
            attempt.fault = X10_COMPRESSOR;
        searched[attempt.index] = true;
        attempt.timing.search.end = x10::Clock::now();
        if (first_async)
            first_done.count_down();
        expect(owns_survivor, "next trim overwrote a searching survivor slot");
        if (fail_search && attempt.index == 0)
            throw std::runtime_error("injected CPU failure");
    }

    void recover(Attempt& attempt) {
        expect(attempt.nonce == first + attempt.index && attempt.key == attempt.nonce * 3 &&
                   attempt.cycle == attempt.nonce,
               "candidate recovery lost graph identity");
        if (attempt.index == 4)
            attempt.fault = X10_RECOVERY_AMBIGUOUS;
    }

    void retry(Attempt& attempt, std::stop_token) {
        expect(latest == 3 || searched[latest], "fallback released the arena with a searching tail");
        expect(attempt.nonce == first + attempt.index && attempt.key == attempt.nonce * 3,
               "fallback received the wrong job");
        if (failed_retry)
            throw std::runtime_error("injected V2 failure");
        retried.push_back(attempt.nonce);
    }

    void publish(const Attempt& attempt) {
        expect(attempt.nonce == first + completed.size(), "tail ledger was reordered or skipped a graph");
        if (attempt.index == 0)
            expect((attempt.timing.next_trim_overlap_seconds > 0) == overlap, "overlap was not measured");
        completed.push_back(attempt.nonce);
    }
};

void check_pipeline() {
    TestBatch serial, async;
    async.overlap = true;
    x10::run_tails(serial, serial.count, false, {});
    x10::run_tails(async, async.count, true, {});
    expect(async.completed.size() == async.count && async.completed == serial.completed &&
               async.retried == serial.retried && async.retried == std::vector<unsigned>{73, 75, 76},
           "pipeline missed a capacity, CPU or recovery retry");

    auto check_abort = [](TestBatch& batch, const char* failure, std::size_t completed) {
        batch.overlap = true;
        try {
            x10::run_tails(batch, batch.count, true, batch.stop.get_token());
            throw std::logic_error("failed run emitted a completion summary");
        } catch (const std::runtime_error& error) {
            expect(std::strcmp(error.what(), failure) == 0, "in-flight failure was not propagated");
        }
        expect(batch.searched[0] && batch.completed.size() == completed && batch.retried.empty(),
               "failed run did not drain safely or published a failed graph");
    };

    TestBatch cancelled, failed_trim, failed_search, failed_retry;
    cancelled.cancel = true;
    check_abort(cancelled, "X10 graph run cancelled", 0);
    failed_trim.fail_trim = true;
    check_abort(failed_trim, "injected CUDA runtime failure", 0);
    failed_search.fail_search = true;
    check_abort(failed_search, "injected CPU failure", 0);
    failed_retry.failed_retry = true;
    check_abort(failed_retry, "injected V2 failure", 1);
}

void check_pipeline_dual() {
    TestBatch serial, dual;
    x10::run_tails(serial, serial.count, false, {});
    x10::run_tails(dual, dual.count, x10::RelayOptions{2, true}, {});
    expect(dual.completed.size() == dual.count && dual.completed == serial.completed &&
               dual.retried == serial.retried && dual.retried == std::vector<unsigned>{73, 75, 76},
           "dual-worker pipeline missed a capacity, CPU or recovery retry");
}
}

int main() {
    try {
        check_compressor();
        check_parallel_cycle();
        check_detached_cycles();
        check_pipeline();
        check_pipeline_dual();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
    std::puts("X10 compressor, cycle search and host pipeline checks passed");
}
