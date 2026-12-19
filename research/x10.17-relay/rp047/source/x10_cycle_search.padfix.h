// Derived from Cuckaroo Cycle.
// Copyright (c) 2018-2020 Jiri Vadura (photon) and John Tromp
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <array>
#include <vector>
#include <stdint.h>

enum X10Fault : unsigned {
  X10_SEEDA_SHARED = 1u, X10_SEEDA_BUCKET = 2u,
  X10_SEEDB_SHARED = 4u, X10_SEEDB_BUCKET = 8u,
  X10_ROUND_BUCKET = 16u, X10_TAIL_CAPACITY = 32u,
  X10_COMPRESSOR = 64u, X10_CANDIDATE_LIMIT = 128u, X10_SEARCH_LIMIT = 256u,
  X10_RECOVERY_MISSING = 512u, X10_RECOVERY_AMBIGUOUS = 1024u,
  X10_INVALID_PROOF = 2048u, X10_INVALID_TAIL = 4096u, X10_EMPTY_TAIL = 8192u
};

struct X10CycleCandidates {
  std::array<std::array<uint2, PROOFSIZE>, MAXSOLS> edges{};
  u32 count = 0;
  unsigned fault = 0;
};

#ifndef X10_SEARCH_PREFETCH
#define X10_SEARCH_PREFETCH 8
#endif

// RP-046 D1: the final drain documents (UINT32_MAX,UINT32_MAX) padding/null
// records. They are not edges. Compact the real records, keep any other
// out-of-range endpoint as X10_INVALID_TAIL (the verifier gate is not weakened),
// and map cycle endpoints through the compacted array.
template <typename StopRequested>
X10CycleCandidates x10_find_cycle_candidates(graph<word_t> &cg, const uint2 *edges,
                                             u32 nedges, StopRequested stop_requested) {
  X10CycleCandidates candidates;
  if (stop_requested())
    return candidates;
  std::vector<uint2> real;
  real.reserve(nedges);
  for (u32 i = 0; i < nedges; i++) {
    if ((i & 1023) == 0 && stop_requested())
      return candidates;
    const uint2 e = edges[i];
    if (e.x == UINT32_MAX && e.y == UINT32_MAX)
      continue; // documented final-drain padding, not an edge
    if (e.x > EDGEMASK || e.y > EDGEMASK) {
      candidates.fault = X10_INVALID_TAIL;
      return candidates;
    }
    real.push_back(e);
  }
  cg.reset();
  const auto prior_overflows = cg.compressu->overflows + cg.compressv->overflows;
  for (std::size_t i = 0; i < real.size(); i++) {
    if ((i & 1023) == 0 && stop_requested())
      return candidates;
#if X10_SEARCH_PREFETCH > 0
    if (i + X10_SEARCH_PREFETCH < real.size())
      cg.prefetch_edge(real[i + X10_SEARCH_PREFETCH].x, real[i + X10_SEARCH_PREFETCH].y);
#endif
    cg.add_compress_edge(real[i].x, real[i].y);
    if (cg.search_limited || cg.nsols == MAXSOLS)
      break;
  }
  if (cg.compressu->overflows + cg.compressv->overflows != prior_overflows)
    candidates.fault |= X10_COMPRESSOR;
  if (cg.search_limited)
    candidates.fault |= X10_SEARCH_LIMIT;
  if (cg.nsols == MAXSOLS)
    candidates.fault |= X10_CANDIDATE_LIMIT;
  if (!candidates.fault && !stop_requested()) {
    candidates.count = cg.nsols;
    for (u32 s = 0; s < candidates.count; ++s)
      for (u32 j = 0; j < PROOFSIZE; ++j)
        candidates.edges[s][j] = real[cg.sols[s][j]];
  }
  return candidates;
}
