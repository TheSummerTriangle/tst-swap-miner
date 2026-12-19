// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
//
// Writes the exact R7 input (the survivors of R0..R6) of a synthetic
// Cuckaroo29s graph, for the host reference alias_ref.cpp. Host only.
//
// The graph is tst::solver::synthetic_job(seed, nonce): pre_pow is the domain
// "TST Miner synthetic Cuckaroo29s v1" followed by the 8-byte seed, and the edges
// come from tst::c29s::sipblock64 (src/consensus). R0 counts u, R1 v, and so
// on; a round keeps an edge when its counted endpoint has degree >= 2 among
// that round's input, which is the exact X10 rule, so the surviving multiset
// equals dship2's R6 output (order differs, which no later rule depends on).
//
// Output: little-endian u64 records u | v << 32 (the uint2 {u, v} layout).
//
// Build (from this directory, the tst-miner checkout):
//   g++ -std=c++20 -O3 -march=native -fopenmp -I../../../include -I../../../src/consensus
//       -I../../../third_party/swap-c29
//       gen_r7.cpp ../../../src/consensus/cuckaroo29s.cpp ../../../third_party/swap-c29/blake2b-ref.c -o gen_r7
// Run: ./gen_r7 NONCE OUT.bin [SEED=0]     (about 4.3 GB of RAM)
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "tst/cuckaroo29s.hpp"

using u32 = std::uint32_t;
using u64 = std::uint64_t;

constexpr u32 kEdges = 1u << 29;
constexpr u32 kMask = kEdges - 1;

static void degree_bits(const std::vector<u64> &edges, u32 shift, std::vector<std::atomic<u32>> &seen,
                        std::vector<std::atomic<u32>> &dup) {
#pragma omp parallel for schedule(static)
  for (long i = 0; i < (long)seen.size(); ++i) {
    seen[i].store(0, std::memory_order_relaxed);
    dup[i].store(0, std::memory_order_relaxed);
  }
#pragma omp parallel for schedule(static)
  for (long i = 0; i < (long)edges.size(); ++i) {
    const u32 x = (u32)(edges[i] >> shift) & kMask;
    const u32 bit = 1u << (x & 31);
    if (seen[x >> 5].fetch_or(bit, std::memory_order_relaxed) & bit)
      dup[x >> 5].fetch_or(bit, std::memory_order_relaxed);
  }
}

int main(int argc, char **argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: %s NONCE OUT.bin [SEED=0]\n", argv[0]);
    return 2;
  }
  const u32 nonce = (u32)std::strtoul(argv[1], nullptr, 0);
  const u64 seed = argc > 3 ? std::strtoull(argv[3], nullptr, 0) : 0;
  constexpr std::string_view domain = "TST Miner synthetic Cuckaroo29s v1";
  tst::c29s::Bytes pre_pow(domain.begin(), domain.end());
  for (unsigned i = 0; i < 8; ++i)
    pre_pow.push_back((std::uint8_t)(seed >> (8 * i)));
  const auto keys = tst::c29s::derive_keys(pre_pow, nonce);

  std::vector<u64> edges(kEdges);
#pragma omp parallel for schedule(dynamic, 1024)
  for (long block = 0; block < (long)(kEdges / 64); ++block) {
    const auto out = tst::c29s::sipblock64(keys, (u32)block * 64);
    for (u32 i = 0; i < 64; ++i)
      edges[(size_t)block * 64 + i] = (out[i] & kMask) | (((out[i] >> 32) & kMask) << 32);
  }
  std::vector<std::atomic<u32>> seen(kEdges / 32), dup(kEdges / 32);
  for (u32 r = 0; r < 7; ++r) {
    const u32 shift = (r & 1) ? 32 : 0;
    degree_bits(edges, shift, seen, dup);
    size_t o = 0;
    for (size_t i = 0; i < edges.size(); ++i) {
      const u32 x = (u32)(edges[i] >> shift) & kMask;
      if ((dup[x >> 5].load(std::memory_order_relaxed) >> (x & 31)) & 1)
        edges[o++] = edges[i];
    }
    edges.resize(o);
    std::printf("exact %u R%u %zu\n", nonce, r, o);
    std::fflush(stdout);
  }
  std::ofstream out(argv[2], std::ios::binary);
  out.write(reinterpret_cast<const char *>(edges.data()), (std::streamsize)(edges.size() * 8));
  out.close();
  if (!out) {
    std::fprintf(stderr, "write failed\n");
    return 1;
  }
  std::printf("r7-input %u %zu %s\n", nonce, edges.size(), argv[2]);
  return 0;
}
