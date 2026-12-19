#!/usr/bin/env python3
"""Adapt tst-research keystone.cpp (SHA-256 396ec6c9...89e6a) into the K' in-process engine.

usage: adapt_keystone.py <tst-research>/research/cpu/supernova-keystone/engine/keystone.cpp OUT

Every replacement is exact-match with an asserted count; the peel, rename and
compaction algorithms are untouched. Changes:
  1. the pin context is thread_local and inherited by engine worker threads
     (kthread), so several completion lanes can pin disjoint CPU sets in one process;
  2. per-run core time = calling-thread delta + every worker thread's delta
     (QueryThreadCycleTime on Windows, CLOCK_THREAD_CPUTIME_ID elsewhere);
  3. an input stride (2 = the interleaved uint2 cut, read in place) and an
     interleaved, capacity-checked output for the relay search;
  4. reserve() pre-sizes the engine; set_validate_range() rejects a cut endpoint
     outside the 29-bit node range instead of masking it (hand-off lane only);
  5. KEYSTONE_LIBRARY compiles out main()/CLI and adds the keystone::Lane API.
"""
import hashlib, sys
src, dst = sys.argv[1], sys.argv[2]
s = open(src, encoding="utf-8").read()
assert hashlib.sha256(s.encode()).hexdigest() == "396ec6c92a6bfeb72b1cbe56267f8aa39173944412c6ff8a6b0c5e4dc5689e6a", "unexpected keystone.cpp"

def rep(old, new, count=1):
    global s
    n = s.count(old)
    assert n == count, (n, count, old[:80])
    s = s.replace(old, new)

rep("""// SPDX-License-Identifier: GPL-3.0-or-later
// Supernova Keystone — exact CPU continuation of a fixed-round Cuckaroo29s peel.
""", """// SPDX-License-Identifier: GPL-3.0-or-later
// Supernova Keystone — exact CPU continuation of a fixed-round Cuckaroo29s peel.
//
// K' (K20 hand-off) in-process engine. Derived from TheSummerTriangle/tst-research
// research/cpu/supernova-keystone/engine/keystone.cpp, SHA-256
// 396ec6c92a6bfeb72b1cbe56267f8aa39173944412c6ff8a6b0c5e4dc5689e6a (GPL-3.0-or-later),
// by tst-k20h-ops/adapt_keystone.py. The peel, rename and compaction algorithms are
// unchanged. Added: thread-local, inherited pinning (several lanes per process),
// per-run thread core-time accounting, an input stride (interleaved uint2 cut),
// an interleaved capacity-checked output, and the keystone::Lane library API
// (KEYSTONE_LIBRARY compiles out the CLI).
""")

# 1+2. thread-local pin context, inherited by engine threads; per-thread core time.
rep("""static const std::vector<int>* g_pin = nullptr;
static inline void pin_tid(int tid) {
    if (g_pin && !g_pin->empty()) pin_this_thread((*g_pin)[(size_t)tid % g_pin->size()]);
}
""", """static thread_local const std::vector<int>* g_pin = nullptr;
static inline void pin_tid(int tid) {
    if (g_pin && !g_pin->empty()) pin_this_thread((*g_pin)[(size_t)tid % g_pin->size()]);
}

// Thread core time in "ticks": QueryThreadCycleTime cycles on Windows (TSC based on
// invariant-TSC systems; converted with a calibrated rate), CPU nanoseconds elsewhere.
static inline u64 thread_ticks_now() {
#ifdef _WIN32
    ULONG64 c = 0;
    QueryThreadCycleTime(GetCurrentThread(), &c);
    return (u64)c;
#else
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (u64)ts.tv_sec * 1000000000ull + (u64)ts.tv_nsec;
#endif
}
static thread_local std::atomic<u64>* g_ticks = nullptr;

// std::thread replacement for engine workers: inherits the caller's pin order and
// core-time accumulator, and adds the worker's own core ticks when it finishes.
class kthread {
    std::thread t_;
public:
    template <class F, class... A>
    explicit kthread(F&& f, A&&... a) {
        const std::vector<int>* pin = g_pin;
        std::atomic<u64>* acc = g_ticks;
        t_ = std::thread(
            [pin, acc](typename std::decay<F>::type fn, typename std::decay<A>::type... args) {
                g_pin = pin;
                g_ticks = acc;
                const u64 c0 = thread_ticks_now();
                fn(args...);
                if (acc) acc->fetch_add(thread_ticks_now() - c0, std::memory_order_relaxed);
            },
            std::forward<F>(f), std::forward<A>(a)...);
    }
    kthread(kthread&&) = default;
    kthread& operator=(kthread&&) = default;
    void join() { t_.join(); }
};
""")
rep("std::vector<std::thread> ts;", "std::vector<kthread> ts;", count=14)

# stats: core ticks
rep("""    double cpu_s = 0;
    u32 peak_rss_mb = 0;""", """    double cpu_s = 0;
    u64 core_ticks = 0;   // calling thread + every engine worker thread (see thread_ticks_now)
    u32 peak_rss_mb = 0;""")

# 3. engine members: stride and interleaved output
rep("""    void set_collect_tau(bool v) { collect_tau_ = v; }
""", """    void set_collect_tau(bool v) { collect_tau_ = v; }
    // K' hand-off: read u at eu[i*stride], v at ev[i*stride] (stride 2 = interleaved
    // uint2 cut) and, when out_uv is set, write survivors interleaved into out_uv
    // (capacity out_cap; exceeding it fails the run, nothing is written past it).
    void set_input_stride(u32 s) { in_stride_ = s ? s : 1; }
    void set_interleaved_output(u32* out_uv, u32 out_cap) { out_uv_ = out_uv; out_cap_ = out_cap; }
    // K' hand-off: size (and, through value-initialisation, pre-fault) the per-run
    // arrays for cuts of up to E edges before the first timed completion.
    void reserve(u32 E) { ensure_capacity(E); }
    // K' hand-off: reject (instead of masking to 29 bits) any cut endpoint outside the
    // node range, e.g. a 0xFFFFFFFF padding record. The CLI keeps its masking.
    void set_validate_range(bool v) { validate_range_ = v; }
""")
rep("""    bool collect_tau_ = false;
""", """    bool collect_tau_ = false;
    u32 in_stride_ = 1;
    bool validate_range_ = false;
    u32 range_or_ = 0;   // OR of every input endpoint seen by the radix rename
    u32* out_uv_ = nullptr;
    u32 out_cap_ = 0;
    std::atomic<u64> ticks_{0};
""")
rep("""    for (u32 i = 0; i < E; ++i) pairA_[(size_t)i] = ((u64)i << 32) | eu[i];
""", """    const size_t S = in_stride_;
    u32 orU = 0;
    for (u32 i = 0; i < E; ++i) {
        const u32 x = eu[(size_t)i * S];
        orU |= x;
        pairA_[(size_t)i] = ((u64)i << 32) | x;
    }
    range_or_ = orU;
""")
rep("""    for (u32 e = 0; e < E; ++e) pairA_[(size_t)e] = ((u64)e << 32) | ev[e];
    const u64* sortedV = radix_sort_pairs(pairA_.data(), pairB_.data(), E, threads);
    u64 ts2 = now_ns();""", """    u32 orV = 0;
    for (u32 e = 0; e < E; ++e) {
        const u32 y = ev[(size_t)e * S];
        orV |= y;
        pairA_[(size_t)e] = ((u64)e << 32) | y;
    }
    range_or_ |= orV;
    const u64* sortedV = radix_sort_pairs(pairA_.data(), pairB_.data(), E, threads);
    u64 ts2 = now_ns();""")
# ubucket path (not used by the production radix rename; kept consistent): only stride 1.
rep("""    if (rename_mode_ == "ubucket") rename_state_ubucket(eu, ev, E, threads, stats);
    else rename_state_radix(eu, ev, E, threads, stats);
    u64 t1 = now_ns();""",
    """    range_or_ = 0;
    if (rename_mode_ == "ubucket" && in_stride_ == 1 && !validate_range_)
        rename_state_ubucket(eu, ev, E, threads, stats);
    else rename_state_radix(eu, ev, E, threads, stats);
    if (validate_range_ && (range_or_ & ~EDGE_MASK)) {
        if (err) *err = "cut endpoint outside the 29-bit node range (padding or corrupt record)";
        g_ticks = nullptr;
        return false;
    }
    u64 t1 = now_ns();""")

# run(): set the thread-local context for this lane, account core ticks, interleaved output.
rep("""    ensure_capacity(E);
    pin_tid(0);
    bad_.store(false);""", """    ensure_capacity(E);
    g_pin = &pin_order_;
    ticks_.store(0, std::memory_order_relaxed);
    g_ticks = &ticks_;
    const u64 self_t0 = thread_ticks_now();
    pin_tid(0);
    bad_.store(false);""")
rep("""    u32 survivors = cnt[TC];
    stats->survivors = survivors;
    outU->resize(survivors);
    outV->resize(survivors);
    {
        std::vector<kthread> ts;
        auto body = [&](u32 tid) {
            pin_tid((int)tid);
            u32 lo = tid * chunk, hi = std::min(E, lo + chunk);
            u32 o = cnt[tid];
            for (u32 e = lo; e < hi; ++e)
                if (tau8_[e] == 0xFF) {
                    (*outU)[o] = eu[e];
                    (*outV)[o] = ev[e];
                    ++o;
                }
        };""", """    u32 survivors = cnt[TC];
    stats->survivors = survivors;
    if (out_uv_) {
        if (survivors > out_cap_) {
            if (err) *err = "survivors exceed the interleaved output capacity";
            g_ticks = nullptr;
            return false;
        }
    } else {
        outU->resize(survivors);
        outV->resize(survivors);
    }
    {
        const size_t S = in_stride_;
        u32* const ouv = out_uv_;
        std::vector<kthread> ts;
        auto body = [&](u32 tid) {
            pin_tid((int)tid);
            u32 lo = tid * chunk, hi = std::min(E, lo + chunk);
            u32 o = cnt[tid];
            for (u32 e = lo; e < hi; ++e)
                if (tau8_[e] == 0xFF) {
                    if (ouv) {
                        ouv[2 * (size_t)o] = eu[(size_t)e * S];
                        ouv[2 * (size_t)o + 1] = ev[(size_t)e * S];
                    } else {
                        (*outU)[o] = eu[(size_t)e * S];
                        (*outV)[o] = ev[(size_t)e * S];
                    }
                    ++o;
                }
        };""")
rep("""    stats->cpu_s = process_cpu_seconds() - cpu0;
    stats->peak_rss_mb = peak_rss_mb();
    return true;
}""", """    stats->cpu_s = process_cpu_seconds() - cpu0;
    stats->core_ticks = ticks_.load(std::memory_order_relaxed) + (thread_ticks_now() - self_t0);
    g_ticks = nullptr;
    stats->peak_rss_mb = peak_rss_mb();
    return true;
}""")
# early-return paths after g_ticks was set must clear it
rep("""    if (bad_.load()) {
        if (err) *err = "edge id outside range at a degree-1 node";
        return false;
    }""", """    if (bad_.load()) {
        if (err) *err = "edge id outside range at a degree-1 node";
        g_ticks = nullptr;
        return false;
    }""")

# CLI: report thread core ticks too (kept for the local exactness/timing cross-check).
rep("int main(int argc, char** argv) {", "#ifndef KEYSTONE_LIBRARY\nint main(int argc, char** argv) {")
s = s.rstrip("\n") + "\n#endif  // KEYSTONE_LIBRARY\n"

# 4. library API
s += r"""
// ---------------------------------------------------------------- K' library API
#include "keystone_engine.hpp"
#ifdef _WIN32
#include <intrin.h>
#endif

namespace keystone {

double ticks_per_ms() {
#ifdef _WIN32
    static const double rate = [] {
        // QueryThreadCycleTime counts TSC ticks on invariant-TSC systems; calibrate
        // the TSC against QPC over ~100 ms once per process.
        LARGE_INTEGER f, q0, q1;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&q0);
        const u64 t0 = __rdtsc();
        do { QueryPerformanceCounter(&q1); } while ((q1.QuadPart - q0.QuadPart) * 10 < f.QuadPart);
        const u64 t1 = __rdtsc();
        const double ms = (double)(q1.QuadPart - q0.QuadPart) * 1000.0 / (double)f.QuadPart;
        return (double)(t1 - t0) / ms;
    }();
    return rate;
#else
    return 1e6;  // CLOCK_THREAD_CPUTIME_ID ns
#endif
}

bool pin_current_thread(const char* cpus) {
    if (!cpus || !*cpus) return false;
    std::string spec(cpus);
    if (spec.rfind("cpus:", 0) == 0) spec = spec.substr(5);
    const std::vector<int> list = parse_cpu_list(spec);
    if (list.empty()) return false;
#ifdef _WIN32
    DWORD_PTR mask = 0;
    for (int c : list)
        if (c >= 0 && c < 64) mask |= (DWORD_PTR)1 << c;
    return mask != 0 && SetThreadAffinityMask(GetCurrentThread(), mask) != 0;
#else
    cpu_set_t set;
    CPU_ZERO(&set);
    for (int c : list)
        if (c >= 0 && c < CPU_SETSIZE) CPU_SET(c, &set);
    return sched_setaffinity(0, sizeof(set), &set) == 0;
#endif
}

struct Lane::Impl {
    CompletionEngine eng;
    std::vector<u8> sched;
    int threads = 8;
    u32 K = 20, T = 50;
};

Lane::Lane(const char* pin, int threads, uint32_t K, uint32_t T) : impl_(new Impl) {
    impl_->threads = threads < 1 ? 1 : threads;
    impl_->K = K;
    impl_->T = T;
    impl_->sched.resize(T);
    for (u32 t = 0; t < T; ++t) impl_->sched[t] = (u8)(t & 1);  // production "alt"
    impl_->eng.set_peel_mode("sorted");
    impl_->eng.set_rename_mode("radix");
    impl_->eng.set_input_stride(2);
    impl_->eng.set_validate_range(true);
    impl_->eng.set_pin_mode(pin ? std::string(pin) : std::string("none"), impl_->threads);
    g_pin = nullptr;  // set_pin_mode bound the constructing thread; run() rebinds per call
}

Lane::~Lane() { delete impl_; }

void Lane::reserve(uint32_t E) { impl_->eng.reserve(E); }

bool Lane::complete(const uint32_t* uv, uint32_t E, uint32_t* out_uv, uint32_t out_cap,
                    uint32_t* survivors, LaneStats* st, char* err, size_t err_len) {
    EngineStats es;
    std::string e;
    impl_->eng.set_interleaved_output(out_uv, out_cap);
    const u64 w0 = now_ns();
    std::vector<u32> unusedU, unusedV;
    const bool ok = impl_->eng.run(uv, uv + 1, E, impl_->K, impl_->T, impl_->sched,
                                   impl_->threads, &es, &unusedU, &unusedV, &e);
    const u64 w1 = now_ns();
    if (survivors) *survivors = ok ? es.survivors : 0;
    if (err && err_len) {
        std::snprintf(err, err_len, "%s", ok ? "" : e.c_str());
    }
    if (st) {
        st->E = E;
        st->survivors = es.survivors;
        st->wall_ms = (w1 - w0) / 1e6;
        st->core_ticks = es.core_ticks;
        st->core_ms = (double)es.core_ticks / ticks_per_ms();
        st->rename_ms = es.rename_ns / 1e6;
        st->seed_ms = es.seed_ns / 1e6;
        st->peel_ms = es.peel_ns / 1e6;
        st->compact_ms = es.compact_ns / 1e6;
        st->nU = es.nU;
        st->nV = es.nV;
        st->capacity_fault = !ok && e.find("capacity") != std::string::npos;
    }
    return ok;
}

}  // namespace keystone
"""
open(dst, "w", encoding="utf-8").write(s)
print("adapted ->", dst, hashlib.sha256(s.encode()).hexdigest())
