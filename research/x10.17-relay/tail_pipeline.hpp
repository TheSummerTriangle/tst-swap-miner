// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
//
// Multi-worker search relay — research prototype for Supernova O1/S3.
//
// Generalizes the pinned X10.17 `run_tails` relay (one worker, two slots) to
// one to three independent inter-graph search workers over workers+1 slots.
// W3 is the S3 extension authorized by Mav (#24, 2026-12-11) for the E2f
// 4-deep host pipeline; W1/W2 remain the pinned fallbacks.
// Per-graph search is unchanged, so survivor/proof exactness is structural.
// Publication stays in graph order on the caller. Async recovery stays in the
// search worker as in X10.17 r39d, but a relay-level mutex serializes it so two
// workers never enter GPU recovery concurrently. Retry and publication stay on
// the caller, and every lane is drained before a fallback runs.
//
// Equivalence with the pinned relay: publication order, retry set and
// one-retry-per-graph are identical. Search/recovery faults also drain the
// freshly dispatched graph before retry, as r39d does. A trim-fault retry is
// deferred by `workers` iterations (r39d finishes it synchronously); this is a
// timing difference only and is called out in README.md.
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <thread>
#include <vector>

namespace x10 {
using Clock = std::chrono::steady_clock;

inline double seconds_since(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

struct Stage {
    Clock::time_point begin{}, end{};

    double seconds() const {
        return std::chrono::duration<double>(end - begin).count();
    }

    double overlap(Stage other) const {
        return std::max(0.0, Stage{std::max(begin, other.begin), std::min(end, other.end)}.seconds());
    }
};

struct TailTiming {
    Stage trim, search, recovery;
    double next_trim_overlap_seconds = 0;
    double recovery_overlap_seconds = 0;
    double wait_seconds = 0;
};

inline void check_cancelled(std::stop_token stop) {
    if (stop.stop_requested())
        throw std::runtime_error("X10 graph run cancelled");
}

// One to three inter-graph search workers. `workers == 0` (or `async == false`)
// keeps the serial path. `workers == 1` reproduces the pinned X10.17 relay.
struct RelayOptions {
    unsigned workers = 1;
    bool async = true;
};

struct RelayStats {
    unsigned workers = 0;
    std::uint64_t publishes = 0;
    std::uint64_t retries = 0;
    std::uint64_t faults = 0;
    std::uint64_t trim_faults = 0;
    // Measured high-water marks (caller-side counters), not formulas.
    unsigned max_in_flight = 0; // prepared but not yet published
    unsigned max_active = 0;    // dispatched but not yet joined
    std::uint64_t waits = 0;         // joins entered before the lane was fully done
    std::uint64_t stalls = 0;        // joins entered before search finished
    std::uint64_t recovery_waits = 0; // joins entered after search, before recovery
    double wait_seconds = 0;
    double max_wait_seconds = 0;
    double worker_busy_seconds[3] = {0, 0, 0};   // search + recovery wait + recovery
    double worker_search_seconds[3] = {0, 0, 0}; // search only
    double worker_recovery_wait_seconds[3] = {0, 0, 0}; // mutex acquisition
};

namespace detail {
constexpr std::uint64_t kNoGraph = UINT64_MAX;

inline unsigned clamp_workers(unsigned requested) {
    if (requested > 3)
        throw std::invalid_argument("X10 relay supports at most three search workers");
    return requested;
}
} // namespace detail

// Backward-compatible entry point used by the pinned X10.17 backend.
template <class Backend>
RelayStats run_tails(Backend& backend, unsigned count, bool async, std::stop_token stop) {
    RelayOptions options;
    options.async = async;
    options.workers = async ? 1u : 0u;
    return run_tails(backend, count, options, stop);
}

template <class Backend>
RelayStats run_tails(Backend& backend, std::optional<std::uint64_t> count, RelayOptions options, std::stop_token stop) {
    using Attempt = typename Backend::Attempt;
    using detail::kNoGraph;

    RelayStats stats;
    const bool async = options.async;
    const unsigned workers = async ? detail::clamp_workers(options.workers) : 0u;
    stats.workers = workers;

    if (workers == 0) {
        // Serial: search, recover, retry and publish one graph at a time.
        std::optional<Attempt> slot;
        unsigned in_flight = 0;
        for (std::uint64_t i = 0; !count || i < *count; ++i) {
            check_cancelled(stop);
            auto& current = slot.emplace(backend.prepare(i, 0));
            ++in_flight;
            stats.max_in_flight = std::max(stats.max_in_flight, in_flight);
            if (current.fault == 0) {
                backend.search(current, stop);
                if (!current.fault)
                    backend.recover(current);
            } else {
                ++stats.trim_faults;
            }
            check_cancelled(stop);
            if (current.fault) {
                ++stats.faults;
                check_cancelled(stop);
                backend.retry(current, stop);
                ++stats.retries;
            }
            check_cancelled(stop);
            backend.publish(current);
            ++stats.publishes;
            --in_flight;
        }
        return stats;
    }

    const unsigned slots_count = workers + 1;
    std::vector<std::optional<Attempt>> slots(slots_count);
    std::vector<char> dispatched(slots_count, 0);
    std::mutex recovery_mutex;
    unsigned in_flight = 0;
    unsigned active = 0;

    struct Lane {
        std::jthread thread;
        std::atomic<bool> search_done{false};
        std::atomic<bool> done{false};
        std::uint64_t graph = kNoGraph;
        std::exception_ptr error;
        double search_busy = 0;
        double recovery_wait = 0;
        double busy = 0;
    };
    std::array<Lane, 3> lanes;

    // On unwind, stop all lanes before joining so no worker can outlive
    // the lane state or the slots it references.
    struct StopOnExit {
        std::array<Lane, 3>& lanes;
        unsigned workers;
        ~StopOnExit() {
            for (unsigned lane = 0; lane < workers; ++lane)
                if (lanes[lane].thread.joinable())
                    lanes[lane].thread.request_stop();
            for (unsigned lane = 0; lane < workers; ++lane)
                if (lanes[lane].thread.joinable())
                    lanes[lane].thread.join();
        }
    } stop_on_exit{lanes, workers};

    auto join_lane = [&](unsigned lane, Attempt* attempt) {
        if (!lanes[lane].thread.joinable())
            return false;
        const bool finished = lanes[lane].done.load();
        const bool searched = lanes[lane].search_done.load();
        if (!finished) {
            ++stats.waits;
            if (!searched)
                ++stats.stalls;
            else
                ++stats.recovery_waits;
        }
        const auto start = Clock::now();
        lanes[lane].thread.join();
        const double waited = seconds_since(start);
        stats.wait_seconds += waited;
        stats.max_wait_seconds = std::max(stats.max_wait_seconds, waited);
        if (!finished && attempt)
            attempt->timing.wait_seconds += waited;
        stats.worker_busy_seconds[lane] += lanes[lane].busy;
        stats.worker_search_seconds[lane] += lanes[lane].search_busy;
        stats.worker_recovery_wait_seconds[lane] += lanes[lane].recovery_wait;
        --active;
        lanes[lane].graph = kNoGraph;
        if (lanes[lane].error)
            std::rethrow_exception(lanes[lane].error);
        return true;
    };

    auto dispatch = [&](std::uint64_t i, unsigned lane) {
        const auto slot = i % slots_count;
        dispatched[slot] = 1;
        ++active;
        stats.max_active = std::max(stats.max_active, active);
        lanes[lane].graph = i;
        lanes[lane].error = nullptr;
        lanes[lane].search_busy = 0;
        lanes[lane].recovery_wait = 0;
        lanes[lane].busy = 0;
        lanes[lane].search_done = false;
        lanes[lane].done = false;
        lanes[lane].thread = std::jthread([&, slot, lane, stop](std::stop_token own) {
            const auto start = Clock::now();
            auto& attempt = *slots[slot];
            bool search_ok = false;
            try {
                backend.search(attempt, own);
                search_ok = true;
            } catch (...) {
                lanes[lane].error = std::current_exception();
            }
            lanes[lane].search_busy = seconds_since(start);
            lanes[lane].search_done = true;
            if (search_ok && !attempt.fault && !own.stop_requested() && !stop.stop_requested()) {
                const auto lock_start = Clock::now();
                std::lock_guard<std::mutex> lock(recovery_mutex);
                lanes[lane].recovery_wait = seconds_since(lock_start);
                if (!own.stop_requested() && !stop.stop_requested()) {
                    try {
                        backend.recover(attempt);
                    } catch (...) {
                        lanes[lane].error = std::current_exception();
                    }
                }
            }
#ifdef TST_SESSION_SHIP
            if (search_ok && !lanes[lane].error && !attempt.fault &&
                !own.stop_requested() && !stop.stop_requested()) {
                try {
                    backend.publish_ready(attempt);
                } catch (...) {
                    lanes[lane].error = std::current_exception();
                }
            }
#endif
            lanes[lane].busy = seconds_since(start);
            lanes[lane].done = true;
        });
    };

    // A recoverable fault must not run the fallback while any worker still
    // borrows the shared search/recovery arena. Quiesce every lane first, then
    // retry on the caller. This is the design-supplement DRAIN state.
    auto drain_all = [&] {
        std::exception_ptr first_error;
        for (unsigned lane = 0; lane < workers; ++lane) {
            if (!lanes[lane].thread.joinable())
                continue;
            Attempt* attempt = lanes[lane].graph == kNoGraph
                                   ? nullptr
                                   : &*slots[lanes[lane].graph % slots_count];
            try {
                join_lane(lane, attempt);
            } catch (...) {
                if (!first_error)
                    first_error = std::current_exception();
            }
        }
        if (first_error)
            std::rethrow_exception(first_error);
    };

    auto complete = [&](std::uint64_t graph) {
        Attempt& attempt = *slots[graph % slots_count];
        check_cancelled(stop);
        if (attempt.fault) {
            ++stats.faults;
            drain_all();
            check_cancelled(stop);
            backend.retry(attempt, stop);
            ++stats.retries;
        }
        check_cancelled(stop);
        backend.publish(attempt);
        ++stats.publishes;
        --in_flight;
    };

    for (std::uint64_t i = 0; !count || i < *count; ++i) {
        check_cancelled(stop);
        const auto slot = i % slots_count;
        dispatched[slot] = 0;
        auto& current = slots[slot].emplace(backend.prepare(i, slot));
        ++in_flight;
        stats.max_in_flight = std::max(stats.max_in_flight, in_flight);
        const bool trim_ok = current.fault == 0;
        if (!trim_ok)
            ++stats.trim_faults;

        if (i >= workers) {
            const auto oldest = i - workers;
            if (dispatched[oldest % slots_count]) {
                Attempt& attempt = *slots[oldest % slots_count];
                join_lane(static_cast<unsigned>(oldest % workers), &attempt);
                attempt.timing.next_trim_overlap_seconds =
                    attempt.timing.search.overlap(current.timing.trim);
                attempt.timing.recovery_overlap_seconds =
                    attempt.timing.recovery.overlap(current.timing.trim);
            }
        }
        check_cancelled(stop);

        if (trim_ok)
            dispatch(i, static_cast<unsigned>(i % workers));

        if (i >= workers)
            complete(i - workers);
    }

    const auto end = count.value(); // The unlimited loop exits through cancellation.
    for (auto graph = end > workers ? end - workers : 0; graph < end; ++graph) {
        if (dispatched[graph % slots_count])
            join_lane(static_cast<unsigned>(graph % workers), &*slots[graph % slots_count]);
        complete(graph);
    }
    return stats;
}
} // namespace x10
