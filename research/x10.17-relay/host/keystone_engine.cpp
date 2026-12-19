// SPDX-License-Identifier: GPL-3.0-or-later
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
//
// Input: a compacted survivor list from the NVIDIA late trim (uint2 u,v,
// full masked 29-bit endpoints), the half-round K at which the GPU stopped,
// and the fixed horizon T (production T=50, alternating U/V).
//
// The engine completes half-rounds K..T-1 exactly with a frontier peel over
// per-node (degree, XOR of incident edge ids) state. Edge id = input position,
// so parallel copies stay distinct. Output is the exact round-T survivor
// multiset in input order; the unchanged CPU search / GPU recovery can follow.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <condition_variable>
#include <numeric>
#include <random>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <intrin.h>
#include <psapi.h>
#else
#include <sched.h>
#include <unistd.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <fstream>
#endif

using u32 = std::uint32_t;
using u64 = std::uint64_t;
using u8 = std::uint8_t;

static constexpr u32 EDGE_MASK = (1u << 29) - 1;
static constexpr u64 EMPTY64 = ~0ull;

// ---------------------------------------------------------------- utilities

static double seconds(std::chrono::steady_clock::duration d) {
    return std::chrono::duration<double>(d).count();
}

static u64 now_ns() {
    return (u64)std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

static double process_cpu_seconds() {
#ifdef _WIN32
    FILETIME c, e, k, u;
    if (!GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) return 0.0;
    auto to_s = [](const FILETIME& f) {
        return ((u64)f.dwHighDateTime << 32 | f.dwLowDateTime) * 1e-7;
    };
    return to_s(k) + to_s(u);
#else
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) != 0) return 0.0;
    return ru.ru_utime.tv_sec + ru.ru_utime.tv_usec * 1e-6 +
           ru.ru_stime.tv_sec + ru.ru_stime.tv_usec * 1e-6;
#endif
}

static u32 peak_rss_mb() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pmc;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) return 0;
    return (u32)(pmc.PeakWorkingSetSize >> 20);
#else
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) != 0) return 0;
    return (u32)(ru.ru_maxrss / 1024);
#endif
}

static bool read_file(const char* path, std::vector<u8>& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    std::streamoff n = f.tellg();
    if (n < 0) return false;
    f.seekg(0, std::ios::beg);
    out.resize((size_t)n);
    if (n) f.read((char*)out.data(), n);
    return (bool)f;
}

static bool write_file(const char* path, const void* data, size_t bytes) {
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f.write((const char*)data, (std::streamsize)bytes);
    return (bool)f;
}

// Order-independent multiset digest: sum and xor of a 64-bit edge digest.
struct ListDigest {
    u64 sum = 0;
    u64 xr = 0;
    u32 count = 0;
    void add(u32 u, u32 v) {
        u64 h = ((u64)u << 32) | v;
        h ^= h >> 33;
        h *= 0xff51afd7ed558ccdULL;
        h ^= h >> 33;
        sum += h;
        xr ^= h;
        ++count;
    }
    bool operator==(const ListDigest& o) const {
        return count == o.count && sum == o.sum && xr == o.xr;
    }
};

// ---------------------------------------------------------------- atomics

static inline u32 atomic_add_u32(u32* p, u32 v) {
#ifdef _MSC_VER
    return (u32)_InterlockedExchangeAdd((volatile long*)p, (long)v);
#else
    return __atomic_fetch_add(p, v, __ATOMIC_RELAXED);
#endif
}

static inline u32 atomic_sub_u32(u32* p, u32 v) {
#ifdef _MSC_VER
    return (u32)_InterlockedExchangeAdd((volatile long*)p, -(long)v);
#else
    return __atomic_fetch_sub(p, v, __ATOMIC_RELAXED);
#endif
}

static inline u64 atomic_xor_u64(u64* p, u64 v) {
#ifdef _MSC_VER
    return (u64)_InterlockedXor64((volatile __int64*)p, (__int64)v);
#else
    return __atomic_fetch_xor(p, v, __ATOMIC_RELAXED);
#endif
}

static inline void prefetch_read(const void* p) {
#if defined(_MSC_VER)
    _mm_prefetch((const char*)p, _MM_HINT_T0);
#else
    __builtin_prefetch(p, 0, 3);
#endif
}

// ---------------------------------------------------------------- barrier

struct SpinBarrier {
    std::mutex m;
    std::condition_variable cv;
    u32 count = 0;
    u32 gen = 0;
    u32 n = 1;
    explicit SpinBarrier(u32 n_) : n(n_) {}
    void wait() {
        if (n <= 1) return;
        std::unique_lock<std::mutex> lk(m);
        u32 g = gen;
        if (++count == n) {
            count = 0;
            ++gen;
            cv.notify_all();
        } else {
            cv.wait(lk, [&] { return gen != g; });
        }
    }
};

// ---------------------------------------------------------------- topology

struct Topology {
    // One entry per physical core: the logical CPUs (SMT siblings) of that core.
    std::vector<std::vector<int>> cores;
    // One entry per L3 domain (CCX on Zen 2): logical CPUs sharing that L3.
    std::vector<std::vector<int>> l3s;
};

static std::vector<int> parse_cpu_list(const std::string& s) {
    std::vector<int> out;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && (s[i] == ',' || s[i] == ' ')) ++i;
        if (i >= s.size()) break;
        size_t j = i;
        while (j < s.size() && s[j] != ',' && s[j] != ' ') ++j;
        std::string tok = s.substr(i, j - i);
        size_t dash = tok.find('-');
        if (dash != std::string::npos) {
            int a = std::atoi(tok.substr(0, dash).c_str());
            int b = std::atoi(tok.substr(dash + 1).c_str());
            for (int c = a; c <= b; ++c) out.push_back(c);
        } else {
            out.push_back(std::atoi(tok.c_str()));
        }
        i = j;
    }
    return out;
}

#if defined(_WIN32)
static Topology read_topology() {
    Topology t;
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len);
    if (len == 0) return t;
    std::vector<char> buf(len);
    if (!GetLogicalProcessorInformationEx(RelationProcessorCore, (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buf.data(), &len))
        return t;
    size_t off = 0;
    while (off + sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX) <= len) {
        auto* p = (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(buf.data() + off);
        if (p->Relationship == RelationProcessorCore) {
            std::vector<int> cpus;
            const auto& ga = p->Processor.GroupMask[0];
            for (int i = 0; i < 64; ++i)
                if (ga.Mask & (1ull << i)) cpus.push_back(i);
            if (!cpus.empty()) t.cores.push_back(std::move(cpus));
        }
        off += p->Size;
    }
    len = 0;
    GetLogicalProcessorInformationEx(RelationCache, nullptr, &len);
    if (len) {
        std::vector<char> b2(len);
        if (GetLogicalProcessorInformationEx(RelationCache, (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)b2.data(), &len)) {
            off = 0;
            while (off + sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX) <= len) {
                auto* p = (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(b2.data() + off);
                if (p->Relationship == RelationCache && p->Cache.Level == 3) {
                    std::vector<int> cpus;
                    const auto& ga = p->Cache.GroupMask;
                    for (int i = 0; i < 64; ++i)
                        if (ga.Mask & (1ull << i)) cpus.push_back(i);
                    if (!cpus.empty()) t.l3s.push_back(std::move(cpus));
                }
                off += p->Size;
            }
        }
    }
    std::sort(t.cores.begin(), t.cores.end(),
              [](const std::vector<int>& a, const std::vector<int>& b) { return a[0] < b[0]; });
    for (auto& c : t.cores) std::sort(c.begin(), c.end());
    std::sort(t.l3s.begin(), t.l3s.end(),
              [](const std::vector<int>& a, const std::vector<int>& b) { return a[0] < b[0]; });
    for (auto& c : t.l3s) std::sort(c.begin(), c.end());
    return t;
}
static void pin_this_thread(int cpu) {
    if (cpu < 0 || cpu >= 64) return;
    SetThreadAffinityMask(GetCurrentThread(), (DWORD_PTR)1 << cpu);
}
#else
static std::string read_text(const std::string& path) {
    std::ifstream f(path);
    std::string s;
    std::getline(f, s);
    return s;
}

static Topology read_topology() {
    Topology t;
    const int maxcpu = (int)sysconf(_SC_NPROCESSORS_CONF);
    std::vector<int> cores(maxcpu, -1);
    std::vector<int> l3id(maxcpu, -1);
    std::vector<std::vector<int>> core_groups;
    std::vector<std::vector<int>> l3_groups;
    for (int c = 0; c < maxcpu; ++c) {
        std::string base = "/sys/devices/system/cpu/cpu" + std::to_string(c);
        std::string online = read_text(base + "/online");
        if (!online.empty() && online != "1") continue;
        std::string core_s = read_text(base + "/topology/core_id");
        if (core_s.empty()) continue;
        int core = std::atoi(core_s.c_str());
        int pkg = std::atoi(read_text(base + "/topology/physical_package_id").c_str());
        int key = pkg * 100000 + core;
        if ((int)core_groups.size() <= key) core_groups.resize((size_t)key + 1);
        core_groups[(size_t)key].push_back(c);
        std::string l3 = read_text(base + "/cache/index3/shared_cpu_list");
        if (!l3.empty()) {
            // Use the first CPU in the shared list as the L3 identity.
            std::vector<int> cpus = parse_cpu_list(l3);
            int id = cpus.empty() ? -1 : cpus[0];
            if (id >= 0) {
                if ((int)l3_groups.size() <= id) l3_groups.resize((size_t)id + 1);
                l3_groups[(size_t)id].push_back(c);
            }
        }
        cores[c] = core;
        l3id[c] = key;
    }
    for (auto& g : core_groups) if (!g.empty()) t.cores.push_back(std::move(g));
    for (auto& g : l3_groups) {
        if (g.empty()) continue;
        std::sort(g.begin(), g.end());
        g.erase(std::unique(g.begin(), g.end()), g.end());
        t.l3s.push_back(std::move(g));
    }
    for (auto& c : t.cores) std::sort(c.begin(), c.end());
    std::sort(t.cores.begin(), t.cores.end(),
              [](const std::vector<int>& a, const std::vector<int>& b) { return a[0] < b[0]; });
    std::sort(t.l3s.begin(), t.l3s.end(),
              [](const std::vector<int>& a, const std::vector<int>& b) { return a[0] < b[0]; });
    return t;
}
static void pin_this_thread(int cpu) {
    if (cpu < 0) return;
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    sched_setaffinity(0, sizeof(set), &set);
}
#endif

static thread_local const std::vector<int>* g_pin = nullptr;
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

// Build the CPU order for a pin mode. Returns -1 entries when unconstrained.
static std::vector<int> cpu_order(const Topology& t, const std::string& mode, int threads) {
    std::vector<int> order;
    if (mode == "none" || mode.empty()) return order;
    if (mode == "physical") {
        for (const auto& c : t.cores) order.push_back(c.front());
    } else if (mode == "smt") {
        // Interleave one logical CPU per physical core first, then second siblings.
        size_t maxsib = 0;
        for (const auto& c : t.cores) maxsib = std::max(maxsib, c.size());
        for (size_t s = 0; s < maxsib; ++s)
            for (const auto& c : t.cores)
                if (s < c.size()) order.push_back(c[s]);
    } else if (mode.rfind("l3:", 0) == 0) {
        int idx = std::atoi(mode.c_str() + 3);
        if (idx >= 0 && idx < (int)t.l3s.size()) {
            for (int c : t.l3s[(size_t)idx]) order.push_back(c);
        }
    } else if (mode.rfind("cpus:", 0) == 0) {
        order = parse_cpu_list(mode.substr(5));
    }
    if (order.empty()) {
        for (int i = 0; i < threads; ++i) order.push_back(i);
    }
    if ((int)order.size() < threads) {
        // Wrap rather than silently unpinning.
        std::vector<int> w;
        for (int i = 0; i < threads; ++i) w.push_back(order[(size_t)i % order.size()]);
        order.swap(w);
    }
    return order;
}

// ---------------------------------------------------------------- reference

// Small-graph exact reference: round-by-round fixed-horizon peel.
// tau[e] = half-round removed, or UINT32_MAX if it survives to T.
static void reference_peel(const std::vector<u32>& eu, const std::vector<u32>& ev,
                           u32 nU, u32 nV, const std::vector<u8>& sched, u32 K, u32 T,
                           std::vector<u32>& tau) {
    const u32 E = (u32)eu.size();
    tau.assign(E, UINT32_MAX);
    std::vector<u8> live(E, 1);
    for (u32 t = 0; t < K; ++t) {
        u32 side = sched[t] & 1;
        std::vector<u32> deg(side ? nV : nU, 0);
        for (u32 e = 0; e < E; ++e)
            if (live[e]) ++deg[side ? ev[e] : eu[e]];
        for (u32 e = 0; e < E; ++e)
            if (live[e] && deg[side ? ev[e] : eu[e]] < 2) {
                live[e] = 0;
                tau[e] = t;
            }
    }
    for (u32 t = K; t < T; ++t) {
        u32 side = sched[t] & 1;
        std::vector<u32> deg(side ? nV : nU, 0);
        for (u32 e = 0; e < E; ++e)
            if (live[e]) ++deg[side ? ev[e] : eu[e]];
        for (u32 e = 0; e < E; ++e)
            if (live[e] && deg[side ? ev[e] : eu[e]] < 2) {
                live[e] = 0;
                tau[e] = t;
            }
    }
}

// ---------------------------------------------------------------- engine

struct EngineStats {
    u64 rename_ns = 0, init_ns = 0, seed_ns = 0, peel_ns = 0, compact_ns = 0;
    u64 insert_ns = 0, assign_ns = 0, lookup_ns = 0;
    u64 pops = 0, pushes = 0;
    u32 ubucket_runs = 0;
    u64 ubucket_ns = 0, vradix_ns = 0;
    bool ubucket_used = false;
    u32 max_frontier = 0;
    u32 nU = 0, nV = 0;
    u32 survivors = 0;
    u32 E = 0;
    u32 K = 0, T = 0;
    double cpu_s = 0;
    u64 core_ticks = 0;   // calling thread + every engine worker thread (see thread_ticks_now)
    u32 peak_rss_mb = 0;
    std::vector<u32> frontier_sizes;
    std::vector<u32> round_counts;
    std::vector<u32> tau;   // only when collect_tau is requested
};

// Packed per-node state: high 32 bits degree, low 32 bits XOR of incident edge
// ids. One 64-bit word, one cache line per four nodes.
static inline u32 node_deg(u64 v) { return (u32)(v >> 32); }
static inline u32 node_acc(u64 v) { return (u32)v; }
static inline u64 node_make(u32 deg, u32 acc) { return ((u64)deg << 32) | acc; }

static inline void node_add_xor_atomic(u64* p, u32 d, u32 x) {
    u64 old = *p;
    for (;;) {
        u64 nw = node_make(node_deg(old) + d, node_acc(old) ^ x);
#ifdef _MSC_VER
        u64 prev = (u64)_InterlockedCompareExchange64((volatile __int64*)p, (__int64)nw, (__int64)old);
        if (prev == old) return;
        old = prev;
#else
        if (__atomic_compare_exchange_n(p, &old, nw, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            return;
#endif
    }
}

static inline u32 node_sub_xor_atomic(u64* p, u32 x) {
    u64 old = *p;
    for (;;) {
        u32 d = node_deg(old);
        u64 nw = node_make(d - 1, node_acc(old) ^ x);
#ifdef _MSC_VER
        u64 prev = (u64)_InterlockedCompareExchange64((volatile __int64*)p, (__int64)nw, (__int64)old);
        if (prev == old) return d - 1;
        old = prev;
#else
        if (__atomic_compare_exchange_n(p, &old, nw, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            return d - 1;
#endif
    }
}

struct EdgeId { u32 u; u32 v; };

class CompletionEngine {
public:
    bool run(const u32* eu, const u32* ev, u32 E, u32 K, u32 T,
             const std::vector<u8>& sched, int threads, EngineStats* stats,
             std::vector<u32>* outU, std::vector<u32>* outV, std::string* err);

    void set_pin_mode(const std::string& mode, int threads);
    void set_engine(const std::string&) {}  // retained for CLI compatibility
    void set_peel_mode(const std::string& m) { peel_mode_ = m; }
    void set_rename_mode(const std::string& m) { rename_mode_ = m; }
    void set_collect_tau(bool v) { collect_tau_ = v; }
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

    static void selfcheck(u32 cases, u64 seed, u32 threads);

private:
    std::vector<EdgeId> eids_;
    std::vector<u64> stU_, stV_;
    std::vector<u8> tau8_;
    std::vector<u32> cand_[2];
    std::vector<u32> cur_;
    std::vector<std::vector<u32>> push_[2];
    std::vector<std::vector<u64>> upd_;
    std::string peel_mode_ = "sorted";
    std::string rename_mode_ = "radix";

    std::vector<int> pin_order_;
    std::vector<u64> pairA_, pairB_;
    bool collect_tau_ = false;
    u32 in_stride_ = 1;
    bool validate_range_ = false;
    u32 range_or_ = 0;   // OR of every input endpoint seen by the radix rename
    u32* out_uv_ = nullptr;
    u32 out_cap_ = 0;
    std::atomic<u64> ticks_{0};

    u32 nU_ = 0, nV_ = 0;
    std::atomic<bool> bad_{false};

    void ensure_capacity(u32 E);
    void rename_state_radix(const u32* eu, const u32* ev, u32 E, int threads, EngineStats* st);
    void rename_state_ubucket(const u32* eu, const u32* ev, u32 E, int threads, EngineStats* st);
    void seed_candidates(int threads);
    void peel(u32 K, u32 T, const std::vector<u8>& sched, int threads, EngineStats* st);
    void peel_sorted(u32 K, u32 T, const std::vector<u8>& sched, int threads, EngineStats* st);
};

void CompletionEngine::ensure_capacity(u32 E) {
    if (eids_.size() < E) {
        eids_.resize(E);
        tau8_.resize(E);
    }
    if (stU_.size() < E) {
        stU_.resize(E);
        stV_.resize(E);
    }
    if (pairA_.size() < (size_t)E) {
        pairA_.resize(E);
        pairB_.resize(E);
    }
}

// Stable LSD radix sort of (edge_id << 32 | key) by the low 32 bits.
// 3 passes of 10 bits; returns the sorted buffer (src or dst).
static constexpr u32 RBITS = 10;
static constexpr u32 RBINS = 1u << RBITS;
static inline u32 radix_bits(u64 v, int shift) { return (u32)((v >> shift) & (RBINS - 1)); }

static u64* radix_sort_pairs(u64* src, u64* dst, u32 n, int threads) {
    if (n == 0) return src;
    if (threads < 1) threads = 1;
    if ((u32)threads > n) threads = (int)n;
    std::vector<u32> hist((size_t)threads * RBINS, 0);
    std::vector<u32> pos(RBINS, 0), off((size_t)threads * RBINS, 0);
    std::vector<u32> start((size_t)threads + 1, 0);
    const u32 chunk = (n + (u32)threads - 1) / (u32)threads;
    for (int t = 0; t < threads; ++t) start[(size_t)t] = (u32)t * chunk;
    start[(size_t)threads] = n;
    auto run_pass = [&](int shift, u64* in, u64* out) {
        std::fill(hist.begin(), hist.end(), 0);
        auto body = [&](int tid) {
            pin_tid(tid);
            u32 lo = start[(size_t)tid], hi = std::min(n, start[(size_t)tid + 1]);
            u32* h = &hist[(size_t)tid * RBINS];
            for (u32 i = lo; i < hi; ++i) ++h[radix_bits(in[i], shift)];
        };
        std::vector<kthread> ts;
        for (int i = 1; i < threads; ++i) ts.emplace_back(body, i);
        body(0);
        for (auto& t : ts) t.join();
        u32 sum = 0;
        for (u32 b = 0; b < RBINS; ++b) {
            u32 cnt = 0;
            for (int t = 0; t < threads; ++t) cnt += hist[(size_t)t * RBINS + b];
            pos[b] = sum;
            sum += cnt;
            u32 cur = pos[b];
            for (int t = 0; t < threads; ++t) {
                off[(size_t)t * RBINS + b] = cur;
                cur += hist[(size_t)t * RBINS + b];
            }
        }
        auto scatter = [&](int tid) {
            pin_tid(tid);
            u32 lo = start[(size_t)tid], hi = std::min(n, start[(size_t)tid + 1]);
            u32* o = &off[(size_t)tid * RBINS];
            for (u32 i = lo; i < hi; ++i) {
                u64 v = in[i];
                out[o[radix_bits(v, shift)]++] = v;
            }
        };
        ts.clear();
        for (int i = 1; i < threads; ++i) ts.emplace_back(scatter, i);
        scatter(0);
        for (auto& t : ts) t.join();
    };
    run_pass(0, src, dst);
    run_pass(10, dst, src);
    run_pass(20, src, dst);
    return dst;
}

void CompletionEngine::rename_state_radix(const u32* eu, const u32* ev, u32 E, int threads,
                                          EngineStats* st) {
    const u64 KMASK = 0x1FFFFFFFull;
    const u32 T = (u32)std::max(1, threads);
    const u32 chunk = (E + T - 1) / T;
    std::vector<u32> start((size_t)T + 1, 0), counts((size_t)T, 0);

    u64 ts0 = now_ns();
    // ---------------- U side ----------------
    const size_t S = in_stride_;
    u32 orU = 0;
    for (u32 i = 0; i < E; ++i) {
        const u32 x = eu[(size_t)i * S];
        orU |= x;
        pairA_[(size_t)i] = ((u64)i << 32) | x;
    }
    range_or_ = orU;
    const u64* sortedU = radix_sort_pairs(pairA_.data(), pairB_.data(), E, threads);
    u64 ts1 = now_ns();
    std::memset(stU_.data(), 0, sizeof(u64) * (size_t)E);
    for (u32 t = 0; t < T; ++t) start[t] = t * chunk;
    start[T] = E;
    auto count_body = [&](u32 tid) {
        pin_tid((int)tid);
        u32 lo = start[tid], hi = std::min(E, start[tid + 1]);
        u32 c = 0;
        for (u32 i = lo; i < hi; ++i) {
            u64 k = sortedU[i] & KMASK;
            if (i == 0 || k != (sortedU[i - 1] & KMASK)) ++c;
        }
        counts[tid] = c;
    };
    {
        std::vector<kthread> ts;
        for (u32 t = 1; t < T; ++t) ts.emplace_back(count_body, t);
        count_body(0);
        for (auto& th : ts) th.join();
    }
    {
        counts.resize((size_t)T + 1);
        u32 acc = 0;
        for (u32 t = 0; t < T; ++t) { u32 c = counts[t]; counts[t] = acc; acc += c; }
        counts[T] = acc;
    }
    auto scan_body = [&](u32 tid) {
        pin_tid((int)tid);
        u32 lo = start[tid], hi = std::min(E, start[tid + 1]);
        u32 id = (lo > 0 && (sortedU[lo] & KMASK) == (sortedU[lo - 1] & KMASK))
                     ? counts[tid] - 1
                     : counts[tid];
        u32 i = lo;
        while (i < hi) {
            u64 k = sortedU[i] & KMASK;
            u64 xacc = sortedU[i] >> 32;
            u32 deg = 1;
            u32 j = i + 1;
            while (j < hi && (sortedU[j] & KMASK) == k) {
                xacc ^= sortedU[j] >> 32;
                ++deg;
                ++j;
            }
            bool cont_lo = (i == lo && lo > 0 && (sortedU[lo - 1] & KMASK) == k);
            bool cont_hi = (j == hi && hi < E && (sortedU[hi] & KMASK) == k);
            if (cont_lo || cont_hi) {
                node_add_xor_atomic(&stU_[id], deg, (u32)xacc);
            } else {
                stU_[id] = node_make(deg, (u32)xacc);
            }
            for (u32 q = i; q < j; ++q) eids_[(size_t)(sortedU[q] >> 32)].u = id;
            ++id;
            i = j;
        }
    };
    {
        std::vector<kthread> ts;
        for (u32 t = 1; t < T; ++t) ts.emplace_back(scan_body, t);
        scan_body(0);
        for (auto& th : ts) th.join();
    }
    nU_ = counts[T];

    // ---------------- V side ----------------
    u32 orV = 0;
    for (u32 e = 0; e < E; ++e) {
        const u32 y = ev[(size_t)e * S];
        orV |= y;
        pairA_[(size_t)e] = ((u64)e << 32) | y;
    }
    range_or_ |= orV;
    const u64* sortedV = radix_sort_pairs(pairA_.data(), pairB_.data(), E, threads);
    u64 ts2 = now_ns();
    std::memset(stV_.data(), 0, sizeof(u64) * (size_t)E);
    for (u32 t = 0; t < T; ++t) start[t] = t * chunk;
    start[T] = E;
    auto count_body_v = [&](u32 tid) {
        pin_tid((int)tid);
        u32 lo = start[tid], hi = std::min(E, start[tid + 1]);
        u32 c = 0;
        for (u32 i = lo; i < hi; ++i) {
            u64 k = sortedV[i] & KMASK;
            if (i == 0 || k != (sortedV[i - 1] & KMASK)) ++c;
        }
        counts[tid] = c;
    };
    auto scan_body_v = [&](u32 tid) {
        pin_tid((int)tid);
        u32 lo = start[tid], hi = std::min(E, start[tid + 1]);
        u32 id = (lo > 0 && (sortedV[lo] & KMASK) == (sortedV[lo - 1] & KMASK))
                     ? counts[tid] - 1
                     : counts[tid];
        u32 i = lo;
        while (i < hi) {
            u64 k = sortedV[i] & KMASK;
            u64 xacc = sortedV[i] >> 32;
            u32 deg = 1;
            u32 j = i + 1;
            while (j < hi && (sortedV[j] & KMASK) == k) {
                xacc ^= sortedV[j] >> 32;
                ++deg;
                ++j;
            }
            bool cont_lo = (i == lo && lo > 0 && (sortedV[lo - 1] & KMASK) == k);
            bool cont_hi = (j == hi && hi < E && (sortedV[hi] & KMASK) == k);
            if (cont_lo || cont_hi) {
                node_add_xor_atomic(&stV_[id], deg, (u32)xacc);
            } else {
                stV_[id] = node_make(deg, (u32)xacc);
            }
            for (u32 q = i; q < j; ++q) eids_[(size_t)(sortedV[q] >> 32)].v = id;
            ++id;
            i = j;
        }
    };
    {
        std::vector<kthread> ts;
        for (u32 t = 1; t < T; ++t) ts.emplace_back(count_body_v, t);
        count_body_v(0);
        for (auto& th : ts) th.join();
    }
    {
        counts.resize((size_t)T + 1);
        u32 acc = 0;
        for (u32 t = 0; t < T; ++t) { u32 c = counts[t]; counts[t] = acc; acc += c; }
        counts[T] = acc;
    }
    {
        std::vector<kthread> ts;
        for (u32 t = 1; t < T; ++t) ts.emplace_back(scan_body_v, t);
        scan_body_v(0);
        for (auto& th : ts) th.join();
    }
    nV_ = counts[T];
    u64 ts3 = now_ns();
    st->insert_ns = ts1 - ts0;
    st->assign_ns = ts2 - ts1;
    st->lookup_ns = ts3 - ts2;
}


// SNR-002 H1: the authentic Tail list contains exactly one contiguous run per
// next-side U bucket (u >> 15). U is renamed with a worker-private 2^15-entry
// local map indexed by the low 15 bits; V keeps the stable radix reference.
void CompletionEngine::rename_state_ubucket(const u32* eu, const u32* ev, u32 E, int threads,
                                            EngineStats* st) {
    const u32 NSHIFT = 15;          // high 14 bits select the U bucket
    const u32 NBUCK = 1u << 14;     // 16,384 possible U buckets
    const u32 KMASK = (1u << 15) - 1;  // low 15 bits index the local map
    const u32 KMAP = 1u << 15;      // 32,768 entries = 128 KiB per worker
    const u32 T = (u32)std::max(1, threads);

    struct Run { u32 start, len, bucket, uniq, base; };
    std::vector<Run> runs;
    runs.reserve(NBUCK);
    std::vector<u8> seen(NBUCK, 0);
    u64 t0 = now_ns();
    u32 i = 0;
    bool repeated = false;
    while (i < E) {
        u32 b = eu[i] >> NSHIFT;
        if (b >= NBUCK) { repeated = true; break; }
        u32 j = i + 1;
        while (j < E && (eu[j] >> NSHIFT) == b) ++j;
        runs.push_back(Run{i, j - i, b, 0, 0});
        if (seen[b]) repeated = true;
        seen[b] = 1;
        i = j;
    }
    if (repeated || runs.empty()) {
        st->ubucket_used = false;
        rename_state_radix(eu, ev, E, threads, st);
        return;
    }
    st->ubucket_used = true;
    st->ubucket_runs = (u32)runs.size();
    u64 t1 = now_ns();

    std::vector<std::vector<u32>> maps((size_t)T, std::vector<u32>(KMAP, UINT32_MAX));
    std::vector<std::vector<u32>> touched((size_t)T);
    for (auto& v : touched) v.reserve(32768);
    auto count_body = [&](u32 tid) {
        pin_tid((int)tid);
        auto& map = maps[tid];
        auto& touch = touched[tid];
        for (u32 r = tid; r < (u32)runs.size(); r += T) {
            Run& run = runs[r];
            u32 uniq = 0;
            for (u32 e = run.start; e < run.start + run.len; ++e) {
                u32 k = eu[e] & KMASK;
                if (map[k] == UINT32_MAX) {
                    map[k] = 1;
                    touch.push_back(k);
                    ++uniq;
                }
            }
            run.uniq = uniq;
            for (u32 k : touch) map[k] = UINT32_MAX;
            touch.clear();
        }
    };
    {
        std::vector<kthread> ts;
        for (u32 t = 1; t < T; ++t) ts.emplace_back(count_body, t);
        count_body(0);
        for (auto& th : ts) th.join();
    }
    u32 total = 0;
    for (auto& r : runs) { r.base = total; total += r.uniq; }
    nU_ = total;
    if (nU_ > E) {
        bad_.store(true, std::memory_order_relaxed);
        return;
    }
    std::memset(stU_.data(), 0, sizeof(u64) * (size_t)E);
    auto assign_body = [&](u32 tid) {
        pin_tid((int)tid);
        auto& map = maps[tid];
        auto& touch = touched[tid];
        for (u32 r = tid; r < (u32)runs.size(); r += T) {
            const Run& run = runs[r];
            u32 local = 0;
            for (u32 e = run.start; e < run.start + run.len; ++e) {
                u32 k = eu[e] & KMASK;
                u32 slot = map[k];
                if (slot == UINT32_MAX) {
                    slot = local++;
                    map[k] = slot;
                    touch.push_back(k);
                    stU_[run.base + slot] = 0;
                }
                u32 id = run.base + slot;
                u64 v = stU_[id];
                stU_[id] = node_make(node_deg(v) + 1, node_acc(v) ^ e);
                eids_[e].u = id;
            }
            for (u32 k : touch) map[k] = UINT32_MAX;
            touch.clear();
        }
    };
    {
        std::vector<kthread> ts;
        for (u32 t = 1; t < T; ++t) ts.emplace_back(assign_body, t);
        assign_body(0);
        for (auto& th : ts) th.join();
    }
    u64 t3 = now_ns();

    // ---------------- V side: unchanged stable radix ----------------
    const u64 VKMASK = 0x1FFFFFFFull;
    const u32 chunk = (E + T - 1) / T;
    std::vector<u32> start((size_t)T + 1, 0), counts((size_t)T, 0);
    for (u32 e = 0; e < E; ++e) pairA_[(size_t)e] = ((u64)e << 32) | ev[e];
    const u64* sortedV = radix_sort_pairs(pairA_.data(), pairB_.data(), E, threads);
    std::memset(stV_.data(), 0, sizeof(u64) * (size_t)E);
    for (u32 t = 0; t < T; ++t) start[t] = t * chunk;
    start[T] = E;
    auto count_body_v = [&](u32 tid) {
        pin_tid((int)tid);
        u32 lo = start[tid], hi = std::min(E, start[tid + 1]);
        u32 c = 0;
        for (u32 i = lo; i < hi; ++i) {
            u64 k = sortedV[i] & VKMASK;
            if (i == 0 || k != (sortedV[i - 1] & VKMASK)) ++c;
        }
        counts[tid] = c;
    };
    auto scan_body_v = [&](u32 tid) {
        pin_tid((int)tid);
        u32 lo = start[tid], hi = std::min(E, start[tid + 1]);
        u32 id = (lo > 0 && (sortedV[lo] & VKMASK) == (sortedV[lo - 1] & VKMASK))
                     ? counts[tid] - 1
                     : counts[tid];
        u32 i = lo;
        while (i < hi) {
            u64 k = sortedV[i] & VKMASK;
            u64 xacc = sortedV[i] >> 32;
            u32 deg = 1;
            u32 j = i + 1;
            while (j < hi && (sortedV[j] & VKMASK) == k) {
                xacc ^= sortedV[j] >> 32;
                ++deg;
                ++j;
            }
            bool cont_lo = (i == lo && lo > 0 && (sortedV[lo - 1] & VKMASK) == k);
            bool cont_hi = (j == hi && hi < E && (sortedV[hi] & VKMASK) == k);
            if (cont_lo || cont_hi) {
                node_add_xor_atomic(&stV_[id], deg, (u32)xacc);
            } else {
                stV_[id] = node_make(deg, (u32)xacc);
            }
            for (u32 q = i; q < j; ++q) eids_[(size_t)(sortedV[q] >> 32)].v = id;
            ++id;
            i = j;
        }
    };
    {
        std::vector<kthread> ts;
        for (u32 t = 1; t < T; ++t) ts.emplace_back(count_body_v, t);
        count_body_v(0);
        for (auto& th : ts) th.join();
    }
    {
        counts.resize((size_t)T + 1);
        u32 acc = 0;
        for (u32 t = 0; t < T; ++t) { u32 c = counts[t]; counts[t] = acc; acc += c; }
        counts[T] = acc;
    }
    {
        std::vector<kthread> ts;
        for (u32 t = 1; t < T; ++t) ts.emplace_back(scan_body_v, t);
        scan_body_v(0);
        for (auto& th : ts) th.join();
    }
    nV_ = counts[T];
    u64 t5 = now_ns();
    st->insert_ns = t1 - t0;       // run discovery
    st->assign_ns = t3 - t1;       // U count + prefix + assign
    st->lookup_ns = t5 - t3;       // V radix total
    st->ubucket_ns = t3 - t0;      // U bucket path total
    st->vradix_ns = t5 - t3;       // V radix total
}

void CompletionEngine::seed_candidates(int threads) {
    std::vector<kthread> ts;
    std::vector<std::vector<u32>> local0((size_t)threads), local1((size_t)threads);
    auto body = [&](int tid) {
        pin_tid(tid);
        auto& l0 = local0[(size_t)tid];
        auto& l1 = local1[(size_t)tid];
        for (u32 i = (u32)tid; i < nU_; i += (u32)threads)
            if (node_deg(stU_[i]) == 1) l0.push_back(i);
        for (u32 i = (u32)tid; i < nV_; i += (u32)threads)
            if (node_deg(stV_[i]) == 1) l1.push_back(i);
    };
    for (int i = 1; i < threads; ++i) ts.emplace_back(body, i);
    body(0);
    for (auto& t : ts) t.join();
    cand_[0].clear();
    cand_[1].clear();
    for (int t = 0; t < threads; ++t) {
        cand_[0].insert(cand_[0].end(), local0[(size_t)t].begin(), local0[(size_t)t].end());
        cand_[1].insert(cand_[1].end(), local1[(size_t)t].begin(), local1[(size_t)t].end());
    }
}

struct ThreadCtx {
    u64 pops = 0;
    u64 pushes = 0;
};


// Sorted-frontier variant: build (far_id, edge_id) updates, sort by far_id,
// then let one thread own each far-id range. No far-state atomics, and the far
// state is touched in id order.
void CompletionEngine::peel_sorted(u32 K, u32 T, const std::vector<u8>& sched, int threads,
                                   EngineStats* st) {
    push_[0].resize((size_t)threads);
    push_[1].resize((size_t)threads);
    upd_.resize((size_t)threads);
    for (auto& v : push_[0]) v.clear();
    for (auto& v : push_[1]) v.clear();
    for (auto& v : upd_) v.clear();
    u64 pops = 0, pushes = 0;
    u32 maxfront = 0;
    st->frontier_sizes.clear();

    SpinBarrier bar((u32)threads);
    std::vector<ThreadCtx> ctx((size_t)threads);
    std::vector<kthread> ts;
    auto body = [&](int tid) {
        pin_tid(tid);
        for (u32 t = K; t < T; ++t) {
            const u32 s = sched[t] & 1;
            if (tid == 0) {
                cur_.swap(cand_[s]);
                cand_[s].clear();
                for (auto& v : push_[0]) v.clear();
                for (auto& v : push_[1]) v.clear();
                st->frontier_sizes.push_back((u32)cur_.size());
            }
            bar.wait();
            const u32 other = s ^ 1;
            auto& own = (s == 0) ? stU_ : stV_;
            const EdgeId* far_id = eids_.data();
            auto& myupd = upd_[(size_t)tid];
            myupd.clear();
            const size_t n = cur_.size();
            const size_t lo = n * (size_t)tid / (size_t)threads;
            const size_t hi = n * (size_t)(tid + 1) / (size_t)threads;
            u32 local_pops = 0;
            for (size_t i = lo; i < hi; ++i) {
                u32 a = cur_[i];
                u64 na = own[a];
                if (node_deg(na) != 1) continue;
                ++local_pops;
                u32 e = node_acc(na);
                if (e >= st->E) {
                    bad_.store(true, std::memory_order_relaxed);
                    continue;
                }
                own[a] = 0;
                tau8_[e] = (u8)t;
                u32 b = (s == 0) ? far_id[e].v : far_id[e].u;
                myupd.push_back(((u64)e << 32) | b);
            }
            ctx[(size_t)tid].pops = local_pops;
            bar.wait();
            // Concatenate the per-thread update vectors, then sort by far id.
            u32 total = 0;
            if (tid == 0) {
                for (int i = 0; i < threads; ++i) {
                    pops += ctx[(size_t)i].pops;
                    total += (u32)upd_[(size_t)i].size();
                }
                u32 off = 0;
                for (int i = 0; i < threads; ++i) {
                    auto& v = upd_[(size_t)i];
                    std::memcpy(pairA_.data() + off, v.data(), v.size() * sizeof(u64));
                    off += (u32)v.size();
                }
                // store total in ctx[0] for the other threads
                ctx[0].pops = 0;  // reused as total slot
                ctx[0].pushes = total;
            }
            bar.wait();
            total = (u32)ctx[0].pushes;
            if (tid == 0 && total > 1)
                radix_sort_pairs(pairA_.data(), pairB_.data(), total, 1);
            bar.wait();
            const u64* sorted = (total > 1) ? pairB_.data() : pairA_.data();
            // Each thread owns a contiguous far-id range and applies all
            // updates for that range without atomics.
            const u32 farN = (other == 0) ? nU_ : nV_;
            auto& farst = (other == 0) ? stU_ : stV_;
            auto& mypush = push_[other][(size_t)tid];
            const u32 b_lo = (u32)((u64)farN * (u64)tid / (u64)threads);
            const u32 b_hi = (u32)((u64)farN * (u64)(tid + 1) / (u64)threads);
            u32 lo_i = 0, hi_i = 0;
            // lower_bound by b
            {
                u32 a = 0, b = total;
                while (a < b) { u32 m = (a + b) / 2; if ((u32)sorted[m] < b_lo) a = m + 1; else b = m; }
                lo_i = a;
            }
            {
                u32 a = 0, b = total;
                while (a < b) { u32 m = (a + b) / 2; if ((u32)sorted[m] < b_hi) a = m + 1; else b = m; }
                hi_i = a;
            }
            u32 i = lo_i;
            while (i < hi_i) {
                u32 b = (u32)sorted[i];
                u32 j = i + 1;
                u64 xacc = (u32)(sorted[i] >> 32);
                u32 cnt = 1;
                while (j < hi_i && (u32)sorted[j] == b) {
                    xacc ^= (u32)(sorted[j] >> 32);
                    ++cnt;
                    ++j;
                }
                if (b >= farN) { bad_.store(true, std::memory_order_relaxed); i = j; continue; }
                u64 nb = farst[b];
                u32 nd = node_deg(nb);
                if (nd < cnt) {
                    bad_.store(true, std::memory_order_relaxed);
                } else {
                    nd -= cnt;
                    farst[b] = node_make(nd, node_acc(nb) ^ (u32)xacc);
                    if (nd == 1) mypush.push_back(b);
                }
                i = j;
            }
            bar.wait();
            if (tid == 0) {
                u64 pp = 0;
                for (int i = 0; i < threads; ++i) pp += push_[other][(size_t)i].size();
                pushes += pp;
                for (int i = 0; i < threads; ++i) {
                    auto& v = push_[other][(size_t)i];
                    cand_[other].insert(cand_[other].end(), v.begin(), v.end());
                }
            }
            bar.wait();
        }
    };
    for (int i = 1; i < threads; ++i) ts.emplace_back(body, i);
    body(0);
    for (auto& t : ts) t.join();
    st->pops = pops;
    st->pushes = pushes;
    for (u32 f : st->frontier_sizes) maxfront = std::max(maxfront, f);
    st->max_frontier = maxfront;
}

void CompletionEngine::peel(u32 K, u32 T, const std::vector<u8>& sched, int threads,
                            EngineStats* st) {
    push_[0].resize((size_t)threads);
    push_[1].resize((size_t)threads);
    for (auto& v : push_[0]) v.clear();
    for (auto& v : push_[1]) v.clear();
    u64 pops = 0, pushes = 0;
    u32 maxfront = 0;
    st->frontier_sizes.clear();

    SpinBarrier bar((u32)threads);
    std::vector<ThreadCtx> ctx((size_t)threads);
    std::vector<kthread> ts;
    auto body = [&](int tid) {
        pin_tid(tid);
        for (u32 t = K; t < T; ++t) {
            const u32 s = sched[t] & 1;
            if (tid == 0) {
                cur_.swap(cand_[s]);
                cand_[s].clear();
                for (auto& v : push_[0]) v.clear();
                for (auto& v : push_[1]) v.clear();
                st->frontier_sizes.push_back((u32)cur_.size());
            }
            bar.wait();
            const u32 other = s ^ 1;
            auto& mypush = push_[other][(size_t)tid];
            const size_t n = cur_.size();
            const size_t lo = n * (size_t)tid / (size_t)threads;
            const size_t hi = n * (size_t)(tid + 1) / (size_t)threads;
            auto& own = (s == 0) ? stU_ : stV_;
            auto& farst = (other == 0) ? stU_ : stV_;
            u32 local_pops = 0;
            for (size_t i = lo; i < hi; ++i) {
                u32 a = cur_[i];
                u64 na = own[a];
                if (node_deg(na) != 1) continue;
                ++local_pops;
                u32 e = node_acc(na);
                if (e >= st->E) {
                    bad_.store(true, std::memory_order_relaxed);
                    continue;
                }
                tau8_[e] = (u8)t;
                u32 b = (s == 0) ? eids_[e].v : eids_[e].u;
                u32 nd = node_sub_xor_atomic(&farst[b], e);
                if (nd == 1) mypush.push_back(b);
            }
            ctx[(size_t)tid].pops = local_pops;
            bar.wait();
            if (tid == 0) {
                u64 rp = 0, pp = 0;
                for (int i = 0; i < threads; ++i) {
                    rp += ctx[(size_t)i].pops;
                    pp += push_[other][(size_t)i].size();
                }
                pops += rp;
                pushes += pp;
                for (int i = 0; i < threads; ++i) {
                    auto& v = push_[other][(size_t)i];
                    cand_[other].insert(cand_[other].end(), v.begin(), v.end());
                }
            }
            bar.wait();
        }
    };
    for (int i = 1; i < threads; ++i) ts.emplace_back(body, i);
    body(0);
    for (auto& t : ts) t.join();
    st->pops = pops;
    st->pushes = pushes;
    for (u32 f : st->frontier_sizes) maxfront = std::max(maxfront, f);
    st->max_frontier = maxfront;
}

bool CompletionEngine::run(const u32* eu, const u32* ev, u32 E, u32 K, u32 T,
                           const std::vector<u8>& sched, int threads, EngineStats* stats,
                           std::vector<u32>* outU, std::vector<u32>* outV, std::string* err) {
    if (threads < 1) threads = 1;
    if (K > T || T > 255) {
        if (err) *err = "invalid K/T (T must be <= 255)";
        return false;
    }
    ensure_capacity(E);
    g_pin = &pin_order_;
    ticks_.store(0, std::memory_order_relaxed);
    g_ticks = &ticks_;
    const u64 self_t0 = thread_ticks_now();
    pin_tid(0);
    bad_.store(false);
    std::memset(tau8_.data(), 0xFF, E);

    double cpu0 = process_cpu_seconds();
    u64 t0 = now_ns();
    range_or_ = 0;
    if (rename_mode_ == "ubucket" && in_stride_ == 1 && !validate_range_)
        rename_state_ubucket(eu, ev, E, threads, stats);
    else rename_state_radix(eu, ev, E, threads, stats);
    if (validate_range_ && (range_or_ & ~EDGE_MASK)) {
        if (err) *err = "cut endpoint outside the 29-bit node range (padding or corrupt record)";
        g_ticks = nullptr;
        return false;
    }
    u64 t1 = now_ns();
    seed_candidates(threads);
    u64 t3 = now_ns();
    stats->E = E;
    stats->K = K;
    stats->T = T;
    stats->nU = nU_;
    stats->nV = nV_;
    if (peel_mode_ == "sorted") peel_sorted(K, T, sched, threads, stats);
    else peel(K, T, sched, threads, stats);
    u64 t4 = now_ns();
    if (bad_.load()) {
        if (err) *err = "edge id outside range at a degree-1 node";
        g_ticks = nullptr;
        return false;
    }
    // Parallel compaction: count survivors per contiguous chunk, prefix, then
    // write the survivors in input order.
    const u32 TC = (u32)threads;
    const u32 chunk = (E + TC - 1) / TC;
    std::vector<u32> cnt((size_t)TC + 1, 0);
    {
        std::vector<kthread> ts;
        auto body = [&](u32 tid) {
            pin_tid((int)tid);
            u32 lo = tid * chunk, hi = std::min(E, lo + chunk);
            u32 c = 0;
            for (u32 e = lo; e < hi; ++e) c += (tau8_[e] == 0xFF);
            cnt[tid] = c;
        };
        for (u32 t = 1; t < TC; ++t) ts.emplace_back(body, t);
        body(0);
        for (auto& th : ts) th.join();
    }
    {
        u32 acc = 0;
        for (u32 t = 0; t < TC; ++t) { u32 c = cnt[t]; cnt[t] = acc; acc += c; }
        cnt[TC] = acc;
    }
    u32 survivors = cnt[TC];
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
        };
        for (u32 t = 1; t < TC; ++t) ts.emplace_back(body, t);
        body(0);
        for (auto& th : ts) th.join();
    }
    u64 t5 = now_ns();
    stats->rename_ns = t1 - t0;
    stats->init_ns = 0;
    stats->seed_ns = t3 - t1;
    stats->peel_ns = t4 - t3;
    stats->compact_ns = t5 - t4;
    stats->round_counts.assign(T > K ? (T - K) + 1 : 1, 0);
    for (u32 e = 0; e < E; ++e) {
        u32 t = tau8_[e];
        if (t == 0xFF) ++stats->round_counts[stats->round_counts.size() - 1];
        else if (t >= K && t < T) ++stats->round_counts[t - K];
    }
    if (collect_tau_) {
        stats->tau.resize(E);
        for (u32 e = 0; e < E; ++e) stats->tau[e] = (tau8_[e] == 0xFF) ? UINT32_MAX : tau8_[e];
    } else {
        stats->tau.clear();
    }
    stats->cpu_s = process_cpu_seconds() - cpu0;
    stats->core_ticks = ticks_.load(std::memory_order_relaxed) + (thread_ticks_now() - self_t0);
    g_ticks = nullptr;
    stats->peak_rss_mb = peak_rss_mb();
    return true;
}

void CompletionEngine::set_pin_mode(const std::string& mode, int threads) {
    if (mode.empty() || mode == "none") {
        pin_order_.clear();
        g_pin = &pin_order_;
        return;
    }
    Topology t = read_topology();
    pin_order_ = cpu_order(t, mode, threads);
    g_pin = &pin_order_;
}

// ---------------------------------------------------------------- selfcheck

static std::vector<u8> schedule_vector(const std::string& kind, u32 T, std::mt19937_64& rng) {
    std::vector<u8> s(T);
    if (kind == "alt") {
        for (u32 t = 0; t < T; ++t) s[t] = (u8)(t & 1);
    } else if (kind == "altv") {
        for (u32 t = 0; t < T; ++t) s[t] = (u8)(1 - (t & 1));
    } else {
        for (u32 t = 0; t < T; ++t) s[t] = (u8)(rng() & 1);
    }
    return s;
}

void CompletionEngine::selfcheck(u32 cases, u64 seed, u32 threads) {
    std::mt19937_64 rng(seed);
    u32 fails = 0;
    for (u32 c = 0; c < cases; ++c) {
        const u32 nU = 2 + (u32)(rng() % 62);
        const u32 nV = 2 + (u32)(rng() % 62);
        u32 E = 1 + (u32)(rng() % 220);
        const u32 T = 1 + (u32)(rng() % 50);
        const u32 K = (u32)(rng() % (T + 1));
        std::string kind;
        switch (c % 3) {
            case 0: kind = "alt"; break;
            case 1: kind = "altv"; break;
            default: kind = "rand"; break;
        }
        std::vector<u8> sched = schedule_vector(kind, T, rng);
        std::vector<u32> eu(E), ev(E);
        const u32 mode = c % 5;
        for (u32 e = 0; e < E; ++e) {
            if (mode == 0 || mode == 1) {
                eu[e] = (u32)(rng() % nU);
                ev[e] = (u32)(rng() % nV);
            } else if (mode == 2) {
                eu[e] = (u32)(rng() % nU);
                ev[e] = (u32)(rng() % nV);
                if (e > 2 && (rng() % 4)) {
                    eu[e] = eu[e - 1];
                    ev[e] = (e & 1) ? (u32)(rng() % nV) : ev[e - 1];
                }
            } else if (mode == 3) {
                eu[e] = (u32)(rng() % 2);
                ev[e] = (u32)(rng() % nV);
            } else {
                eu[e] = (u32)(rng() % std::min<u32>(nU, 8));
                ev[e] = (u32)(rng() % std::min<u32>(nV, 8));
            }
        }
        std::vector<u32> tau;
        reference_peel(eu, ev, nU, nV, sched, 0, T, tau);
        std::vector<u32> leu, lev;
        for (u32 e = 0; e < E; ++e)
            if (tau[e] >= K) {
                leu.push_back(eu[e]);
                lev.push_back(ev[e]);
            }
        CompletionEngine eng;
        eng.set_collect_tau(true);
        eng.set_peel_mode(getenv("KEYSTONE_PEEL") ? getenv("KEYSTONE_PEEL") : "atomic");
        EngineStats st;
        std::vector<u32> ou, ov;
        std::string err;
        if (!eng.run(leu.data(), lev.data(), (u32)leu.size(), K, T, sched, (int)threads, &st,
                     &ou, &ov, &err)) {
            std::fprintf(stderr, "selfcheck case %u run failed: %s\n", c, err.c_str());
            ++fails;
            continue;
        }
        std::vector<u32> live_ids;
        for (u32 e = 0; e < E; ++e)
            if (tau[e] >= K) live_ids.push_back(e);
        bool ok = live_ids.size() == leu.size() && st.survivors == ou.size() &&
                  st.tau.size() == leu.size();
        if (ok) {
            for (size_t i = 0; i < live_ids.size() && ok; ++i) {
                u32 e = live_ids[i];
                if (st.tau[i] != tau[e]) ok = false;
            }
            u32 si = 0;
            for (size_t i = 0; i < live_ids.size() && ok; ++i) {
                u32 e = live_ids[i];
                if (tau[e] == UINT32_MAX) {
                    if (si >= ou.size() || ou[si] != eu[e] || ov[si] != ev[e]) ok = false;
                    ++si;
                }
            }
            if (si != ou.size()) ok = false;
        }
        if (!ok) {
            std::fprintf(stderr,
                         "selfcheck MISMATCH case %u nU=%u nV=%u E=%u K=%u T=%u sched=%s "
                         "(survivors %u/%zu)\n",
                         c, nU, nV, E, K, T, kind.c_str(), st.survivors, ou.size());
            int shown = 0;
            for (size_t i = 0; i < live_ids.size() && shown < 8; ++i) {
                u32 e = live_ids[i];
                if (i < st.tau.size() && st.tau[i] != tau[e]) {
                    std::fprintf(stderr, "  tau live_i=%zu edge=%u got=%u want=%u\n", i, e,
                                 st.tau[i], tau[e]);
                    ++shown;
                }
            }
            for (size_t i = 0; i < ou.size() && shown < 8; ++i) {
                if (i < live_ids.size() && (ou[i] != eu[live_ids[i]] || ov[i] != ev[live_ids[i]])) {
                    std::fprintf(stderr, "  out i=%zu got=(%u,%u) want=(%u,%u)\n", i, ou[i], ov[i],
                                 eu[live_ids[i]], ev[live_ids[i]]);
                    ++shown;
                }
            }
            ++fails;
        }
    }
    std::printf("selfcheck: %u cases, %u failures (seed %llu)\n", cases, fails,
                (unsigned long long)seed);
    if (fails) std::exit(1);
}

// ---------------------------------------------------------------- CLI

static void usage() {
    std::printf(
        "keystone — exact CPU continuation for a partially trimmed Cuckaroo29s graph\n"
        "\n"
        "usage:\n"
        "  keystone run --input LIST --K K [--count E] [--T 50] [--sched alt|altv]\n"
        "               [--threads T] [--reps R] [--pin none|physical|smt|l3:N|cpus:LIST]\n"
        "               [--out FINAL] [--json FILE]\n"
        "  keystone selfcheck [--cases N] [--seed S] [--threads T]\n"
        "  keystone compare --a FILE --b FILE [--an N] [--bn M]\n"
        "  keystone topo\n"
        "\n"
        "LIST/FINAL are raw little-endian uint2 arrays (u32 u, u32 v), 8 B/edge.\n"
        "K is the first half-round the host completes; production K is even and\n"
        "the GPU has completed half-rounds 0..K-1. T=50 is the gate horizon.\n");
}

static bool load_list(const char* path, std::vector<u32>& u, std::vector<u32>& v, u32 count) {
    std::vector<u8> raw;
    if (!read_file(path, raw)) {
        std::fprintf(stderr, "cannot read %s\n", path);
        return false;
    }
    if (raw.size() % 8 != 0) {
        std::fprintf(stderr, "%s size %zu is not a multiple of 8\n", path, raw.size());
        return false;
    }
    u32 n = (u32)(raw.size() / 8);
    if (count != UINT32_MAX && count != n) {
        std::fprintf(stderr, "%s has %u edges, --count says %u\n", path, n, count);
        return false;
    }
    u.resize(n);
    v.resize(n);
    for (u32 i = 0; i < n; ++i) {
        std::memcpy(&u[i], raw.data() + (size_t)i * 8, 4);
        std::memcpy(&v[i], raw.data() + (size_t)i * 8 + 4, 4);
        if (u[i] > EDGE_MASK || v[i] > EDGE_MASK) {
            std::fprintf(stderr, "%s edge %u endpoint out of mask: %u %u\n", path, i, u[i], v[i]);
            return false;
        }
    }
    return true;
}

static void write_list(const char* path, const std::vector<u32>& u, const std::vector<u32>& v) {
    std::vector<u8> raw(u.size() * 8);
    for (size_t i = 0; i < u.size(); ++i) {
        std::memcpy(raw.data() + i * 8, &u[i], 4);
        std::memcpy(raw.data() + i * 8 + 4, &v[i], 4);
    }
    if (!write_file(path, raw.data(), raw.size())) {
        std::fprintf(stderr, "cannot write %s\n", path);
        std::exit(2);
    }
}

static void topo_cmd() {
    Topology t = read_topology();
    std::printf("physical cores: %zu\n", t.cores.size());
    for (size_t i = 0; i < t.cores.size(); ++i) {
        std::printf("core %zu:", i);
        for (int c : t.cores[i]) std::printf(" %d", c);
        std::printf("\n");
    }
    std::printf("L3 domains: %zu\n", t.l3s.size());
    for (size_t i = 0; i < t.l3s.size(); ++i) {
        std::printf("l3 %zu:", i);
        for (int c : t.l3s[i]) std::printf(" %d", c);
        std::printf("\n");
    }
}

#ifndef KEYSTONE_LIBRARY
int main(int argc, char** argv) {
    if (argc < 2) {
        usage();
        return 1;
    }
    std::string cmd = argv[1];
    if (cmd == "sorttest") {
        u32 n = argc > 2 ? (u32)std::strtoul(argv[2], nullptr, 0) : 1000000;
        int th = argc > 3 ? std::atoi(argv[3]) : 4;
        std::vector<u64> a(n), b(n);
        std::mt19937_64 rng(1);
        for (u32 i = 0; i < n; ++i) a[i] = ((u64)(rng() % n) << 32) | (u32)(rng() % (n / 2 + 1));
        u64* sorted = radix_sort_pairs(a.data(), b.data(), n, th);
        u32 bad = 0;
        for (u32 i = 1; i < n; ++i) if ((u32)sorted[i] < (u32)sorted[i-1]) { ++bad; if (bad < 5) std::fprintf(stderr, "bad %u: %u < %u\n", i, (u32)sorted[i], (u32)sorted[i-1]); }
        std::printf("sorttest n=%u threads=%d bad=%u\n", n, th, bad);
        return bad ? 1 : 0;
    }
    if (cmd == "topo") {
        topo_cmd();
        return 0;
    }
    if (cmd == "selfcheck") {
        u32 cases = 200;
        u64 seed = 1;
        u32 threads = 1;
        for (int i = 2; i < argc; ++i) {
            std::string a = argv[i];
            if (a == "--cases" && i + 1 < argc) cases = (u32)std::strtoul(argv[++i], nullptr, 0);
            else if (a == "--seed" && i + 1 < argc) seed = std::strtoull(argv[++i], nullptr, 0);
            else if (a == "--threads" && i + 1 < argc) threads = (u32)std::strtoul(argv[++i], nullptr, 0);
            else { usage(); return 1; }
        }
        CompletionEngine::selfcheck(cases, seed, threads);
        return 0;
    }
    if (cmd == "compare") {
        const char *ap = nullptr, *bp = nullptr;
        u32 an = UINT32_MAX, bn = UINT32_MAX;
        for (int i = 2; i < argc; ++i) {
            std::string a = argv[i];
            if (a == "--a" && i + 1 < argc) ap = argv[++i];
            else if (a == "--b" && i + 1 < argc) bp = argv[++i];
            else if (a == "--an" && i + 1 < argc) an = (u32)std::strtoul(argv[++i], nullptr, 0);
            else if (a == "--bn" && i + 1 < argc) bn = (u32)std::strtoul(argv[++i], nullptr, 0);
            else { usage(); return 1; }
        }
        if (!ap || !bp) { usage(); return 1; }
        std::vector<u32> au, av, bu, bv;
        if (!load_list(ap, au, av, an) || !load_list(bp, bu, bv, bn)) return 2;
        ListDigest da, db;
        for (size_t i = 0; i < au.size(); ++i) da.add(au[i], av[i]);
        for (size_t i = 0; i < bu.size(); ++i) db.add(bu[i], bv[i]);
        bool same = da == db;
        std::printf("A: %zu edges sum=%016llx xor=%016llx\n", au.size(),
                    (unsigned long long)da.sum, (unsigned long long)da.xr);
        std::printf("B: %zu edges sum=%016llx xor=%016llx\n", bu.size(),
                    (unsigned long long)db.sum, (unsigned long long)db.xr);
        std::printf("%s\n", same ? "MULTISET MATCH" : "MULTISET MISMATCH");
        return same ? 0 : 1;
    }
    if (cmd == "run") {
        const char* input = nullptr;
        const char* out = nullptr;
        const char* json = nullptr;
        const char* tau_out = nullptr;
        u32 count = UINT32_MAX;
        u32 K = 30, T = 50, threads = 1, reps = 1;
        std::string sched_kind = "alt";
        std::string pin = "none";
        std::string engine = "radix";
        std::string peel = "sorted";
        std::string rename = "radix";
        for (int i = 2; i < argc; ++i) {
            std::string a = argv[i];
            if (a == "--input" && i + 1 < argc) input = argv[++i];
            else if (a == "--out" && i + 1 < argc) out = argv[++i];
            else if (a == "--json" && i + 1 < argc) json = argv[++i];
            else if (a == "--tau-out" && i + 1 < argc) tau_out = argv[++i];
            else if (a == "--count" && i + 1 < argc) count = (u32)std::strtoul(argv[++i], nullptr, 0);
            else if (a == "--K" && i + 1 < argc) K = (u32)std::strtoul(argv[++i], nullptr, 0);
            else if (a == "--T" && i + 1 < argc) T = (u32)std::strtoul(argv[++i], nullptr, 0);
            else if (a == "--threads" && i + 1 < argc) threads = (u32)std::strtoul(argv[++i], nullptr, 0);
            else if (a == "--reps" && i + 1 < argc) reps = (u32)std::strtoul(argv[++i], nullptr, 0);
            else if (a == "--sched" && i + 1 < argc) sched_kind = argv[++i];
            else if (a == "--pin" && i + 1 < argc) pin = argv[++i];
            else if (a == "--engine" && i + 1 < argc) engine = argv[++i];
            else if (a == "--peel" && i + 1 < argc) peel = argv[++i];
            else if (a == "--rename" && i + 1 < argc) rename = argv[++i];
            else { usage(); return 1; }
        }
        if (!input) { usage(); return 1; }
        std::vector<u32> eu, ev;
        if (!load_list(input, eu, ev, count)) return 2;
        std::vector<u8> sched;
        std::mt19937_64 rng(0);
        if (sched_kind == "alt") {
            sched.resize(T);
            for (u32 t = 0; t < T; ++t) sched[t] = (u8)(t & 1);
        } else if (sched_kind == "altv") {
            sched.resize(T);
            for (u32 t = 0; t < T; ++t) sched[t] = (u8)(1 - (t & 1));
        } else {
            std::fprintf(stderr, "unknown --sched %s\n", sched_kind.c_str());
            return 1;
        }
        CompletionEngine eng;
        eng.set_engine(engine);
        eng.set_peel_mode(peel);
        eng.set_rename_mode(rename);
        if (tau_out) eng.set_collect_tau(true);
        eng.set_pin_mode(pin, (int)threads);
        std::vector<u32> ou, ov;
        std::vector<double> walls, cpu_ms, rename_ms, seed_ms, peel_ms, compact_ms;
        std::vector<u32> survivors_v;
        EngineStats last;
        for (u32 r = 0; r < reps; ++r) {
            auto w0 = std::chrono::steady_clock::now();
            std::string err;
            EngineStats st;
            if (!eng.run(eu.data(), ev.data(), (u32)eu.size(), K, T, sched, (int)threads, &st,
                         &ou, &ov, &err)) {
                std::fprintf(stderr, "run failed: %s\n", err.c_str());
                return 2;
            }
            auto w1 = std::chrono::steady_clock::now();
            walls.push_back(seconds(w1 - w0));
            cpu_ms.push_back(st.cpu_s * 1e3);
            rename_ms.push_back(st.rename_ns / 1e6);
            seed_ms.push_back(st.seed_ns / 1e6);
            peel_ms.push_back(st.peel_ns / 1e6);
            compact_ms.push_back(st.compact_ns / 1e6);
            survivors_v.push_back(st.survivors);
            last = std::move(st);
        }
        auto median_of = [](std::vector<double>& v) {
            std::sort(v.begin(), v.end());
            return v.empty() ? 0.0 : v[v.size() / 2];
        };
        double wall_sum = 0.0, cpu_sum = 0.0;
        for (double x : walls) wall_sum += x;
        for (double x : cpu_ms) cpu_sum += x;
        double med = median_of(walls);
        double best = walls.empty() ? 0.0 : walls.front();
        double cpu_med = median_of(cpu_ms);
        double wall_mean = reps ? wall_sum / reps : 0.0;
        double cpu_mean = reps ? cpu_sum / reps : 0.0;
        double ren_med = median_of(rename_ms);
        double seed_med = median_of(seed_ms);
        double peel_med = median_of(peel_ms);
        double cmp_med = median_of(compact_ms);
        ListDigest dig;
        for (size_t i = 0; i < ou.size(); ++i) dig.add(ou[i], ov[i]);
        if (out) write_list(out, ou, ov);
        if (tau_out) {
            std::vector<u8> raw(last.tau.size() * 4);
            for (size_t i = 0; i < last.tau.size(); ++i) std::memcpy(raw.data() + i * 4, &last.tau[i], 4);
            if (!write_file(tau_out, raw.data(), raw.size())) {
                std::fprintf(stderr, "cannot write %s\n", tau_out);
                return 2;
            }
        }
        std::printf(
            "keystone K=%u T=%u E=%u threads=%u reps=%u survivors=%u "
            "wall_med_ms=%.3f wall_best_ms=%.3f ns_edge=%.3f rename_ms=%.2f "
            "[ins=%.2f asg=%.2f lkp=%.2f] init_ms=%.2f "
            "seed_ms=%.2f peel_ms=%.2f compact_ms=%.2f pops=%llu pushes=%llu maxfront=%u "
            "nU=%u nV=%u core_ms=%.1f rss_mb=%u ubucket=%u runs=%u ubsk_ms=%.2f vrad_ms=%.2f digest=%016llx/%016llx\n",
            K, T, (u32)eu.size(), threads, reps, last.survivors, med * 1e3, best * 1e3,
            med * 1e9 / std::max<u32>(1, (u32)eu.size()),
            ren_med, last.insert_ns / 1e6, last.assign_ns / 1e6,
            last.lookup_ns / 1e6, last.init_ns / 1e6, seed_med, peel_med,
            cmp_med, (unsigned long long)last.pops,
            (unsigned long long)last.pushes, last.max_frontier, last.nU, last.nV,
            cpu_mean, last.peak_rss_mb, (unsigned)last.ubucket_used, last.ubucket_runs,
            last.ubucket_ns / 1e6, last.vradix_ns / 1e6,
            (unsigned long long)dig.sum, (unsigned long long)dig.xr);
        if (json) {
            std::ofstream f(json);
            f << "{\n";
            f << "  \"K\": " << K << ", \"T\": " << T << ", \"E\": " << eu.size()
              << ", \"threads\": " << threads << ", \"reps\": " << reps
              << ", \"survivors\": " << last.survivors << ",\n";
            f << "  \"wall_med_s\": " << med << ", \"wall_best_s\": " << best
              << ", \"core_ms\": " << cpu_mean
              << ", \"core_ms_median\": " << cpu_med
              << ", \"wall_mean_s\": " << wall_mean << ",\n";
            f << "  \"rename_ms\": " << ren_med
              << ", \"seed_ms\": " << seed_med
              << ", \"peel_ms\": " << peel_med
              << ", \"compact_ms\": " << cmp_med << ",\n";
            f << "  \"pops\": " << last.pops << ", \"pushes\": " << last.pushes
              << ", \"max_frontier\": " << last.max_frontier << ",\n";
            f << "  \"nU\": " << last.nU << ", \"nV\": " << last.nV
              << ", \"peak_rss_mb\": " << last.peak_rss_mb
              << ", \"ubucket_used\": " << (last.ubucket_used ? 1 : 0)
              << ", \"ubucket_runs\": " << last.ubucket_runs
              << ", \"ubucket_ms\": " << last.ubucket_ns / 1e6
              << ", \"vradix_ms\": " << last.vradix_ns / 1e6 << ",\n";
            f << "  \"digest_sum\": " << dig.sum << ", \"digest_xor\": " << dig.xr << ",\n";
            f << "  \"round_counts\": [";
            for (size_t i = 0; i < last.round_counts.size(); ++i)
                f << (i ? ", " : "") << last.round_counts[i];
            f << "]\n";
            f << "}\n";
        }
        return 0;
    }
    usage();
    return 1;
}
#endif  // KEYSTONE_LIBRARY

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
