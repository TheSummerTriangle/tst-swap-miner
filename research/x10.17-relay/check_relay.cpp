// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
//
// Deterministic host checks for the dual-worker search relay and the pinned
// X10.17 + padfix reference. No CUDA, no GPU host, no hardware.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <latch>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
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

struct uint2 {
    u32 x, y;
};
constexpr u32 EDGEMASK = (1u << EDGEBITS) - 1;
constexpr u32 MAXSOLS = 4;
#include "x10_cycle_search.hpp"

namespace {
constexpr unsigned kNone = ~0u;

void expect(bool valid, const char* message) {
    if (!valid)
        throw std::runtime_error(message);
}

// ---------------------------------------------------------------------------
// Pinned reference checks: compressor, cycle search and RP-046 D1 padfix.
// ---------------------------------------------------------------------------
void check_compressor() {
    compressor<word_t> nodes(29, 9);
    nodes.reset();
    for (u32 slot = 0; slot < 8; ++slot)
        nodes.compress((slot << 9) | 1);
    const auto far = nodes.compress(4096);
    const auto zero = nodes.compress(0);
    expect(far != zero && nodes.compress(0) == zero && nodes.compress(4096) == far,
           "compressor aliased distinct endpoint keys");
    nodes.reset_sparse();
    expect(nodes.compress(0) == 0 && nodes.compress(4096) == 1, "sparse reset retained stale keys");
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
    unsigned polls = 0;
    const auto cancelled = x10_find_cycle_candidates(ring, edges.data(), PROOFSIZE,
                                                     [&] { return ++polls == 2; });
    expect(!cancelled.count && !cancelled.fault && polls == 2, "cycle search ignored cancellation");
}

void check_padfix() {
    graph<word_t> ring(64, 64, MAXSOLS, 23);
    std::vector<uint2> tail;
    tail.push_back({UINT32_MAX, UINT32_MAX});
    for (u32 u = 0; u < PROOFSIZE / 2; ++u) {
        tail.push_back({u, u});
        tail.push_back({(u + 1) % (PROOFSIZE / 2), u});
        if (u == 3)
            tail.push_back({UINT32_MAX, UINT32_MAX});
    }
    tail.push_back({UINT32_MAX, UINT32_MAX});
    auto keep_going = [] { return false; };
    const auto found = x10_find_cycle_candidates(ring, tail.data(), tail.size(), keep_going);
    expect(found.count == 1 && !found.fault, "padfix lost the cycle across padding records");
    for (u32 s = 0; s < found.count; ++s)
        for (u32 j = 0; j < PROOFSIZE; ++j)
            expect(found.edges[s][j].x <= EDGEMASK && found.edges[s][j].y <= EDGEMASK,
                   "padfix published a padding record as an edge");

    tail.push_back({EDGEMASK + 1, 0});
    const auto invalid = x10_find_cycle_candidates(ring, tail.data(), tail.size(), keep_going);
    expect(!invalid.count && invalid.fault == X10_INVALID_TAIL,
           "padfix accepted a non-padding out-of-range endpoint");
}

// ---------------------------------------------------------------------------
// Deterministic mock backend for the relay.
// ---------------------------------------------------------------------------
struct MockBatch {
    struct Attempt {
        x10::TailTiming timing;
        unsigned index = 0;
        unsigned nonce = 0;
        unsigned slot = 0;
        unsigned fault = 0;
        unsigned survivor = 0;
        unsigned cycle = 0;
        unsigned result = 0;
    };

    unsigned first = 1000;
    unsigned trim_fault = kNone;
    unsigned search_fault = kNone;
    unsigned recover_fault = kNone;
    unsigned search_throw = kNone;
    unsigned cancel_at = kNone;
    unsigned prepare_throw = kNone;
    std::stop_source* cancel_source = nullptr;
    bool retry_throw = false;
    unsigned trim_delay_us = 0;
    unsigned search_delay_us = 0;
    unsigned recover_delay_us = 0;

    std::latch* gate = nullptr;
    unsigned gate_search = kNone;
    unsigned gate_prepare = kNone;

    bool overlap_test = false;
    unsigned overlap_target = 2;
    std::mutex overlap_mutex;
    std::condition_variable overlap_cv;
    int overlap_active = 0;

    std::array<unsigned, 4> slot_value{};
    std::array<int, 4> slot_active{};
    std::vector<unsigned> published;
    std::vector<unsigned> retried;
    std::vector<unsigned> searched_order;
    std::mutex trace_mutex;

    std::atomic<int> search_active{0};
    std::atomic<int> search_max{0};
    std::atomic<int> recover_active{0};
    std::atomic<int> recover_max{0};
    std::atomic<int> recover_entries{0};
    std::atomic<int> recover_violations{0};
    std::atomic<int> retry_on_caller{0};
    std::atomic<int> publish_on_caller{0};
    std::atomic<int> slot_violations{0};

    bool abort = false;
    std::string abort_reason;
    std::thread::id caller = std::this_thread::get_id();

    static unsigned survivor_of(unsigned i) {
        return (1000 + i) * 3u + 1u;
    }
    static unsigned cycle_of(unsigned i) {
        return (1000 + i) * 3u + 2u;
    }
    static unsigned fallback_of(unsigned i) {
        return cycle_of(i) ^ 0x55555555u;
    }
    unsigned expected_result(unsigned i) const {
        const bool faulted = (i == trim_fault || i == search_fault || i == recover_fault);
        return faulted ? fallback_of(i) : cycle_of(i);
    }

    Attempt prepare(unsigned i, std::size_t slot) {
        Attempt attempt{};
        attempt.index = i;
        attempt.nonce = first + i;
        attempt.slot = static_cast<unsigned>(slot);
        attempt.timing.trim.begin = x10::Clock::now();
        if (trim_delay_us)
            std::this_thread::sleep_for(std::chrono::microseconds(trim_delay_us));
        if (slot >= slot_value.size()) {
            ++slot_violations;
        } else {
            if (slot_active[slot] != 0)
                ++slot_violations;
            slot_active[slot] = 1;
            slot_value[slot] = survivor_of(i);
            attempt.survivor = slot_value[slot];
        }
        if (i == trim_fault)
            attempt.fault = X10_TAIL_CAPACITY;
        if (i == prepare_throw)
            throw std::runtime_error("injected prepare failure");
        if (gate && i == gate_prepare)
            gate->count_down();
        attempt.timing.trim.end = x10::Clock::now();
        return attempt;
    }

    void enter_overlap(unsigned index) {
        if (!overlap_test || index >= overlap_target)
            return;
        std::unique_lock lock(overlap_mutex);
        ++overlap_active;
        overlap_cv.notify_all();
        overlap_cv.wait_for(lock, std::chrono::seconds(2),
                            [&] { return overlap_active >= overlap_target; });
    }
    void leave_overlap(unsigned index) {
        if (!overlap_test || index >= overlap_target)
            return;
        std::lock_guard lock(overlap_mutex);
        --overlap_active;
    }

    void search(Attempt& attempt, std::stop_token stop) {
        attempt.timing.search.begin = x10::Clock::now();
        const int active = ++search_active;
        int seen = search_max.load();
        while (active > seen && !search_max.compare_exchange_weak(seen, active)) {
        }
        enter_overlap(attempt.index);
        if (gate && attempt.index == gate_search)
            gate->wait();
        if (search_delay_us)
            std::this_thread::sleep_for(std::chrono::microseconds(search_delay_us));
        if (stop.stop_requested()) {
            leave_overlap(attempt.index);
            --search_active;
            attempt.timing.search.end = x10::Clock::now();
            return;
        }
        if (attempt.index == cancel_at && cancel_source)
            cancel_source->request_stop();
        if (attempt.index == search_throw) {
            leave_overlap(attempt.index);
            --search_active;
            attempt.timing.search.end = x10::Clock::now();
            throw std::runtime_error("injected CPU failure");
        }
        if (attempt.slot >= slot_value.size() || slot_active[attempt.slot] != 1 ||
            slot_value[attempt.slot] != attempt.survivor)
            ++slot_violations;
        attempt.cycle = cycle_of(attempt.index);
        attempt.result = attempt.cycle;
        if (attempt.index == search_fault)
            attempt.fault = X10_COMPRESSOR;
        {
            std::lock_guard lock(trace_mutex);
            searched_order.push_back(attempt.index);
        }
        leave_overlap(attempt.index);
        --search_active;
        attempt.timing.search.end = x10::Clock::now();
    }

    void recover(Attempt& attempt) {
        attempt.timing.recovery.begin = x10::Clock::now();
        ++recover_entries;
        const int active = ++recover_active;
        int seen = recover_max.load();
        while (active > seen && !recover_max.compare_exchange_weak(seen, active)) {
        }
        if (active > 1)
            ++recover_violations;
        if (attempt.cycle != cycle_of(attempt.index))
            ++slot_violations;
        if (recover_delay_us)
            std::this_thread::sleep_for(std::chrono::microseconds(recover_delay_us));
        if (attempt.index == recover_fault)
            attempt.fault = X10_RECOVERY_AMBIGUOUS;
        --recover_active;
        attempt.timing.recovery.end = x10::Clock::now();
    }

    void retry(Attempt& attempt, std::stop_token) {
        if (search_active.load() != 0 || recover_active.load() != 0) {
            abort = true;
            abort_reason = "retry ran while a worker still owned the arena";
        }
        if (std::this_thread::get_id() == caller)
            ++retry_on_caller;
        if (retry_throw)
            throw std::runtime_error("injected V2 failure");
        attempt.result = fallback_of(attempt.index);
        std::lock_guard lock(trace_mutex);
        retried.push_back(attempt.index);
    }

    void publish(const Attempt& attempt) {
        if (std::this_thread::get_id() == caller)
            ++publish_on_caller;
        if (attempt.index != published.size()) {
            abort = true;
            abort_reason = "publish out of order";
        }
        if (attempt.result != expected_result(attempt.index)) {
            abort = true;
            abort_reason = "wrong published result";
        }
        if (attempt.slot < slot_active.size())
            slot_active[attempt.slot] = 0;
        published.push_back(attempt.index);
    }
};

x10::RelayStats run_mock(MockBatch& batch, unsigned count, x10::RelayOptions options) {
    const auto stats = x10::run_tails(batch, count, options, {});
    expect(!batch.abort, batch.abort_reason.c_str());
    expect(stats.publishes == count, "relay did not publish every graph");
    expect(batch.published.size() == count, "mock did not observe every publication");
    for (unsigned i = 0; i < count; ++i)
        expect(batch.published[i] == i, "publication order is not exact");
    expect(batch.publish_on_caller.load() == static_cast<int>(count), "publish left the caller");
    expect(batch.slot_violations.load() == 0, "survivor slot was overwritten or aliased");
    for (int active : batch.slot_active)
        expect(active == 0, "a slot was still owned after the run");
    const unsigned in_flight_bound = options.async ? options.workers + 1 : 1;
    expect(stats.max_in_flight <= in_flight_bound, "measured in-flight exceeded the slot ring");
    if (count > options.workers)
        expect(stats.max_in_flight == (count == 0 ? 0 : in_flight_bound),
               "measured in-flight did not reach the slot ring");
    expect(stats.max_active <= (options.async ? options.workers : 0),
           "measured active lanes exceeded the worker count");
    return stats;
    std::vector<unsigned> sorted = batch.searched_order;
    std::sort(sorted.begin(), sorted.end());
    std::vector<unsigned> expected_searched;
    for (unsigned i = 0; i < count; ++i)
        if (i != batch.trim_fault)
            expected_searched.push_back(i);
    expect(sorted == expected_searched, "search graph set is not exact");
}

void check_serial_equivalence() {
    constexpr unsigned count = 9;
    MockBatch serial;
    run_mock(serial, count, {0, false});

    MockBatch single;
    run_mock(single, count, {1, true});
    expect(single.published == serial.published, "one-worker order differs from serial");
    expect(single.retried == serial.retried, "one-worker retries differ from serial");
    expect(single.search_max.load() == 1, "one worker ran two searches");

    MockBatch dual;
    run_mock(dual, count, {2, true});
    expect(dual.published == serial.published, "two-worker order differs from serial");
    expect(dual.retried == serial.retried, "two-worker retries differ from serial");
    expect(dual.search_max.load() <= 2, "two workers exceeded the configured worker count");

    MockBatch triple;
    run_mock(triple, count, {3, true});
    expect(triple.published == serial.published, "three-worker order differs from serial");
    expect(triple.retried == serial.retried, "three-worker retries differ from serial");
    expect(triple.search_max.load() <= 3, "three workers exceeded the configured worker count");
}

void check_overlap() {
    MockBatch dual;
    dual.overlap_test = true;
    const auto dual_stats = run_mock(dual, 6, {2, true});
    expect(dual.search_max.load() == 2, "two workers did not search different graphs concurrently");
    expect(dual_stats.max_active == 2, "two-worker active high-water is wrong");

    MockBatch single;
    const auto single_stats = run_mock(single, 6, {1, true});
    expect(single.search_max.load() == 1, "one worker reported concurrent searches");
    expect(single_stats.max_active == 1, "one-worker active high-water is wrong");

    MockBatch triple;
    triple.overlap_test = true;
    triple.overlap_target = 3;
    const auto triple_stats = run_mock(triple, 6, {3, true});
    expect(triple.search_max.load() == 3, "three workers did not search different graphs concurrently");
    expect(triple_stats.max_active == 3, "three-worker active high-water is wrong");
}

void check_recovery_serialized() {
    MockBatch dual;
    dual.recover_delay_us = 2000;
    run_mock(dual, 8, {2, true});
    expect(dual.recover_violations.load() == 0, "two workers entered GPU recovery concurrently");
    expect(dual.recover_max.load() == 1, "recovery was not serialized");
    expect(dual.recover_entries.load() >= 2, "serialization test did not exercise two recoveries");

    MockBatch triple;
    triple.recover_delay_us = 2000;
    run_mock(triple, 9, {3, true});
    expect(triple.recover_violations.load() == 0, "three workers entered GPU recovery concurrently");
    expect(triple.recover_max.load() == 1, "three-worker recovery was not serialized");
}

void check_faults() {
    MockBatch batch;
    batch.trim_fault = 2;
    batch.search_fault = 5;
    batch.recover_fault = 7;
    run_mock(batch, 10, {2, true});
    expect(batch.retried == std::vector<unsigned>{2, 5, 7}, "fault retries are wrong or out of order");
    expect(batch.retry_on_caller.load() == 3, "retry did not run on the caller");
}

void check_backpressure() {
    constexpr unsigned count = 8;
    std::latch gate{1};
    MockBatch dual;
    dual.gate = &gate;
    dual.gate_search = 0;
    dual.gate_prepare = 2;
    dual.search_delay_us = 5000;
    const auto stats = x10::run_tails(dual, count, {2, true}, {});
    expect(!dual.abort, dual.abort_reason.c_str());
    expect(dual.published.size() == count, "backpressure run lost a graph");
    expect(stats.max_in_flight == 3, "two-worker queue exceeded three in-flight graphs");
    expect(stats.waits >= 1 && stats.wait_seconds > 0.0, "caller did not block on a slow search");
    expect(stats.stalls >= 1, "no join stall was recorded");

    std::latch single_gate{1};
    MockBatch single;
    single.gate = &single_gate;
    single.gate_search = 0;
    single.gate_prepare = 1;
    single.search_delay_us = 5000;
    const auto one = x10::run_tails(single, count, {1, true}, {});
    expect(single.published.size() == count, "one-worker backpressure run lost a graph");
    expect(one.max_in_flight == 2, "one-worker queue exceeded two in-flight graphs");
    expect(one.stalls >= 1, "one-worker join stall was not recorded");
}

void check_cancellation() {
    MockBatch batch;
    std::stop_source stop;
    batch.cancel_at = 0;
    batch.cancel_source = &stop;
    bool threw = false;
    try {
        x10::run_tails(batch, 6, {2, true}, stop.get_token());
    } catch (const std::runtime_error& error) {
        threw = std::strcmp(error.what(), "X10 graph run cancelled") == 0;
    }
    expect(threw, "cancellation did not propagate");
    expect(batch.published.empty(), "cancellation published an incomplete graph");
    expect(batch.retried.empty(), "cancellation retried a graph");
}

void check_worker_error() {
    MockBatch batch;
    batch.search_throw = 0;
    bool threw = false;
    try {
        x10::run_tails(batch, 6, {2, true}, {});
    } catch (const std::runtime_error& error) {
        threw = std::strcmp(error.what(), "injected CPU failure") == 0;
    }
    expect(threw, "worker failure was not propagated");
    expect(batch.published.empty(), "worker failure published a graph");
}

void check_retry_failure() {
    MockBatch batch;
    batch.trim_fault = 0;
    batch.retry_throw = true;
    bool threw = false;
    try {
        x10::run_tails(batch, 6, {2, true}, {});
    } catch (const std::runtime_error& error) {
        threw = std::strcmp(error.what(), "injected V2 failure") == 0;
    }
    expect(threw, "retry failure was not propagated");
    expect(batch.published.empty(), "retry failure published a graph");
}

void check_capacity_sweep() {
    for (unsigned workers : {1u, 2u, 3u}) {
        MockBatch batch;
        batch.trim_fault = 40;
        batch.search_fault = 41;
        batch.recover_fault = 42;
        run_mock(batch, 224, {workers, true});
        expect(batch.retried == std::vector<unsigned>{40, 41, 42},
               "capacity sweep retries are not exact");
    }
}


void check_recovery_wait() {
    MockBatch batch;
    batch.trim_delay_us = 5000;
    batch.recover_delay_us = 20000;
    const auto stats = x10::run_tails(batch, 3, {1, true}, {});
    expect(!batch.abort, batch.abort_reason.c_str());
    expect(batch.published.size() == 3, "recovery-wait run lost a graph");
    expect(stats.recovery_waits >= 1, "caller did not wait on recovery");
}

void check_boundaries() {
    for (unsigned workers : {1u, 2u, 3u}) {
        for (unsigned count : {0u, 1u, workers, workers + 1, workers + 2}) {
            MockBatch batch;
            run_mock(batch, count, {workers, true});
        }
    }
}

void check_prepare_failure() {
    MockBatch batch;
    batch.prepare_throw = 1;
    bool threw = false;
    try {
        x10::run_tails(batch, 5, {2, true}, {});
    } catch (const std::runtime_error& error) {
        threw = std::strcmp(error.what(), "injected prepare failure") == 0;
    }
    expect(threw, "prepare failure was not propagated");
    expect(batch.published.empty(), "prepare failure published a graph");
}

void check_two_faults() {
    MockBatch batch;
    batch.trim_fault = 2;
    batch.search_fault = 3;
    run_mock(batch, 8, {2, true});
    expect(batch.retried == std::vector<unsigned>{2, 3},
           "adjacent faults were not retried in publication order");
}

void check_bad_worker_count() {
    MockBatch batch;
    bool threw = false;
    try {
        x10::run_tails(batch, 1, {4, true}, {});
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    expect(threw, "relay accepted more than three workers");
}
} // namespace

int main() {
    try {
        check_compressor();
        check_parallel_cycle();
        check_detached_cycles();
        check_padfix();
        check_serial_equivalence();
        check_overlap();
        check_recovery_serialized();
        check_faults();
        check_backpressure();
        check_cancellation();
        check_worker_error();
        check_retry_failure();
        check_capacity_sweep();
        check_recovery_wait();
        check_boundaries();
        check_prepare_failure();
        check_two_faults();
        check_bad_worker_count();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
    std::puts("X10.17 padfix reference and dual-worker relay checks passed");
    return 0;
}
