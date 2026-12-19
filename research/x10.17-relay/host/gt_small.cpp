// SPDX-License-Identifier: GPL-3.0-or-later
// K20 hand-off ground truth on small graphs (CPU only, no GPU). Gate G of the tst-research
// K20-HANDOFF-PREREG.md (Mav, 2026-12-11: the K20 correctness gate is solution-set parity).
//
// Synthetic cuckoo graphs: 2^EB edges and 2^EB nodes per side (the C29 density: edges = nodes
// per side), edge e = (sip24(k, 2e) & mask, sip24(k, 2e+1) & mask), SipHash-2-4 keyed by four
// splitmix64 words of the graph seed. On each graph it compares the set of 32-cycles, each as
// its 32 edge indices sorted ascending, found by:
//   GT    exhaustive DFS over the untrimmed graph (components without a cycle are skipped)
//   E50   reference trimmer, half-rounds 0..49 (side t&1, synchronous, degree < 2), then DFS
//   K20   reference trimmer 0..19, then keystone::Lane K20->K50 (the K' host engine), then DFS
//   CORE  reference trimmer 0..19, then a queue peel of the cut to its 2-core (equal to the
//         graph's 2-core), then DFS (Mav: the host may peel to the 2-core instead of K50)
// Diagnostic: K20's K50 equals E50's survivors (same edges, same order).
// Negative controls: N1 one cycle edge dropped before the search (must be reported missing);
// N2 an over-trimming first round (degree < 3) (must lose cycles, never gain); N3 a cut
// endpoint beyond 29 bits (the lane must refuse it); N4 an output capacity one below K50
// (the lane must refuse, write nothing past the capacity and flag capacity_fault).
//
// Built with -DGT_X10_FINDER (and -I to the K-build finder sources, see K20-HANDOFF.md) it also
// runs the production cycle finder (graph.r39b + compress.r39 + x10_cycle_search.padfix,
// GPL-2.0-or-later, MAXSOLS 4, SEARCH_LIMIT 16M) on E50's survivors and on the lane's K50, and
// compares its cycles, as sorted (u,v) lists, with GT's; a finder fault is counted, not compared.
//
// usage: gt_small FIRST COUNT [threads] [edgebits] [json]
#include "keystone_engine.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using u32 = uint32_t;
using u64 = uint64_t;
using Proof = std::array<u32, 32>;

#ifdef GT_X10_FINDER
#ifndef GT_EDGEBITS
#define GT_EDGEBITS 19
#endif
struct uint2 { u32 x, y; };
typedef u32 word_t;
#define SQUASH_OUTPUT 1
#define print_log(...) ((void)0)
#define EDGEBITS GT_EDGEBITS
#define NEDGES ((word_t)1 << EDGEBITS)
#define EDGEMASK (NEDGES - 1)
#define PROOFSIZE 32
#define GT_COMPRESSBITS 6          // compressor capacity 2^(EDGEBITS-6) nodes per side
#include "graph.hpp"
#define MAXSOLS 4                  // after graph.hpp (a member there has this name), as in mean_c29.cu
#include "x10_cycle_search.hpp"
using X10Graph = graph<word_t>;
#endif
static constexpr u32 L = 32;   // PROOFSIZE
static constexpr u32 KCUT = 20, TFULL = 50;

struct Keys { u64 k0, k1, k2, k3; };

static u64 splitmix64(u64& s) {
    u64 z = (s += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

static inline u64 rotl(u64 x, int b) { return (x << b) | (x >> (64 - b)); }

static inline u64 sip24(const Keys& k, u64 nonce) {
    u64 v0 = k.k0, v1 = k.k1, v2 = k.k2, v3 = k.k3 ^ nonce;
#define SIPROUND                                                     \
    do {                                                             \
        v0 += v1; v2 += v3; v1 = rotl(v1, 13); v3 = rotl(v3, 16);    \
        v1 ^= v0; v3 ^= v2; v0 = rotl(v0, 32);                       \
        v2 += v1; v0 += v3; v1 = rotl(v1, 17); v3 = rotl(v3, 21);    \
        v1 ^= v2; v3 ^= v0; v2 = rotl(v2, 32);                       \
    } while (0)
    SIPROUND; SIPROUND;
    v0 ^= nonce;
    v2 ^= 0xff;
    SIPROUND; SIPROUND; SIPROUND; SIPROUND;
#undef SIPROUND
    return (v0 ^ v1) ^ (v2 ^ v3);
}

struct Work {
    std::vector<u32> off, pos, deg, parent, nodes, ecount, adje, adjn, live, next, q;
    std::vector<uint8_t> onpath, touched, dead;
    std::vector<u64> keys, sorted;
    void size(u32 NE, u32 NN) {
        const size_t NX = 2 * (size_t)NN;
        off.assign(NX + 1, 0); pos.assign(NX, 0); deg.assign(NX, 0); parent.assign(NX, 0);
        nodes.assign(NX, 0); ecount.assign(NX, 0); adje.assign(2 * (size_t)NE, 0); adjn.assign(2 * (size_t)NE, 0);
        onpath.assign(NX, 0); touched.assign(NX, 0); dead.assign(NE, 0);
        live.reserve(NE); next.reserve(NE); q.reserve(NX); keys.assign(NE, 0); sorted.assign(NE, 0);
    }
};

struct Graph {
    u32 NE = 0, NN = 0;
    std::vector<u32> eu, ev;
};

static void generate(u64 seed, u32 eb, Graph& g) {
    u64 s = seed ^ 0x6b32305f67743139ULL;  // "k20_gt19"
    Keys k{splitmix64(s), splitmix64(s), splitmix64(s), splitmix64(s)};
    g.NE = 1u << eb;
    g.NN = 1u << eb;
    const u32 mask = g.NN - 1;
    g.eu.resize(g.NE);
    g.ev.resize(g.NE);
    for (u32 e = 0; e < g.NE; ++e) {
        g.eu[e] = (u32)(sip24(k, 2ull * e) & mask);
        g.ev[e] = (u32)(sip24(k, 2ull * e + 1) & mask);
    }
}

// Reference trimmer (the specification Keystone implements): half-round t trims side t&1;
// an edge dies if its side endpoint has fewer than `keep` live edges at the round start.
static std::vector<u32> trim_rounds(const Graph& g, const std::vector<u32>& in, u32 t0, u32 t1, Work& w,
                                    u32 first_keep = 2) {
    std::vector<u32>& live = w.live;
    std::vector<u32>& next = w.next;
    std::vector<u32>& deg = w.deg;
    live.assign(in.begin(), in.end());
    for (u32 t = t0; t < t1; ++t) {
        const bool v = t & 1;
        const u32 keep = (t == t0) ? first_keep : 2;
        std::fill(deg.begin(), deg.begin() + g.NN, 0);
        for (u32 e : live) ++deg[v ? g.ev[e] : g.eu[e]];
        next.clear();
        for (u32 e : live)
            if (deg[v ? g.ev[e] : g.eu[e]] >= keep) next.push_back(e);
        live.swap(next);
    }
    return std::vector<u32>(live.begin(), live.end());
}

// Queue peel of the edge subset `es` to its 2-core (both sides, until no degree-1 node is left).
static std::vector<u32> two_core(const Graph& g, const std::vector<u32>& es, Work& w) {
    const u32 NN = g.NN;
    const size_t NX = 2 * (size_t)NN;
    std::fill(w.off.begin(), w.off.begin() + NX + 1, 0);
    for (u32 e : es) { ++w.off[g.eu[e] + 1]; ++w.off[NN + g.ev[e] + 1]; }
    for (size_t x = 0; x < NX; ++x) w.off[x + 1] += w.off[x];
    std::copy(w.off.begin(), w.off.begin() + NX, w.pos.begin());
    for (u32 e : es) { w.adje[w.pos[g.eu[e]]++] = e; w.adje[w.pos[NN + g.ev[e]]++] = e; }
    for (u32 e : es) { w.deg[g.eu[e]] = 0; w.deg[NN + g.ev[e]] = 0; w.dead[e] = 0; }
    for (u32 e : es) { ++w.deg[g.eu[e]]; ++w.deg[NN + g.ev[e]]; }
    w.q.clear();
    for (u32 e : es) {
        if (w.deg[g.eu[e]] == 1) w.q.push_back(g.eu[e]);
        if (w.deg[NN + g.ev[e]] == 1) w.q.push_back(NN + g.ev[e]);
    }
    while (!w.q.empty()) {
        const u32 x = w.q.back();
        w.q.pop_back();
        if (w.deg[x] != 1) continue;
        for (u32 k = w.off[x]; k < w.off[x + 1]; ++k) {
            const u32 e = w.adje[k];
            if (w.dead[e]) continue;
            w.dead[e] = 1;
            const u32 a = g.eu[e], b = NN + g.ev[e];
            const u32 y = (a == x) ? b : a;
            --w.deg[x];
            if (--w.deg[y] == 1) w.q.push_back(y);
            break;
        }
    }
    std::vector<u32> out;
    for (u32 e : es)
        if (!w.dead[e]) out.push_back(e);
    return out;
}

// Exhaustive enumeration of 32-cycles over the edge subset `es`: each cycle once, started at its
// smallest edge index e1 = (u0, v0) and continued from v0 through larger indices back to u0.
struct Cycles {
    std::vector<Proof> found;
    u64 steps = 0, duplicates = 0;
};

static Cycles enumerate(const Graph& g, const std::vector<u32>& es, const std::vector<uint8_t>* start_ok, Work& w) {
    const u32 NN = g.NN;
    const size_t NX = 2 * (size_t)NN;
    std::vector<u32>& off = w.off;
    std::vector<u32>& adje = w.adje;
    std::vector<u32>& adjn = w.adjn;
    std::vector<u32>& pos = w.pos;
    std::fill(off.begin(), off.begin() + NX + 1, 0);
    for (u32 e : es) { ++off[g.eu[e] + 1]; ++off[NN + g.ev[e] + 1]; }
    for (size_t x = 0; x < NX; ++x) off[x + 1] += off[x];
    std::copy(off.begin(), off.begin() + NX, pos.begin());
    for (u32 e : es) {
        const u32 a = g.eu[e], b = NN + g.ev[e];
        adje[pos[a]] = e; adjn[pos[a]++] = b;
        adje[pos[b]] = e; adjn[pos[b]++] = a;
    }
    Cycles c;
    std::vector<uint8_t>& onpath = w.onpath;  // all zero between calls
    u32 path[L];
    u32 e1 = 0, u0 = 0;
    // Iterative-free recursion: depth is at most 31.
    struct Rec {
        const std::vector<u32>& off; const std::vector<u32>& adje; const std::vector<u32>& adjn;
        std::vector<uint8_t>& onpath; u32* path; u32& e1; u32& u0; Cycles& c;
        void go(u32 x, u32 d) {
            for (u32 k = off[x]; k < off[x + 1]; ++k) {
                const u32 e = adje[k];
                if (e <= e1) continue;
                const u32 y = adjn[k];
                ++c.steps;
                if (d == L - 1) {
                    if (y == u0) {
                        path[d] = e;
                        Proof p;
                        std::copy(path, path + L, p.begin());
                        std::sort(p.begin(), p.end());
                        c.found.push_back(p);
                    }
                    continue;
                }
                if (onpath[y]) continue;
                onpath[y] = 1;
                path[d] = e;
                go(y, d + 1);
                onpath[y] = 0;
            }
        }
    } rec{off, adje, adjn, onpath, path, e1, u0, c};
    for (u32 e : es) {
        if (start_ok && !(*start_ok)[e]) continue;
        e1 = e;
        u0 = g.eu[e];
        const u32 v0 = NN + g.ev[e];
        onpath[u0] = onpath[v0] = 1;
        path[0] = e;
        rec.go(v0, 1);
        onpath[u0] = onpath[v0] = 0;
    }
    std::sort(c.found.begin(), c.found.end());
    const size_t before = c.found.size();
    c.found.erase(std::unique(c.found.begin(), c.found.end()), c.found.end());
    c.duplicates = before - c.found.size();
    return c;
}

// Edges of components with at least as many edges as nodes (a tree component holds no cycle).
static std::vector<uint8_t> cyclic_components(const Graph& g, Work& w) {
    const u32 NN = g.NN;
    const size_t NX = 2 * (size_t)NN;
    std::vector<u32>& parent = w.parent;
    for (size_t x = 0; x < NX; ++x) parent[x] = (u32)x;
    auto find = [&](u32 x) {
        while (parent[x] != x) { parent[x] = parent[parent[x]]; x = parent[x]; }
        return x;
    };
    std::fill(w.touched.begin(), w.touched.begin() + NX, 0);
    for (u32 e = 0; e < g.NE; ++e) {
        const u32 a = g.eu[e], b = NN + g.ev[e];
        w.touched[a] = w.touched[b] = 1;
        const u32 ra = find(a), rb = find(b);
        if (ra != rb) parent[ra] = rb;
    }
    for (size_t x = 0; x < NX; ++x) parent[x] = find((u32)x);  // flatten: parent[x] is the root
    std::fill(w.nodes.begin(), w.nodes.begin() + NX, 0);
    std::fill(w.ecount.begin(), w.ecount.begin() + NX, 0);
    for (size_t x = 0; x < NX; ++x)
        if (w.touched[x]) ++w.nodes[parent[x]];
    for (u32 e = 0; e < g.NE; ++e) ++w.ecount[parent[g.eu[e]]];
    std::vector<uint8_t> ok(g.NE, 0);
    for (u32 e = 0; e < g.NE; ++e) {
        const u32 r = parent[g.eu[e]];
        ok[e] = w.ecount[r] >= w.nodes[r];
    }
    return ok;
}

using NodeCycle = std::vector<u64>;   // the cycle's (u<<32|v) keys, sorted

#ifdef GT_X10_FINDER
static std::vector<NodeCycle> x10_cycles(const Graph& g, const std::vector<u32>& es, X10Graph& cg, unsigned& fault) {
    std::vector<uint2> in(es.size());
    for (size_t i = 0; i < es.size(); ++i) in[i] = uint2{g.eu[es[i]], g.ev[es[i]]};
    const X10CycleCandidates c = x10_find_cycle_candidates(cg, in.data(), (u32)in.size(), [] { return false; });
    fault = c.fault;
    std::vector<NodeCycle> out;
    for (u32 sidx = 0; sidx < c.count; ++sidx) {
        NodeCycle nc;
        for (u32 j = 0; j < PROOFSIZE; ++j) nc.push_back(((u64)c.edges[sidx][j].x << 32) | c.edges[sidx][j].y);
        std::sort(nc.begin(), nc.end());
        out.push_back(nc);
    }
    std::sort(out.begin(), out.end());
    return out;
}
#endif

struct Result {
    u64 seed = 0;
    size_t gt = 0, e50 = 0, k20 = 0, core = 0;
    bool e50_eq = false, k20_eq = false, core_eq = false, lane_ok = false, k50_identical = false;
    u32 s20 = 0, s50 = 0, k50 = 0, ncore = 0, multi_edges = 0, cycles_on_multi = 0;
    u64 dfs_dups = 0;
    std::string lane_err;
    bool x10_e50_eq = true, x10_k50_eq = true;
    unsigned x10_fault_e50 = 0, x10_fault_k50 = 0;
    // negative controls: applied / detected
    int n1_applied = 0, n1_detected = 0, n2_applied = 0, n2_detected = 0, n2_gained = 0;
    int n3_applied = 0, n3_refused = 0, n4_applied = 0, n4_refused = 0;
    std::vector<Proof> cycles;
};

static void one_graph(u64 seed, u32 eb, keystone::Lane& lane, bool neg_lane, Work& w, void* x10, Result& r) {
    Graph g;
    generate(seed, eb, g);
    r.seed = seed;
    std::vector<u32> all(g.NE);
    for (u32 e = 0; e < g.NE; ++e) all[e] = e;
    // multi-edges (same endpoints): counted, and cycles through one of them reported
    for (u32 e = 0; e < g.NE; ++e) w.keys[e] = ((u64)g.eu[e] << 32) | g.ev[e];
    std::copy(w.keys.begin(), w.keys.begin() + g.NE, w.sorted.begin());
    std::sort(w.sorted.begin(), w.sorted.begin() + g.NE);
    for (u32 i = 1; i < g.NE; ++i)
        if (w.sorted[i] == w.sorted[i - 1]) ++r.multi_edges;
    const std::vector<uint8_t> cyc = cyclic_components(g, w);
    std::vector<u32> cyclic;
    for (u32 e = 0; e < g.NE; ++e)
        if (cyc[e]) cyclic.push_back(e);
    Cycles gt = enumerate(g, cyclic, nullptr, w);
    r.gt = gt.found.size();
    r.dfs_dups += gt.duplicates;
    r.cycles = gt.found;

    const std::vector<u32> s20 = trim_rounds(g, all, 0, KCUT, w);
    const std::vector<u32> s50 = trim_rounds(g, s20, KCUT, TFULL, w);
    r.s20 = (u32)s20.size();
    r.s50 = (u32)s50.size();
    Cycles e50 = enumerate(g, s50, nullptr, w);
    r.e50 = e50.found.size();
    r.e50_eq = e50.found == gt.found;

    // K20 path through the K' host engine.
    std::vector<u32> cut(2 * (size_t)s20.size());
    for (size_t i = 0; i < s20.size(); ++i) { cut[2 * i] = g.eu[s20[i]]; cut[2 * i + 1] = g.ev[s20[i]]; }
    const u32 cap = g.NE;
    std::vector<u32> out(2 * (size_t)cap + 2, 0xA5A5A5A5u);
    u32 n50 = 0;
    keystone::LaneStats st;
    char err[256] = {0};
    r.lane_ok = lane.complete(cut.data(), (u32)s20.size(), out.data(), cap, &n50, &st, err, sizeof(err));
    r.lane_err = err;
    std::vector<u32> k50;
    if (r.lane_ok) {
        r.k50 = n50;
        // The lane keeps input order, so its output is a subsequence of the cut: map it back.
        size_t j = 0;
        bool ok = true;
        for (u32 i = 0; i < n50 && ok; ++i) {
            while (j < s20.size() && !(cut[2 * j] == out[2 * (size_t)i] && cut[2 * j + 1] == out[2 * (size_t)i + 1])) ++j;
            if (j == s20.size()) ok = false;
            else k50.push_back(s20[j++]);
        }
        if (!ok) { r.lane_ok = false; r.lane_err = "lane output is not a subsequence of the cut"; }
    }
    r.k50_identical = r.lane_ok && k50 == s50;
    Cycles k20 = enumerate(g, k50, nullptr, w);
    r.k20 = k20.found.size();
    r.k20_eq = r.lane_ok && k20.found == gt.found;

    const std::vector<u32> core = two_core(g, s20, w);
    r.ncore = (u32)core.size();
    Cycles cr = enumerate(g, core, nullptr, w);
    r.core = cr.found.size();
    r.core_eq = cr.found == gt.found;
    r.dfs_dups += e50.duplicates + k20.duplicates + cr.duplicates;
#ifdef GT_X10_FINDER
    {
        std::vector<NodeCycle> want;
        for (const Proof& p : gt.found) {
            NodeCycle nc;
            for (u32 e : p) nc.push_back(w.keys[e]);
            std::sort(nc.begin(), nc.end());
            want.push_back(nc);
        }
        std::sort(want.begin(), want.end());
        X10Graph& cg = *static_cast<X10Graph*>(x10);
        const std::vector<NodeCycle> xa = x10_cycles(g, s50, cg, r.x10_fault_e50);
        r.x10_e50_eq = r.x10_fault_e50 != 0 || xa == want;
        if (r.lane_ok) {
            const std::vector<NodeCycle> xb = x10_cycles(g, k50, cg, r.x10_fault_k50);
            r.x10_k50_eq = r.x10_fault_k50 != 0 || xb == want;
        }
    }
#else
    (void)x10;
#endif

    if (!gt.found.empty()) {
        // cycles through an edge that has a twin (same endpoints): one node cycle, several proofs
        const auto sb = w.sorted.begin(), se = w.sorted.begin() + g.NE;
        for (const Proof& p : gt.found) {
            bool multi = false;
            for (u32 e : p) {
                auto lo = std::lower_bound(sb, se, w.keys[e]);
                if (lo + 1 != se && *(lo + 1) == w.keys[e]) multi = true;
            }
            r.cycles_on_multi += multi;
        }
        // N1: drop the largest edge of the first cycle from E50's survivors.
        const u32 drop = gt.found[0][L - 1];
        std::vector<u32> s50d;
        for (u32 e : s50) if (e != drop) s50d.push_back(e);
        Cycles n1 = enumerate(g, s50d, nullptr, w);
        ++r.n1_applied;
        if (!std::binary_search(n1.found.begin(), n1.found.end(), gt.found[0])) ++r.n1_detected;
        // N2: over-trim the first half-round (degree < 3), then the normal 49.
        const std::vector<u32> bad = trim_rounds(g, all, 0, TFULL, w, 3);
        Cycles n2 = enumerate(g, bad, nullptr, w);
        ++r.n2_applied;
        if (n2.found != gt.found) ++r.n2_detected;
        for (const Proof& p : n2.found)
            if (!std::binary_search(gt.found.begin(), gt.found.end(), p)) ++r.n2_gained;
    }
    if (neg_lane && !s20.empty() && r.lane_ok) {
        // N3: an endpoint beyond 29 bits must be refused.
        std::vector<u32> badcut = cut;
        badcut[0] = (1u << 29) + 1;
        u32 n = 0;
        keystone::LaneStats s3;
        char e3[256] = {0};
        ++r.n3_applied;
        if (!lane.complete(badcut.data(), (u32)s20.size(), out.data(), cap, &n, &s3, e3, sizeof(e3))) ++r.n3_refused;
        // N4: an output capacity one below K50 must be refused without writing past it.
        if (n50 > 0) {
            std::vector<u32> small(2 * (size_t)n50 + 2, 0x5A5A5A5Au);
            u32 m = 0;
            keystone::LaneStats s4;
            char e4[256] = {0};
            ++r.n4_applied;
            const bool ok4 = lane.complete(cut.data(), (u32)s20.size(), small.data(), n50 - 1, &m, &s4, e4, sizeof(e4));
            const bool sentinel = small[2 * (size_t)(n50 - 1)] == 0x5A5A5A5Au && small[2 * (size_t)(n50 - 1) + 1] == 0x5A5A5A5Au;
            if (!ok4 && s4.capacity_fault && sentinel) ++r.n4_refused;
        }
    }
}

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: gt_small FIRST COUNT [threads] [edgebits] [json]\n");
        return 2;
    }
    const u64 first = std::strtoull(argv[1], nullptr, 10);
    const u64 count = std::strtoull(argv[2], nullptr, 10);
    const int threads = argc > 3 ? std::atoi(argv[3]) : 4;
    const u32 eb = argc > 4 ? (u32)std::atoi(argv[4]) : 19;
    const char* json = argc > 5 ? argv[5] : nullptr;
    if (eb < 10 || eb > 24 || threads < 1 || count == 0) { std::fprintf(stderr, "bad arguments\n"); return 2; }
#ifdef GT_X10_FINDER
    if (eb != GT_EDGEBITS) { std::fprintf(stderr, "this build runs the X10 finder at edgebits %d only\n", GT_EDGEBITS); return 2; }
    const bool x10_built = true;
#else
    const bool x10_built = false;
#endif
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<Result> res(count);
    std::atomic<u64> next{0};
    std::vector<std::thread> pool;
    for (int t = 0; t < threads; ++t) {
        pool.emplace_back([&] {
            keystone::Lane lane(nullptr, 1, KCUT, TFULL);
            Work w;
            w.size(1u << eb, 1u << eb);
            void* x10 = nullptr;
#ifdef GT_X10_FINDER
            X10Graph cg(NEDGES, NEDGES, MAXSOLS, GT_COMPRESSBITS);
            x10 = &cg;
#endif
            for (u64 i; (i = next.fetch_add(1)) < count;)
                one_graph(first + i, eb, lane, i < 200, w, x10, res[i]);   // N3/N4 on the first 200 graphs
        });
    }
    for (auto& th : pool) th.join();
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

    size_t gt = 0, e50 = 0, k20 = 0, core = 0, with = 0, maxc = 0;
    u64 bad_e50 = 0, bad_k20 = 0, bad_core = 0, lane_fail = 0, k50_diff = 0, dups = 0;
    u64 multi = 0, cmulti = 0, x10_bad_e50 = 0, x10_bad_k50 = 0, x10_f_e50 = 0, x10_f_k50 = 0;
    u32 max20 = 0, max50 = 0, maxk50 = 0, maxcore = 0;
    int n1a = 0, n1d = 0, n2a = 0, n2d = 0, n2g = 0, n3a = 0, n3r = 0, n4a = 0, n4r = 0;
    std::vector<u64> mism;
    for (const Result& r : res) {
        gt += r.gt; e50 += r.e50; k20 += r.k20; core += r.core;
        with += r.gt > 0;
        maxc = std::max(maxc, r.gt);
        bad_e50 += !r.e50_eq; bad_k20 += !r.k20_eq; bad_core += !r.core_eq;
        lane_fail += !r.lane_ok; k50_diff += !r.k50_identical; dups += r.dfs_dups;
        multi += r.multi_edges; cmulti += r.cycles_on_multi;
        max20 = std::max(max20, r.s20); max50 = std::max(max50, r.s50);
        maxk50 = std::max(maxk50, r.k50); maxcore = std::max(maxcore, r.ncore);
        n1a += r.n1_applied; n1d += r.n1_detected; n2a += r.n2_applied; n2d += r.n2_detected; n2g += r.n2_gained;
        n3a += r.n3_applied; n3r += r.n3_refused; n4a += r.n4_applied; n4r += r.n4_refused;
        x10_bad_e50 += !r.x10_e50_eq; x10_bad_k50 += !r.x10_k50_eq;
        x10_f_e50 += r.x10_fault_e50 != 0; x10_f_k50 += r.x10_fault_k50 != 0;
        if (!r.e50_eq || !r.k20_eq || !r.core_eq || !r.lane_ok || !r.x10_e50_eq || !r.x10_k50_eq) mism.push_back(r.seed);
        for (const Proof& p : r.cycles) {
            std::printf("cycle %llu", (unsigned long long)r.seed);
            for (u32 e : p) std::printf(" %u", e);
            std::printf("\n");
        }
    }
    const bool parity = bad_e50 == 0 && bad_k20 == 0 && bad_core == 0 && lane_fail == 0 &&
                        x10_bad_e50 == 0 && x10_bad_k50 == 0;
    const bool negs = n1a > 0 && n1d == n1a && n2d > 0 && n2g == 0 && n3a > 0 && n3r == n3a && n4a > 0 && n4r == n4a;
    char buf[6144];
    std::snprintf(buf, sizeof(buf),
        "{\"tool\": \"gt_small\", \"first\": %llu, \"count\": %llu, \"edgebits\": %u, \"threads\": %d, "
        "\"wall_s\": %.3f, \"cycles\": {\"gt\": %zu, \"e50\": %zu, \"k20\": %zu, \"core\": %zu}, "
        "\"graphs_with_cycles\": %zu, \"max_cycles_per_graph\": %zu, "
        "\"mismatched_graphs\": {\"e50\": %llu, \"k20\": %llu, \"core\": %llu, \"lane_fail\": %llu}, "
        "\"k50_not_identical\": %llu, \"dfs_duplicates\": %llu, \"multi_edges\": %llu, \"cycles_on_multi_edges\": %llu, "
        "\"max_edges\": {\"k20_cut\": %u, \"e50\": %u, \"k50\": %u, \"core\": %u}, "
        "\"negative\": {\"n1\": [%d, %d], \"n2\": [%d, %d], \"n2_gained\": %d, \"n3\": [%d, %d], \"n4\": [%d, %d]}, "
        "\"x10_finder\": {\"built\": %s, \"mismatched_e50\": %llu, \"mismatched_k50\": %llu, \"faults_e50\": %llu, \"faults_k50\": %llu}, "
        "\"parity\": %s, \"negative_ok\": %s, \"mismatch_seeds\": [",
        (unsigned long long)first, (unsigned long long)count, eb, threads, wall, gt, e50, k20, core, with, maxc,
        (unsigned long long)bad_e50, (unsigned long long)bad_k20, (unsigned long long)bad_core,
        (unsigned long long)lane_fail, (unsigned long long)k50_diff, (unsigned long long)dups,
        (unsigned long long)multi, (unsigned long long)cmulti, max20, max50, maxk50, maxcore,
        n1a, n1d, n2a, n2d, n2g, n3a, n3r, n4a, n4r, x10_built ? "true" : "false",
        (unsigned long long)x10_bad_e50, (unsigned long long)x10_bad_k50, (unsigned long long)x10_f_e50,
        (unsigned long long)x10_f_k50, parity ? "true" : "false", negs ? "true" : "false");
    std::string js = buf;
    for (size_t i = 0; i < mism.size() && i < 100; ++i)
        js += (i ? ", " : "") + std::to_string(mism[i]);
    js += "]}\n";
    std::printf("%s", js.c_str());
    if (json) {
        FILE* f = std::fopen(json, "w");
        if (f) { std::fputs(js.c_str(), f); std::fclose(f); }
    }
    return parity && negs ? 0 : 1;
}
