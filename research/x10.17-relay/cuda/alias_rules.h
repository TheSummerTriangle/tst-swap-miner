// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
//
// Track A S2 (DRAFT): the rules of the aliased late-round trim, shared by the
// CUDA kernels (alias_trim.cuh) and the host reference (../alias/alias_ref.cpp)
// so that both make the same decision for every edge.
//
// Schedule 0 is the tst-research #113 rule that the S0 model, the S1 residues
// and the S2-P0 probe (#119) use:
//   owners of R7          2048, owner(v) = v >> 18 (eight R6 v>>15 rows each)
//   destinations of r     d = min(2048, ceil(live_in(r) / 12500))
//   owner of an edge      group(x, n) = (x * n) >> 29 on the counted side
//   counted side          v in odd rounds, u in even rounds
//   plane of r            24 KiB if d > 1024, 32 KiB if d > 512, else 64 KiB
//   counter slot          SplitMix64(x + 0x9e3779b97f4a7c15 * (r + 1)), high
//                         32 bits scaled to 4 * plane_bytes two-bit slots
//   keep                  counter >= 2 (saturating), so an edge is removed only
//                         when its slot saw exactly one edge of its owner
//   pass-through          an owner above 16384 edges is kept unfiltered
//   stop                  after the first round that leaves <= 2^19 edges
//
// Schedule 1 is the #117-style variant: the same rule with at least
// X10_ALIAS_MIN_OWNERS owners and the whole shared tile (X10_ALIAS_TILE_BYTES)
// as the plane in every round. #117 modelled a related adaptive plane; there is
// no #113-style host record of this exact rule yet, so schedule 1 needs its own
// host replay (alias_ref.cpp --schedule 1) before any S2 arm uses it.
#pragma once
#include <stdint.h>

#if defined(__CUDACC__)
#define X10A_HD __host__ __device__ __forceinline__
#else
#define X10A_HD inline
#endif

#ifndef X10_ALIAS_SCHEDULE
#define X10_ALIAS_SCHEDULE 0
#endif
// Shared bytes of the staging tile; the counter plane reuses the same bytes.
// 65536 is the S2-P0 geometry. 81920 lets schedule 1 use an 80 KiB plane
// (#117's cap) and still fits 99 KiB with the 16 KiB of run tables.
#ifndef X10_ALIAS_TILE_BYTES
#define X10_ALIAS_TILE_BYTES 65536
#endif
#ifndef X10_ALIAS_MIN_OWNERS
#define X10_ALIAS_MIN_OWNERS 70
#endif

#if X10_ALIAS_SCHEDULE != 0 && X10_ALIAS_SCHEDULE != 1
#error "X10_ALIAS_SCHEDULE must be 0 (#113 rule) or 1 (#117-style planes)"
#endif
#if X10_ALIAS_TILE_BYTES % 8192 != 0 || X10_ALIAS_TILE_BYTES < 65536 || X10_ALIAS_TILE_BYTES > 81920
#error "X10_ALIAS_TILE_BYTES must be a multiple of 8 KiB from 64 KiB to 80 KiB"
#endif

namespace x10a {

typedef uint32_t u32;
typedef uint64_t u64;

constexpr u32 kFirstRound = 7;         // R0..R6 stay the exact dship2 kernels
constexpr u32 kR7Owners = 2048;        // v >> 18
constexpr u32 kMaxOwners = 2048;       // run tables are sized for this
constexpr u32 kOwnerEdges = 12500;     // live edges per destination owner
constexpr u32 kThreads = 1024;
constexpr u32 kPerThread = 16;
constexpr u32 kWindow = kThreads * kPerThread; // 16384 edges filtered at once
constexpr u32 kBucketCap = 16384;      // output records per destination owner
constexpr u32 kStopEdges = 1u << 19;   // hand-off size (the S1 finisher's capacity)
constexpr u32 kNodeBits = 29;
constexpr u32 kTileBytes = X10_ALIAS_TILE_BYTES;
constexpr u32 kTileRecords = kTileBytes / 8;
constexpr u64 kMissing = ~(u64)0;      // never a real edge: endpoints are 29-bit

// Endpoint on the side round r counts: v (high word) in odd rounds, u in even.
X10A_HD u32 side(u64 e, u32 r) { return (u32)(e >> (32 * (r & 1))); }

// Owner of node x among n owners: proportional node ranges.
X10A_HD u32 group(u32 x, u32 n) { return (u32)(((u64)x * n) >> kNodeBits); }

X10A_HD u64 mix(u64 h) {
  h = (h ^ (h >> 30)) * 0xbf58476d1ce4e5b9ULL;
  h = (h ^ (h >> 27)) * 0x94d049bb133111ebULL;
  return h ^ (h >> 31);
}

// Two-bit counter slot of node x in round r, for a plane of `slots` counters.
X10A_HD u32 slot(u32 x, u32 r, u32 slots) {
  const u64 h = mix((u64)x + 0x9e3779b97f4a7c15ULL * (u64)(r + 1));
  return (u32)(((h >> 32) * (u64)slots) >> 32);
}

struct Plan {
  u32 dests;       // owners of this round's output (the next round's owners)
  u32 plane_bytes; // counter plane of this round: 4 two-bit slots per byte
};

X10A_HD Plan plan(u32 live_in) {
  u32 d = (u32)(((u64)live_in + kOwnerEdges - 1) / kOwnerEdges);
  if (d > kMaxOwners) d = kMaxOwners;
#if X10_ALIAS_SCHEDULE == 0
  if (d == 0) d = 1;
  const u32 plane = d > 1024 ? 24576u : d > 512 ? 32768u : 65536u;
#else
  if (d < X10_ALIAS_MIN_OWNERS) d = X10_ALIAS_MIN_OWNERS;
  const u32 plane = kTileBytes;
#endif
  Plan p;
  p.dests = d;
  p.plane_bytes = plane;
  return p;
}

static_assert(kWindow == kBucketCap, "a destination owner must fit one filter window");
static_assert(kMaxOwners == 2 * kThreads, "the run scan gives each thread two destinations");
static_assert(65536 <= kTileBytes, "the schedule 0 plane must fit the tile");

} // namespace x10a
