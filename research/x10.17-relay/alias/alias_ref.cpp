// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
//
// Host reference for the S2 aliased trim (DRAFT). It applies the same rule as
// ../cuda/alias_trim.cuh, through the same ../cuda/alias_rules.h, to an R7 input
// (gen_r7.cpp output, or a recorded R6 dump) and reports, per round:
//   inputs, survivors, owners, destinations, plane, largest owner,
//   pass-through owners, largest destination, nonempty (owner, destination)
//   runs, true leaves and kept leaves.
// It audits every removal against an exact degree table (a removed edge must
// have true degree 1 in its round), checks conservation and the destination
// capacity, and with --core checks that the residue's 2-core equals the input's
// 2-core (no cycle edge lost). The residue digest uses the relay's
// survivor-digest formula (swap_sm86.relay.cu rp044_survivor_digest), so a
// traced S2 run (X10_SURVIVOR_DIGEST) can be compared with it graph by graph.
//
// Build: g++ -std=c++20 -O3 -march=native -fopenmp alias_ref.cpp -o alias_ref
//        (-DX10_ALIAS_SCHEDULE=1 for schedule 1, as for the CUDA build)
// Run:   ./alias_ref NONCE R7.bin [--core] [--residue OUT.bin] > rounds.csv
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "../cuda/alias_rules.h"

#ifndef X10_ALIAS_MAX_ROUND
#define X10_ALIAS_MAX_ROUND 160
#endif

using namespace x10a;
using Edges = std::vector<u64>;

static void must(bool ok, const char *what) {
  if (!ok)
    throw std::runtime_error(what);
}

static Edges read_edges(const char *path) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  must(f.good() && f.tellg() > 0 && f.tellg() % 8 == 0, "R7 input");
  Edges v((size_t)f.tellg() / 8);
  f.seekg(0);
  f.read(reinterpret_cast<char *>(v.data()), (std::streamsize)(v.size() * 8));
  must(f.good(), "R7 read");
  for (u64 e : v)
    must(((u32)e | (u32)(e >> 32)) >> kNodeBits == 0, "endpoint range");
  return v;
}

// rp044_survivor_digest over uint2 {x = u, y = v}: packed = x << 32 | y.
static u64 rp044_mix64(u64 x) {
  x ^= x >> 33;
  x *= 0xff51afd7ed558ccdULL;
  x ^= x >> 33;
  x *= 0xc4ceb9fe1a85ec53ULL;
  x ^= x >> 33;
  return x;
}
static void digest(const Edges &v, u64 &s1, u64 &s2) {
  s1 = s2 = 0;
  for (u64 e : v) {
    const u64 packed = ((u64)(u32)e << 32) | (u32)(e >> 32);
    const u64 m = rp044_mix64(packed);
    s1 += m;
    s2 ^= rp044_mix64(m + 0x9e3779b97f4a7c15ULL);
  }
}

// Exact degree >= 2 test on one side, as a bitmap pair over 2^29 nodes.
struct Degree {
  std::vector<u32> seen = std::vector<u32>((1u << kNodeBits) / 32);
  std::vector<u32> dup = std::vector<u32>((1u << kNodeBits) / 32);
  void build(const Edges &v, u32 r) {
    std::fill(seen.begin(), seen.end(), 0u);
    std::fill(dup.begin(), dup.end(), 0u);
    for (u64 e : v) {
      const u32 x = side(e, r), bit = 1u << (x & 31);
      if (seen[x >> 5] & bit)
        dup[x >> 5] |= bit;
      seen[x >> 5] |= bit;
    }
  }
  bool leaf(u32 x) const { return !((dup[x >> 5] >> (x & 31)) & 1); }
};

struct Round {
  u32 round, owners, dests, plane, max_owner, pass, max_dest;
  u64 in, out, runs, leaves, kept_leaves;
};

// One round of the GPU rule. Owners in input order of their node range; the
// output order is irrelevant to every later decision.
static Round alias_round(Edges &v, u32 r, u32 b, bool &fault, Degree &deg) {
  const Plan p = plan((u32)v.size());
  const u32 d = p.dests, slots = p.plane_bytes * 4;
  Round st{r, b, d, p.plane_bytes, 0, 0, 0, v.size(), 0, 0, 0, 0};
  deg.build(v, r);
  std::vector<u64> start(b + 1, 0);
  for (u64 e : v)
    ++start[group(side(e, r), b) + 1];
  for (u32 k = 0; k < b; ++k)
    start[k + 1] += start[k];
  Edges sorted(v.size());
  {
    std::vector<u64> pos(start.begin(), start.end() - 1);
    for (u64 e : v)
      sorted[pos[group(side(e, r), b)]++] = e;
  }
  std::vector<unsigned char> ctr(slots);
  std::vector<u32> dest(d, 0), run(d, 0);
  Edges out;
  out.reserve(v.size());
  for (u32 o = 0; o < b; ++o) {
    const u64 s0 = start[o], s1 = start[o + 1], n = s1 - s0;
    st.max_owner = std::max<u32>(st.max_owner, (u32)n);
    const bool pass = n > kWindow;
    st.pass += pass;
    if (!pass) {
      std::fill(ctr.begin(), ctr.end(), 0);
      for (u64 i = s0; i < s1; ++i) {
        auto &c = ctr[slot(side(sorted[i], r), r, slots)];
        c += c < 2;
      }
    }
    std::fill(run.begin(), run.end(), 0);
    for (u64 i = s0; i < s1; ++i) {
      const u64 e = sorted[i];
      const u32 x = side(e, r);
      const bool leaf = deg.leaf(x);
      const bool keep = pass || ctr[slot(x, r, slots)] >= 2;
      must(keep || leaf, "SAFETY: removed an edge of degree >= 2");
      st.leaves += leaf;
      st.kept_leaves += leaf && keep;
      if (keep) {
        out.push_back(e);
        const u32 t = group(side(e, r ^ 1), d);
        st.runs += run[t]++ == 0;
        ++dest[t];
      }
    }
  }
  for (u32 t = 0; t < d; ++t) {
    st.max_dest = std::max(st.max_dest, dest[t]);
    if (dest[t] > kBucketCap)
      fault = true; // the GPU faults the graph to V2 here
  }
  must(out.size() + st.leaves - st.kept_leaves == v.size(), "conservation");
  st.out = out.size();
  v.swap(out);
  return st;
}

// 2-core by queue peel on compressed endpoints; sorted packed edges.
static Edges two_core(const Edges &E) {
  const size_t n = E.size();
  std::vector<u32> us(n), vs(n);
  for (size_t i = 0; i < n; ++i) {
    us[i] = (u32)E[i];
    vs[i] = (u32)(E[i] >> 32);
  }
  std::vector<u32> uu = us, vv = vs;
  std::sort(uu.begin(), uu.end());
  uu.erase(std::unique(uu.begin(), uu.end()), uu.end());
  std::sort(vv.begin(), vv.end());
  vv.erase(std::unique(vv.begin(), vv.end()), vv.end());
  const size_t NU = uu.size(), NN = NU + vv.size();
  std::vector<u32> a(n), b(n), deg(NN, 0), off(NN + 1, 0);
  for (size_t i = 0; i < n; ++i) {
    a[i] = (u32)(std::lower_bound(uu.begin(), uu.end(), us[i]) - uu.begin());
    b[i] = (u32)(NU + (std::lower_bound(vv.begin(), vv.end(), vs[i]) - vv.begin()));
    ++deg[a[i]];
    ++deg[b[i]];
  }
  for (size_t k = 0; k < NN; ++k)
    off[k + 1] = off[k] + deg[k];
  std::vector<u32> adj(2 * n), pos(off.begin(), off.end() - 1);
  for (size_t i = 0; i < n; ++i) {
    adj[pos[a[i]]++] = (u32)i;
    adj[pos[b[i]]++] = (u32)i;
  }
  std::vector<char> dead(n, 0);
  std::vector<u32> q;
  for (size_t k = 0; k < NN; ++k)
    if (deg[k] == 1)
      q.push_back((u32)k);
  while (!q.empty()) {
    const u32 k = q.back();
    q.pop_back();
    if (deg[k] != 1)
      continue;
    for (u32 j = off[k]; j < off[k + 1]; ++j) {
      const u32 e = adj[j];
      if (dead[e])
        continue;
      dead[e] = 1;
      --deg[a[e]];
      --deg[b[e]];
      const u32 o = a[e] == k ? b[e] : a[e];
      if (deg[o] == 1)
        q.push_back(o);
      break;
    }
  }
  Edges core;
  for (size_t i = 0; i < n; ++i)
    if (!dead[i])
      core.push_back(E[i]);
  std::sort(core.begin(), core.end());
  return core;
}

int main(int argc, char **argv) {
  try {
    if (argc < 3) {
      std::fprintf(stderr, "usage: %s NONCE R7.bin [--core] [--residue OUT.bin]\n", argv[0]);
      return 2;
    }
    const unsigned nonce = (unsigned)std::strtoul(argv[1], nullptr, 0);
    bool core = false;
    const char *residue_path = nullptr;
    for (int i = 3; i < argc; ++i) {
      if (!std::strcmp(argv[i], "--core"))
        core = true;
      else if (!std::strcmp(argv[i], "--residue") && i + 1 < argc)
        residue_path = argv[++i];
      else
        throw std::runtime_error("unknown argument");
    }
    Edges v = read_edges(argv[2]);
    Edges input_core;
    if (core)
      input_core = two_core(v);
    std::printf("nonce,round,inputs,survivors,owners,destinations,plane_bytes,max_owner,pass_owners,"
                "max_destination,runs,leaves,kept_leaves\n");
    Degree deg;
    u32 b = kR7Owners, r = kFirstRound, final_round = 0;
    bool fault = false, stopped = false;
    for (; r < X10_ALIAS_MAX_ROUND && !fault; ++r) {
      const Round s = alias_round(v, r, b, fault, deg);
      std::printf("%u,%u,%llu,%llu,%u,%u,%u,%u,%u,%u,%llu,%llu,%llu\n", nonce, s.round,
                  (unsigned long long)s.in, (unsigned long long)s.out, s.owners, s.dests, s.plane,
                  s.max_owner, s.pass, s.max_dest, (unsigned long long)s.runs,
                  (unsigned long long)s.leaves, (unsigned long long)s.kept_leaves);
      b = s.dests;
      if (s.out <= kStopEdges) {
        stopped = true;
        final_round = r;
        break;
      }
    }
    u64 s1 = 0, s2 = 0;
    digest(v, s1, s2);
    int core_equal = -1;
    size_t core_size = 0;
    if (core) {
      const Edges rc = two_core(v);
      core_equal = rc == input_core;
      core_size = rc.size();
      must(core_equal == 1, "2-core changed");
    }
    std::fprintf(stderr, "alias-ref %u schedule=%d stopped=%d fault=%d final_round=%u residue=%zu core=%zu "
                         "core_equal=%d\n",
                 nonce, X10_ALIAS_SCHEDULE, stopped, fault, final_round, v.size(), core_size, core_equal);
    std::fprintf(stderr, "survivor-digest %u %zu %016llx %016llx\n", nonce, v.size(), (unsigned long long)s1,
                 (unsigned long long)s2);
    if (residue_path) {
      std::ofstream out(residue_path, std::ios::binary);
      out.write(reinterpret_cast<const char *>(v.data()), (std::streamsize)(v.size() * 8));
      must(out.good(), "residue write");
    }
    return stopped && !fault ? 0 : 3;
  } catch (const std::exception &e) {
    std::fprintf(stderr, "alias-ref failed: %s\n", e.what());
    return 1;
  }
}
