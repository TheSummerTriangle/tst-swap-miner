// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
//
// Track A S1 CPU finisher, copied unchanged (below this comment) from
// TheSummerTriangle/tst-research PR #116, research/nvidia/rp-052-15gs/
// adaptive-s1/host/finisher.hpp at c6175a8cf542174e201ae89e1a4a49fcc7bef856
// (SHA-256 of that file: d7ee4420c50bc670983bd56e1e14746a007285e54bd1489d4560d3b9a2be8a01).
// Exact degree-one peel on full 29-bit side keys, then enumeration of the
// simple 32-cycles left; 2^19-edge capacity; throws "candidate limit" before a
// 65th candidate and "search limit" after 16M steps. If S1 revises it, copy the
// new revision and update the pin.
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <immintrin.h>
#include <span>
#include <stdexcept>
#include <vector>

namespace s1 {
using U = std::uint32_t;
using E = std::uint64_t;
using Cycle = std::array<E,32>;
using List = std::vector<E>;
constexpr U solution_limit = 64;
constexpr U capacity = 1u<<19, side = 1u<<29, none = UINT32_MAX;
constexpr E valid = E(side-1) | (E(side-1)<<32), exact = E(1)<<63;
inline void require(bool ok, const char* msg) {
    if (!ok) throw std::runtime_error(msg);
}

// One worker owns one workspace. No source edge ID or oracle is available.
class Finisher {
    struct Vertex { U key, degree, incident; };
    struct Pair { U u,v; };
    static constexpr U slots = 2*capacity;
    std::vector<Vertex> nodes = std::vector<Vertex>(slots);
    std::vector<Pair> ends = std::vector<Pair>(capacity);
    std::vector<Pair> links = std::vector<Pair>(capacity);
    std::vector<U> queue = std::vector<U>(slots);
    std::array<U,32> path{};
    std::span<const E> input;
    U steps=0;

    static U home(U key) { return (key*2654435769u)>>12; }
    static Pair keys(E e) { return {U(e)+1, (U(e>>32)|side)+1}; }

    U intern(U key, U edge) {
        U h=home(key);
        // At most 2*capacity calls. Before each call there is an empty slot.
        while (nodes[h].key && nodes[h].key!=key) h=(h+1)&(slots-1);
        auto& v=nodes[h];
        v.key=key;
        ++v.degree;
        v.incident ^= edge;
        return h;
    }

    // Start with the smallest edge index in the cycle, going U -> V.
    // After peeling, key becomes adjacency head and degree becomes visited.
    void visit(U x, U depth, U origin) {
        nodes[x].degree=1;
        const bool from_v=depth&1;
        for (U j=nodes[x].key; j!=none; j=from_v?links[j].v:links[j].u) {
            require(++steps<=16'000'000,"search limit");
            if (j<=path[0]) continue;
            U y=from_v?ends[j].u:ends[j].v;
            path[depth]=j;
            if (depth==31) {
                if (y!=origin) continue;
                if (cycles.size()==solution_limit) {
                    cycles.clear();
                    throw std::runtime_error("candidate limit");
                }
                auto& result=cycles.emplace_back();
                for (U k=0;k<32;++k) result[k]=input[path[k]];
                std::sort(result.begin(),result.end());
            } else if (!nodes[y].degree) {
                visit(y,depth+1,origin);
            }
        }
        nodes[x].degree=0;
    }

public:
    U core=0;
    std::vector<Cycle> cycles;
    void run(std::span<const E> edges) {
        require(edges.size()<=capacity,"residue capacity");
        const U n=U(edges.size());
        input=edges;
        steps=core=0;
        cycles.clear();
        std::memset(nodes.data(),0,slots*sizeof(Vertex));
        for (U i=0;i<n;i++) {
            if (i+24<n) {
                auto k=keys(edges[i+24]);
                _mm_prefetch((const char*)&nodes[home(k.u)],_MM_HINT_T0);
                _mm_prefetch((const char*)&nodes[home(k.v)],_MM_HINT_T0);
            }
            require(!(edges[i]&~valid),"endpoint range");
            auto k=keys(edges[i]);
            ends[i]={intern(k.u,i),intern(k.v,i)};
        }
        U head=0,tail=0;
        for (const auto& v:nodes)
            if (v.degree==1) queue[tail++]=v.incident;
        // A vertex enters at most once. Both ends may schedule the same edge.
        while (head<tail) {
            if (head+12<tail) {
                const auto p=ends[queue[head+12]];
                if (p.u!=none) {
                    _mm_prefetch((const char*)&nodes[p.u],_MM_HINT_T0);
                    _mm_prefetch((const char*)&nodes[p.v],_MM_HINT_T0);
                }
            }
            U i=queue[head++];
            auto p=ends[i];
            if (p.u==none) continue;
            ends[i].u=none;
            for (U h:{p.u,p.v}) {
                auto& v=nodes[h];
                v.incident^=i;
                if (--v.degree==1) queue[tail++]=v.incident;
            }
        }
        for (U i=0;i<n;++i) if (ends[i].u!=none) {
            ++core;
            for (U h:{ends[i].u,ends[i].v}) {
                nodes[h].key=none;
                nodes[h].degree=0;
            }
        }
        for (U i=0;i<n;++i) if (ends[i].u!=none) {
            const auto [u,v]=ends[i];
            links[i]={nodes[u].key,nodes[v].key};
            nodes[u].key=nodes[v].key=i;
        }
        for (U i=0;i<n;++i) if (ends[i].u!=none) {
            const auto [u,v]=ends[i];
            path[0]=i;
            nodes[u].degree=1;
            visit(v,1,u);
            nodes[u].degree=0;
        }
        std::sort(cycles.begin(),cycles.end());
    }
};
} // namespace s1
