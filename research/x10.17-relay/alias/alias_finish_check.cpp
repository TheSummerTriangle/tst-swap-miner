// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
//
// Host end-to-end check of the S2 hand-off (DRAFT): runs the S1 finisher
// (../cuda/alias_finisher.hpp, the copy the relay uses) on an alias_ref residue,
// recovers each cycle's edge indices by a full CPU scan of the synthetic graph
// (the GPU Recovery kernel's job in the miner), and verifies every proof with
// tst::c29s::verify. Prints "proof NONCE i0 .. i31" lines in the relay's format.
//
// Build (from this directory):
//   g++ -std=c++20 -O3 -march=native -fopenmp -I../../../include -I../../../src/consensus
//       -I../../../third_party/swap-c29 alias_finish_check.cpp
//       ../../../src/consensus/cuckaroo29s.cpp ../../../third_party/swap-c29/blake2b-ref.c -o alias_finish_check
// Run: ./alias_finish_check NONCE RESIDUE.bin [SEED=0]
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <string_view>
#include <vector>

#include "../cuda/alias_finisher.hpp"
#include "tst/cuckaroo29s.hpp"

using u32 = std::uint32_t;
using u64 = std::uint64_t;

int main(int argc, char **argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: %s NONCE RESIDUE.bin [SEED=0]\n", argv[0]);
    return 2;
  }
  const u32 nonce = (u32)std::strtoul(argv[1], nullptr, 0);
  const u64 seed = argc > 3 ? std::strtoull(argv[3], nullptr, 0) : 0;
  std::ifstream f(argv[2], std::ios::binary | std::ios::ate);
  if (!f || f.tellg() % 8) {
    std::fprintf(stderr, "bad residue\n");
    return 1;
  }
  std::vector<u64> residue((size_t)f.tellg() / 8);
  f.seekg(0);
  f.read(reinterpret_cast<char *>(residue.data()), (std::streamsize)(residue.size() * 8));

  auto finisher = std::make_unique<s1::Finisher>();
  finisher->run(residue);
  std::printf("finish %u residue=%zu core=%u cycles=%zu\n", nonce, residue.size(), finisher->core,
              finisher->cycles.size());

  constexpr std::string_view domain = "TST Miner synthetic Cuckaroo29s v1";
  tst::c29s::Bytes pre_pow(domain.begin(), domain.end());
  for (unsigned i = 0; i < 8; ++i)
    pre_pow.push_back((std::uint8_t)(seed >> (8 * i)));
  const auto keys = tst::c29s::derive_keys(pre_pow, nonce);
  constexpr u32 kEdges = 1u << 29, kMask = kEdges - 1;

  int bad = 0;
  for (const auto &cycle : finisher->cycles) {
    std::vector<u32> ids(32, UINT32_MAX), hits(32, 0);
#pragma omp parallel for schedule(dynamic, 4096)
    for (long block = 0; block < (long)(kEdges / 64); ++block) {
      const auto out = tst::c29s::sipblock64(keys, (u32)block * 64);
      for (u32 i = 0; i < 64; ++i) {
        const u64 e = (out[i] & kMask) | (((out[i] >> 32) & kMask) << 32);
        const auto it = std::lower_bound(cycle.begin(), cycle.end(), e);
        if (it != cycle.end() && *it == e) {
          const size_t k = (size_t)(it - cycle.begin());
#pragma omp critical
          {
            ++hits[k];
            ids[k] = std::min<u32>(ids[k], (u32)block * 64 + i);
          }
        }
      }
    }
    bool ok = true;
    for (u32 k = 0; k < 32; ++k)
      ok &= hits[k] == 1; // missing or ambiguous, as X10_RECOVERY_MISSING / _AMBIGUOUS
    tst::c29s::Proof proof{};
    std::sort(ids.begin(), ids.end());
    std::copy(ids.begin(), ids.end(), proof.begin());
    const bool valid = ok && static_cast<bool>(tst::c29s::verify(pre_pow, nonce, proof));
    std::printf("proof %u", nonce);
    for (u32 id : proof)
      std::printf(" %u", id);
    std::printf("%s\n", valid ? "" : " INVALID");
    bad += !valid;
  }
  return bad ? 3 : 0;
}
