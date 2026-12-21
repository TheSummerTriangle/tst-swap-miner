// Cuckaroo Cycle, a memory-hard proof-of-work by John Tromp
// Copyright (c) 2018-2020 Jiri Vadura (photon) and John Tromp
// This software is covered by the FAIR MINING license
// SPDX-License-Identifier: GPL-2.0-or-later

// X10_MEM8: opt-in 8 GB layout. The default build leaves the token stream
// unchanged so its deterministic executable hash is preserved.
#ifndef X10_MEM8
#define X10_MEM8 0
#endif

#include <stdio.h>
#include <string.h>
#include <vector>
#include <assert.h>
#include <algorithm>
#include <type_traits>
#include "gpu_compat.h"
#include "cuckaroo.hpp"
#include "graph.hpp"
#include "../crypto/siphash.cuh"
#include "../crypto/blake2.h"
#include "seeda_checkpoint.h"

// RP-042 diagnostic: Tail-Resident Checkpoint (TRC-S) selection.
#ifndef SEEDA_TRC_S
#define SEEDA_TRC_S 0
#endif
#ifndef SEEDA_TRC_TPB
#define SEEDA_TRC_TPB 512
#endif
#ifndef SEEDA_TRC_BPSM
#define SEEDA_TRC_BPSM 2
#endif
#if SEEDA_TRC_S
#include "rp042_trc_schedule.h"
#endif

// RP-042 bounded geometries.  The control is the production 512x2 C16 build.
#if !SEEDA_TRC_S && (SEEDA_TRC_TPB != 512 || SEEDA_TRC_BPSM != 2)
#error "C16 control requires SEEDA_TRC_TPB=512, SEEDA_TRC_BPSM=2"
#endif
#if (SEEDA_TRC_S == 20 || SEEDA_TRC_S == 22) && (SEEDA_TRC_TPB != 512 || SEEDA_TRC_BPSM != 2)
#error "TRC-20/22 require SEEDA_TRC_TPB=512, SEEDA_TRC_BPSM=2"
#endif
#if (SEEDA_TRC_S == 32 || SEEDA_TRC_S == 40 || SEEDA_TRC_S == 44) && (SEEDA_TRC_TPB != 256 || SEEDA_TRC_BPSM != 2)
#error "TRC-32/40/44 require SEEDA_TRC_TPB=256, SEEDA_TRC_BPSM=2"
#endif
#if (SEEDA_TRC_S == 56) && (SEEDA_TRC_TPB != 128 || SEEDA_TRC_BPSM != 3)
#error "TRC-56 requires SEEDA_TRC_TPB=128, SEEDA_TRC_BPSM=3"
#endif
#if (SEEDA_TRC_S == 63) && !((SEEDA_TRC_TPB == 128 && SEEDA_TRC_BPSM == 3) || (SEEDA_TRC_TPB == 256 && SEEDA_TRC_BPSM == 1))
#error "TRC-63 requires 128x3 (conditional) or 256x1 (alternative)"
#endif

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint64_t u64; // save some typing

#ifndef MAXSOLS
#define MAXSOLS 4
#endif

#ifndef IDXSHIFT
// number of bits of compression of surviving edge endpoints
// reduces space used in cycle finding, but too high a value
// results in NODE OVERFLOW warnings and fake cycles
#ifndef IDXSHIFT
#define IDXSHIFT 9
#endif
#endif

const u32 MAXEDGES = NEDGES >> IDXSHIFT;
#include "x10_cycle_search.hpp"

// RP-044 diagnostic: the SeedA producer is compiled in a separate TU
// without the global register cap. The production TU keeps its 64-register
// cap for every other kernel and only calls this launcher.
extern "C" cudaError_t rp044_launch_seeda_checked(const siphash_keys &sipkeys,
                                   ulonglong4 *buffer, u32 *indexes,
                                   unsigned blocks, unsigned tpb,
                                   cudaStream_t stream);
extern "C" cudaError_t rp044_seeda_read_fault_checked(unsigned* fault);


#ifndef XBITS
#ifndef XBITS
#define XBITS 6
#endif
#endif

const u32 NX        = 1 << XBITS;
const u32 NX2       = NX * NX;
const u32 XMASK     = NX - 1;
const u32 YBITS     = XBITS;
const u32 NY        = 1 << YBITS;
const u32 YZBITS    = EDGEBITS - XBITS;
const u32 ZBITS     = YZBITS - YBITS;
const u32 NZ        = 1 << ZBITS;
const u32 ZMASK     = NZ - 1;

#ifndef NEPS_A
#define NEPS_A 133
#endif
#ifndef NEPS_B
#define NEPS_B 88
#endif
#define NEPS 128

const u32 EDGES_A = NZ * NEPS_A / NEPS;
const u32 EDGES_B = NZ * NEPS_B / NEPS;

// RP-026 O2 / RP-030 O6: destination-owned Round 0 sub-buckets. The SeedB
// transpose keys each destination stream on u >> (ZBITS - X10_SUBBITS) instead
// of u >> ZBITS. All edges with the same full node0 still share one stream, so
// the saturating 2-bit bucket-local counter identity is exact.
//
// RP-030 candidate A uses one bit fewer of sub-bucket key (32,768 sub-buckets
// of ~16.4k edges instead of 65,536 of ~8.2k). Round 0 then has half as many
// blocks over twice the edges, so the deep-log output has half as many
// (block, segment) runs and twice the run length; SeedB uses 256 bins of 13
// slots (three 512-thread blocks/SM). The deep log and Round1Deep are
// unchanged.
#ifndef X10_SUBBITS
#define X10_SUBBITS 1
#endif
#ifndef X10_EDGES_S
#define X10_EDGES_S 17920
#endif
#ifndef X10_STAGING_SLOTS
#define X10_STAGING_SLOTS 13
#endif
static_assert(X10_EDGES_S >= (1u << (ZBITS - X10_SUBBITS)) + 1536u,
              "RP-030 candidate A needs a 1536-edge capacity margin over the mean sub-bucket");
constexpr int X10_NSUB = 1 << X10_SUBBITS;
constexpr u32 X10_NZSUB = NZ >> X10_SUBBITS;
constexpr u32 X10_NXSUB = NX2 << X10_SUBBITS;
constexpr u32 X10_BINS_PER_ROW = NX << X10_SUBBITS;
constexpr u32 X10_BINMASK = X10_BINS_PER_ROW - 1;
constexpr u32 X10_SUBMASK = X10_NSUB - 1;

const u32 ROW_EDGES_A = EDGES_A * NY;
const u32 ROW_EDGES_B = EDGES_B * NY;

#ifndef WARP_DST_ATOMICS
#define WARP_DST_ATOMICS 1
#endif
#ifndef WARP_DST_ATOMICS_LATE
#define WARP_DST_ATOMICS_LATE 0
#endif

#ifndef ROUND_U64_EDGE_LOAD
#define ROUND_U64_EDGE_LOAD 0
#endif
#ifndef ROUND1_COUNT_NORMAL_LOAD
#define ROUND1_COUNT_NORMAL_LOAD 0
#endif
#ifndef ROUND23_COUNT_NORMAL_LOAD
#define ROUND23_COUNT_NORMAL_LOAD 0
#endif
#ifndef FUSE_FINAL_TAIL_COUNT_NORMAL_LOAD
#define FUSE_FINAL_TAIL_COUNT_NORMAL_LOAD 0
#endif
#ifndef TARI_C29_DEFAULT_NTRIMS
#define TARI_C29_DEFAULT_NTRIMS 50
#endif
#ifndef ROUND_U64_EDGE_STORE
#define ROUND_U64_EDGE_STORE 1
#endif

#ifndef ROUND0_TPB
#define ROUND0_TPB 1024
#endif
#ifndef ROUND1_TPB
#define ROUND1_TPB 1024
#endif
#ifndef ROUND23_TPB
#define ROUND23_TPB 1024
#endif
#ifndef ROUND_LATE_TPB
#define ROUND_LATE_TPB 0
#endif

#ifndef SKIP_LATE_NULL_CHECKS
#define SKIP_LATE_NULL_CHECKS 1
#endif

#ifndef PINNED_EDGE_HOST
#define PINNED_EDGE_HOST 1
#endif
#ifndef TARI_TEST_FORCE_ZERO_YIELD
#define TARI_TEST_FORCE_ZERO_YIELD 0
#endif
#ifndef TARI_TEST_FORCE_CUDA_ERROR
#define TARI_TEST_FORCE_CUDA_ERROR 0
#endif

#ifndef RECOVERY_SMALL_OUTPUT
#define RECOVERY_SMALL_OUTPUT 0
#endif

#ifndef SEEDA_REHASH
#define SEEDA_REHASH 0
#endif
// Experimental. SeedA buffers the first C hashes of each 64-edge block in
// registers and restarts from a saved state for the rest (seeda_checkpoint.h):
// 64 + (63 - C) hashes per block instead of 127. Non-zero overrides SEEDA_REHASH.
#ifndef SEEDA_CHECKPOINT
#define SEEDA_CHECKPOINT 0
#endif
#if SEEDA_CHECKPOINT != 0 && SEEDA_CHECKPOINT != 8 && SEEDA_CHECKPOINT != 16 && SEEDA_CHECKPOINT != 32
#error "SEEDA_CHECKPOINT must be 0, 8, 16 or 32"
#endif

#ifndef GPUASSERT_RESET_ON_ERROR
#define GPUASSERT_RESET_ON_ERROR 0
#endif

#ifndef TRIM_STAGE_TIMING
#define TRIM_STAGE_TIMING 0
#endif

#ifndef SEEDB_REVERSE_LOOP
#define SEEDB_REVERSE_LOOP 0
#endif
#ifndef ROUND0_DST_HASH_DYNAMIC_BITS
#define ROUND0_DST_HASH_DYNAMIC_BITS 0
#endif
#ifndef ROUND0_DST_HASH_DYNAMIC_PROBES
#define ROUND0_DST_HASH_DYNAMIC_PROBES 8
#endif
#ifndef ROUND0_DST_HASH_FALLBACK_PLAIN
#define ROUND0_DST_HASH_FALLBACK_PLAIN 0
#endif
#ifndef ROUND0_DST_HASH_REPLAY_NORMAL_LOAD
#define ROUND0_DST_HASH_REPLAY_NORMAL_LOAD 0
#endif
#ifndef ROUND0_DST_HASH_REVERSE_INSERT
#define ROUND0_DST_HASH_REVERSE_INSERT 0
#endif
#ifndef FUSE_FINAL_TAIL_CURRENT
#define FUSE_FINAL_TAIL_CURRENT 0
#endif
// Experimental. Rounds 2, 3 and the late rounds zero their source bucket
// counts once they have read them, replacing the per-round index memsets.
#ifndef LATE_ROUND_SELF_ZERO_IDX
#define LATE_ROUND_SELF_ZERO_IDX 0
#endif
// Experimental. Each trimmer gets its own stream, and Round 0 through the
// final count copy is launched as one CUDA graph built on first use.
#ifndef TRIM_CUDA_GRAPH
#define TRIM_CUDA_GRAPH 0
#endif
// Experimental. A trim round normally reads each source bucket twice: once to
// build the shared degree bitmaps and once to filter and write survivors. When
// ROUND_STAGE_CACHE is set, single-part rounds also copy the leading part of the
// bucket into dynamic shared memory during the counting pass and filter from
// that copy, so the second pass stops re-reading those edges from DRAM. Only the
// first stageEdges slots of a bucket are staged; the rest of a wider bucket keeps
// the existing two-read path, so the limit can be tuned per round to the shared
// memory an SM can supply without losing resident blocks. The host checks the
// device's shared memory limits before opting a kernel in and falls back to the
// two-read path if they do not fit.
#ifndef ROUND_STAGE_CACHE
#define ROUND_STAGE_CACHE 1
#endif
// Rounds 0, 2 and 3 run 1024 threads per block, which already limits the SM to one
// resident block at the 64-register cap, so they can stage as much of the bucket as
// shared memory holds: a whole Round 2 or Round 3 bucket, a third of a Round 0 one.
#ifndef ROUND0_STAGE_EDGES
#define ROUND0_STAGE_EDGES (EDGES_B / 2)
#endif
#ifndef ROUND23_STAGE_EDGES
#define ROUND23_STAGE_EDGES (EDGES_B / 2)
#endif
// Late rounds run 320 threads per block and must keep ROUND_LATE_BLOCKS_PER_SM
// resident blocks per SM, so their staging is capped.
#ifndef ROUND_LATE_STAGE_EDGES
#define ROUND_LATE_STAGE_EDGES 2560
#endif
// Resident late-round blocks per SM that staging must not take away: 320 threads at
// the 64-register cap.
#ifndef ROUND_LATE_BLOCKS_PER_SM
#define ROUND_LATE_BLOCKS_PER_SM 3
#endif
// RP-032 (rebased from RP-027 S6): from this late round on, use a register-window
// sparse kernel that keeps the whole bucket in registers (no shared staging, no
// second read).  X10.12's late rounds are byte-identical to X10.10's.
#ifndef ROUND_LATE_SPARSE_FROM
#define ROUND_LATE_SPARSE_FROM 11
#endif
#ifndef ROUND_LATE_SPARSE_TPB
#define ROUND_LATE_SPARSE_TPB 128
#endif
#ifndef ROUND_LATE_SPARSE_WIN
#define ROUND_LATE_SPARSE_WIN 8
#endif
// Diagnostics only: with this set, every Round block adds its staged and re-read edge
// counts to two global counters that the host can read back outside the timed region.
// It costs two global atomics per block per round inside the timed region, so the
// screened build leaves it off.
#ifndef ROUND_STAGE_DIAGNOSTICS
#define ROUND_STAGE_DIAGNOSTICS 0
#endif
// Template argument of the launched Round instantiations; 0 with the flag off, which
// is the original kernel taking no dynamic shared memory.
#if ROUND_STAGE_CACHE
#define ROUND0_STAGE_CAP ROUND0_STAGE_EDGES
#define ROUND23_STAGE_CAP ROUND23_STAGE_EDGES
#define ROUND_LATE_STAGE_CAP ROUND_LATE_STAGE_EDGES
#else
#define ROUND0_STAGE_CAP 0
#define ROUND23_STAGE_CAP 0
#define ROUND_LATE_STAGE_CAP 0
#endif
#if TRIM_CUDA_GRAPH && !SQUASH_OUTPUT
#error "TRIM_CUDA_GRAPH needs SQUASH_OUTPUT: the verbose path syncs the device between rounds"
#endif
#if TRIM_CUDA_GRAPH && TARI_GPU_HIP
#error "TRIM_CUDA_GRAPH is not supported by the HIP (AMD) build"
#endif
// Experimental. Source buckets per block in the late rounds; 1 keeps Round,
// 2, 4 or 8 use RoundMulti with NX2 / LATE_ROUND_BPB blocks.
#ifndef LATE_ROUND_BPB
#define LATE_ROUND_BPB 1
#endif
#if LATE_ROUND_BPB != 1 && LATE_ROUND_BPB != 2 && LATE_ROUND_BPB != 4 && LATE_ROUND_BPB != 8
#error "LATE_ROUND_BPB must be 1, 2, 4 or 8"
#endif
// Number of Parts of BufferB, all but one of which will overlap BufferA
#ifndef NB
#define NB 2
#endif

#ifndef NA
#define NA  ((NB * NEPS_A + NEPS_B-1) / NEPS_B)
#endif

__constant__ uint2 recoveredges[PROOFSIZE];
// X10 runs a single slot, so one sticky error word covers all trim launches.
__device__ unsigned x10_trim_fault;

__device__ void x10_flag_trim_fault(X10Fault fault) {
  atomicOr(&x10_trim_fault, fault);
}

__device__ u64 dipblock(const siphash_keys &keys, const word_t edge, u64 *buf) {
  diphash_state<> shs(keys);
  word_t edge0 = edge & ~EDGE_BLOCK_MASK;
  u32 i;
  for (i=0; i < EDGE_BLOCK_MASK; i++) {
    shs.hash24(edge0 + i);
    buf[i] = shs.xor_lanes();
  }
  shs.hash24(edge0 + i);
  buf[i] = 0;
  return shs.xor_lanes();
}

__device__ u32 endpoint(uint2 nodes, int uorv) {
  return uorv ? nodes.y : nodes.x;
}

#ifndef FLUSHA // should perhaps be in trimparams and passed as template parameter
#define FLUSHA 8
#endif

// Rank 1 SeedA (cooperative four-edge flush): staging window in uint2 slots.
// 46 uint2 = 92 banks per row (gcd(92,32)=4) is bank-strided, unlike the old
// 32-slot 64-bank (aliased) row. 46*NX*8 + NX*4 = 47,616 B keeps two 512-thread
// blocks under the 48 KiB static shared limit and the SM86 register file.
#ifndef SEEDA_STAGING_A
#if SEEDA_TRC_TPB == 128
#define SEEDA_STAGING_A 30
#else
#define SEEDA_STAGING_A 46
#endif
#endif

// RP-042 diagnostic: owner lanes per staging row for the flush mapping.
#if SEEDA_TRC_TPB == 128
#define SEEDA_OWNER_LANES 1
#elif SEEDA_TRC_TPB == 256
#define SEEDA_OWNER_LANES 2
#else
#define SEEDA_OWNER_LANES 4
#endif

// SeedA's per-edge body. Every thread of the block must call it the same
// number of times (64 per edge block), because it has two barriers.
// Keep the upstream flush threshold and reserve extra shared slots for skew.
template<int maxOut>
__device__ __forceinline__ void seedAEmit(const u64 edge, uint2 (*tmp)[4*FLUSHA], int *counters, const int col,
                                          ulonglong4 * __restrict__ buffer, u32 * __restrict__ indexes) {
  const int STAGING_A = 4*FLUSHA;
  const int TMPPERLL4 = sizeof(ulonglong4) / sizeof(uint2);
  u32 node0 = edge & EDGEMASK;
  u32 node1 = (edge >> 32) & EDGEMASK;
  int row = node0 >> YZBITS;
  int counter = atomicAdd(counters + row, 1);
  if (counter < STAGING_A)
    tmp[row][counter] = make_uint2(node0, node1);
  else
    x10_flag_trim_fault(X10_SEEDA_SHARED);
  __syncthreads();
  if (counter == FLUSHA-1) {
    int localIdx = min(STAGING_A, counters[row]);
    int newCount = localIdx % FLUSHA;
    int nflush = localIdx - newCount;
    u32 grp = row * NX + col;
    int cnt = atomicAdd(indexes + grp, nflush);
    if (cnt > maxOut - nflush)
      x10_flag_trim_fault(X10_SEEDA_BUCKET);
    else
      for (int i = 0; i < nflush; i += TMPPERLL4)
        buffer[((u64)grp * maxOut + cnt + i) / TMPPERLL4] = *(ulonglong4 *)(&tmp[row][i]);
    for (int t = 0; t < newCount; t++) {
      tmp[row][t] = tmp[row][t + nflush];
    }
    counters[row] = newCount;
  }
  __syncthreads();
}

// Rank 1 cooperative SeedA flushing. seedAPush stages or directly overflows one
// edge and performs no barrier; every thread of the block must still call it 64
// times per 64-edge block (in emit order). seedAFlush drains each row's staged
// window using the four threads that own that row (512-thread block, NX=128 rows
// => exactly 4 owner threads per row: row = lid >> 2, sub = lid & 3).
//
// The SipHash C16 checkpoint schedule (seedaCheckpointBlock) is untouched: it
// calls emit() exactly 64 times, so the caller flushes once every four pushes.
// 64 is a multiple of 4, so flushes fall in lockstep across every thread and
// both barriers stay a whole-block rendezvous.

// One staged-or-direct edge, no barrier. Mirrors the X10.6 SeedB direct-overflow
// mechanism so a staging spill never faults the whole graph.
template<int maxOut>
__device__ __forceinline__ void seedAPush(const u64 edge, uint2 (*tmp)[SEEDA_STAGING_A], int *counters,
                                          const int col, ulonglong4 * __restrict__ buffer,
                                          u32 * __restrict__ indexes) {
  const u32 node0 = edge & EDGEMASK;
  const u32 node1 = (edge >> 32) & EDGEMASK;
  const int row = node0 >> YZBITS;
  const int counter = atomicAdd(counters + row, 1);
  if (counter < SEEDA_STAGING_A) {
    tmp[row][counter] = make_uint2(node0, node1);
  } else {
    // Direct overflow is already ordered by the shared ticket; reserve one slot.
    const u32 grp = row * NX + col;
    const int cnt = atomicAdd(indexes + grp, 1);
    if (cnt >= maxOut)
      x10_flag_trim_fault(X10_SEEDA_BUCKET);
    else
      reinterpret_cast<uint2 *>(buffer)[(u64)grp * maxOut + cnt] = make_uint2(node0, node1);
  }
}

// Cooperative four-lane flush for the row that owns thread `lid`.
template<int maxOut>
__device__ __noinline__ void seedAFlush(uint2 (*tmp)[SEEDA_STAGING_A], int *counters, const int col,
                                           ulonglong4 * __restrict__ buffer, u32 * __restrict__ indexes,
                                           const int lid) {
  __syncthreads(); // publish every staged write / direct reservation of the batch
#if SEEDA_OWNER_LANES == 4
  const int row = lid >> 2;   // 0..NX-1 when dim == NX*4
  const int sub = lid & 3;    // 0..3 within the owner group
  const int leader = lid & 28; // warp-local lane of this owner group's sub==0 lane
  const unsigned owner_mask = 0xFu << leader;
#elif SEEDA_OWNER_LANES == 2
  const int row = lid >> 1;
  const int sub = lid & 1;
  const int leader = lid & 30;
  const unsigned owner_mask = 0x3u << leader;
#else
  const int row = lid;
  const int sub = 0;
  const int leader = lid;
  const unsigned owner_mask = 0xFFFFFFFFu;
#endif
  if (row < NX) {
    const u32 grp = (u32)row * NX + col;
    int newCount = 0, nflush = 0, cnt = 0;
    if (sub == 0) {
      const int localIdx = min(SEEDA_STAGING_A, counters[row]);
      newCount = localIdx & (SEEDA_OWNER_LANES - 1);
      nflush = localIdx - newCount;
      if (nflush > 0)
        cnt = atomicAdd(indexes + grp, nflush);
    }
#if SEEDA_OWNER_LANES > 1
    newCount = __shfl_sync(0xffffffffu, newCount, leader);
    nflush   = __shfl_sync(0xffffffffu, nflush,   leader);
    cnt      = __shfl_sync(0xffffffffu, cnt,      leader);
#endif
    if (nflush > 0) {
      if (cnt > maxOut - nflush) {
        if (sub == 0)
          x10_flag_trim_fault(X10_SEEDA_BUCKET);
      } else if (cnt & 1) {
        // A prior direct overflow left the base unaligned: exact per-slot stores.
        uint2 *dst2 = reinterpret_cast<uint2 *>(buffer) + (u64)grp * maxOut + cnt;
#pragma unroll 1
        for (int i = sub; i < nflush; i += SEEDA_OWNER_LANES)
          dst2[i] = tmp[row][i];
      } else {
        // Aligned fast path. Odd row stride (46) keeps rows 16-byte (uint4) but
        // not 32-byte aligned, so drain as uint4 (two uint2 each), not ulonglong4.
        uint4 *dst4 = reinterpret_cast<uint4 *>(buffer) + ((u64)grp * maxOut + cnt) / 2;
        const uint4 *src4 = reinterpret_cast<const uint4 *>(&tmp[row][0]);
#pragma unroll 1
        for (int j = sub; j < (nflush >> 1); j += SEEDA_OWNER_LANES)
          dst4[j] = src4[j];
      }
#if SEEDA_OWNER_LANES > 1
      // the owner lanes only: finish staging reads before overwriting residual slots
      __syncwarp(owner_mask);
#endif // the four owner lanes only: finish staging reads before overwriting residual slots
#pragma unroll 1
      for (int t = sub; t < newCount; t += SEEDA_OWNER_LANES)
        tmp[row][t] = tmp[row][nflush + t];
      if (sub == 0)
        counters[row] = newCount;
    }
  }
  __syncthreads(); // stage the reset before the next batch's pushes
}

#ifndef RP044_EXTERNAL_SEEDA
template<int maxOut>
__global__ void
#if SEEDA_TRC_S
__launch_bounds__(SEEDA_TRC_TPB, SEEDA_TRC_BPSM)
#endif
SeedA(const siphash_keys sipkeys, ulonglong4 * __restrict__ buffer, u32 * __restrict__ indexes) {
  const int group = blockIdx.x;
  const int dim = blockDim.x;
  const int lid = threadIdx.x;
  const int gid = group * dim + lid;
  const int nthreads = gridDim.x * dim;

  __shared__ TARI_LDS_ALIGN_ULL4 uint2 tmp[NX][SEEDA_STAGING_A]; // rows 16-byte (uint4) aligned
  __shared__ int counters[NX];
#if !SEEDA_CHECKPOINT && !SEEDA_REHASH
  u64 buf[EDGE_BLOCK_SIZE];
#endif

  for (int row = lid; row < NX; row += dim)
    counters[row] = 0;
  __syncthreads();

  const int col = group % NX;
  const int loops = NEDGES / nthreads; // assuming THREADS_HAVE_EDGES checked
  int emitted = 0; // per-thread emit counter; flush once every four pushes
  for (int blk = 0; blk < loops; blk += EDGE_BLOCK_SIZE) {
    u32 nonce0 = gid * loops + blk;
#if SEEDA_TRC_S
    static_assert(EDGE_BLOCK_SIZE == 64, "seedaTrcBlock assumes 64-edge blocks");
    auto emit = [&](const u64 edge) {
      seedAPush<maxOut>(edge, tmp, counters, col, buffer, indexes);
      if (((++emitted) & 3) == 0)
        seedAFlush<maxOut>(tmp, counters, col, buffer, indexes, lid);
    };
    rp042::seedaTrcBlock<SEEDA_TRC_S, diphash_state<> >(sipkeys, nonce0 & ~EDGE_BLOCK_MASK, emit);
#elif SEEDA_CHECKPOINT
    static_assert(EDGE_BLOCK_SIZE == 64, "seedaCheckpointBlock assumes 64-edge blocks");
    auto emit = [&](const u64 edge) {
      seedAPush<maxOut>(edge, tmp, counters, col, buffer, indexes);
      if (((++emitted) & 3) == 0)
        seedAFlush<maxOut>(tmp, counters, col, buffer, indexes, lid);
    };
    seedaCheckpointBlock<SEEDA_CHECKPOINT, diphash_state<> >(sipkeys, nonce0 & ~EDGE_BLOCK_MASK, emit);
#elif SEEDA_REHASH
    const word_t edge0 = nonce0 & ~EDGE_BLOCK_MASK;
    diphash_state<> lastState(sipkeys);
    for (u32 e = 0; e < EDGE_BLOCK_SIZE; e++)
      lastState.hash24(edge0 + e);
    const u64 last = lastState.xor_lanes();
    diphash_state<> shs(sipkeys);
    for (u32 e = 0; e < EDGE_BLOCK_SIZE; e++) {
      u64 edge;
      if (e < EDGE_BLOCK_MASK) {
        shs.hash24(edge0 + e);
        edge = shs.xor_lanes() ^ last;
      } else {
        edge = last;
      }
      seedAEmit<maxOut>(edge, tmp, counters, col, buffer, indexes);
    }
#else
    const u64 last = dipblock(sipkeys, nonce0, buf);
    for (u32 e = 0; e < EDGE_BLOCK_SIZE; e++)
      seedAEmit<maxOut>(buf[e] ^ last, tmp, counters, col, buffer, indexes);
#endif
  }
  const uint2 padding = make_uint2(UINT32_MAX, UINT32_MAX);
  __syncthreads(); // last batch flush is complete: staging residual and counters are final
  for (int row = lid; row < NX; row += dim) {
    const int localIdx = min(SEEDA_STAGING_A, counters[row]);
    const u32 grp = row * NX + col;
    if (localIdx == 0)
      continue;
    const int padded = (localIdx + 1) & ~1; // round up to a whole uint4 (two uint2)
    for (int j = localIdx; j < padded; j++) // pad the final odd slot
      tmp[row][j] = padding;
    const u64 base = (u64)grp * maxOut;
#pragma unroll 1
    for (int i = 0; i < padded; i += 2) {
      const int cnt = atomicAdd(indexes + grp, 2);
      if (cnt > maxOut - 2)
        x10_flag_trim_fault(X10_SEEDA_BUCKET);
      else if ((cnt & 1) != 0) { // direct overflow left base unaligned: exact uint2 slots
        reinterpret_cast<uint2 *>(buffer)[base + cnt]     = tmp[row][i];
        reinterpret_cast<uint2 *>(buffer)[base + cnt + 1] = tmp[row][i + 1];
      } else {
        reinterpret_cast<uint4 *>(buffer)[(base + cnt) / 2] =
            *reinterpret_cast<const uint4 *>(&tmp[row][i]);
      }
    }
  }
}
#endif

template <typename Edge> __device__ bool null(Edge e);

__device__ bool null(u32 nonce) {
  return nonce == 0;
}

__device__ bool null(uint2 nodes) {
  return nodes.x == UINT32_MAX && nodes.y == UINT32_MAX;
}

#ifndef FLUSHB
#define FLUSHB 8
#endif

template<int maxSrc, int maxOut>
__global__ void SeedB(const uint2 * __restrict__ source, ulonglong4 * __restrict__ destination, const u32 * __restrict__ srcIdx, u32 * __restrict__ dstIdx) {
  const int group = blockIdx.x;
  const int dim = blockDim.x;
  const int lid = threadIdx.x;
  // RP-026: stage by the full RP-026 sub-bucket key (u >> (ZBITS - SUBBITS)),
  // so the drain has four contiguous sub-runs ready and never rescans.
  // 512 rows of 9 usable uint2 slots plus counters fit under 48 KiB and keep
  // two 512-thread blocks per SM. EDGE_BATCH*512/bins = 4 arrivals per bin per
  // batch; a 9-slot window holds the normal Poisson tail.
  constexpr int EDGE_BATCH = 4;
  constexpr int STAGING_SLOTS = X10_STAGING_SLOTS;
  constexpr int STAGING_STRIDE = STAGING_SLOTS + 2;

  __shared__ TARI_LDS_ALIGN_ULL4 uint2 tmp[X10_BINS_PER_ROW][STAGING_STRIDE];
  __shared__ int counters[X10_BINS_PER_ROW];

  for (int bin = lid; bin < X10_BINS_PER_ROW; bin += dim)
    counters[bin] = 0;
  __syncthreads();
  const int row = group / NX;
  const int bucketEdges = srcIdx[group] <= maxSrc ? srcIdx[group] : 0;
  const int loops = (bucketEdges + dim * EDGE_BATCH - 1) / (dim * EDGE_BATCH);
  const int sub = lid & 3;       // four owner lanes per destination bin
  const int binLane = lid >> 2;  // bin within the current 128-bin pass
  for (int loop = 0; loop < loops; loop++) {
#pragma unroll
    for (int p = 0; p < EDGE_BATCH; p++) {
      const int edgeIndex = (loop * EDGE_BATCH + p) * dim + lid;
      if (edgeIndex < bucketEdges) {
        const int index = group * maxSrc + edgeIndex;
        const uint2 edge = __ldg(&source[index]);
        if (!null(edge)) {
          const int dcol = (edge.x >> (ZBITS - X10_SUBBITS)) & X10_BINMASK;
          const int counter = atomicAdd(counters + dcol, 1);
          if (counter < STAGING_SLOTS) {
            tmp[dcol][counter] = edge;
          } else {
            // Overflow is already ordered by the shared ticket. Write it
            // directly into its sub-bucket instead of losing the edge or
            // forcing a whole-graph fallback; the drain accounts only for
            // staged edges.
            const u32 grp = (u32)row * X10_BINS_PER_ROW + dcol;
            const int cnt = atomicAdd(dstIdx + grp, 1);
            if (cnt >= maxOut)
              x10_flag_trim_fault(X10_SEEDB_BUCKET);
            else
              reinterpret_cast<uint2 *>(destination)[(u64)grp * maxOut + cnt] = edge;
          }
        }
      }
    }
    __syncthreads();
    // Cooperative drain over 128 bins per pass: the four lanes that own a bin
    // reserve its whole staged run with one atomic and write it together as
    // contiguous 8-byte lane stores (four lanes cover 32 bytes per shot).
    // Every staged edge is written exactly once into its own sub-bucket.
    const int binsPerPass = dim >> 2;
    for (int binBase = 0; binBase < X10_BINS_PER_ROW; binBase += binsPerPass) {
      const int bin = binBase + binLane;
      int localIdx = 0, cnt = 0;
      if (sub == 0)
        localIdx = min(STAGING_SLOTS, counters[bin]);
      localIdx = __shfl_sync(0xffffffffu, localIdx, 0, 4);
      if (sub == 0 && localIdx)
        cnt = atomicAdd(dstIdx + (u32)row * X10_BINS_PER_ROW + bin, localIdx);
      cnt = __shfl_sync(0xffffffffu, cnt, 0, 4);
      if (localIdx) {
        if (cnt > maxOut - localIdx) {
          if (sub == 0)
            x10_flag_trim_fault(X10_SEEDB_BUCKET);
        } else {
          uint2 *dst2 = reinterpret_cast<uint2 *>(destination) +
                        (u64)((u32)row * X10_BINS_PER_ROW + bin) * maxOut + cnt;
#pragma unroll 1
          for (int i = sub; i < localIdx; i += 4)
            dst2[i] = tmp[bin][i];
        }
        if (sub == 0)
          counters[bin] = 0;
      }
    }
    __syncthreads();
  }
}
#ifndef ROUND_COUNTER_PAD
#define ROUND_COUNTER_PAD 1
#endif

// Cumulative over the trimmed graphs: how many single-part round source edges were read
// once (staged in shared memory between the counting and the filter pass) and how many
// were still read twice. Both counters are zeroed per graph and read back by the host
// outside the timed region.
__device__ unsigned long long g_roundStageEdges = 0;
__device__ unsigned long long g_roundStageReread = 0;

__device__ __forceinline__ void x10_add_stage_counter(unsigned long long *counter, const unsigned long long amount) {
  if (amount)
    atomicAdd(counter, amount);
}

constexpr int DUP_COUNTER_OFFSET = NZ / 32 + ROUND_COUNTER_PAD;
constexpr int ROUND_COUNTER_WORDS = NZ / 16 + ROUND_COUNTER_PAD;
// Counter planes for one RP-026 sub-bucket: X10_NZSUB uZ values, two bits each.
constexpr int X10_SUB_DUP_OFFSET = X10_NZSUB / 32 + ROUND_COUNTER_PAD;
constexpr int X10_SUB_COUNTER_WORDS = X10_NZSUB / 16 + ROUND_COUNTER_PAD;

// DUP_OFFSET is the word offset of the "seen twice" bitmap; RoundMulti uses
// a larger one for its BPB-bucket bitmap.
template<int DUP_OFFSET = DUP_COUNTER_OFFSET>
__device__ __forceinline__  void Increase2bCounter(u32 *ecounters, const int bucket) {
  int word = bucket >> 5;
  unsigned char bit = bucket & 0x1F;
  u32 mask = 1 << bit;

  u32 old = atomicOr(ecounters + word, mask) & mask;
  if (old)
    atomicOr(ecounters + word + DUP_OFFSET, mask);
}

template<int DUP_OFFSET = DUP_COUNTER_OFFSET>
__device__ __forceinline__  bool Read2bCounter(u32 *ecounters, const int bucket) {
  int word = bucket >> 5;
  unsigned char bit = bucket & 0x1F;

  return (ecounters[word + DUP_OFFSET] >> bit) & 1;
}

__device__ __forceinline__ uint2 LoadRoundEdge(const uint2 *src, const int index) {
#if ROUND_U64_EDGE_LOAD
  const u64 raw = __ldg(reinterpret_cast<const u64 *>(src) + index);
  return make_uint2((u32)raw, (u32)(raw >> 32));
#else
  return __ldg(&src[index]);
#endif
}

__device__ __forceinline__ void StoreRoundEdge(uint2 *dst, const int index, const uint2 edge) {
#if ROUND_U64_EDGE_STORE
  reinterpret_cast<u64 *>(dst)[index] = ((u64)edge.y << 32) | edge.x;
#else
  dst[index] = edge;
#endif
}

// Load form used by the counting pass of Round, kept in one place so a paired
// step and a single-edge step read a round shape the same way.
template<int NP, int maxIn, int maxOut, int UORV>
__device__ __forceinline__ uint2 LoadRoundCountEdge(const uint2 *src, const int index) {
#if ROUND1_COUNT_NORMAL_LOAD || ROUND23_COUNT_NORMAL_LOAD
  if constexpr ((ROUND1_COUNT_NORMAL_LOAD &&
                 NP == NB && maxIn == EDGES_B/NB && maxOut == EDGES_B/2 && UORV == 1) ||
                (ROUND23_COUNT_NORMAL_LOAD &&
                 NP == 1 && ((maxIn == EDGES_B/2 && maxOut == EDGES_A/4 && UORV == 0) ||
                             (maxIn == EDGES_A/4 && maxOut == EDGES_B/4 && UORV == 1))))
    return src[index];
  else
    return LoadRoundEdge(src, index);
#else
  return LoadRoundEdge(src, index);
#endif
}

// One edge of the counting pass: the null test and the two-bit degree counter
// update exactly as Round does them.
template<int CHECK_NULL, int UORV>
__device__ __forceinline__ void CountRoundEdge(u32 *ecounters, const uint2 edge) {
  if constexpr (CHECK_NULL) {
    if (null(edge))
      return;
  }
  const u32 node = UORV ? edge.y : edge.x;
  Increase2bCounter(ecounters, node & ZMASK);
}

#if ROUND0_DST_HASH_DYNAMIC_BITS
constexpr u32 ROUND0_DST_HASH_EMPTY = 0xffffffffu;
constexpr int ROUND0_DST_HASH_DYNAMIC_SLOTS = 1 << ROUND0_DST_HASH_DYNAMIC_BITS;
constexpr int ROUND0_DST_HASH_DYNAMIC_WORDS = ROUND_COUNTER_WORDS + 3 * ROUND0_DST_HASH_DYNAMIC_SLOTS;
#if TARI_GPU_HIP
static_assert(ROUND0_DST_HASH_DYNAMIC_WORDS * sizeof(u32) <= TARI_HIP_MAX_LDS_BYTES,
              "ROUND0_DST_HASH_DYNAMIC_BITS needs more than the 64 KB of shared memory an AMD workgroup has; use 12 or less");
#endif

__device__ __forceinline__ u32 Round0DstHashBucket(const u32 bucket) {
  u32 h = bucket ^ (bucket >> ROUND0_DST_HASH_DYNAMIC_BITS);
  return (h * 0x9e3779b1u) & (ROUND0_DST_HASH_DYNAMIC_SLOTS - 1);
}

__device__ __forceinline__ int Round0DstHashFindOrInsert(u32 *keys, const u32 bucket) {
  u32 slot0 = Round0DstHashBucket(bucket);
#pragma unroll
  for (int probe = 0; probe < ROUND0_DST_HASH_DYNAMIC_PROBES; probe++) {
    const u32 slot = (slot0 + probe) & (ROUND0_DST_HASH_DYNAMIC_SLOTS - 1);
    const u32 old = atomicCAS(keys + slot, ROUND0_DST_HASH_EMPTY, bucket);
    if (old == ROUND0_DST_HASH_EMPTY || old == bucket)
      return (int)slot;
  }
  return -1;
}

__device__ __forceinline__ int Round0DstHashFind(const u32 *keys, const u32 bucket) {
  u32 slot0 = Round0DstHashBucket(bucket);
#pragma unroll
  for (int probe = 0; probe < ROUND0_DST_HASH_DYNAMIC_PROBES; probe++) {
    const u32 slot = (slot0 + probe) & (ROUND0_DST_HASH_DYNAMIC_SLOTS - 1);
    const u32 key = keys[slot];
    if (key == bucket)
      return (int)slot;
    if (key == ROUND0_DST_HASH_EMPTY)
      return -1;
  }
  return -1;
}

__device__ __forceinline__ void StoreRoundDirectWarp(uint2 *dst, u32 *dstIdx, const int maxOut,
                                                     const u32 bucket, const uint2 edge,
                                                     const unsigned activeMask) {
#if WARP_DST_ATOMICS
  const unsigned lane = threadIdx.x & 31;
  const unsigned mask = tari_match_any_sync(activeMask, bucket);
  const unsigned rank = __popc(mask & ((1u << lane) - 1));
  const unsigned count = __popc(mask);
  const unsigned leader = __ffs(mask) - 1;
  u32 base = 0;
  if (lane == leader)
    base = atomicAdd(dstIdx + bucket, count);
  base = tari_shfl_sync(mask, base, leader);
  const u32 bktIdx = base + rank;
  if (bktIdx < maxOut)
    StoreRoundEdge(dst, bucket * maxOut + bktIdx, edge);
  else
    x10_flag_trim_fault(X10_ROUND_BUCKET);
#else
  const u32 bktIdx = atomicAdd(dstIdx + bucket, 1);
  if (bktIdx < maxOut)
    StoreRoundEdge(dst, bucket * maxOut + bktIdx, edge);
  else
    x10_flag_trim_fault(X10_ROUND_BUCKET);
#endif
}

template<int maxIn, int maxOut>
__global__ void Round0DstHashDynamic(const uint2 * __restrict__ src, uint2 * __restrict__ dst,
                                     const u32 * __restrict__ srcIdx, u32 * __restrict__ dstIdx) {
  const int group = blockIdx.x;
  const int dim = blockDim.x;
  const int lid = threadIdx.x;

  extern __shared__ u32 smem[];
  u32 *ecounters = smem;
  u32 *keys = ecounters + ROUND_COUNTER_WORDS;
  u32 *counts = keys + ROUND0_DST_HASH_DYNAMIC_SLOTS;
  u32 *bases = counts + ROUND0_DST_HASH_DYNAMIC_SLOTS;

  for (int i = lid; i < ROUND_COUNTER_WORDS; i += dim)
    ecounters[i] = 0;
  for (int i = lid; i < ROUND0_DST_HASH_DYNAMIC_SLOTS; i += dim) {
    keys[i] = ROUND0_DST_HASH_EMPTY;
    counts[i] = 0;
    bases[i] = 0;
  }
  __syncthreads();

  const int edgesInBucket = min(srcIdx[group], (u32)maxIn);
  const int loops = (edgesInBucket + dim-1) / dim;

  for (int loop = 0; loop < loops; loop++) {
    const int lindex = loop * dim + lid;
    if (lindex < edgesInBucket) {
      const int index = maxIn * group + lindex;
      uint2 edge = LoadRoundEdge(src, index);
      if (null(edge)) continue;
      Increase2bCounter(ecounters, edge.x & ZMASK);
    }
  }

  __syncthreads();

  for (int loop = 0; loop < loops; loop++) {
    const int pos = loop * dim + lid;
    const int lindex =
#if ROUND0_DST_HASH_REVERSE_INSERT
      edgesInBucket - 1 - pos;
#else
      pos;
#endif
    bool fallback = false;
    u32 bucket = 0;
    uint2 outEdge = make_uint2(0, 0);
    if (pos < edgesInBucket) {
      const int index = maxIn * group + lindex;
      uint2 edge = LoadRoundEdge(src, index);
      if (!null(edge) && Read2bCounter(ecounters, edge.x & ZMASK)) {
        bucket = edge.y >> ZBITS;
        outEdge = make_uint2(edge.x, edge.y);
        const int slot = Round0DstHashFindOrInsert(keys, bucket);
        if (slot >= 0)
          atomicAdd(counts + slot, 1);
        else
          fallback = true;
      }
    }
#if ROUND0_DST_HASH_FALLBACK_PLAIN
    if (fallback) {
      const u32 bktIdx = atomicAdd(dstIdx + bucket, 1);
      if (bktIdx < maxOut)
        StoreRoundEdge(dst, bucket * maxOut + bktIdx, outEdge);
      else
        x10_flag_trim_fault(X10_ROUND_BUCKET);
    }
#else
    const unsigned fallbackMask = tari_ballot_sync(tari_activemask(), fallback);
    if (fallback)
      StoreRoundDirectWarp(dst, dstIdx, maxOut, bucket, outEdge, fallbackMask);
#endif
  }

  __syncthreads();

  for (int i = lid; i < ROUND0_DST_HASH_DYNAMIC_SLOTS; i += dim) {
    const u32 bucket = keys[i];
    if (bucket != ROUND0_DST_HASH_EMPTY) {
      const u32 count = counts[i];
      const u32 base = atomicAdd(dstIdx + bucket, count);
      bases[i] = base;
      counts[i] = 0;
    }
  }

  __syncthreads();

  for (int loop = 0; loop < loops; loop++) {
    const int lindex = loop * dim + lid;
    if (lindex < edgesInBucket) {
      const int index = maxIn * group + lindex;
#if ROUND0_DST_HASH_REPLAY_NORMAL_LOAD
      uint2 edge = src[index];
#else
      uint2 edge = LoadRoundEdge(src, index);
#endif
      if (!null(edge) && Read2bCounter(ecounters, edge.x & ZMASK)) {
        const u32 bucket = edge.y >> ZBITS;
        const int slot = Round0DstHashFind(keys, bucket);
        if (slot >= 0) {
          const u32 rank = atomicAdd(counts + slot, 1);
          const u32 base = (u32)bases[slot];
          const u32 bktIdx = min(base + rank, (u32)(maxOut - 1));
          StoreRoundEdge(dst, bucket * maxOut + bktIdx, make_uint2(edge.x, edge.y));
        }
      }
    }
  }
}

#endif

// With ZERO_SRC_IDX, block `group` (the only reader of srcIdx[group]) zeroes
// that count after its last read, so the index buffer is already clear when a
// later round uses it as its destination.
//
// STAGE is how many leading source edges this launch can keep in dynamic shared memory
// between the two passes (0 keeps the original behavior of reading the source bucket from
// global memory twice). The counting pass stores each edge it reads into stageBucket[] and
// the filter pass reads it back, which takes one global read per staged edge out of the
// round. Both passes still see the same uint2, at the same source index, in the same order,
// so the two-bit counters, ballots, reservations, stores and bucket capacities are exactly
// as before; an edge that does not fit in the staged window is read from global memory by
// the filter pass as before.
__host__ __device__ constexpr int RoundStageEdges(const int cap, const int maxIn) {
  return cap < maxIn ? cap : maxIn;
}

// Dynamic shared memory a staged round asks for, on top of the static
// ROUND_COUNTER_WORDS degree bitmap that every Round block already uses.
__host__ __device__ constexpr size_t RoundStageSmem(const int cap, const int maxIn) {
  return (size_t)RoundStageEdges(cap, maxIn) * sizeof(uint2);
}

template<int NP, int maxIn, int maxOut, int UORV, int CHECK_NULL, int ZERO_SRC_IDX = 0, int STAGE = 0>
__global__ void Round(const uint2 * __restrict__ src, uint2 * __restrict__ dst,
                      typename std::conditional<ZERO_SRC_IDX != 0, u32, const u32>::type * __restrict__ srcIdx,
                      u32 * __restrict__ dstIdx, const int stageEdges) {
  const int group = blockIdx.x;
  const int dim = blockDim.x;
  const int lid = threadIdx.x;

  __shared__ u32 ecounters[ROUND_COUNTER_WORDS];
  extern __shared__ uint2 stageBucket[]; // stageEdges entries, dynamic: may exceed 48 KB
  constexpr int stageMax = RoundStageEdges(STAGE, maxIn);
  static_assert(NP == 1 || STAGE == 0, "the staged bucket covers one source plane");
  const int stageN = stageEdges < stageMax ? stageEdges : stageMax;
#if ROUND_STAGE_DIAGNOSTICS
  int stagedEdges = 0, rereadEdges = 0; // per-block tallies for the single-read fraction
#endif
  for (int i = lid; i < ROUND_COUNTER_WORDS; i += dim)
    ecounters[i] = 0;
  __syncthreads();

  for (int i = 0; i < NP; i++, src += NX2 * maxIn, srcIdx += NX2) {
    const int edgesInBucket = srcIdx[group] <= maxIn ? srcIdx[group] : 0;
    // if (!group && !lid) printf("round %d size  %d\n", round, edgesInBucket);
    const int loops = (edgesInBucket + dim-1) / dim;
#if ROUND_STAGE_DIAGNOSTICS
    if (lid == 0) {
      const int staged = edgesInBucket < stageN ? edgesInBucket : stageN;
      stagedEdges += staged;
      rereadEdges += edgesInBucket - staged;
    }
#endif
    // Iterations 0 .. full-1 have every lane in range, so their loads need no
    // bounds test and can be taken two at a time: both edge loads are issued
    // before either counter update, keeping two memory requests in flight.
    const int full = edgesInBucket / dim;
    const uint2 *const row = src + maxIn * group;

    int loop = 0;
    for (; loop + 1 < full; loop += 2) {
      const int lindex = loop * dim + lid;
      const uint2 edge0 = LoadRoundCountEdge<NP, maxIn, maxOut, UORV>(row, lindex);
      const uint2 edge1 = LoadRoundCountEdge<NP, maxIn, maxOut, UORV>(row, lindex + dim);
      if (lindex < stageN)
        stageBucket[lindex] = edge0; // the filter pass reads this copy back
      if (lindex + dim < stageN)
        stageBucket[lindex + dim] = edge1;
      CountRoundEdge<CHECK_NULL, UORV>(ecounters, edge0);
      CountRoundEdge<CHECK_NULL, UORV>(ecounters, edge1);
    }
    for (; loop < loops; loop++) {
      const int lindex = loop * dim + lid;
      if (lindex < edgesInBucket) {
        const uint2 edge = LoadRoundCountEdge<NP, maxIn, maxOut, UORV>(row, lindex);
        if (lindex < stageN)
          stageBucket[lindex] = edge; // the filter pass reads this copy back
        CountRoundEdge<CHECK_NULL, UORV>(ecounters, edge);
      }
    }
  }

  __syncthreads();

  src -= NP * NX2 * maxIn; srcIdx -= NP * NX2;
  for (int i = 0; i < NP; i++, src += NX2 * maxIn, srcIdx += NX2) {
    const int edgesInBucket = srcIdx[group] <= maxIn ? srcIdx[group] : 0;
    const int loops = (edgesInBucket + dim-1) / dim;
    for (int loop = 0; loop < loops; loop++) {
      const int lindex = loop * dim + lid;
      if (lindex < edgesInBucket) {
        const int index = maxIn * group + lindex;
        uint2 edge;
        if (lindex < stageN)
          edge = stageBucket[lindex]; // staged by the counting pass, no global read
        else
          edge = LoadRoundEdge(src, index);
        if constexpr (CHECK_NULL) {
          if (null(edge)) continue;
        }
        u32 node0 = UORV ? edge.y : edge.x;
        if (Read2bCounter(ecounters, node0 & ZMASK)) {
          u32 node1 = UORV ? edge.x : edge.y;
          const int bucket = node1 >> ZBITS;
          const uint2 outEdge = UORV ? make_uint2(node1, node0) : make_uint2(node0, node1);
#if WARP_DST_ATOMICS
          if constexpr (maxIn > EDGES_B/4 || WARP_DST_ATOMICS_LATE) {
          const unsigned lane = threadIdx.x & 31;
          const unsigned mask = tari_match_any_sync(tari_activemask(), bucket);
          const unsigned rank = __popc(mask & ((1u << lane) - 1));
          const unsigned count = __popc(mask);
          const unsigned leader = __ffs(mask) - 1;
          u32 base = 0;
          if (lane == leader)
            base = atomicAdd(dstIdx + bucket, count);
          base = tari_shfl_sync(mask, base, leader);
          const u32 bktIdx = base + rank;
          if (bktIdx < maxOut)
            StoreRoundEdge(dst, bucket * maxOut + bktIdx, outEdge);
          else
            x10_flag_trim_fault(X10_ROUND_BUCKET);
          } else {
          const u32 bktIdx = atomicAdd(dstIdx + bucket, 1);
          if (bktIdx < maxOut)
            StoreRoundEdge(dst, bucket * maxOut + bktIdx, outEdge);
          else
            x10_flag_trim_fault(X10_ROUND_BUCKET);
          }
#else
          const u32 bktIdx = atomicAdd(dstIdx + bucket, 1);
          if (bktIdx < maxOut)
            StoreRoundEdge(dst, bucket * maxOut + bktIdx, outEdge);
          else
            x10_flag_trim_fault(X10_ROUND_BUCKET);
#endif
        }
      }
    }
  }

#if ROUND_STAGE_DIAGNOSTICS
  if (lid == 0) {
    // One global read per staged edge instead of two, and one re-read kept.
    x10_add_stage_counter(&g_roundStageEdges, stagedEdges);
    x10_add_stage_counter(&g_roundStageReread, rereadEdges);
  }
#endif

  if constexpr (ZERO_SRC_IDX != 0) {
    static_assert(NP == 1, "ZERO_SRC_IDX supports single-part rounds only");
    srcIdx -= NP * NX2;
    // Every thread has read srcIdx[group] for the second pass.
    __syncthreads();
    if (lid == 0)
      srcIdx[group] = 0;
  }
}

// RP-032 (rebased from RP-027 S6): sparse late-round kernel. The whole bucket is held
// in a register window (ROUND_LATE_SPARSE_WIN per thread). When the bucket fits
// the window (every sparse late round) the degree plane is initialized lazily:
// each thread clears exactly the two words its own edges use, then counts, then
// filters from the same registers. Untouched words keep stale bits but are never
// read; every word that is read was zeroed before any increment. Buckets beyond
// the window take the conservative full clear and the two-read fallback, so
// semantics are identical to Round.
template<int maxIn, int maxOut, int UORV, int WIN>
__global__ void RoundSparse(const uint2 * __restrict__ src, uint2 * __restrict__ dst,
                            const u32 * __restrict__ srcIdx, u32 * __restrict__ dstIdx) {
  const int group = blockIdx.x;
  const int dim = blockDim.x;
  const int lid = threadIdx.x;

  __shared__ u32 ecounters[ROUND_COUNTER_WORDS];
  static_assert(ROUND_LATE_SPARSE_TPB == 128, "RoundSparse window mapping assumes 128 threads");
  const int WINDOW = WIN * ROUND_LATE_SPARSE_TPB;
  const uint2 nullEdge = make_uint2(UINT32_MAX, UINT32_MAX);

  const int edgesInBucket = srcIdx[group] <= maxIn ? srcIdx[group] : 0;
  const uint2 * const row = src + (u64)maxIn * group;

  uint2 e[WIN];
#pragma unroll
  for (int k = 0; k < WIN; k++) {
    const int index = k * dim + lid;
    e[k] = index < edgesInBucket ? __ldg(&row[index]) : nullEdge;
  }

  if (edgesInBucket <= WINDOW) {
#pragma unroll
    for (int k = 0; k < WIN; k++) {
      if (!null(e[k])) {
        const u32 z = (UORV ? e[k].y : e[k].x) & ZMASK;
        const int word = z >> 5;
        atomicExch(ecounters + word, 0u);
        atomicExch(ecounters + word + DUP_COUNTER_OFFSET, 0u);
      }
    }
    __syncthreads();

#pragma unroll
    for (int k = 0; k < WIN; k++) {
      if (!null(e[k]))
        Increase2bCounter(ecounters, (UORV ? e[k].y : e[k].x) & ZMASK);
    }

    __syncthreads();

#pragma unroll
    for (int k = 0; k < WIN; k++) {
      const uint2 edge = e[k];
      if (!null(edge) && Read2bCounter(ecounters, (UORV ? edge.y : edge.x) & ZMASK)) {
        const u32 node0 = UORV ? edge.y : edge.x;
        const u32 node1 = UORV ? edge.x : edge.y;
        const int bucket = node1 >> ZBITS;
        const uint2 outEdge = UORV ? make_uint2(node1, node0) : make_uint2(node0, node1);
        const u32 bktIdx = atomicAdd(dstIdx + bucket, 1);
        if (bktIdx < maxOut)
          StoreRoundEdge(dst, bucket * maxOut + bktIdx, outEdge);
        else
          x10_flag_trim_fault(X10_ROUND_BUCKET);
      }
    }
  } else {
    for (int i = lid; i < ROUND_COUNTER_WORDS; i += dim)
      ecounters[i] = 0;
    __syncthreads();

#pragma unroll
    for (int k = 0; k < WIN; k++) {
      if (!null(e[k]))
        Increase2bCounter(ecounters, (UORV ? e[k].y : e[k].x) & ZMASK);
    }
    for (int index = WINDOW + lid; index < edgesInBucket; index += dim) {
      const uint2 edge = __ldg(&row[index]);
      Increase2bCounter(ecounters, (UORV ? edge.y : edge.x) & ZMASK);
    }

    __syncthreads();

#pragma unroll
    for (int k = 0; k < WIN; k++) {
      const uint2 edge = e[k];
      if (!null(edge) && Read2bCounter(ecounters, (UORV ? edge.y : edge.x) & ZMASK)) {
        const u32 node0 = UORV ? edge.y : edge.x;
        const u32 node1 = UORV ? edge.x : edge.y;
        const int bucket = node1 >> ZBITS;
        const uint2 outEdge = UORV ? make_uint2(node1, node0) : make_uint2(node0, node1);
        const u32 bktIdx = atomicAdd(dstIdx + bucket, 1);
        if (bktIdx < maxOut)
          StoreRoundEdge(dst, bucket * maxOut + bktIdx, outEdge);
        else
          x10_flag_trim_fault(X10_ROUND_BUCKET);
      }
    }
    for (int index = WINDOW + lid; index < edgesInBucket; index += dim) {
      const uint2 edge = __ldg(&row[index]);
      if (Read2bCounter(ecounters, (UORV ? edge.y : edge.x) & ZMASK)) {
        const u32 node0 = UORV ? edge.y : edge.x;
        const u32 node1 = UORV ? edge.x : edge.y;
        const int bucket = node1 >> ZBITS;
        const uint2 outEdge = UORV ? make_uint2(node1, node0) : make_uint2(node0, node1);
        const u32 bktIdx = atomicAdd(dstIdx + bucket, 1);
        if (bktIdx < maxOut)
          StoreRoundEdge(dst, bucket * maxOut + bktIdx, outEdge);
        else
          x10_flag_trim_fault(X10_ROUND_BUCKET);
      }
    }
  }
}

// ---------------------------------------------------------------------------
// X10_RP020_LOG_REFINE
//
// Round 0 output used to be scattered one 8-byte edge at a time through a
// per-destination atomic. Every survivor therefore paid one 32-byte atomic
// sector plus one 32-byte store sector in L1TEX/L2. The X10.10 architecture
// writes survivors into XBITS coarse regions keyed by the top XBITS of the
// destination endpoint, then a pure-permutation refine splits each region by
// the remaining YBITS into the bucket-major Round 1 input.
//
// RP-029 O3 replaces that refine with a deeper log key. Round 0 stages by
// v >> (ZBITS + 3) (11 bits, 2048 segments), each segment holding exactly the
// eight consecutive Round-1 buckets whose low three bucket bits it fixes.
// Round 1 then builds the eight bucket-local 2-bit degree planes in shared
// memory and filters from the same segment, so the permutation is never
// materialized. The per-bucket edge multiset Round 1 observes is identical;
// only the source partition is coarser and the segment capacity replaces the
// per-bucket input capacity.
// ---------------------------------------------------------------------------
#ifndef X10_LOG_REFINE
#define X10_LOG_REFINE 1
#endif

#if X10_LOG_REFINE
// RP-029 O3 (deep log): R0 groups survivors by v >> (ZBITS + 3) (11 bits, 2048
// segments) instead of v >> (ZBITS + YBITS) (7 bits, 128 regions). A segment
// holds exactly the 8 consecutive Round-1 buckets (v >> 15) that share its low
// three bucket bits, so a Round-1 block can hold all eight bucket-local 2-bit
// degree planes (8 x ROUND_COUNTER_WORDS) in shared memory, count them from
// the segment, and filter from the same segment. The separate RefineLog
// permutation is therefore never materialized. The segment capacity keeps the
// total allocation byte-identical to X10.10 (2048 * 175000 == 128 * 2800000).
#ifndef X10_LOG_CAP
#define X10_LOG_CAP 175000
#endif

// RP-034: the R2 deep log can use an independent capacity so the forced-capacity
// fault path can be exercised at the R2->R3 boundary without shrinking R0's log.
#ifndef X10_R2_LOG_CAP
#define X10_R2_LOG_CAP X10_LOG_CAP
#endif

constexpr int X10_DEEP_FINE_BITS = 3;
constexpr int X10_DEEP_BUCKETS = 1 << X10_DEEP_FINE_BITS;
constexpr int X10_LOG_REGIONS = NX2 >> X10_DEEP_FINE_BITS;
// RP-033: the 81,920-byte Round-0 stage is split into two half-segment passes
// (1024 rows x 10 slots) instead of one 2048 x 5 pass.  The mean run is ~5.1
// edges, so ~40% of the (block,segment) runs currently spill the sixth and
// later survivors as individual dependent atomic+8B stores.  With ten slots
// only runs above ten spill (1.5% of rows), removing ~59M reservations and
// ~59M extra store-sector touches per graph without changing the log layout.
#ifndef X10_DEEP_OUT_SLOTS
#define X10_DEEP_OUT_SLOTS 10
#endif
constexpr int X10_DEEP_HALF_REGIONS = X10_LOG_REGIONS / 2;
constexpr int X10_DEEP_PLANE_WORDS = ROUND_COUNTER_WORDS;
constexpr size_t X10_DEEP_PLANE_BYTES =
    (size_t)X10_DEEP_BUCKETS * X10_DEEP_PLANE_WORDS * sizeof(u32);
constexpr size_t X10_DEEP_STAGE_BYTES =
    (size_t)X10_DEEP_HALF_REGIONS * X10_DEEP_OUT_SLOTS * sizeof(uint2);

// RP-033: drain one half of the segment space (half 0 = segments 0..1023,
// half 1 = 1024..2047).  Same four-owner-lane protocol as X10.13.
template<int CAP>
__device__ __forceinline__ void x10_log_flush_deep_half(uint2 (*stage)[X10_DEEP_OUT_SLOTS], int *counters,
                                                        uint2 * __restrict__ log, u32 * __restrict__ logIdx,
                                                        const int half, const int lid, const int dim) {
  const int baseSeg = half * X10_DEEP_HALF_REGIONS;
  const int groups = dim >> 2;
  for (int base = 0; base < X10_DEEP_HALF_REGIONS; base += groups) {
    const int row = base + (lid >> 2);
    const int sub = lid & 3;
    if (row < X10_DEEP_HALF_REGIONS) {
      int nflush = 0;
      u32 cnt = 0;
      if (sub == 0) {
        nflush = min(X10_DEEP_OUT_SLOTS, counters[row]);
        if (nflush > 0)
          cnt = atomicAdd(logIdx + baseSeg + row, (u32)nflush);
      }
      const int leader = lid & 28;
      nflush = __shfl_sync(0xffffffffu, nflush, leader);
      cnt = __shfl_sync(0xffffffffu, cnt, leader);
      if (nflush > 0) {
        if (cnt > CAP - (u32)nflush) {
          if (sub == 0)
            x10_flag_trim_fault(X10_ROUND_BUCKET);
        } else {
          uint2 *dst = log + (u64)(baseSeg + row) * CAP + cnt;
#pragma unroll 1
          for (int t = sub; t < nflush; t += 4)
            dst[t] = stage[row][t];
        }
      }
    }
  }
}

// RP-026 Round 0: one block owns one destination sub-bucket keyed on
// u >> (ZBITS - X10_SUBBITS). Every edge of the sub-bucket is contiguous in
// bufferA, so the block loads it once into registers, builds the exact
// bucket-local saturating 2-bit degree plane, and filters the same registers
// after the barrier. No second global read and no cross-block synchronization
// are required; duplicate node0s always share this block because the sub-bucket
// key contains every node0 bit above the counter index.
//
// RP-029 O3: survivors are staged by the deep log segment (v >> (ZBITS + 3))
// into a 2048 x 4 window and drained once, so the log is already grouped
// finely enough for Round 1's eight-bucket degree planes.
template<int maxIn>
__global__ void Round0Sub(const uint2 * __restrict__ src, const u32 * __restrict__ srcIdx,
                          uint2 * __restrict__ log, u32 * __restrict__ logIdx) {
  constexpr int EPB = (maxIn + ROUND0_TPB - 1) / ROUND0_TPB;
  const int group = blockIdx.x;
  const int dim = blockDim.x;
  const int lid = threadIdx.x;

  extern __shared__ uint2 outStageFlat[];
  uint2 (*outStage)[X10_DEEP_OUT_SLOTS] =
      reinterpret_cast<uint2 (*)[X10_DEEP_OUT_SLOTS]>(outStageFlat);
  __shared__ u32 ecounters[X10_SUB_COUNTER_WORDS];
  __shared__ int outCounters[X10_LOG_REGIONS];

  for (int i = lid; i < X10_SUB_COUNTER_WORDS; i += dim)
    ecounters[i] = 0;
  for (int i = lid; i < X10_LOG_REGIONS; i += dim)
    outCounters[i] = 0;
  __syncthreads();

  const int edgesInBucket = srcIdx[group] <= maxIn ? srcIdx[group] : 0;
  const uint2 * const row = src + (u64)maxIn * group;
  const uint2 nullEdge = make_uint2(UINT32_MAX, UINT32_MAX);

  // RP-033: keep 16 edges per thread register-resident (32 registers) and
  // stream the short capacity tail (<= 1,536 edges per block) directly into the
  // log after both half flushes.  The tail is ~0.3% of the survivors, so its
  // per-edge atomics are negligible; this removes the null sentinel and the
  // tail staging code from the high-pressure region.  The production
  // -flcm=cg flag sends compiler local-memory spills to DRAM, so the register
  // window is kept at 16 edges to stay spill-free.
  constexpr int REG_EDGES = EPB < 16 ? EPB : 16;
  static_assert(REG_EDGES <= 32, "survMask holds one bit per register-resident edge");
  uint2 e[REG_EDGES];
#pragma unroll
  for (int k = 0; k < REG_EDGES; k++) {
    const int index = k * dim + lid;
    if (index < edgesInBucket) {
      e[k] = __ldg(&row[index]);
      Increase2bCounter<X10_SUB_DUP_OFFSET>(ecounters, e[k].x & (X10_NZSUB - 1));
    } else {
      e[k] = make_uint2(0u, 0u);
    }
  }
  for (int index = REG_EDGES * dim + lid; index < edgesInBucket; index += dim) {
    const uint2 edge = __ldg(&row[index]);
    Increase2bCounter<X10_SUB_DUP_OFFSET>(ecounters, edge.x & (X10_NZSUB - 1));
  }
  __syncthreads();

  // Half 0: test the degree plane once and cache the survivor bits.  Survivors
  // of segments 0..1023 are staged into the 1024 x 10 window and flushed.
  u32 survMask = 0;
  for (int i = lid; i < X10_DEEP_HALF_REGIONS; i += dim)
    outCounters[i] = 0;
  __syncthreads();
#pragma unroll
  for (int k = 0; k < REG_EDGES; k++) {
    const int index = k * dim + lid;
    if (index >= edgesInBucket) continue;
    const uint2 edge = e[k];
    if (!Read2bCounter<X10_SUB_DUP_OFFSET>(ecounters, edge.x & (X10_NZSUB - 1)))
      continue;
    survMask |= 1u << k;
    const u32 seg = edge.y >> (ZBITS + X10_DEEP_FINE_BITS);
    if (seg >= X10_DEEP_HALF_REGIONS) continue;
    const int ticket = atomicAdd(outCounters + seg, 1);
    if (ticket < X10_DEEP_OUT_SLOTS) {
      outStage[seg][ticket] = edge;
    } else {
      const u32 slot = atomicAdd(logIdx + seg, 1);
      if (slot < X10_LOG_CAP)
        log[(u64)seg * X10_LOG_CAP + slot] = edge;
      else
        x10_flag_trim_fault(X10_ROUND_BUCKET);
    }
  }
  __syncthreads();
  x10_log_flush_deep_half<X10_LOG_CAP>(outStage, outCounters, log, logIdx, 0, lid, dim);
  __syncthreads();

  // Half 1: the survivor test is already in survMask; stage segments
  // 1024..2047 into the reused window and flush.
  for (int i = lid; i < X10_DEEP_HALF_REGIONS; i += dim)
    outCounters[i] = 0;
  __syncthreads();
#pragma unroll
  for (int k = 0; k < REG_EDGES; k++) {
    if (((survMask >> k) & 1u) == 0) continue;
    const uint2 edge = e[k];
    const u32 seg = edge.y >> (ZBITS + X10_DEEP_FINE_BITS);
    if (seg < X10_DEEP_HALF_REGIONS) continue;
    const u32 rowIdx = seg - X10_DEEP_HALF_REGIONS;
    const int ticket = atomicAdd(outCounters + rowIdx, 1);
    if (ticket < X10_DEEP_OUT_SLOTS) {
      outStage[rowIdx][ticket] = edge;
    } else {
      const u32 slot = atomicAdd(logIdx + seg, 1);
      if (slot < X10_LOG_CAP)
        log[(u64)seg * X10_LOG_CAP + slot] = edge;
      else
        x10_flag_trim_fault(X10_ROUND_BUCKET);
    }
  }
  __syncthreads();
  x10_log_flush_deep_half<X10_LOG_CAP>(outStage, outCounters, log, logIdx, 1, lid, dim);
  __syncthreads();

  // Capacity tail: direct per-edge log writes (rare; exact same multiset).
  for (int index = REG_EDGES * dim + lid; index < edgesInBucket; index += dim) {
    const uint2 edge = __ldg(&row[index]);
    if (!Read2bCounter<X10_SUB_DUP_OFFSET>(ecounters, edge.x & (X10_NZSUB - 1)))
      continue;
    const u32 seg = edge.y >> (ZBITS + X10_DEEP_FINE_BITS);
    const u32 slot = atomicAdd(logIdx + seg, 1);
    if (slot < X10_LOG_CAP)
      log[(u64)seg * X10_LOG_CAP + slot] = edge;
    else
      x10_flag_trim_fault(X10_ROUND_BUCKET);
  }
}


// RP-034: Round-2 deep-log producer.  One block owns one u>>15 input bucket
// (the R1 output layout).  It builds the exact bucket-local 2-bit u-degree
// plane (u & ZMASK inside u>>15), then stages survivors by their v>>18 deep
// log segment in two 1024 x 10 halves and flushes each half with one
// reservation per occupied (block,segment) run.  The 11-edge register window
// holds the whole bucket (EDGES_B/2 = 11,264 = 11 x 1,024), so the input is
// read exactly once and the stage is spill-free for runs <= 10.  This is the
// X10.14 two-half Round-0 pattern applied to the R2 output boundary.
template<int maxIn>
__global__ void Round2DeepProducer(const uint2 * __restrict__ src, const u32 * __restrict__ srcIdx,
                                   uint2 * __restrict__ log, u32 * __restrict__ logIdx) {
  constexpr int EPB = (maxIn + ROUND0_TPB - 1) / ROUND0_TPB;
  const int group = blockIdx.x;
  const int dim = blockDim.x;
  const int lid = threadIdx.x;

  extern __shared__ uint2 outStageFlat[];
  uint2 (*outStage)[X10_DEEP_OUT_SLOTS] =
      reinterpret_cast<uint2 (*)[X10_DEEP_OUT_SLOTS]>(outStageFlat);
  __shared__ u32 ecounters[ROUND_COUNTER_WORDS];
  __shared__ int outCounters[X10_LOG_REGIONS];

  for (int i = lid; i < ROUND_COUNTER_WORDS; i += dim)
    ecounters[i] = 0;
  for (int i = lid; i < X10_LOG_REGIONS; i += dim)
    outCounters[i] = 0;
  __syncthreads();

  const int edgesInBucket = srcIdx[group] <= maxIn ? srcIdx[group] : 0;
  const uint2 * const row = src + (u64)maxIn * group;

  constexpr int REG_EDGES = EPB < 16 ? EPB : 16;
  static_assert(REG_EDGES * ROUND0_TPB >= maxIn, "register window must cover the bucket");
  uint2 e[REG_EDGES];
#pragma unroll
  for (int k = 0; k < REG_EDGES; k++) {
    const int index = k * dim + lid;
    if (index < edgesInBucket) {
      e[k] = __ldg(&row[index]);
      Increase2bCounter<DUP_COUNTER_OFFSET>(ecounters, e[k].x & ZMASK);
    } else {
      e[k] = make_uint2(0u, 0u);
    }
  }
  __syncthreads();

  u32 survMask = 0;
  for (int i = lid; i < X10_DEEP_HALF_REGIONS; i += dim)
    outCounters[i] = 0;
  __syncthreads();
#pragma unroll
  for (int k = 0; k < REG_EDGES; k++) {
    const int index = k * dim + lid;
    if (index >= edgesInBucket) continue;
    const uint2 edge = e[k];
    if (!Read2bCounter<DUP_COUNTER_OFFSET>(ecounters, edge.x & ZMASK))
      continue;
    survMask |= 1u << k;
    const u32 seg = edge.y >> (ZBITS + X10_DEEP_FINE_BITS);
    if (seg >= X10_DEEP_HALF_REGIONS) continue;
    const int ticket = atomicAdd(outCounters + seg, 1);
    if (ticket < X10_DEEP_OUT_SLOTS) {
      outStage[seg][ticket] = edge;
    } else {
      const u32 slot = atomicAdd(logIdx + seg, 1);
      if (slot < X10_R2_LOG_CAP)
        log[(u64)seg * X10_R2_LOG_CAP + slot] = edge;
      else
        x10_flag_trim_fault(X10_ROUND_BUCKET);
    }
  }
  __syncthreads();
  x10_log_flush_deep_half<X10_R2_LOG_CAP>(outStage, outCounters, log, logIdx, 0, lid, dim);
  __syncthreads();

  for (int i = lid; i < X10_DEEP_HALF_REGIONS; i += dim)
    outCounters[i] = 0;
  __syncthreads();
#pragma unroll
  for (int k = 0; k < REG_EDGES; k++) {
    if (((survMask >> k) & 1u) == 0) continue;
    const uint2 edge = e[k];
    const u32 seg = edge.y >> (ZBITS + X10_DEEP_FINE_BITS);
    if (seg < X10_DEEP_HALF_REGIONS) continue;
    const u32 rowIdx = seg - X10_DEEP_HALF_REGIONS;
    const int ticket = atomicAdd(outCounters + rowIdx, 1);
    if (ticket < X10_DEEP_OUT_SLOTS) {
      outStage[rowIdx][ticket] = edge;
    } else {
      const u32 slot = atomicAdd(logIdx + seg, 1);
      if (slot < X10_R2_LOG_CAP)
        log[(u64)seg * X10_R2_LOG_CAP + slot] = edge;
      else
        x10_flag_trim_fault(X10_ROUND_BUCKET);
    }
  }
  __syncthreads();
  x10_log_flush_deep_half<X10_R2_LOG_CAP>(outStage, outCounters, log, logIdx, 1, lid, dim);
}

// RP-029 O3: Round 1 consumes the deep log directly. One block owns the eight
// R1 buckets of one 11-bit segment (v >> 18), builds the eight bucket-local
// 2-bit vZ degree planes in shared memory, and filters the segment in a second
// read. The per-bucket multiset, the saturating degree test and the output
// scatter are exactly Round's; only the source partition is coarser, and it is
// fine enough to be bucket-complete because a segment holds only the eight
// consecutive buckets whose low three bits it fixes.
template<int NBUCK, int maxIn, int maxOut>
__global__ void Round1Deep(const uint2 * __restrict__ src, const u32 * __restrict__ srcIdx,
                           uint2 * __restrict__ dst, u32 * __restrict__ dstIdx) {
  extern __shared__ u32 planes[];
  const int dim = blockDim.x;
  const int lid = threadIdx.x;
  const int group = blockIdx.x;

  for (int i = lid; i < NBUCK * X10_DEEP_PLANE_WORDS; i += dim)
    planes[i] = 0;
  __syncthreads();

  const u32 total = min(srcIdx[group], (u32)maxIn);
  const uint2 * const row = src + (u64)maxIn * group;
  const int loops = (int)((total + (u32)dim - 1) / (u32)dim);
  const int full = (int)(total / (u32)dim);

  int loop = 0;
  for (; loop + 1 < full; loop += 2) {
    const int lindex = loop * dim + lid;
    const uint2 edge0 = __ldg(row + lindex);
    const uint2 edge1 = __ldg(row + lindex + dim);
    CountRoundEdge<0, 1>(planes + (((edge0.y >> ZBITS) & (NBUCK - 1)) * X10_DEEP_PLANE_WORDS), edge0);
    CountRoundEdge<0, 1>(planes + (((edge1.y >> ZBITS) & (NBUCK - 1)) * X10_DEEP_PLANE_WORDS), edge1);
  }
  for (; loop < loops; loop++) {
    const int lindex = loop * dim + lid;
    if (lindex < (int)total) {
      const uint2 edge = __ldg(row + lindex);
      CountRoundEdge<0, 1>(planes + (((edge.y >> ZBITS) & (NBUCK - 1)) * X10_DEEP_PLANE_WORDS), edge);
    }
  }
  __syncthreads();

  for (int i = 0; i < loops; i++) {
    const int lindex = i * dim + lid;
    if (lindex < (int)total) {
      const uint2 edge = __ldg(row + lindex);
      const u32 b = (edge.y >> ZBITS) & (NBUCK - 1);
      if (Read2bCounter(planes + b * X10_DEEP_PLANE_WORDS, edge.y & ZMASK)) {
        const u32 bucket = edge.x >> ZBITS;
#if WARP_DST_ATOMICS
        const unsigned lane = threadIdx.x & 31;
        const unsigned mask = tari_match_any_sync(tari_activemask(), bucket);
        const unsigned rank = __popc(mask & ((1u << lane) - 1));
        const unsigned count = __popc(mask);
        const unsigned leader = __ffs(mask) - 1;
        u32 base = 0;
        if (lane == leader)
          base = atomicAdd(dstIdx + bucket, count);
        base = tari_shfl_sync(mask, base, leader);
        const u32 bktIdx = base + rank;
        if (bktIdx < maxOut)
          StoreRoundEdge(dst, bucket * maxOut + bktIdx, edge);
        else
          x10_flag_trim_fault(X10_ROUND_BUCKET);
#else
        const u32 bktIdx = atomicAdd(dstIdx + bucket, 1);
        if (bktIdx < maxOut)
          StoreRoundEdge(dst, bucket * maxOut + bktIdx, edge);
        else
          x10_flag_trim_fault(X10_ROUND_BUCKET);
#endif
      }
    }
  }
}

// ---------------------------------------------------------------------------
// RP-038 Project Mosaic III: packed Round-0 -> Round-1 deep log.
//
// The X10.15 R0->R1 deep log stores the full 8-byte (u,v) edge, although the
// segment row (v >> 18) already fixes the top 11 bits of v and the producer
// block key (u >> 14) fixes the top 15 bits of u.  The exact information is
// 14 bits of u + 18 bits of v = 32 bits per edge.  The log is therefore a
// direct-mapped array of 32-byte rows, one row per (segment, u-sub-bucket),
// holding up to eight 32-bit records.  Row identity supplies u>>14 and v>>18;
// a record supplies u&0x3FFF and v&0x3FFFF.  Rows beyond eight edges and the
// single reserved record value 0xFFFFFFFF are stored in a per-segment
// overflow region as full uint2 edges; the producer never pads a run into a
// partial sector, never takes a global reservation per run, and the consumer
// reads/writes exactly two 32-byte sectors per row.
// ---------------------------------------------------------------------------
constexpr u32 X10_R0_SLOTS = 8;
constexpr u32 X10_R0_SENTINEL = 0xFFFFFFFFu;
constexpr size_t X10_R0_ROW_WORDS = (size_t)X10_LOG_REGIONS * X10_NXSUB * X10_R0_SLOTS;
constexpr size_t X10_R0_ROW_BYTES = X10_R0_ROW_WORDS * sizeof(u32);
#ifndef X10_R0_OV_CAP
#define X10_R0_OV_CAP 32768
#endif
#if X10_MEM8
// The 8 GB layout keeps the R0 rows and overflow inside the bufferA block. The
// observed per-segment maximum is 4,646 (RP-038/GV-002), so 8,192 retains a
// 1.76x margin and shrinks the log from 2,560 to 2,176 MiB.
constexpr u32 X10_R0_OV_CAP_12G = X10_R0_OV_CAP;
#ifndef X10_R0_OV_CAP_8G
#define X10_R0_OV_CAP_8G 8192
#endif
constexpr size_t X10_R0_OV_BYTES_8G = (size_t)X10_LOG_REGIONS * X10_R0_OV_CAP_8G * sizeof(uint2);
#endif
constexpr size_t X10_R0_OV_BYTES = (size_t)X10_LOG_REGIONS * X10_R0_OV_CAP * sizeof(uint2);
constexpr size_t X10_R0_STAGE_BYTES = (size_t)X10_LOG_REGIONS * X10_R0_SLOTS * sizeof(u32);
static_assert(X10_R0_ROW_BYTES + X10_R0_OV_BYTES <=
                  (size_t)X10_LOG_REGIONS *
                      (X10_LOG_CAP > X10_R2_LOG_CAP ? X10_LOG_CAP : X10_R2_LOG_CAP) *
                      sizeof(uint2),
              "RP-038 R0 row+overflow layout exceeds the X10.15 log allocation");
static_assert(X10_R0_SLOTS == 8, "RP-038 flush protocol is eight-lane per row");
#if X10_MEM8
static_assert(X10_LOG_REFINE == 1, "the 8 GB layout uses the packed deep log");
#endif

// Stage one R0 survivor.  The record value 0xFFFFFFFF is reserved as the row
// terminator, so an edge that would collide with it goes to the overflow log.
// Rows with more than eight edges also overflow; the row keeps the first eight.
__device__ __forceinline__ void x10_r0_stage_edge(const uint2 edge, const u32 seg,
                                                  u32 *stage, int *counts,
                                                  u32 *ovIdx, uint2 *ov) {
  const u32 rec = (edge.x & 0x3FFFu) | ((edge.y & 0x3FFFFu) << 14);
  if (rec != X10_R0_SENTINEL) {
    const int ticket = atomicAdd(counts + seg, 1);
    if (ticket < (int)X10_R0_SLOTS) {
      stage[seg * X10_R0_SLOTS + ticket] = rec;
      return;
    }
  }
  const u32 slot = atomicAdd(ovIdx + seg, 1);
  if (slot < X10_R0_OV_CAP)
    ov[(u64)seg * X10_R0_OV_CAP + slot] = edge;
  else
    x10_flag_trim_fault(X10_ROUND_BUCKET);
}

// RP-038 Round 0 producer: one block owns one u>>14 sub-bucket.  It keeps the
// X10.14 register window (16 edges/thread) and the cached degree test is not
// needed because the survivor test is evaluated once in a single pass.  The
// 64 KB stage is 2,048 rows x 8 four-byte slots; the flush writes every row,
// including empty ones, so the consumer never reads stale graph data.
template<int maxIn>
__global__ void Round0Packed(const uint2 * __restrict__ src, const u32 * __restrict__ srcIdx,
                             u32 * __restrict__ rows, u32 * __restrict__ ovIdx,
                             uint2 * __restrict__ ov) {
  constexpr int EPB = (maxIn + ROUND0_TPB - 1) / ROUND0_TPB;
  const int group = blockIdx.x;
  const int dim = blockDim.x;
  const int lid = threadIdx.x;

  extern __shared__ u32 outStage[];
  __shared__ u32 ecounters[X10_SUB_COUNTER_WORDS];
  __shared__ int outCounters[X10_LOG_REGIONS];

  for (int i = lid; i < X10_SUB_COUNTER_WORDS; i += dim)
    ecounters[i] = 0;
  for (int i = lid; i < X10_LOG_REGIONS; i += dim)
    outCounters[i] = 0;
  __syncthreads();

  const int edgesInBucket = srcIdx[group] <= maxIn ? srcIdx[group] : 0;
  const uint2 * const row = src + (u64)maxIn * group;

  constexpr int REG_EDGES = EPB < 16 ? EPB : 16;
  static_assert(REG_EDGES <= 32, "RP-038 register window");
  uint2 e[REG_EDGES];
#pragma unroll
  for (int k = 0; k < REG_EDGES; k++) {
    const int index = k * dim + lid;
    if (index < edgesInBucket) {
      e[k] = __ldg(&row[index]);
      Increase2bCounter<X10_SUB_DUP_OFFSET>(ecounters, e[k].x & (X10_NZSUB - 1));
    } else {
      e[k] = make_uint2(0u, 0u);
    }
  }
  for (int index = REG_EDGES * dim + lid; index < edgesInBucket; index += dim) {
    const uint2 edge = __ldg(&row[index]);
    Increase2bCounter<X10_SUB_DUP_OFFSET>(ecounters, edge.x & (X10_NZSUB - 1));
  }
  __syncthreads();

#pragma unroll
  for (int k = 0; k < REG_EDGES; k++) {
    const int index = k * dim + lid;
    if (index >= edgesInBucket) continue;
    const uint2 edge = e[k];
    if (!Read2bCounter<X10_SUB_DUP_OFFSET>(ecounters, edge.x & (X10_NZSUB - 1)))
      continue;
    x10_r0_stage_edge(edge, edge.y >> (ZBITS + X10_DEEP_FINE_BITS), outStage,
                      outCounters, ovIdx, ov);
  }
  for (int index = REG_EDGES * dim + lid; index < edgesInBucket; index += dim) {
    const uint2 edge = __ldg(&row[index]);
    if (!Read2bCounter<X10_SUB_DUP_OFFSET>(ecounters, edge.x & (X10_NZSUB - 1)))
      continue;
    x10_r0_stage_edge(edge, edge.y >> (ZBITS + X10_DEEP_FINE_BITS), outStage,
                      outCounters, ovIdx, ov);
  }
  __syncthreads();

  // Eight lanes per row: one aligned 32-byte sector, four rows per warp.
  const int groups = dim >> 3;
  for (int base = 0; base < X10_LOG_REGIONS; base += groups) {
    const int seg = base + (lid >> 3);
    if (seg >= X10_LOG_REGIONS) continue;
    const int sub = lid & 7;
    const int cnt = min(outCounters[seg], (int)X10_R0_SLOTS);
    const u32 rec = sub < cnt ? outStage[seg * X10_R0_SLOTS + sub] : X10_R0_SENTINEL;
    rows[((u64)seg * X10_NXSUB + group) * X10_R0_SLOTS + sub] = rec;
  }
}

#if X10_MEM8
// Runtime-capacity copies for the opt-in build. The default functions above
// keep the original compile-time X10_R0_OV_CAP so the default executable is
// unchanged.
template<int OV_CAP>
__device__ __forceinline__ void x10_r0_stage_edge_cap(const uint2 edge, const u32 seg,
                                                       u32 *stage, int *counts,
                                                       u32 *ovIdx, uint2 *ov) {
  const u32 rec = (edge.x & 0x3FFFu) | ((edge.y & 0x3FFFFu) << 14);
  if (rec != X10_R0_SENTINEL) {
    const int ticket = atomicAdd(counts + seg, 1);
    if (ticket < (int)X10_R0_SLOTS) {
      stage[seg * X10_R0_SLOTS + ticket] = rec;
      return;
    }
  }
  const u32 slot = atomicAdd(ovIdx + seg, 1);
  if (slot < OV_CAP)
    ov[(u64)seg * OV_CAP + slot] = edge;
  else
    x10_flag_trim_fault(X10_ROUND_BUCKET);
}

template<int maxIn, int OV_CAP>
__global__ void Round0PackedCap(const uint2 * __restrict__ src, const u32 * __restrict__ srcIdx,
                                u32 * __restrict__ rows, u32 * __restrict__ ovIdx,
                                uint2 * __restrict__ ov) {
  constexpr int EPB = (maxIn + ROUND0_TPB - 1) / ROUND0_TPB;
  const int group = blockIdx.x;
  const int dim = blockDim.x;
  const int lid = threadIdx.x;

  extern __shared__ u32 outStage[];
  __shared__ u32 ecounters[X10_SUB_COUNTER_WORDS];
  __shared__ int outCounters[X10_LOG_REGIONS];

  for (int i = lid; i < X10_SUB_COUNTER_WORDS; i += dim)
    ecounters[i] = 0;
  for (int i = lid; i < X10_LOG_REGIONS; i += dim)
    outCounters[i] = 0;
  __syncthreads();

  const int edgesInBucket = srcIdx[group] <= maxIn ? srcIdx[group] : 0;
  const uint2 * const row = src + (u64)maxIn * group;

  constexpr int REG_EDGES = EPB < 16 ? EPB : 16;
  static_assert(REG_EDGES <= 32, "RP-038 register window");
  uint2 e[REG_EDGES];
#pragma unroll
  for (int k = 0; k < REG_EDGES; k++) {
    const int index = k * dim + lid;
    if (index < edgesInBucket) {
      e[k] = __ldg(&row[index]);
      Increase2bCounter<X10_SUB_DUP_OFFSET>(ecounters, e[k].x & (X10_NZSUB - 1));
    } else {
      e[k] = make_uint2(0u, 0u);
    }
  }
  for (int index = REG_EDGES * dim + lid; index < edgesInBucket; index += dim) {
    const uint2 edge = __ldg(&row[index]);
    Increase2bCounter<X10_SUB_DUP_OFFSET>(ecounters, edge.x & (X10_NZSUB - 1));
  }
  __syncthreads();

#pragma unroll
  for (int k = 0; k < REG_EDGES; k++) {
    const int index = k * dim + lid;
    if (index >= edgesInBucket) continue;
    const uint2 edge = e[k];
    if (!Read2bCounter<X10_SUB_DUP_OFFSET>(ecounters, edge.x & (X10_NZSUB - 1)))
      continue;
    x10_r0_stage_edge_cap<OV_CAP>(edge, edge.y >> (ZBITS + X10_DEEP_FINE_BITS), outStage,
                                 outCounters, ovIdx, ov);
  }
  for (int index = REG_EDGES * dim + lid; index < edgesInBucket; index += dim) {
    const uint2 edge = __ldg(&row[index]);
    if (!Read2bCounter<X10_SUB_DUP_OFFSET>(ecounters, edge.x & (X10_NZSUB - 1)))
      continue;
    x10_r0_stage_edge_cap<OV_CAP>(edge, edge.y >> (ZBITS + X10_DEEP_FINE_BITS), outStage,
                                 outCounters, ovIdx, ov);
  }
  __syncthreads();

  const int groups = dim >> 3;
  for (int base = 0; base < X10_LOG_REGIONS; base += groups) {
    const int seg = base + (lid >> 3);
    if (seg >= X10_LOG_REGIONS) continue;
    const int sub = lid & 7;
    const int cnt = min(outCounters[seg], (int)X10_R0_SLOTS);
    const u32 rec = sub < cnt ? outStage[seg * X10_R0_SLOTS + sub] : X10_R0_SENTINEL;
    rows[((u64)seg * X10_NXSUB + group) * X10_R0_SLOTS + sub] = rec;
  }
}
#endif

// The Round-1 output scatter is unchanged from Round1Deep; it is factored here
// only so both the row path and the overflow path use the identical protocol.
__device__ __forceinline__ void x10_r1_scatter(uint2 * __restrict__ dst,
                                               u32 * __restrict__ dstIdx,
                                               const u32 bucket, const uint2 edge,
                                               const int maxOut) {
#if WARP_DST_ATOMICS
  const unsigned lane = threadIdx.x & 31;
  const unsigned mask = tari_match_any_sync(tari_activemask(), bucket);
  const unsigned rank = __popc(mask & ((1u << lane) - 1));
  const unsigned count = __popc(mask);
  const unsigned leader = __ffs(mask) - 1;
  u32 base = 0;
  if (lane == leader)
    base = atomicAdd(dstIdx + bucket, count);
  base = tari_shfl_sync(mask, base, leader);
  const u32 bktIdx = base + rank;
  if (bktIdx < (u32)maxOut)
    StoreRoundEdge(dst, bucket * maxOut + bktIdx, edge);
  else
    x10_flag_trim_fault(X10_ROUND_BUCKET);
#else
  const u32 bktIdx = atomicAdd(dstIdx + bucket, 1);
  if (bktIdx < (u32)maxOut)
    StoreRoundEdge(dst, bucket * maxOut + bktIdx, edge);
  else
    x10_flag_trim_fault(X10_ROUND_BUCKET);
#endif
}

// RP-038 Round-1 consumer.  It builds the same eight bucket-local vZ planes as
// Round1Deep, counts the (segment, u-sub-bucket) rows plus the segment's
// overflow edges, and filters them twice.  A record reconstructs exactly
// u = (u_sub << 14) | u14 and v = (segment << 18) | v18.
template<int NBUCK, int OV_CAP, int maxOut>
__global__ void Round1DeepPacked(const u32 * __restrict__ rows,
                                 const uint2 * __restrict__ ov,
                                 const u32 * __restrict__ ovIdx,
                                 uint2 * __restrict__ dst, u32 * __restrict__ dstIdx) {
  extern __shared__ u32 planes[];
  const int dim = blockDim.x;
  const int lid = threadIdx.x;
  const int group = blockIdx.x;

  for (int i = lid; i < NBUCK * X10_DEEP_PLANE_WORDS; i += dim)
    planes[i] = 0;
  __syncthreads();

  const u32 * const rowPtr = rows + (u64)group * X10_NXSUB * X10_R0_SLOTS;
  const uint2 * const ovPtr = ov + (u64)group * OV_CAP;
  const u32 ovN = min(ovIdx[group], (u32)OV_CAP);
  constexpr int RECORDS = X10_NXSUB * X10_R0_SLOTS;

  for (int base0 = lid * 4; base0 < RECORDS; base0 += dim * 4) {
    const uint4 r = *reinterpret_cast<const uint4 *>(rowPtr + base0);
    const u32 rec[4] = {r.x, r.y, r.z, r.w};
#pragma unroll
    for (int j = 0; j < 4; ++j) {
      const u32 x = rec[j];
      if (x == X10_R0_SENTINEL) continue;
      Increase2bCounter(planes + ((x >> 29) & (NBUCK - 1)) * X10_DEEP_PLANE_WORDS,
                        (x >> 14) & ZMASK);
    }
  }
  for (u32 i = lid; i < ovN; i += dim) {
    const uint2 edge = __ldg(ovPtr + i);
    CountRoundEdge<0, 1>(planes + (((edge.y >> ZBITS) & (NBUCK - 1)) * X10_DEEP_PLANE_WORDS), edge);
  }
  __syncthreads();

  for (int base0 = lid * 4; base0 < RECORDS; base0 += dim * 4) {
    const uint4 r = *reinterpret_cast<const uint4 *>(rowPtr + base0);
    const u32 rec[4] = {r.x, r.y, r.z, r.w};
#pragma unroll
    for (int j = 0; j < 4; ++j) {
      const u32 x = rec[j];
      if (x == X10_R0_SENTINEL) continue;
      if (Read2bCounter(planes + ((x >> 29) & (NBUCK - 1)) * X10_DEEP_PLANE_WORDS,
                        (x >> 14) & ZMASK)) {
        const u32 u = (((u32)((base0 + j) >> 3)) << 14) | (x & 0x3FFFu);
        const u32 v = ((u32)group << 18) | (x >> 14);
        x10_r1_scatter(dst, dstIdx, u >> ZBITS, make_uint2(u, v), maxOut);
      }
    }
  }
  for (u32 i = lid; i < ovN; i += dim) {
    const uint2 edge = __ldg(ovPtr + i);
    if (Read2bCounter(planes + (((edge.y >> ZBITS) & (NBUCK - 1)) * X10_DEEP_PLANE_WORDS),
                      edge.y & ZMASK)) {
      x10_r1_scatter(dst, dstIdx, edge.x >> ZBITS, edge, maxOut);
    }
  }
}

#endif // X10_LOG_REFINE

#if LATE_ROUND_BPB > 1
// Shared memory words for RoundMulti: two bitmaps of BPB * NZ bits.
__host__ __device__ constexpr int MultiCounterWords(const int bpb) {
  return bpb * NZ / 16 + ROUND_COUNTER_PAD;
}

// Late-round copy of Round<1, ...>: each block counts and filters BPB
// consecutive source buckets with one bitmap of BPB * NZ nodes, so the grid
// is NX2 / BPB blocks. Bucket j of the block owns counters
// (j << ZBITS) | (node & ZMASK), an NZ-bit slice of its own, so each bucket
// keeps exactly the counts Round keeps for it. The output layout is unchanged.
template<int maxIn, int maxOut, int UORV, int CHECK_NULL, int BPB, int ZERO_SRC_IDX>
__global__ void RoundMulti(const uint2 * __restrict__ src, uint2 * __restrict__ dst,
                           typename std::conditional<ZERO_SRC_IDX != 0, u32, const u32>::type * __restrict__ srcIdx,
                           u32 * __restrict__ dstIdx) {
  constexpr int COUNTER_WORDS = MultiCounterWords(BPB);
  constexpr int DUP_OFFSET = BPB * NZ / 32 + ROUND_COUNTER_PAD;
  const int dim = blockDim.x;
  const int lid = threadIdx.x;

  extern __shared__ u32 multiCounters[]; // COUNTER_WORDS, dynamic: may exceed 48 KB
  for (int i = lid; i < COUNTER_WORDS; i += dim)
    multiCounters[i] = 0;
  __syncthreads();

  for (int j = 0; j < BPB; j++) {
    const int group = blockIdx.x * BPB + j;
    const int edgesInBucket = srcIdx[group] <= maxIn ? srcIdx[group] : 0;
    const int loops = (edgesInBucket + dim-1) / dim;

    for (int loop = 0; loop < loops; loop++) {
      const int lindex = loop * dim + lid;
      if (lindex < edgesInBucket) {
        const int index = maxIn * group + lindex;
        uint2 edge = LoadRoundEdge(src, index);
        if constexpr (CHECK_NULL) {
          if (null(edge)) continue;
        }
        u32 node = UORV ? edge.y : edge.x;
        Increase2bCounter<DUP_OFFSET>(multiCounters, (j << ZBITS) | (node & ZMASK));
      }
    }
  }

  __syncthreads();

  for (int j = 0; j < BPB; j++) {
    const int group = blockIdx.x * BPB + j;
    const int edgesInBucket = srcIdx[group] <= maxIn ? srcIdx[group] : 0;
    const int loops = (edgesInBucket + dim-1) / dim;
    for (int loop = 0; loop < loops; loop++) {
      const int lindex = loop * dim + lid;
      if (lindex < edgesInBucket) {
        const int index = maxIn * group + lindex;
        uint2 edge = LoadRoundEdge(src, index);
        if constexpr (CHECK_NULL) {
          if (null(edge)) continue;
        }
        u32 node0 = UORV ? edge.y : edge.x;
        if (Read2bCounter<DUP_OFFSET>(multiCounters, (j << ZBITS) | (node0 & ZMASK))) {
          u32 node1 = UORV ? edge.x : edge.y;
          const int bucket = node1 >> ZBITS;
          const uint2 outEdge = UORV ? make_uint2(node1, node0) : make_uint2(node0, node1);
#if WARP_DST_ATOMICS
          if constexpr (maxIn > EDGES_B/4 || WARP_DST_ATOMICS_LATE) {
          const unsigned lane = threadIdx.x & 31;
          const unsigned mask = tari_match_any_sync(tari_activemask(), bucket);
          const unsigned rank = __popc(mask & ((1u << lane) - 1));
          const unsigned count = __popc(mask);
          const unsigned leader = __ffs(mask) - 1;
          u32 base = 0;
          if (lane == leader)
            base = atomicAdd(dstIdx + bucket, count);
          base = tari_shfl_sync(mask, base, leader);
          const u32 bktIdx = base + rank;
          if (bktIdx < maxOut)
            StoreRoundEdge(dst, bucket * maxOut + bktIdx, outEdge);
          else
            x10_flag_trim_fault(X10_ROUND_BUCKET);
          } else {
          const u32 bktIdx = atomicAdd(dstIdx + bucket, 1);
          if (bktIdx < maxOut)
            StoreRoundEdge(dst, bucket * maxOut + bktIdx, outEdge);
          else
            x10_flag_trim_fault(X10_ROUND_BUCKET);
          }
#else
          const u32 bktIdx = atomicAdd(dstIdx + bucket, 1);
          if (bktIdx < maxOut)
            StoreRoundEdge(dst, bucket * maxOut + bktIdx, outEdge);
          else
            x10_flag_trim_fault(X10_ROUND_BUCKET);
#endif
        }
      }
    }
  }

  if constexpr (ZERO_SRC_IDX != 0) {
    // Every thread has read the block's counts for the second pass.
    __syncthreads();
    for (int j = lid; j < BPB; j += dim)
      srcIdx[blockIdx.x * BPB + j] = 0;
  }
}

constexpr size_t LATE_ROUND_MULTI_SMEM = MultiCounterWords(LATE_ROUND_BPB) * sizeof(u32);
#if TARI_GPU_HIP
static_assert(LATE_ROUND_MULTI_SMEM <= TARI_HIP_MAX_LDS_BYTES,
              "LATE_ROUND_BPB needs more than the 64 KB of shared memory an AMD workgroup has; use 1, 2 or 4");
#endif
#endif

template<int maxIn>
__global__ void Tail(const uint2 *source, uint2 *destination, const u32 *srcIdx, u32 *dstIdx) {
  const int lid = threadIdx.x;
  const int group = blockIdx.x;
  const int dim = blockDim.x;
  int myEdges = srcIdx[group];
  __shared__ int destIdx;

  if (myEdges > maxIn) {
    if (lid == 0)
      x10_flag_trim_fault(X10_TAIL_CAPACITY);
    return;
  }
  if (lid == 0) {
    destIdx = atomicAdd(dstIdx, myEdges);
    if (destIdx + myEdges > MAXEDGES)
      x10_flag_trim_fault(X10_TAIL_CAPACITY);
  }
  __syncthreads();
  if (destIdx + myEdges > MAXEDGES)
    return;
  for (int i = lid; i < myEdges; i += dim)
    destination[destIdx + i] = source[group * maxIn + i];
}

#if FUSE_FINAL_TAIL_CURRENT
template<int maxIn>
__global__ void FusedFinalTail(const uint2 * __restrict__ src, uint2 * __restrict__ dst,
                               const u32 * __restrict__ srcIdx, u32 * __restrict__ dstIdx) {
  const int group = blockIdx.x;
  const int dim = blockDim.x;
  const int lid = threadIdx.x;

  __shared__ u32 ecounters[ROUND_COUNTER_WORDS];
  for (int i = lid; i < ROUND_COUNTER_WORDS; i += dim)
    ecounters[i] = 0;
  __syncthreads();

  const int edgesInBucket = min(srcIdx[group], (u32)maxIn);
  const int loops = (edgesInBucket + dim-1) / dim;

  for (int loop = 0; loop < loops; loop++) {
    const int lindex = loop * dim + lid;
    if (lindex < edgesInBucket) {
      const int index = maxIn * group + lindex;
#if FUSE_FINAL_TAIL_COUNT_NORMAL_LOAD
      uint2 edge = src[index];
#else
      uint2 edge = LoadRoundEdge(src, index);
#endif
      Increase2bCounter(ecounters, edge.y & ZMASK);
    }
  }

  __syncthreads();

  for (int loop = 0; loop < loops; loop++) {
    const int lindex = loop * dim + lid;
    bool keep = false;
    uint2 edge = make_uint2(0, 0);
    if (lindex < edgesInBucket) {
      const int index = maxIn * group + lindex;
      edge = LoadRoundEdge(src, index);
      keep = Read2bCounter(ecounters, edge.y & ZMASK);
    }
    const unsigned activeMask = tari_activemask();
    const unsigned keepMask = tari_ballot_sync(activeMask, keep);
    if (keep) {
      const unsigned lane = threadIdx.x & 31;
      const unsigned rank = __popc(keepMask & ((1u << lane) - 1));
      const unsigned count = __popc(keepMask);
      const unsigned leader = __ffs(keepMask) - 1;
      u32 base = 0;
      if (lane == leader)
        base = atomicAdd(dstIdx, count);
      base = tari_shfl_sync(keepMask, base, leader);
      dst[base + rank] = edge;
    }
  }
}

#endif

// [tari-c29 portability patch] GNU statement-expressions -> do/while for MSVC host compiler
#define checkCudaErrors_V(ans) do { if (gpuAssert((ans), __FILE__, __LINE__) != cudaSuccess) return; } while(0)
#define checkCudaErrors_N(ans) do { if (gpuAssert((ans), __FILE__, __LINE__) != cudaSuccess) return NULL; } while(0)
#define checkCudaErrors(ans) do { int retval = gpuAssert((ans), __FILE__, __LINE__); if (retval != cudaSuccess) return retval; } while(0)

inline int gpuAssert(cudaError_t code, const char *file, int line, bool abort=true) {
  int device_id;
  cudaGetDevice(&device_id);
  if (code != cudaSuccess) {
    snprintf(LAST_ERROR_REASON, MAX_NAME_LEN, "Device %d GPUassert: %s %s %d", device_id, cudaGetErrorString(code), file, line);
#if GPUASSERT_RESET_ON_ERROR
    cudaDeviceReset();
#endif
    if (abort) return code;
  }
  return code;
}

// Recovery with a small shared-memory hash filter. The scan still regenerates
// every edge; the filter replaces the 32-way linear target comparison with a
// single shared-memory probe for all but the rare matching edges. Semantics are
// identical to Recovery: per-target match count and lowest matching nonce.
__device__ __forceinline__ u32 recovery_slot(u32 u, u32 v) {
  u32 h = (u * 2654435761u) ^ (v * 2246822519u);
  h ^= h >> 15;
  return h & 127u;
}

__global__ void RecoveryHashed(const siphash_keys sipkeys, u32 *indexes) {
  const int gid = blockDim.x * blockIdx.x + threadIdx.x;
  const int lid = threadIdx.x;
  const int nthreads = blockDim.x * gridDim.x;
  const int loops = NEDGES / nthreads;
  __shared__ u32 nonces[PROOFSIZE];
  __shared__ u32 matches[PROOFSIZE];
  __shared__ u32 slots[128];
  u64 buf[EDGE_BLOCK_SIZE];

  for (int i = lid; i < 128; i += blockDim.x)
    slots[i] = UINT32_MAX;
  if (lid < PROOFSIZE) {
    nonces[lid] = UINT32_MAX;
    matches[lid] = 0;
  }
  __syncthreads();
  if (lid < PROOFSIZE) {
    const uint2 t = recoveredges[lid];
    u32 pos = recovery_slot(t.x, t.y);
    for (int probe = 0; probe < 128; ++probe) {
      const u32 old = atomicCAS(&slots[pos], UINT32_MAX, (u32)lid + 1);
      if (old == UINT32_MAX)
        break;
      pos = (pos + 1) & 127u;
    }
  }
  __syncthreads();

  for (int blk = 0; blk < loops; blk += EDGE_BLOCK_SIZE) {
    u32 nonce0 = gid * loops + blk;
    const u64 last = dipblock(sipkeys, nonce0, buf);
    for (int i = 0; i < EDGE_BLOCK_SIZE; i++) {
      u64 edge = buf[i] ^ last;
      u32 u = edge & EDGEMASK;
      u32 v = (edge >> 32) & EDGEMASK;
      u32 pos = recovery_slot(u, v);
      for (int probe = 0; probe < 128; ++probe) {
        const u32 e = slots[pos];
        if (e == UINT32_MAX)
          break;
        const u32 p = e - 1;
        if (recoveredges[p].x == u && recoveredges[p].y == v) {
          atomicMin(&nonces[p], nonce0 + i);
          atomicAdd(&matches[p], 1);
        }
        pos = (pos + 1) & 127u;
      }
    }
  }
  __syncthreads();
  if (lid < PROOFSIZE) {
    if (matches[lid]) {
      atomicMin(&indexes[lid], nonces[lid]);
      atomicAdd(&indexes[PROOFSIZE + lid], matches[lid]);
    }
  }
}

__global__ void Recovery(const siphash_keys sipkeys, ulonglong4 *buffer, u32 *indexes) {
  const int gid = blockDim.x * blockIdx.x + threadIdx.x;
  const int lid = threadIdx.x;
  const int nthreads = blockDim.x * gridDim.x;
  const int loops = NEDGES / nthreads;
  __shared__ u32 nonces[PROOFSIZE];
  __shared__ u32 matches[PROOFSIZE];
  u64 buf[EDGE_BLOCK_SIZE];

  if (lid < PROOFSIZE) {
    nonces[lid] = UINT32_MAX;
    matches[lid] = 0;
  }
  __syncthreads();
  for (int blk = 0; blk < loops; blk += EDGE_BLOCK_SIZE) {
    u32 nonce0 = gid * loops + blk;
    const u64 last = dipblock(sipkeys, nonce0, buf);
    for (int i = 0; i < EDGE_BLOCK_SIZE; i++) {
      u64 edge = buf[i] ^ last;
      u32 u = edge & EDGEMASK;
      u32 v = (edge >> 32) & EDGEMASK;
      for (int p = 0; p < PROOFSIZE; p++) { //YO
        if (recoveredges[p].x == u && recoveredges[p].y == v) {
          atomicMin(&nonces[p], nonce0 + i);
          atomicAdd(&matches[p], 1);
        }
      }
    }
  }
  __syncthreads();
  if (lid < PROOFSIZE) {
    if (matches[lid]) {
      atomicMin(&indexes[lid], nonces[lid]);
      atomicAdd(&indexes[PROOFSIZE + lid], matches[lid]);
    }
  }
}

#if X10_ALIAS_TRIM
// Track A S2 (DRAFT, tst-research #24): aliased late rounds from R7 to <= 2^19
// edges, then the S1 CPU finisher (swap_sm86.relay.cu). See ALIAS-TRIM.md.
#include "alias_trim.cuh"
static_assert(NX2 == 8 * x10a::kR7Owners, "R7 owners are eight R6 v>>15 rows (XBITS=7)");
static_assert(x10a::kStopEdges <= MAXEDGES, "the residue must fit the host survivor buffers");
static_assert(!TRIM_CUDA_GRAPH && !FUSE_FINAL_TAIL_CURRENT && LATE_ROUND_BPB == 1,
              "the aliased trim replaces the late loop and Tail of the default path only");
#endif
struct blockstpb {
  u16 blocks;
  u16 tpb;
};

struct trimparams {
  u16 ntrims;
  blockstpb genA;
  blockstpb genB;
  blockstpb trim;
  blockstpb tail;
  blockstpb recover;

  trimparams() {
    ntrims              = TARI_C29_DEFAULT_NTRIMS;
    genA.blocks         = 32768;
    genA.tpb            =  128;
    genB.blocks         =  NX2;
    genB.tpb            =  128;
    trim.blocks         =  NX2;
    trim.tpb            =  320;
    tail.blocks         =  NX2;
    tail.tpb            = 1024;
    recover.blocks      = 1024;
    recover.tpb         = 1024;
  }
};

typedef u32 proof[PROOFSIZE];

#if X10_MEM8
// The relay selects the layout once per process from free VRAM (--mem-mode).
// The default build never sees this function or the alternate pointers.
static bool x10_mem8_layout() {
  const char *mode = getenv("TST_MEM_MODE");
  return mode && strcmp(mode, "8g") == 0;
}
#endif

// maintains set of trimmable edges
struct edgetrimmer {
  trimparams tp;
  edgetrimmer *dt = nullptr;
  size_t sizeA, sizeB;
  size_t sizeDstA; // RP-026 SeedB/Round0 sub-bucket area
  const size_t indexesSize = X10_NXSUB * sizeof(u32);
  u8 *bufferA = nullptr;
  u8 *bufferB = nullptr;
  u8 *bufferAB = nullptr;
  u32 *indexesE[1+NB] = {};
#if X10_LOG_REFINE
  uint2 *logBuffer = nullptr; // 2048 deep log segments of X10_LOG_CAP uint2 each
  u32 *logIdx = nullptr;      // 2048 per-segment write counters
#endif
#if X10_MEM8
  size_t bufferSize = 0;      // total bytes of the single bufferA allocation
  bool log_in_buffer = false; // 8 GB layout owns logBuffer inside bufferA
  uint2 *deepLog = nullptr;   // R2->R3 log; bufferA + sizeB/NB in the 8 GB layout
#endif
  u32 nedges = 0;
  cudaError_t trim_error = cudaSuccess;
  siphash_keys sipkeys;
  bool abort = false;
  bool initsuccess = false;
  bool x10_profile_buckets = false;
  u32 x10_nonce = 0;
  unsigned x10_capacity_fault = 0;
  // Leading source edges a block keeps in shared memory between the two passes of a
  // single-part round, per round class. 0 leaves the round reading its bucket twice.
  int stage0Edges = 0, stage2Edges = 0, stage3Edges = 0, stageLateEdges = 0;
  // All trim and recovery work goes to this stream. It stays 0, the calling
  // thread's default stream, unless TRIM_CUDA_GRAPH is set.
  cudaStream_t stream = 0;
  // Final survivor copy: a dedicated non-blocking stream so the D2H transfer
  // overlaps the next graph's SeedA/SeedB. copyDone[slot] is the completion
  // event the search worker waits on; pending_copy is the previous graph's
  // event that the next trim waits on before it can overwrite bufferB.
  // slots 0..3: S3/W3 has workers+1 = 4 in-flight graphs (W1/W2 use 0..2).
  cudaStream_t copyStream = nullptr;
  cudaEvent_t copyDone[4] = {nullptr, nullptr, nullptr, nullptr};
  // D-ship tail staging (supervisor, 2026-12-11: the D2H from bufferB raced the
  // next graph's SeedA, which writes bufferB through bufferAB). The tail leaves
  // bufferB by a device-to-device copy on the trim stream, which the next SeedA
  // follows in stream order; the D2H then reads cutDev on copyStream and
  // overlaps the next trim. cutFree is the D2H that last read cutDev; the next
  // D2D waits on it. X10_TAIL_COPY selects the mode (read once at start-up):
  //   stage  (default) D2D to cutDev, then D2H from cutDev
  //   direct legacy D2H from bufferB; the next trim waits only before Round 0
  //          (SeedA may overwrite bufferB while the D2H still reads it)
  //   serial legacy D2H from bufferB; the next trim waits before SeedA
  enum { X10_TAIL_STAGE = 0, X10_TAIL_DIRECT = 1, X10_TAIL_SERIAL = 2 };
  int tail_copy_mode = X10_TAIL_STAGE;
  uint2 *cutDev = nullptr;
  cudaEvent_t cutFree = nullptr;
  cudaEvent_t pending_seed = nullptr;
  cudaEvent_t stageDone[4] = {nullptr, nullptr, nullptr, nullptr};
  cudaEvent_t pending_copy = nullptr;
#if X10_K_HANDOFF
  // K' (K20 hand-off). The K20 cut ends in bufferB, which the next graph's SeedA
  // overwrites through bufferAB: a 34 MB cut spans SeedA rows 43-44 (groups
  // 5543-5669). The hypothesis for the K20 W1 fault-64 is that a D2H still
  // reading bufferB when SeedA reaches those rows copies SeedA records into the
  // cut; X10_TAIL_COPY=direct reproduces the legacy copy to test it. The cut
  // leaves bufferB through tail_copy_async like D's tail. The events are
  // timing-enabled and give each slot's GPU timeline relative to kRef.
  static_assert(!TRIM_CUDA_GRAPH && !FUSE_FINAL_TAIL_CURRENT,
                "K' hand-off copies the cut from bufferB on the per-thread trim stream");
  cudaEvent_t kRef = nullptr;
  cudaEvent_t kTrimBegin[4] = {nullptr, nullptr, nullptr, nullptr};
  cudaEvent_t kTrimEnd[4] = {nullptr, nullptr, nullptr, nullptr};
  cudaEvent_t kD2DEnd[4] = {nullptr, nullptr, nullptr, nullptr};
  cudaEvent_t kD2HBegin[4] = {nullptr, nullptr, nullptr, nullptr};
  cudaEvent_t kD2HEnd[4] = {nullptr, nullptr, nullptr, nullptr};
  unsigned k_slot = 0;
#endif
#if X10_ALIAS_TRIM
  x10a::Trim alias; // R7 to the stop and the compaction (alias_trim.cuh)
#endif
#if TRIM_CUDA_GRAPH
  cudaGraphExec_t graphExec = nullptr; // Round 0 through the final count copy
  u16 graphNtrims = 0;                 // tp.ntrims the graph was captured with
  u32 *hostCount = nullptr;            // pinned target of the graph's count copy
#endif

  edgetrimmer(const trimparams _tp) : tp(_tp) {
#if TRIM_CUDA_GRAPH
    checkCudaErrors_V(cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking));
    checkCudaErrors_V(cudaMallocHost((void**)&hostCount, sizeof(u32)));
#endif
    checkCudaErrors_V(cudaMalloc((void**)&dt, sizeof(edgetrimmer)));
    for (int i = 0; i < 1+NB; i++) {
      checkCudaErrors_V(cudaMalloc((void**)&indexesE[i], indexesSize));
    }
    checkCudaErrors_V(cudaStreamCreateWithFlags(&copyStream, cudaStreamNonBlocking));
    checkCudaErrors_V(cudaEventCreateWithFlags(&copyDone[0], cudaEventDisableTiming));
    checkCudaErrors_V(cudaEventCreateWithFlags(&copyDone[1], cudaEventDisableTiming));
    checkCudaErrors_V(cudaEventCreateWithFlags(&copyDone[2], cudaEventDisableTiming));
    checkCudaErrors_V(cudaEventCreateWithFlags(&copyDone[3], cudaEventDisableTiming));
    for (int s = 0; s < 4; s++)
      checkCudaErrors_V(cudaEventCreateWithFlags(&stageDone[s], cudaEventDisableTiming));
    if (const char *mode = getenv("X10_TAIL_COPY")) {
      if (!strcmp(mode, "stage"))
        tail_copy_mode = X10_TAIL_STAGE;
      else if (!strcmp(mode, "direct"))
        tail_copy_mode = X10_TAIL_DIRECT;
      else if (!strcmp(mode, "serial"))
        tail_copy_mode = X10_TAIL_SERIAL;
      else {
        fprintf(stderr, "X10_TAIL_COPY must be stage, direct or serial\n");
        exit(2);
      }
    }
    if (tail_copy_mode == X10_TAIL_STAGE)
      checkCudaErrors_V(cudaMalloc((void**)&cutDev, sizeof(uint2) * (size_t)MAXEDGES));
#if X10_K_HANDOFF
    checkCudaErrors_V(cudaEventCreate(&kRef));
    for (int s = 0; s < 4; s++) {
      checkCudaErrors_V(cudaEventCreate(&kTrimBegin[s]));
      checkCudaErrors_V(cudaEventCreate(&kTrimEnd[s]));
      checkCudaErrors_V(cudaEventCreate(&kD2DEnd[s]));
      checkCudaErrors_V(cudaEventCreate(&kD2HBegin[s]));
      checkCudaErrors_V(cudaEventCreate(&kD2HEnd[s]));
    }
    checkCudaErrors_V(cudaEventRecord(kRef, stream));
#endif
    sizeA = ROW_EDGES_A * NX * sizeof(uint2);
    sizeB = ROW_EDGES_B * NX * sizeof(uint2);
    sizeDstA = (size_t)X10_NXSUB * X10_EDGES_S * sizeof(uint2);
#if X10_MEM8
    // 8 GB layout: one allocation carries D [0,4,480) and the R0 log at 4,480.
    // The deep R2/R3 log reuses the dead R0 input at 1,408. seedB is the last
    // reader of bufferAB before R0 publishes the log; bufferB is first written
    // at R4, after the log's last read at R1. Every same-address pair is
    // time-disjoint.
    if (x10_mem8_layout()) {
      const size_t r0LogBytes = X10_R0_ROW_BYTES + X10_R0_OV_BYTES_8G;
      bufferSize = sizeDstA + r0LogBytes;
      checkCudaErrors_V(cudaMalloc((void**)&bufferA, bufferSize));
      bufferAB = bufferA + sizeB / NB;
      bufferB = bufferA + sizeDstA;
      logBuffer = reinterpret_cast<uint2 *>(bufferA + sizeDstA);
      deepLog = reinterpret_cast<uint2 *>(bufferA + sizeB / NB);
      log_in_buffer = true;
      assert(bufferSize >= sizeDstA);
      assert((size_t)(bufferB - bufferA) == sizeDstA);
      assert(reinterpret_cast<u8 *>(logBuffer) + r0LogBytes == bufferA + bufferSize);
      const size_t deepLogBytes = (size_t)X10_LOG_REGIONS *
          (X10_LOG_CAP > X10_R2_LOG_CAP ? X10_LOG_CAP : X10_R2_LOG_CAP) * sizeof(uint2);
      assert(reinterpret_cast<u8 *>(deepLog) + deepLogBytes <= bufferA + sizeDstA);
      assert(bufferB + (size_t)(EDGES_B / 4) * NX2 * sizeof(uint2) <= bufferA + bufferSize);
      fprintf(stderr, "mem-mode=8g bufferA=%zu MiB log=%zu MiB deep-log=%zu MiB\n",
              bufferSize >> 20, r0LogBytes >> 20, deepLogBytes >> 20);
    } else {
      bufferSize = sizeA + sizeB / NB;
      assert(bufferSize >= sizeDstA);
      assert(bufferSize >= sizeB + sizeB / NB / 2);
      checkCudaErrors_V(cudaMalloc((void**)&bufferA, bufferSize));
      bufferAB = bufferA + sizeB / NB;
      bufferB = bufferA + bufferSize - sizeB;
      assert(bufferA + sizeA == bufferB + sizeB * (NB-1) / NB);
      fprintf(stderr, "mem-mode=12g bufferA=%zu MiB\n", bufferSize >> 20);
    }
#else
    const size_t bufferSize = sizeA + sizeB / NB;
    assert(bufferSize >= sizeDstA); // sub-bucket area must fit the allocation
    assert(bufferSize >= sizeB + sizeB / NB / 2); // ensure enough space for Round 1
    checkCudaErrors_V(cudaMalloc((void**)&bufferA, bufferSize));
    bufferAB = bufferA + sizeB / NB;
    bufferB  = bufferA + bufferSize - sizeB;
    assert(bufferA + sizeA == bufferB + sizeB * (NB-1) / NB); // ensure alignment of overlap
#endif
    // SeedB writes slice i before slice i+1 writes over earlier source slices,
    // so destination slice i must end at or below source slice i's start.
    for (u32 i = 0; i < NA; i++)
      assert((u64)(i + 1) * sizeDstA / NA <= sizeB / NB + (u64)i * sizeA / NA);
#if X10_ALIAS_TRIM
    {
      // Odd aliased rounds write bufferA + 0, even ones bufferB + 0 (R6's rows
      // there are dead after R7), 256 MiB each; the residue goes to the 4 MiB
      // after the first. None of it reaches bufferB's start. The next graph's
      // seeds overwrite all three, so the tail must leave by the staged D2D.
      const size_t plane = (size_t)x10a::kMaxOwners * x10a::kBucketCap * sizeof(u64);
      u8 *const tailBuf = bufferA + plane;
      assert(tailBuf + (size_t)x10a::kStopEdges * sizeof(u64) <= bufferB);
      assert(plane <= sizeB);
      if (tail_copy_mode != X10_TAIL_STAGE) {
        fprintf(stderr, "X10_ALIAS_TRIM needs X10_TAIL_COPY=stage\n");
        return;
      }
      checkCudaErrors_V(alias.init(reinterpret_cast<u64 *>(bufferA), reinterpret_cast<u64 *>(bufferB),
                                   reinterpret_cast<u64 *>(tailBuf), x10a::kStopEdges, NX2, EDGES_B / 4));
      print_log("alias-trim schedule=%d tile=%u seq_end=%d extra=%d max_round=%d device_loop=%d grid=%u\n",
                X10_ALIAS_SCHEDULE, x10a::kTileBytes, X10_ALIAS_SEQ_END, X10_ALIAS_EXTRA,
                X10_ALIAS_MAX_ROUND, X10_ALIAS_DEVICE_LOOP, alias.grid);
    }
#endif
#if X10_LOG_REFINE
    const size_t x10_log_stride = X10_LOG_CAP > X10_R2_LOG_CAP ? X10_LOG_CAP : X10_R2_LOG_CAP;
#if X10_MEM8
    if (!log_in_buffer)
      checkCudaErrors_V(cudaMalloc((void**)&logBuffer,
                                   (size_t)X10_LOG_REGIONS * x10_log_stride * sizeof(uint2)));
#else
    checkCudaErrors_V(cudaMalloc((void**)&logBuffer,
                                 (size_t)X10_LOG_REGIONS * x10_log_stride * sizeof(uint2)));
#endif
    checkCudaErrors_V(cudaMalloc((void**)&logIdx, X10_LOG_REGIONS * sizeof(u32)));
    // RP-029 O3: both deep-log kernels opt in to the 48 KB+ dynamic shared
    // windows (the 2048 x 4 R0 stage and the eight Round-1 degree planes).
    checkCudaErrors_V(cudaFuncSetAttribute(Round0Sub<X10_EDGES_S>,
                                           cudaFuncAttributeMaxDynamicSharedMemorySize,
                                           (int)X10_DEEP_STAGE_BYTES));
    checkCudaErrors_V(cudaFuncSetAttribute(Round1Deep<X10_DEEP_BUCKETS, X10_LOG_CAP, EDGES_B/2>,
                                           cudaFuncAttributeMaxDynamicSharedMemorySize,
                                           (int)X10_DEEP_PLANE_BYTES));
    // RP-034: R2 producer stage and the R3 deep-log consumer planes.
    checkCudaErrors_V(cudaFuncSetAttribute(Round2DeepProducer<EDGES_B/2>,
                                           cudaFuncAttributeMaxDynamicSharedMemorySize,
                                           (int)X10_DEEP_STAGE_BYTES));
    checkCudaErrors_V(cudaFuncSetAttribute(Round1Deep<X10_DEEP_BUCKETS, X10_R2_LOG_CAP, EDGES_B/4>,
                                           cudaFuncAttributeMaxDynamicSharedMemorySize,
                                           (int)X10_DEEP_PLANE_BYTES));
    // RP-038 packed R0 log: the 2,048 x 8 x 4 B stage and the same eight
    // Round-1 planes.
#if X10_MEM8
    checkCudaErrors_V(cudaFuncSetAttribute(Round0PackedCap<X10_EDGES_S, X10_R0_OV_CAP_12G>,
                                           cudaFuncAttributeMaxDynamicSharedMemorySize,
                                           (int)X10_R0_STAGE_BYTES));
    checkCudaErrors_V(cudaFuncSetAttribute(Round1DeepPacked<X10_DEEP_BUCKETS, X10_R0_OV_CAP_12G, EDGES_B/2>,
                                           cudaFuncAttributeMaxDynamicSharedMemorySize,
                                           (int)X10_DEEP_PLANE_BYTES));
    checkCudaErrors_V(cudaFuncSetAttribute(Round0PackedCap<X10_EDGES_S, X10_R0_OV_CAP_8G>,
                                           cudaFuncAttributeMaxDynamicSharedMemorySize,
                                           (int)X10_R0_STAGE_BYTES));
    checkCudaErrors_V(cudaFuncSetAttribute(Round1DeepPacked<X10_DEEP_BUCKETS, X10_R0_OV_CAP_8G, EDGES_B/2>,
                                           cudaFuncAttributeMaxDynamicSharedMemorySize,
                                           (int)X10_DEEP_PLANE_BYTES));
#else
    checkCudaErrors_V(cudaFuncSetAttribute(Round0Packed<X10_EDGES_S>,
                                           cudaFuncAttributeMaxDynamicSharedMemorySize,
                                           (int)X10_R0_STAGE_BYTES));
    checkCudaErrors_V(cudaFuncSetAttribute(Round1DeepPacked<X10_DEEP_BUCKETS, X10_R0_OV_CAP, EDGES_B/2>,
                                           cudaFuncAttributeMaxDynamicSharedMemorySize,
                                           (int)X10_DEEP_PLANE_BYTES));
#endif
#endif
#if ROUND0_DST_HASH_DYNAMIC_BITS
    checkCudaErrors_V(cudaFuncSetAttribute(Round0DstHashDynamic<EDGES_A, EDGES_B/NB>,
                                           cudaFuncAttributeMaxDynamicSharedMemorySize,
                                           ROUND0_DST_HASH_DYNAMIC_WORDS * sizeof(u32)));
#endif
#if LATE_ROUND_SELF_ZERO_IDX
    assert(tp.trim.blocks == NX2); // one trim block per bucket, so every count gets zeroed
#endif
#if LATE_ROUND_BPB > 1
    assert(tp.trim.blocks % LATE_ROUND_BPB == 0);
    checkCudaErrors_V(cudaFuncSetAttribute(RoundMulti<EDGES_B/4, EDGES_B/4, 0, !SKIP_LATE_NULL_CHECKS, LATE_ROUND_BPB, LATE_ROUND_SELF_ZERO_IDX>,
                                           cudaFuncAttributeMaxDynamicSharedMemorySize,
                                           LATE_ROUND_MULTI_SMEM));
    checkCudaErrors_V(cudaFuncSetAttribute(RoundMulti<EDGES_B/4, EDGES_B/4, 1, !SKIP_LATE_NULL_CHECKS, LATE_ROUND_BPB, LATE_ROUND_SELF_ZERO_IDX>,
                                           cudaFuncAttributeMaxDynamicSharedMemorySize,
                                           LATE_ROUND_MULTI_SMEM));
#endif
#if ROUND_STAGE_CACHE && !TARI_GPU_HIP
    // Staging a source bucket costs dynamic shared memory, above the 48 KB default that
    // every kernel has to opt in to. Ask the device what each block may use and what an
    // SM has in total, and opt in only the kernels that fit without taking resident
    // blocks away from a round; whatever does not fit stages nothing and keeps reading
    // its bucket twice. The HIP build stages nothing and keeps the two-read path.
    int gpuDevice = 0;
    int sharedOptin = 0, sharedPerSM = 0;
    cudaError_t stageErr = cudaGetDevice(&gpuDevice);
    if (stageErr == cudaSuccess)
      stageErr = cudaDeviceGetAttribute(&sharedOptin, cudaDevAttrMaxSharedMemoryPerBlockOptin, gpuDevice);
    if (stageErr == cudaSuccess)
      stageErr = cudaDeviceGetAttribute(&sharedPerSM, cudaDevAttrMaxSharedMemoryPerMultiprocessor, gpuDevice);
    if (stageErr != cudaSuccess) {
      cudaGetLastError(); // the queries above are informational, clear any error they left
      stageErr = cudaSuccess;
      print_log("Shared memory query failed, trim rounds re-read their source buckets\n");
    } else {
      const size_t counterBytes = ROUND_COUNTER_WORDS * sizeof(u32);
      const size_t reservedBytes = 1024; // the driver keeps this per block next to the two allocations
      const size_t stage0 = RoundStageSmem(ROUND0_STAGE_EDGES, EDGES_A);
      const size_t stage2 = RoundStageSmem(ROUND23_STAGE_EDGES, EDGES_B/2);
      const size_t stageLate = RoundStageSmem(ROUND_LATE_STAGE_EDGES, EDGES_B/4);
      if ((size_t)sharedOptin < stage0 + counterBytes + reservedBytes ||
          (size_t)sharedOptin < stage2 + counterBytes + reservedBytes ||
          (size_t)sharedOptin < stageLate + counterBytes + reservedBytes ||
          (size_t)sharedPerSM < (size_t)ROUND_LATE_BLOCKS_PER_SM * (stageLate + counterBytes + reservedBytes)) {
        print_log("%d KB of shared memory per block, trim rounds re-read their source buckets\n", sharedOptin / 1024);
      } else {
        stageErr = cudaFuncSetAttribute(Round<1, EDGES_A, EDGES_B/NB, 0, 1, 0, ROUND0_STAGE_CAP>,
                                        cudaFuncAttributeMaxDynamicSharedMemorySize, (int)stage0);
        if (stageErr == cudaSuccess)
          stageErr = cudaFuncSetAttribute(Round<1, EDGES_B/2, EDGES_A/4, 0, !SKIP_LATE_NULL_CHECKS, LATE_ROUND_SELF_ZERO_IDX, ROUND23_STAGE_CAP>,
                                          cudaFuncAttributeMaxDynamicSharedMemorySize,
                                          (int)RoundStageSmem(ROUND23_STAGE_EDGES, EDGES_B/2));
        if (stageErr == cudaSuccess)
          stageErr = cudaFuncSetAttribute(Round<1, EDGES_A/4, EDGES_B/4, 1, !SKIP_LATE_NULL_CHECKS, LATE_ROUND_SELF_ZERO_IDX, ROUND23_STAGE_CAP>,
                                          cudaFuncAttributeMaxDynamicSharedMemorySize,
                                          (int)RoundStageSmem(ROUND23_STAGE_EDGES, EDGES_A/4));
#if LATE_ROUND_BPB == 1
        if (stageErr == cudaSuccess)
          stageErr = cudaFuncSetAttribute(Round<1, EDGES_B/4, EDGES_B/4, 0, !SKIP_LATE_NULL_CHECKS, LATE_ROUND_SELF_ZERO_IDX, ROUND_LATE_STAGE_CAP>,
                                          cudaFuncAttributeMaxDynamicSharedMemorySize, (int)stageLate);
        if (stageErr == cudaSuccess)
          stageErr = cudaFuncSetAttribute(Round<1, EDGES_B/4, EDGES_B/4, 1, !SKIP_LATE_NULL_CHECKS, LATE_ROUND_SELF_ZERO_IDX, ROUND_LATE_STAGE_CAP>,
                                          cudaFuncAttributeMaxDynamicSharedMemorySize, (int)stageLate);
#endif
        if (stageErr != cudaSuccess) {
          cudaGetLastError(); // fall back to the two-read path instead of failing the run
          stageErr = cudaSuccess;
          print_log("Kernel shared memory limit not accepted, trim rounds re-read their source buckets\n");
        } else {
          stage0Edges = RoundStageEdges(ROUND0_STAGE_EDGES, EDGES_A);
          stage2Edges = RoundStageEdges(ROUND23_STAGE_EDGES, EDGES_B/2);
          stage3Edges = RoundStageEdges(ROUND23_STAGE_EDGES, EDGES_A/4);
          stageLateEdges = RoundStageEdges(ROUND_LATE_STAGE_EDGES, EDGES_B/4);
        }
      }
    }
#endif
    checkCudaErrors_V(cudaMemcpy(dt, this, sizeof(edgetrimmer), cudaMemcpyHostToDevice));
    initsuccess = true;
  }
  u64 globalbytes() const {
#if X10_MEM8
    return bufferSize + (1+NB) * indexesSize + sizeof(edgetrimmer)
#if X10_LOG_REFINE
         + X10_LOG_REGIONS * sizeof(u32)
#endif
#if X10_K_HANDOFF
         + sizeof(uint2) * (u64)MAXEDGES
#endif
#if X10_ALIAS_TRIM
         + sizeof(x10a::Ctl)
#endif
         ;
#else
    return (sizeA+sizeB/NB) + (1+NB) * indexesSize + sizeof(edgetrimmer)
#if X10_LOG_REFINE
         + (u64)X10_LOG_REGIONS * (X10_LOG_CAP > X10_R2_LOG_CAP ? X10_LOG_CAP : X10_R2_LOG_CAP) * sizeof(uint2) + X10_LOG_REGIONS * sizeof(u32)
#endif
#if X10_K_HANDOFF
         + sizeof(uint2) * (u64)MAXEDGES
#endif
#if X10_ALIAS_TRIM
         + sizeof(x10a::Ctl)
#endif
         ;
#endif
  }
  ~edgetrimmer() {
#if TRIM_CUDA_GRAPH
    if (graphExec)
      checkCudaErrors_V(cudaGraphExecDestroy(graphExec));
    if (stream)
      checkCudaErrors_V(cudaStreamDestroy(stream));
    if (hostCount)
      checkCudaErrors_V(cudaFreeHost(hostCount));
#endif
    if (copyDone[0])
      checkCudaErrors_V(cudaEventDestroy(copyDone[0]));
    if (copyDone[1])
      checkCudaErrors_V(cudaEventDestroy(copyDone[1]));
    if (copyDone[2])
      checkCudaErrors_V(cudaEventDestroy(copyDone[2]));
    if (copyDone[3])
      checkCudaErrors_V(cudaEventDestroy(copyDone[3]));
    if (copyStream)
      checkCudaErrors_V(cudaStreamDestroy(copyStream));
    for (int s = 0; s < 4; s++)
      if (stageDone[s])
        checkCudaErrors_V(cudaEventDestroy(stageDone[s]));
    if (cutDev)
      checkCudaErrors_V(cudaFree(cutDev));
#if X10_K_HANDOFF
    for (int s = 0; s < 4; s++) {
      if (kTrimBegin[s]) checkCudaErrors_V(cudaEventDestroy(kTrimBegin[s]));
      if (kTrimEnd[s]) checkCudaErrors_V(cudaEventDestroy(kTrimEnd[s]));
      if (kD2DEnd[s]) checkCudaErrors_V(cudaEventDestroy(kD2DEnd[s]));
      if (kD2HBegin[s]) checkCudaErrors_V(cudaEventDestroy(kD2HBegin[s]));
      if (kD2HEnd[s]) checkCudaErrors_V(cudaEventDestroy(kD2HEnd[s]));
    }
    if (kRef)
      checkCudaErrors_V(cudaEventDestroy(kRef));
#endif
#if X10_ALIAS_TRIM
    alias.destroy();
#endif
    if (bufferA)
      checkCudaErrors_V(cudaFree(bufferA));
#if X10_LOG_REFINE
#if X10_MEM8
    if (logBuffer && !log_in_buffer)
      checkCudaErrors_V(cudaFree(logBuffer));
#else
    if (logBuffer)
      checkCudaErrors_V(cudaFree(logBuffer));
#endif
    if (logIdx)
      checkCudaErrors_V(cudaFree(logIdx));
#endif
    for (int i = 0; i < 1+NB; i++) {
      if (indexesE[i])
        checkCudaErrors_V(cudaFree(indexesE[i]));
    }
    if (dt)
      checkCudaErrors_V(cudaFree(dt));
  }
  // cudaMemset on this trimmer's stream. Without TRIM_CUDA_GRAPH that stream
  // is the calling thread's default stream and this is the plain call.
  cudaError_t memset_zero(void *dst, size_t bytes) {
#if TRIM_CUDA_GRAPH
    return cudaMemsetAsync(dst, 0, bytes, stream);
#else
    return cudaMemset(dst, 0, bytes);
#endif
  }
  // Device-to-host copy, ordered after the work queued on this trimmer's
  // stream and finished when it returns, like cudaMemcpy.
  cudaError_t copy_to_host(void *dst, const void *src, size_t bytes) {
#if TRIM_CUDA_GRAPH
    cudaError_t rc = cudaMemcpyAsync(dst, src, bytes, cudaMemcpyDeviceToHost, stream);
    return rc == cudaSuccess ? cudaStreamSynchronize(stream) : rc;
#else
    return cudaMemcpy(dst, src, bytes, cudaMemcpyDeviceToHost);
#endif
  }

  // Starts the tail transfer after the trim kernels (the blocking count copy in
  // trim() has already ordered them) and records its completion in
  // copyDone[slot], which the search worker waits on. The mode decides what the
  // next trim waits on before it may overwrite bufferB (see X10_TAIL_COPY).
  // K' records its timeline events around the same operations.
  cudaError_t tail_copy_async(void *dst, const void *src, size_t bytes, unsigned slot) {
    cudaError_t rc = cudaSuccess;
#if X10_K_HANDOFF
    rc = cudaEventRecord(kTrimEnd[slot], stream);
#endif
    const void *from = src;
    if (tail_copy_mode == X10_TAIL_STAGE) {
      if (rc == cudaSuccess && cutFree)
        rc = cudaStreamWaitEvent(stream, cutFree, 0);
      if (rc == cudaSuccess)
        rc = cudaMemcpyAsync(cutDev, src, bytes, cudaMemcpyDeviceToDevice, stream);
      from = cutDev;
    }
#if X10_K_HANDOFF
    if (rc == cudaSuccess)
      rc = cudaEventRecord(kD2DEnd[slot], stream);
#endif
    if (rc == cudaSuccess)
      rc = cudaEventRecord(stageDone[slot], stream);
    if (rc == cudaSuccess)
      rc = cudaStreamWaitEvent(copyStream, stageDone[slot], 0);
#if X10_K_HANDOFF
    if (rc == cudaSuccess)
      rc = cudaEventRecord(kD2HBegin[slot], copyStream);
#endif
    if (rc == cudaSuccess)
      rc = cudaMemcpyAsync(dst, from, bytes, cudaMemcpyDeviceToHost, copyStream);
#if X10_K_HANDOFF
    if (rc == cudaSuccess)
      rc = cudaEventRecord(kD2HEnd[slot], copyStream);
#endif
    if (rc == cudaSuccess)
      rc = cudaEventRecord(copyDone[slot], copyStream);
    if (rc == cudaSuccess) {
      if (tail_copy_mode == X10_TAIL_STAGE)
        cutFree = copyDone[slot];
      else if (tail_copy_mode == X10_TAIL_DIRECT)
        pending_copy = copyDone[slot];
      else
        pending_seed = copyDone[slot];
    }
    return rc;
  }

  cudaEvent_t copy_event(unsigned slot) const { return copyDone[slot]; }
#if X10_K_HANDOFF
  struct KHandoffEvents {
    cudaEvent_t ref, trim_begin, trim_end, d2d_end, d2h_begin, d2h_end;
  };
  KHandoffEvents k_events(unsigned slot) const {
    return {kRef, kTrimBegin[slot], kTrimEnd[slot], kD2DEnd[slot], kD2HBegin[slot], kD2HEnd[slot]};
  }
#endif

  bool wait_pending_copy() {
    if (!pending_copy)
      return true;
    trim_error = cudaStreamWaitEvent(stream, pending_copy, 0);
    pending_copy = nullptr;
    return trim_error == cudaSuccess;
  }
  // Final surviving-edge count. In graph mode this is a captured copy into
  // pinned hostCount, read after the graph has run.
  void copy_count(const u32 *src) {
#if TRIM_CUDA_GRAPH
    cudaMemcpyAsync(hostCount, src, sizeof(u32), cudaMemcpyDeviceToHost, stream);
#else
    trim_error = cudaMemcpy(&nedges, src, sizeof(u32), cudaMemcpyDeviceToHost);
#endif
  }
  bool x10_zero_indexes(u32 *indexes) {
    if (trim_error == cudaSuccess)
      trim_error = cudaPeekAtLastError();
    if (trim_error == cudaSuccess)
      trim_error = memset_zero(indexes, indexesSize);
    return trim_error == cudaSuccess;
  }

  bool x10_check_capacity() {
    trim_error = cudaPeekAtLastError();
    if (trim_error != cudaSuccess)
      return false;
    // The trimmer can own a nonblocking stream. Check its execution status
    // before reading either fault symbol; a failed copy is a CUDA error, not a
    // capacity fallback. Keep the two flags distinct until both reads succeed.
    trim_error = cudaStreamSynchronize(stream);
    if (trim_error != cudaSuccess) return false;
    unsigned trim_fault = 0, seed_fault = 0;
    trim_error = cudaMemcpyFromSymbol(&trim_fault, x10_trim_fault, sizeof(trim_fault));
    if (trim_error != cudaSuccess) return false;
    trim_error = rp044_seeda_read_fault_checked(&seed_fault);
    if (trim_error != cudaSuccess) return false;
    x10_capacity_fault |= trim_fault | seed_fault;
    return x10_capacity_fault == 0;
  }

  void x10_bucket_snapshot(const char *stage, const u32 *counts, u32 cap, u32 n = NX2) {
    if (!x10_profile_buckets || trim_error != cudaSuccess)
      return;
    std::vector<u32> buckets(n);
    trim_error = copy_to_host(buckets.data(), counts, n * sizeof(u32));
    if (trim_error != cudaSuccess)
      return;
    std::sort(buckets.begin(), buckets.end());
    unsigned over = 0;
    u64 excess = 0, total = 0;
    for (u32 demand : buckets) {
      total += demand;
      if (demand > cap) {
        ++over;
        excess += demand - cap;
      }
    }
    printf("bucket %u %s %u %u %u %u %u %u %u %llu %llu\n", x10_nonce, stage, cap,
           buckets[0], buckets[n / 2], buckets[(u64)n * 95 / 100], buckets[(u64)n * 99 / 100],
           buckets[n - 1], over, (unsigned long long)excess, (unsigned long long)total);
  }

  // Diagnostic only: needs both the bucket profiling flag and ROUND_STAGE_DIAGNOSTICS,
  // because the in-kernel tallies are compiled out otherwise. Reports how many Round
  // source edges the filter pass took from shared memory and how many it still read
  // from global memory. Cumulative over the rounds trimmed so far in this graph.
  void x10_stage_snapshot(const char *stage) {
    if (!x10_profile_buckets || trim_error != cudaSuccess)
      return;
    u64 staged = 0, reread = 0;
    trim_error = cudaMemcpyFromSymbol(&staged, g_roundStageEdges, sizeof(staged));
    if (trim_error == cudaSuccess)
      trim_error = cudaMemcpyFromSymbol(&reread, g_roundStageReread, sizeof(reread));
    if (trim_error != cudaSuccess)
      return;
    printf("bucket %u %s staged %llu reread %llu\n", x10_nonce, stage,
           (unsigned long long)staged, (unsigned long long)reread);
  }
  void x10_zero_stage_counters() {
    const u64 zero = 0;
    cudaError_t status = cudaMemcpyToSymbol(g_roundStageEdges, &zero, sizeof(zero));
    if (status == cudaSuccess)
      status = cudaMemcpyToSymbol(g_roundStageReread, &zero, sizeof(zero));
    if (status != cudaSuccess && trim_error == cudaSuccess)
      trim_error = status;
  }

  u32 trim() {
    nedges = 0;
    trim_error = cudaSuccess;
    x10_capacity_fault = 0;
    if (pending_seed) {
      trim_error = cudaStreamWaitEvent(stream, pending_seed, 0);
      pending_seed = nullptr;
      if (trim_error != cudaSuccess)
        return 0;
    }
#if X10_K_HANDOFF
    cudaEventRecord(kTrimBegin[k_slot], stream);
#endif
    if (x10_profile_buckets)
      x10_zero_stage_counters();
    u32 qA = 0;
    u32 qE = 0;
#if TRIM_STAGE_TIMING
    cudaEvent_t timingStart, timingStop;
    checkCudaErrors(cudaEventCreate(&timingStart));
    checkCudaErrors(cudaEventCreate(&timingStop));
    float timingSeedA = 0.0f, timingSeedB = 0.0f;
#if TRIM_CUDA_GRAPH
    float timingGraph = 0.0f;
#else
    float timingRound0 = 0.0f;
    float timingRound1 = 0.0f, timingRound2 = 0.0f, timingRound3 = 0.0f;
    float timingLate = 0.0f, timingTail = 0.0f;
#endif
#define TARI_TIMING_BEGIN() cudaEventRecord(timingStart, stream)
#define TARI_TIMING_END(dst) do { \
      cudaEventRecord(timingStop, stream); \
      cudaEventSynchronize(timingStop); \
      cudaEventElapsedTime(&(dst), timingStart, timingStop); \
    } while (0)
#else
#define TARI_TIMING_BEGIN() do {} while (0)
#define TARI_TIMING_END(dst) do {} while (0)
#endif
#if TRIM_CUDA_GRAPH
    // Rounds 0 to the final count copy run as one graph and are timed as one
    // stage; host event syncs cannot be captured.
#define TARI_ROUND_TIMING_BEGIN() do {} while (0)
#define TARI_ROUND_TIMING_END(dst) do {} while (0)
#else
#define TARI_ROUND_TIMING_BEGIN() TARI_TIMING_BEGIN()
#define TARI_ROUND_TIMING_END(dst) TARI_TIMING_END(dst)
#endif
#if SQUASH_OUTPUT
    TARI_TIMING_BEGIN();
    if (!x10_zero_indexes(indexesE[1])) return false;
    trim_error = rp044_launch_seeda_checked(sipkeys, (ulonglong4*)bufferAB, indexesE[1],
                                               tp.genA.blocks, tp.genA.tpb, stream);
    if (trim_error != cudaSuccess) return false;
    TARI_TIMING_END(timingSeedA);
    x10_bucket_snapshot("SeedA", indexesE[1], EDGES_A);
    if (trim_error != cudaSuccess || !x10_check_capacity() || abort) return false;

    TARI_TIMING_BEGIN();
    if (!x10_zero_indexes(indexesE[0])) return false;
    qA = sizeA/NA;
    qE = NX2 / NA;
    const u32 qD = (u32)(sizeDstA / NA);
    const u32 qEd = X10_NXSUB / NA;
    for (u32 i = 0; i < NA; i++) {
      SeedB<EDGES_A, X10_EDGES_S><<<tp.genB.blocks/NA, tp.genB.tpb, 0, stream>>>((uint2*)(bufferAB+(u64)i*qA), (ulonglong4*)(bufferA+(u64)i*qD), indexesE[1]+(u64)i*qE, indexesE[0]+(u64)i*qEd);
      if (abort) return false;
    }
    TARI_TIMING_END(timingSeedB);
    x10_bucket_snapshot("SeedB", indexesE[0], X10_EDGES_S, X10_NXSUB);
    if (trim_error != cudaSuccess || !x10_check_capacity() || abort) return false;
#else
    cudaEvent_t start, stop;
    checkCudaErrors(cudaEventCreate(&start)); checkCudaErrors(cudaEventCreate(&stop));

    cudaDeviceSynchronize();
    float durationA, durationB;
    cudaEventRecord(start, NULL);

    cudaMemset(indexesE[1], 0, indexesSize);

    trim_error = rp044_launch_seeda_checked(sipkeys, (ulonglong4*)bufferAB, indexesE[1],
                                               tp.genA.blocks, tp.genA.tpb, 0);
    if (trim_error != cudaSuccess) return false;

    checkCudaErrors(cudaDeviceSynchronize()); cudaEventRecord(stop, NULL);
    cudaEventSynchronize(stop); cudaEventElapsedTime(&durationA, start, stop);
    if (!x10_check_capacity() || abort) return false;
    cudaEventRecord(start, NULL);

    cudaMemset(indexesE[0], 0, indexesSize);

    qA = sizeA/NA;
    qE = NX2 / NA;
    const u32 qD = (u32)(sizeDstA / NA);
    const u32 qEd = X10_NXSUB / NA;
    for (u32 i = 0; i < NA; i++) {
      SeedB<EDGES_A, X10_EDGES_S><<<tp.genB.blocks/NA, tp.genB.tpb>>>((uint2*)(bufferAB+(u64)i*qA), (ulonglong4*)(bufferA+(u64)i*qD), indexesE[1]+(u64)i*qE, indexesE[0]+(u64)i*qEd);
      if (abort) return false;
    }

    checkCudaErrors(cudaDeviceSynchronize()); cudaEventRecord(stop, NULL);
    cudaEventSynchronize(stop); cudaEventElapsedTime(&durationB, start, stop);
    checkCudaErrors(cudaEventDestroy(start)); checkCudaErrors(cudaEventDestroy(stop));
    print_log("Seeding completed in %.0f + %.0f ms\n", durationA, durationB);
    if (abort) return false;
#endif

    // Round 0 through the final count copy. Every parameter here is fixed per
    // context, so with TRIM_CUDA_GRAPH this is captured once into a graph.
    // Returns false if aborted.
    auto rounds = [&]() -> bool {
    if (!wait_pending_copy())
      return false;
    TARI_ROUND_TIMING_BEGIN();
    for (u32 i = 0; i < NB; i++)
      if (!x10_zero_indexes(indexesE[1+i])) return false;
#if X10_LOG_REFINE
    if (trim_error == cudaSuccess)
      trim_error = memset_zero(logIdx, X10_LOG_REGIONS * sizeof(u32));
    if (trim_error != cudaSuccess) return false;
#endif

    qA = sizeA/NB;
    const size_t qB = sizeB/NB;
    qE = NX2 / NB;
#if X10_LOG_REFINE
    u32 * const r0Rows = reinterpret_cast<u32 *>(logBuffer);
    uint2 * const r0Ov = reinterpret_cast<uint2 *>(
        reinterpret_cast<u8 *>(logBuffer) + X10_R0_ROW_BYTES);
#if X10_MEM8
    if (x10_mem8_layout()) {
      Round0PackedCap<X10_EDGES_S, X10_R0_OV_CAP_8G><<<X10_NXSUB, ROUND0_TPB ? ROUND0_TPB : tp.trim.tpb,
          X10_R0_STAGE_BYTES, stream>>>(
          (const uint2*)bufferA, indexesE[0], r0Rows, logIdx, r0Ov);
    } else {
      Round0PackedCap<X10_EDGES_S, X10_R0_OV_CAP_12G><<<X10_NXSUB, ROUND0_TPB ? ROUND0_TPB : tp.trim.tpb,
          X10_R0_STAGE_BYTES, stream>>>(
          (const uint2*)bufferA, indexesE[0], r0Rows, logIdx, r0Ov);
    }
#else
    Round0Packed<X10_EDGES_S><<<X10_NXSUB, ROUND0_TPB ? ROUND0_TPB : tp.trim.tpb,
        X10_R0_STAGE_BYTES, stream>>>(
        (const uint2*)bufferA, indexesE[0], r0Rows, logIdx, r0Ov);
#endif
    if (abort) return false;
    TARI_ROUND_TIMING_END(timingRound0);
    x10_bucket_snapshot("R0", indexesE[0], X10_EDGES_S, X10_NXSUB);
#else
    for (u32 i = NB; i--; ) {
#if ROUND0_DST_HASH_DYNAMIC_BITS
      Round0DstHashDynamic<EDGES_A, EDGES_B/NB><<<tp.trim.blocks/NB, ROUND0_TPB ? ROUND0_TPB : tp.trim.tpb, ROUND0_DST_HASH_DYNAMIC_WORDS * sizeof(u32), stream>>>((uint2*)(bufferA+i*qA), (uint2*)(bufferB+i*qB), indexesE[0]+i*qE, indexesE[1+i]);
#else
      Round<1, EDGES_A, EDGES_B/NB, 0, 1, 0, ROUND0_STAGE_CAP><<<tp.trim.blocks/NB, ROUND0_TPB ? ROUND0_TPB : tp.trim.tpb, stage0Edges * sizeof(uint2), stream>>>((uint2*)(bufferA+i*qA), (uint2*)(bufferB+i*qB), indexesE[0]+i*qE, indexesE[1+i], stage0Edges); // to .632
#endif
      if (abort) return false;
    }
    TARI_ROUND_TIMING_END(timingRound0);
    x10_bucket_snapshot("R0a", indexesE[1], EDGES_B / NB);
    x10_bucket_snapshot("R0b", indexesE[2], EDGES_B / NB);
#endif

    TARI_ROUND_TIMING_BEGIN();
    if (!x10_zero_indexes(indexesE[0])) return false;

#if X10_LOG_REFINE
#if X10_MEM8
    if (x10_mem8_layout()) {
      Round1DeepPacked<X10_DEEP_BUCKETS, X10_R0_OV_CAP_8G, EDGES_B/2><<<X10_LOG_REGIONS,
          ROUND1_TPB ? ROUND1_TPB : tp.trim.tpb, X10_DEEP_PLANE_BYTES, stream>>>(
          r0Rows, r0Ov, logIdx, (uint2 *)bufferA, indexesE[0]);
    } else {
      Round1DeepPacked<X10_DEEP_BUCKETS, X10_R0_OV_CAP_12G, EDGES_B/2><<<X10_LOG_REGIONS,
          ROUND1_TPB ? ROUND1_TPB : tp.trim.tpb, X10_DEEP_PLANE_BYTES, stream>>>(
          r0Rows, r0Ov, logIdx, (uint2 *)bufferA, indexesE[0]);
    }
#else
    Round1DeepPacked<X10_DEEP_BUCKETS, X10_R0_OV_CAP, EDGES_B/2><<<X10_LOG_REGIONS,
        ROUND1_TPB ? ROUND1_TPB : tp.trim.tpb, X10_DEEP_PLANE_BYTES, stream>>>(
        r0Rows, r0Ov, logIdx, (uint2 *)bufferA, indexesE[0]);
#endif
#else
    Round<NB, EDGES_B/NB, EDGES_B/2, 1, !SKIP_LATE_NULL_CHECKS, 0, 0><<<tp.trim.blocks, ROUND1_TPB ? ROUND1_TPB : tp.trim.tpb, 0, stream>>>((const uint2 *)bufferB, (uint2 *)bufferA, indexesE[1], indexesE[0], 0); // to .296
#endif
    if (abort) return false;
    TARI_ROUND_TIMING_END(timingRound1);
    x10_bucket_snapshot("R1", indexesE[0], EDGES_B / 2);

    TARI_ROUND_TIMING_BEGIN();
    // RP-034 R2->R3 deep-log fusion.  Round 2 consumes the R1 output (u>>15
    // buckets) and writes a v>>18 deep log; Round 3 consumes that log
    // directly with the eight-bucket degree planes (the Round1Deep kernel).
    trim_error = memset_zero(logIdx, X10_LOG_REGIONS * sizeof(u32));
    if (trim_error != cudaSuccess) return false;
#if X10_MEM8
    // 8 GB: R2/R3 use the dead R0 input at 1,408, not the R0 log at 4,480.
    uint2 * const r23Log = x10_mem8_layout() ? deepLog : logBuffer;
#else
    uint2 * const r23Log = logBuffer;
#endif
    Round2DeepProducer<EDGES_B/2><<<NX2, ROUND0_TPB ? ROUND0_TPB : tp.trim.tpb,
        X10_DEEP_STAGE_BYTES, stream>>>(
        (const uint2 *)bufferA, indexesE[0], r23Log, logIdx);
    if (abort) return false;
    TARI_ROUND_TIMING_END(timingRound2);
    x10_bucket_snapshot("R2", logIdx, X10_R2_LOG_CAP, X10_LOG_REGIONS);
    x10_stage_snapshot("R0-2");

    TARI_ROUND_TIMING_BEGIN();
    if (!x10_zero_indexes(indexesE[0])) return false;

    Round1Deep<X10_DEEP_BUCKETS, X10_R2_LOG_CAP, EDGES_B/4><<<X10_LOG_REGIONS,
        ROUND1_TPB ? ROUND1_TPB : tp.trim.tpb, X10_DEEP_PLANE_BYTES, stream>>>(
        r23Log, logIdx, (uint2 *)bufferA, indexesE[0]);
    if (abort) return false;
    TARI_ROUND_TIMING_END(timingRound3);
    x10_bucket_snapshot("R3", indexesE[0], EDGES_B / 4);
    x10_stage_snapshot("R0-3");

#if !SQUASH_OUTPUT
    cudaDeviceSynchronize();
#endif

    TARI_ROUND_TIMING_BEGIN();
    // With LATE_ROUND_SELF_ZERO_IDX every round from Round 2 on zeroes the
    // index buffer it read, which is the destination of the next kernel:
    // Round 3 leaves indexesE[1] clear, each first late round indexesE[0] and
    // each second late round indexesE[1] again.
#if X10_ALIAS_TRIM
    for (int round = 4; round < (int)x10a::kFirstRound; round += 2) {
#else
    for (int round = 4; round < tp.ntrims; round += 2) {
#endif
#if !LATE_ROUND_SELF_ZERO_IDX
      if (!x10_zero_indexes(indexesE[1])) return false;
#endif
#if LATE_ROUND_BPB > 1
      RoundMulti<EDGES_B/4, EDGES_B/4, 0, !SKIP_LATE_NULL_CHECKS, LATE_ROUND_BPB, LATE_ROUND_SELF_ZERO_IDX><<<tp.trim.blocks / LATE_ROUND_BPB, ROUND_LATE_TPB ? ROUND_LATE_TPB : tp.trim.tpb, LATE_ROUND_MULTI_SMEM, stream>>>((const uint2 *)bufferA, (uint2 *)bufferB, indexesE[0], indexesE[1]);
#elif ROUND_LATE_SPARSE_FROM < 50
      if (round >= ROUND_LATE_SPARSE_FROM) {
        RoundSparse<EDGES_B/4, EDGES_B/4, 0, ROUND_LATE_SPARSE_WIN><<<tp.trim.blocks, ROUND_LATE_SPARSE_TPB, 0, stream>>>((const uint2 *)bufferA, (uint2 *)bufferB, indexesE[0], indexesE[1]);
      } else {
        Round<1, EDGES_B/4, EDGES_B/4, 0, !SKIP_LATE_NULL_CHECKS, LATE_ROUND_SELF_ZERO_IDX, ROUND_LATE_STAGE_CAP><<<tp.trim.blocks, ROUND_LATE_TPB ? ROUND_LATE_TPB : tp.trim.tpb, stageLateEdges * sizeof(uint2), stream>>>((const uint2 *)bufferA, (uint2 *)bufferB, indexesE[0], indexesE[1], stageLateEdges);
      }
#else
      Round<1, EDGES_B/4, EDGES_B/4, 0, !SKIP_LATE_NULL_CHECKS, LATE_ROUND_SELF_ZERO_IDX, ROUND_LATE_STAGE_CAP><<<tp.trim.blocks, ROUND_LATE_TPB ? ROUND_LATE_TPB : tp.trim.tpb, stageLateEdges * sizeof(uint2), stream>>>((const uint2 *)bufferA, (uint2 *)bufferB, indexesE[0], indexesE[1], stageLateEdges);
#endif
      if (abort) return false;
#if X10_ALIAS_TRIM
      if (round + 1 >= (int)x10a::kFirstRound)
        break; // R6 (bufferB, counts indexesE[1]) is the last exact round
#endif
#if FUSE_FINAL_TAIL_CURRENT
      if (round + 2 >= tp.ntrims) {
#if !LATE_ROUND_SELF_ZERO_IDX
        if (!x10_zero_indexes(indexesE[0])) return false;
#endif
        FusedFinalTail<EDGES_B/4><<<tp.trim.blocks, ROUND_LATE_TPB ? ROUND_LATE_TPB : tp.trim.tpb, 0, stream>>>((const uint2 *)bufferB, (uint2 *)bufferA, indexesE[1], indexesE[0]);
        if (abort) return false;
        break;
      }
#endif
#if !LATE_ROUND_SELF_ZERO_IDX
      if (!x10_zero_indexes(indexesE[0])) return false;
#endif
#if LATE_ROUND_BPB > 1
      RoundMulti<EDGES_B/4, EDGES_B/4, 1, !SKIP_LATE_NULL_CHECKS, LATE_ROUND_BPB, LATE_ROUND_SELF_ZERO_IDX><<<tp.trim.blocks / LATE_ROUND_BPB, ROUND_LATE_TPB ? ROUND_LATE_TPB : tp.trim.tpb, LATE_ROUND_MULTI_SMEM, stream>>>((const uint2 *)bufferB, (uint2 *)bufferA, indexesE[1], indexesE[0]);
#elif ROUND_LATE_SPARSE_FROM < 50
      if (round >= ROUND_LATE_SPARSE_FROM) {
        RoundSparse<EDGES_B/4, EDGES_B/4, 1, ROUND_LATE_SPARSE_WIN><<<tp.trim.blocks, ROUND_LATE_SPARSE_TPB, 0, stream>>>((const uint2 *)bufferB, (uint2 *)bufferA, indexesE[1], indexesE[0]);
      } else {
        Round<1, EDGES_B/4, EDGES_B/4, 1, !SKIP_LATE_NULL_CHECKS, LATE_ROUND_SELF_ZERO_IDX, ROUND_LATE_STAGE_CAP><<<tp.trim.blocks, ROUND_LATE_TPB ? ROUND_LATE_TPB : tp.trim.tpb, stageLateEdges * sizeof(uint2), stream>>>((const uint2 *)bufferB, (uint2 *)bufferA, indexesE[1], indexesE[0], stageLateEdges);
      }
#else
      Round<1, EDGES_B/4, EDGES_B/4, 1, !SKIP_LATE_NULL_CHECKS, LATE_ROUND_SELF_ZERO_IDX, ROUND_LATE_STAGE_CAP><<<tp.trim.blocks, ROUND_LATE_TPB ? ROUND_LATE_TPB : tp.trim.tpb, stageLateEdges * sizeof(uint2), stream>>>((const uint2 *)bufferB, (uint2 *)bufferA, indexesE[1], indexesE[0], stageLateEdges);
#endif
      if (abort) return false;
    }
#if X10_ALIAS_TRIM
    // R7 to the stop and the compaction, then one status read: the blocking
    // read that copy_count does on the default path. The status names a
    // capacity or round-limit fault, which AliasTail has already set in
    // x10_trim_fault, so x10_check_capacity sends the graph to V2.
    if (trim_error == cudaSuccess)
      trim_error = alias.run((const uint2 *)bufferB, indexesE[1], stream);
    TARI_ROUND_TIMING_END(timingLate);
    if (trim_error != cudaSuccess || !x10_check_capacity()) return false;
    if (alias.status->tail_status != x10a::kTailDone || alias.status->fault) {
      x10_capacity_fault |= X10_TAIL_CAPACITY;
      return false;
    }
    nedges = alias.status->tail_count;
    return true;
#endif
    TARI_ROUND_TIMING_END(timingLate);
    x10_bucket_snapshot("R49", indexesE[0], EDGES_B / 4);
    x10_stage_snapshot("R0-49");
    if (trim_error != cudaSuccess) return false;

#if FUSE_FINAL_TAIL_CURRENT
    TARI_ROUND_TIMING_BEGIN();
    copy_count(indexesE[0]);
    TARI_ROUND_TIMING_END(timingTail);
#else
    TARI_ROUND_TIMING_BEGIN();
#if !LATE_ROUND_SELF_ZERO_IDX
    if (!x10_zero_indexes(indexesE[1])) return false;
#endif // else the last reader of indexesE[1] (Round 3 or a late round) zeroed it
#if !SQUASH_OUTPUT
    cudaDeviceSynchronize();
#endif
    Tail<EDGES_B/4><<<tp.tail.blocks, tp.tail.tpb, 0, stream>>>((const uint2 *)bufferA, (uint2 *)bufferB, indexesE[0], indexesE[1]);
    trim_error = cudaPeekAtLastError();
    if (trim_error != cudaSuccess) return false;
    copy_count(indexesE[1]);
    TARI_ROUND_TIMING_END(timingTail);
    if (trim_error != cudaSuccess || !x10_check_capacity()) return false;
#endif
#if !SQUASH_OUTPUT
    cudaDeviceSynchronize();
#endif
    return true;
    }; // rounds

#if TRIM_CUDA_GRAPH
    // The graph has no abort checks between its launches; check once here.
    if (abort) return false;
    if (!graphExec || graphNtrims != tp.ntrims) {
      if (graphExec) {
        cudaGraphExecDestroy(graphExec);
        graphExec = nullptr;
      }
      cudaGraph_t graph = nullptr;
      bool complete = false;
      trim_error = cudaStreamBeginCapture(stream, cudaStreamCaptureModeThreadLocal);
      if (trim_error == cudaSuccess) {
        complete = rounds();
        trim_error = cudaStreamEndCapture(stream, &graph);
      }
      if (trim_error == cudaSuccess && complete)
        trim_error = cudaGraphInstantiateWithFlags(&graphExec, graph, 0);
      if (graph)
        cudaGraphDestroy(graph);
      if (trim_error != cudaSuccess) {
        graphExec = nullptr;
        gpuAssert(trim_error, __FILE__, __LINE__); // records LAST_ERROR_REASON
        return 0;
      }
      if (!complete) // aborted while capturing; capture again next time
        return false;
      graphNtrims = tp.ntrims;
    }
    TARI_TIMING_BEGIN();
    trim_error = cudaGraphLaunch(graphExec, stream);
    if (trim_error == cudaSuccess)
      trim_error = cudaStreamSynchronize(stream);
    TARI_TIMING_END(timingGraph);
    if (trim_error == cudaSuccess)
      nedges = *hostCount;
#else
    if (!rounds()) return false;
#endif
#if TRIM_STAGE_TIMING
#if TRIM_CUDA_GRAPH
    printf("stage-ms SeedA %.3f SeedB %.3f graph(R0..tail) %.3f\n",
           timingSeedA, timingSeedB, timingGraph);
#else
    printf("stage-ms SeedA %.3f SeedB %.3f R0 %.3f R1 %.3f R2 %.3f R3 %.3f late %.3f tail %.3f\n",
           timingSeedA, timingSeedB, timingRound0, timingRound1, timingRound2,
           timingRound3, timingLate, timingTail);
#endif
    checkCudaErrors(cudaEventDestroy(timingStart));
    checkCudaErrors(cudaEventDestroy(timingStop));
#endif
#undef TARI_TIMING_BEGIN
#undef TARI_TIMING_END
#undef TARI_ROUND_TIMING_BEGIN
#undef TARI_ROUND_TIMING_END
    return trim_error == cudaSuccess ? nedges : 0;
  }
};

struct SolverTrimResult {
  u32 nedges = 0;
  // Surviving edges before the MAXEDGES cap (nedges is capped). Statistics only.
  u32 uncapped_nedges = 0;
  cudaError_t cuda_error = cudaSuccess;
};

// Each buffer owns its D2H destination independently and can be read after
// trim_copy_to_checked returns, while the next graph uses another buffer.
struct X10HostSurvivors {
  uint2 *data = nullptr;
  bool pinned = false;

  X10HostSurvivors() {
#if PINNED_EDGE_HOST
    if (cudaMallocHost((void **)&data, sizeof(uint2) * (size_t)MAXEDGES) == cudaSuccess) {
      pinned = true;
      return;
    }
    // A handled pin failure must not poison the next CUDA error check.
    cudaGetLastError();
#endif
    data = new uint2[MAXEDGES];
  }

  X10HostSurvivors(const X10HostSurvivors &) = delete;
  X10HostSurvivors &operator=(const X10HostSurvivors &) = delete;

  ~X10HostSurvivors() {
    if (pinned)
      cudaFreeHost(data);
    else
      delete[] data;
  }
};

struct solver_ctx {
  edgetrimmer trimmer;
  bool mutatenonce;
  X10HostSurvivors host_survivors;
  uint2 *const edges = host_survivors.data;
  graph<word_t> cg;
  std::vector<u32> sols; // concatenation of all proof's indices
  // Wall time (steady clock) of the last findcycles_with_keys host search:
  // graph reset, edge inserts and cycle finding, not the GPU recovery of
  // any cycle found. Statistics only.
  double last_host_search_sec = 0.0;
  unsigned x10_search_fault = 0;
#if RECOVERY_SMALL_OUTPUT
  u32 *recoverIndexes;
  cudaStream_t recoverStream = nullptr;
  u32 *recoverHost = nullptr;
#endif

  solver_ctx(const trimparams tp, bool mutate_nonce) : trimmer(tp), cg(MAXEDGES, MAXEDGES, MAXSOLS, IDXSHIFT) {
#if RECOVERY_SMALL_OUTPUT
    recoverIndexes = nullptr;
    checkCudaErrors_V(cudaMalloc((void **)&recoverIndexes, 2 * PROOFSIZE * sizeof(u32)));
    checkCudaErrors_V(cudaStreamCreateWithFlags(&recoverStream, cudaStreamNonBlocking));
    checkCudaErrors_V(cudaMallocHost((void **)&recoverHost, 2 * PROOFSIZE * sizeof(u32)));
#endif
    mutatenonce = mutate_nonce;
  }

  void setheadernonce(char * const headernonce, const u32 len, const u32 nonce) {
    if (mutatenonce)
      ((u32 *)headernonce)[len/sizeof(u32)-1] = htole32(nonce); // place nonce at end
    setheader(headernonce, len, &trimmer.sipkeys);
    sols.clear();
  }
  ~solver_ctx() {
#if RECOVERY_SMALL_OUTPUT
    if (recoverHost)
      cudaFreeHost(recoverHost);
    if (recoverStream)
      cudaStreamDestroy(recoverStream);
    if (recoverIndexes)
      cudaFree(recoverIndexes);
#endif
  }

  int findcycles_with_keys(uint2 *edges, u32 nedges, const siphash_keys &keys, std::vector<u32> &outSols) {
    const auto search_start = std::chrono::steady_clock::now();
    const auto candidates = x10_find_cycle_candidates(cg, edges, nedges, [] { return false; });
    last_host_search_sec = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - search_start).count();
    x10_search_fault = candidates.fault;
    if (x10_search_fault)
      return cudaSuccess;
    return x10_recover_candidates(candidates, keys, outSols, x10_search_fault);
  }

  // GPU owner only. Neither the previous trim output nor its mutable keys are needed.
#if X10_ALIAS_TRIM
  // Also takes the S1 finisher's candidates (up to 64, swap_sm86.relay.cu).
  template <class Candidates>
  int x10_recover_candidates(const Candidates &candidates, const siphash_keys &keys,
#else
  int x10_recover_candidates(const X10CycleCandidates &candidates, const siphash_keys &keys,
#endif
                             std::vector<u32> &outSols, unsigned &fault) {
    for (u32 s = 0; s < candidates.count; ++s) {
      const auto &soledges = candidates.edges[s];
      // Recovery fills this slot. On failure it is removed again, so a caller
      // never sees a half-written proof of zeros that would then be reported as
      // a verification failure.
      const size_t solbase = outSols.size();
      outSols.resize(solbase + PROOFSIZE);
      u32 recovered[2 * PROOFSIZE];
#if RECOVERY_SMALL_OUTPUT
      // Recovery regenerates the graph from the keys and is independent of
      // every trim buffer. Run it on a dedicated non-blocking stream so the
      // search worker can overlap it with the next graph's trim; the caller
      // synchronizes this stream before reading the result.
      cudaError_t rc = cudaMemcpyToSymbolAsync(recoveredges, soledges.data(),
                                               PROOFSIZE * sizeof(uint2), 0,
                                               cudaMemcpyHostToDevice, recoverStream);
      if (rc == cudaSuccess)
        rc = cudaMemsetAsync(recoverIndexes, 0xff, PROOFSIZE * sizeof(u32), recoverStream);
      if (rc == cudaSuccess)
        rc = cudaMemsetAsync(recoverIndexes + PROOFSIZE, 0, PROOFSIZE * sizeof(u32), recoverStream);
      if (rc == cudaSuccess) {
        RecoveryHashed<<<trimmer.tp.recover.blocks, trimmer.tp.recover.tpb, 0, recoverStream>>>(
            keys, recoverIndexes);
        rc = cudaGetLastError();
      }
      if (rc == cudaSuccess)
        rc = cudaMemcpyAsync(recoverHost, recoverIndexes, sizeof(recovered),
                             cudaMemcpyDeviceToHost, recoverStream);
      if (rc == cudaSuccess)
        rc = cudaStreamSynchronize(recoverStream);
      if (rc == cudaSuccess)
        std::copy_n(recoverHost, 2 * PROOFSIZE, recovered);
#else
#if TRIM_CUDA_GRAPH
      // Ordered on the trimmer's stream: a pageable host-to-device copy may
      // still be in flight when the blocking call returns.
      cudaError_t rc = cudaMemcpyToSymbolAsync(recoveredges, soledges.data(), PROOFSIZE * sizeof(uint2), 0,
                                               cudaMemcpyHostToDevice, trimmer.stream);
#else
      cudaError_t rc = cudaMemcpyToSymbol(recoveredges, soledges.data(), PROOFSIZE * sizeof(uint2));
#endif
      if (rc == cudaSuccess)
        rc = cudaMemsetAsync(trimmer.indexesE[1], 0xff, PROOFSIZE * sizeof(u32), trimmer.stream);
      if (rc == cudaSuccess)
        rc = cudaMemsetAsync(trimmer.indexesE[1] + PROOFSIZE, 0, PROOFSIZE * sizeof(u32), trimmer.stream);
      if (rc == cudaSuccess) {
        Recovery<<<trimmer.tp.recover.blocks, trimmer.tp.recover.tpb, 0, trimmer.stream>>>(keys, (ulonglong4*)trimmer.bufferA, trimmer.indexesE[1]);
        rc = cudaGetLastError();
      }
      const u32 *recovery_result = trimmer.indexesE[1];
      if (rc == cudaSuccess)
        rc = trimmer.copy_to_host(recovered, recovery_result, sizeof(recovered));
      if (rc == cudaSuccess)
        rc = cudaStreamSynchronize(trimmer.stream);
#endif
      if (rc != cudaSuccess) {
        outSols.resize(solbase);
        return gpuAssert(rc, __FILE__, __LINE__);
      }
      for (u32 j = 0; j < PROOFSIZE; ++j) {
        if (!recovered[PROOFSIZE + j] || recovered[j] >= NEDGES)
          fault |= X10_RECOVERY_MISSING;
        if (recovered[PROOFSIZE + j] > 1)
          fault |= X10_RECOVERY_AMBIGUOUS;
      }
      if (fault) {
        outSols.clear();
        return cudaSuccess;
      }
      std::sort(recovered, recovered + PROOFSIZE);
      std::copy_n(recovered, PROOFSIZE, &outSols[solbase]);
    }
    return 0;
  }

  int findcycles(uint2 *edges, u32 nedges) {
    return findcycles_with_keys(edges, nedges, trimmer.sipkeys, sols);
  }

  int solve() {
    u64 time0, time1;
    u32 timems,timems2;

    time0 = timestamp();
    u32 nedges = trim_copy();
    if (!nedges)
      return 0;
    time1 = timestamp(); timems  = (time1 - time0) / 1000000;
    time0 = timestamp();
    if (findcycles_copied_status(nedges) != cudaSuccess)
      return 0;
    time1 = timestamp(); timems2 = (time1 - time0) / 1000000;
    print_log("findcycles edges %d time %d ms total %d ms\n", nedges, timems2, timems+timems2);
    return sols.size() / PROOFSIZE;
  }

  u32 trim_copy() {
    return trim_copy_to(edges);
  }

  u32 trim_copy_to(uint2 *outEdges, cudaError_t *copy_error = nullptr,
                   u32 *uncapped_nedges = nullptr, unsigned copy_slot = 0) {
#if TRIM_STAGE_TIMING
    cudaEvent_t copyStart, copyStop;
    checkCudaErrors(cudaEventCreate(&copyStart));
    checkCudaErrors(cudaEventCreate(&copyStop));
#endif
    if (copy_error)
      *copy_error = cudaSuccess;
    if (uncapped_nedges)
      *uncapped_nedges = 0;
    trimmer.abort = false;
#if X10_K_HANDOFF
    trimmer.k_slot = copy_slot;
#endif
    u32 nedges = trimmer.trim();
    if (trimmer.trim_error != cudaSuccess) {
      if (copy_error)
        *copy_error = trimmer.trim_error;
      return 0;
    }
    if (uncapped_nedges)
      *uncapped_nedges = nedges;
    if (!nedges) {
#if TRIM_STAGE_TIMING
      checkCudaErrors(cudaEventDestroy(copyStart));
      checkCudaErrors(cudaEventDestroy(copyStop));
#endif
      return 0;
    }
    if (nedges > MAXEDGES) {
      fprintf(stderr, "OOPS; losing %d edges beyond MAXEDGES=%d\n", nedges-MAXEDGES, MAXEDGES);
      nedges = MAXEDGES;
    }
#if TRIM_STAGE_TIMING
    cudaEventRecord(copyStart, trimmer.stream);
#endif
    cudaError_t edge_copy_error = trimmer.tail_copy_async(outEdges,
#if X10_ALIAS_TRIM
               trimmer.alias.tail,
#else
#if FUSE_FINAL_TAIL_CURRENT
               trimmer.bufferA,
#else
               trimmer.bufferB,
#endif
#endif
               sizeof(uint2) * (size_t)nedges, copy_slot); // [tari-c29 patch] VLA-sizeof -> explicit
    if (copy_error)
      *copy_error = edge_copy_error;
#if TRIM_STAGE_TIMING
    cudaEventRecord(copyStop, trimmer.stream);
    cudaEventSynchronize(copyStop);
    float copyMs = 0.0f;
    cudaEventElapsedTime(&copyMs, copyStart, copyStop);
    printf("stage-ms EdgeCopy %.3f edges %u\n", copyMs, nedges);
    checkCudaErrors(cudaEventDestroy(copyStart));
    checkCudaErrors(cudaEventDestroy(copyStop));
#endif
    return edge_copy_error == cudaSuccess ? nedges : 0;
  }

  SolverTrimResult trim_copy_checked(int device) {
    return trim_copy_to_checked(edges, device);
  }

  SolverTrimResult trim_copy_to_checked(uint2 *outEdges, int device, unsigned copy_slot = 0) {
    SolverTrimResult result;
    cudaError_t rc = cudaSetDevice(device);
    if (rc != cudaSuccess) {
      result.cuda_error = rc;
      return result;
    }

    // CUDA's last-error state belongs to the calling host thread. Inspect and
    // clear it here, before this same thread launches the trim.
    rc = cudaGetLastError();
    if (rc != cudaSuccess) {
      result.cuda_error = rc;
      return result;
    }

    cudaError_t copy_rc = cudaSuccess;
    result.nedges = trim_copy_to(outEdges, &copy_rc, &result.uncapped_nedges, copy_slot);

    // All trim work uses the trimmer's stream: the calling thread's default
    // stream (the release build selects per-thread default streams), or its
    // own stream with TRIM_CUDA_GRAPH. This detects asynchronous execution
    // failures without serializing other pipeline slots.
    cudaError_t sync_rc = cudaStreamSynchronize(trimmer.stream);
    cudaError_t last_rc = cudaGetLastError();
    result.cuda_error = copy_rc != cudaSuccess
        ? copy_rc
        : (sync_rc != cudaSuccess ? sync_rc : last_rc);
#if TARI_TEST_FORCE_ZERO_YIELD
    result.nedges = 0;
    result.uncapped_nedges = 0;
#endif
#if TARI_TEST_FORCE_CUDA_ERROR
    // Exercise the same fatal path with a real CUDA runtime error rather than
    // assigning a synthetic status value. This hook is compiled out normally.
    result.cuda_error = cudaMemset(nullptr, 0, 1);
    if (result.cuda_error == cudaSuccess)
      result.cuda_error = cudaErrorInvalidValue;
#endif
    return result;
  }

  int findcycles_copied_status(u32 nedges) {
    return findcycles(edges, nedges);
  }

  int findcycles_copied(u32 nedges) {
    if (findcycles_copied_status(nedges) != cudaSuccess)
      return 0;
    return sols.size() / PROOFSIZE;
  }

  void abort() {
    trimmer.abort = true;
  }
};

static bool have_device_memory_for_extra_solver_ctx(const solver_ctx *ctx) {
  size_t freeMem = 0, totalMem = 0;
  cudaError_t rc = cudaMemGetInfo(&freeMem, &totalMem);
  if (rc != cudaSuccess) {
    cudaGetLastError();
    return true;
  }
  size_t need = ctx->trimmer.globalbytes();
#if RECOVERY_SMALL_OUTPUT
  need += PROOFSIZE * sizeof(u32);
#endif
  const size_t margin = 256ull << 20;
  return freeMem > need + margin;
}

#include <unistd.h>

// arbitrary length of header hashed into siphash key
#define HEADERLEN 80

typedef solver_ctx SolverCtx;

CALL_CONVENTION int run_solver(SolverCtx* ctx,
                               char* header,
                               int header_length,
                               u32 nonce,
                               u32 range,
                               SolverSolutions *solutions,
                               SolverStats *stats
                               )
{
  u64 time0, time1;
  u32 timems;
  u32 sumnsols = 0;
  int device_id;
  if (stats != NULL) {
    cudaGetDevice(&device_id);
    cudaDeviceProp props;
    cudaGetDeviceProperties(&props, stats->device_id);
    stats->device_id = device_id;
    stats->edge_bits = EDGEBITS;
    strncpy(stats->device_name, props.name, MAX_NAME_LEN);
  }

  if (ctx == NULL || !ctx->trimmer.initsuccess){
    print_log("Error initialising trimmer. Aborting.\n");
    print_log("Reason: %s\n", LAST_ERROR_REASON);
    if (stats != NULL) {
       stats->has_errored = true;
       strncpy(stats->error_reason, LAST_ERROR_REASON, MAX_NAME_LEN);
    }
    return 0;
  }

  for (u32 r = 0; r < range; r++) {
    time0 = timestamp();
    ctx->setheadernonce(header, header_length, nonce + r);
    print_log("nonce %d k0 k1 k2 k3 %llx %llx %llx %llx\n", nonce+r, ctx->trimmer.sipkeys.k0, ctx->trimmer.sipkeys.k1, ctx->trimmer.sipkeys.k2, ctx->trimmer.sipkeys.k3);
    u32 nsols = ctx->solve();
    time1 = timestamp();
    timems = (time1 - time0) / 1000000;
    print_log("Time: %d ms\n", timems);
    for (unsigned s = 0; s < nsols; s++) {
      print_log("Solution");
      u32* prf = &ctx->sols[s * PROOFSIZE];
      for (u32 i = 0; i < PROOFSIZE; i++)
        print_log(" %jx", (uintmax_t)prf[i]);
      print_log("\n");
      if (solutions != NULL){
        solutions->edge_bits = EDGEBITS;
        solutions->num_sols++;
        solutions->sols[sumnsols+s].nonce = nonce + r;
        for (u32 i = 0; i < PROOFSIZE; i++)
          solutions->sols[sumnsols+s].proof[i] = (u64) prf[i];
      }
      int pow_rc = verify(prf, ctx->trimmer.sipkeys);
      if (pow_rc == POW_OK) {
        print_log("Verified with cyclehash ");
        unsigned char cyclehash[32];
        blake2b((void *)cyclehash, sizeof(cyclehash), (const void *)prf, sizeof(proof), 0, 0);
        for (int i=0; i<32; i++)
          print_log("%02x", cyclehash[i]);
        print_log("\n");
      } else {
        print_log("FAILED due to %s\n", errstr[pow_rc]);
      }
    }
    sumnsols += nsols;
    if (stats != NULL) {
      stats->last_start_time = time0;
      stats->last_end_time = time1;
      stats->last_solution_time = time1 - time0;
    }
  }
  print_log("%d total solutions\n", sumnsols);
  return sumnsols > 0;
}

CALL_CONVENTION SolverCtx* create_solver_ctx(SolverParams* params) {
  trimparams tp;
  tp.ntrims = params->ntrims;
  tp.genA.blocks = params->genablocks;
  tp.genA.tpb = params->genatpb;
  tp.genB.tpb = params->genbtpb;
  tp.trim.tpb = params->trimtpb;
  tp.tail.tpb = params->tailtpb;
  tp.recover.blocks = params->recoverblocks;
  tp.recover.tpb = params->recovertpb;

  cudaDeviceProp prop;
  checkCudaErrors_N(cudaGetDeviceProperties(&prop, params->device));
#if TARI_GPU_HIP
  // The kernels use 32-bit lane masks, so only wave32 devices (RDNA) work.
  if (prop.warpSize != 32) {
    snprintf(LAST_ERROR_REASON, MAX_NAME_LEN,
             "device %d (%s, %s) runs %d-lane wavefronts; this build needs 32-lane wavefronts (RDNA2, RDNA3 or RDNA4)",
             params->device, prop.name, prop.gcnArchName, prop.warpSize);
    return NULL;
  }
#endif

  assert(tp.genA.tpb <= prop.maxThreadsPerBlock);
  assert(tp.genB.tpb <= prop.maxThreadsPerBlock);
  assert(tp.trim.tpb <= prop.maxThreadsPerBlock);
  // assert(tp.tailblocks <= prop.threadDims[0]);
  assert(tp.tail.tpb <= prop.maxThreadsPerBlock);
  assert(tp.recover.tpb <= prop.maxThreadsPerBlock);

  assert(tp.genA.blocks * tp.genA.tpb * EDGE_BLOCK_SIZE <= NEDGES); // check THREADS_HAVE_EDGES
  assert(tp.recover.blocks * tp.recover.tpb * EDGE_BLOCK_SIZE <= NEDGES); // check THREADS_HAVE_EDGES
  assert(NEDGES % (tp.genA.blocks * tp.genA.tpb) == 0); // SeedA partitions graph exactly
  assert((NEDGES / (tp.genA.blocks * tp.genA.tpb)) % EDGE_BLOCK_SIZE == 0); // SeedA loops cover full sipblocks
  assert(tp.genA.tpb / NX <= FLUSHA); // check ROWS_LIMIT_LOSSES
  assert(tp.genB.tpb / NX <= FLUSHB); // check COLS_LIMIT_LOSSES

  cudaSetDevice(params->device);
  if (!params->cpuload)
    checkCudaErrors_N(cudaSetDeviceFlags(cudaDeviceScheduleBlockingSync));

  SolverCtx* ctx = new SolverCtx(tp, params->mutate_nonce);

  return ctx;
}

CALL_CONVENTION void destroy_solver_ctx(SolverCtx* ctx) {
  delete ctx;
}

CALL_CONVENTION void stop_solver(SolverCtx* ctx) {
  ctx->abort();
}

CALL_CONVENTION void fill_default_params(SolverParams* params) {
  trimparams tp;
  params->device = 0;
  params->ntrims = tp.ntrims;
  params->genablocks = min((u32)tp.genA.blocks, NEDGES/EDGE_BLOCK_SIZE/tp.genA.tpb);
  params->genatpb = tp.genA.tpb;
  params->genbtpb = tp.genB.tpb;
  params->trimtpb = tp.trim.tpb;
  params->tailtpb = tp.tail.tpb;
  params->recoverblocks = min((u32)tp.recover.blocks, NEDGES/EDGE_BLOCK_SIZE/tp.recover.tpb);
  params->recovertpb = tp.recover.tpb;
  params->cpuload = false;
}

int main(int argc, char **argv) {
  trimparams tp;
  u32 nonce = 0;
  u32 range = 1;
  u32 device = 0;
  char header[HEADERLEN];
  u32 len;
  int c;

  // set defaults
  SolverParams params;
  fill_default_params(&params);

  memset(header, 0, sizeof(header));
  while ((c = getopt(argc, argv, "scb:d:h:k:m:n:r:U:u:v:w:y:Z:z:")) != -1) {
    switch (c) {
      case 's':
        print_log("SYNOPSIS\n  cuda%d [-s] [-c] [-d device] [-h hexheader] [-m trims] [-n nonce] [-r range] [-U seedAblocks] [-u seedAthreads] [-v seedBthreads] [-w Trimthreads] [-y Tailthreads] [-Z recoverblocks] [-z recoverthreads]\n", EDGEBITS);
        print_log("DEFAULTS\n  cuda%d -d %d -h \"\" -m %d -n %d -r %d -U %d -u %d -v %d -w %d -y %d -Z %d -z %d\n", EDGEBITS, device, tp.ntrims, nonce, range, tp.genA.blocks, tp.genA.tpb, tp.genB.tpb, tp.trim.tpb, tp.tail.tpb, tp.recover.blocks, tp.recover.tpb);
        exit(0);
      case 'c':
        params.cpuload = false;
        break;
      case 'd':
        device = params.device = atoi(optarg);
        break;
      case 'h':
        len = strlen(optarg)/2;
        assert(len <= sizeof(header));
        for (u32 i=0; i<len; i++)
          sscanf(optarg+2*i, "%2hhx", header+i); // hh specifies storage of a single byte
        break;
      case 'n':
        nonce = atoi(optarg);
        break;
      case 'm':
        params.ntrims = atoi(optarg) & -2; // make even as required by solve()
        break;
      case 'r':
        range = atoi(optarg);
        break;
      case 'U':
        params.genablocks = atoi(optarg);
        break;
      case 'u':
        params.genatpb = atoi(optarg);
        break;
      case 'v':
        params.genbtpb = atoi(optarg);
        break;
      case 'w':
        params.trimtpb = atoi(optarg);
        break;
      case 'y':
        params.tailtpb = atoi(optarg);
        break;
      case 'Z':
        params.recoverblocks = atoi(optarg);
        break;
      case 'z':
        params.recovertpb = atoi(optarg);
        break;
    }
  }

  int nDevices;
  checkCudaErrors(cudaGetDeviceCount(&nDevices));
  assert(device < nDevices);
  cudaDeviceProp prop;
  checkCudaErrors(cudaGetDeviceProperties(&prop, device));
  u64 dbytes = prop.totalGlobalMem;
  int dunit;
  for (dunit=0; dbytes >= 102040; dbytes>>=10,dunit++) ;
  print_log("%s with %d%cB @ %d bits x %dMHz\n", prop.name, (u32)dbytes, " KMGT"[dunit], prop.memoryBusWidth, 0/*[tari-c29 patch] memoryClockRate removed in CUDA 13*/);
  // cudaSetDevice(device);

  print_log("Looking for %d-cycle on cuckaroo%d(\"%s\",%d", PROOFSIZE, EDGEBITS, header, nonce);
  if (range > 1)
    print_log("-%d", nonce+range-1);
  print_log(") with 50%% edges, %d*%d buckets, %d trims, and %d thread blocks.\n", NX, NY, params.ntrims, NX);

  SolverCtx* ctx = create_solver_ctx(&params);

  u64 bytes = ctx->trimmer.globalbytes();
  int unit;
  for (unit=0; bytes >= 102400; bytes>>=10,unit++) ;
  print_log("Using %d%cB of global memory.\n", (u32)bytes, " KMGT"[unit]);

  run_solver(ctx, header, sizeof(header), nonce, range, NULL, NULL);

  return 0;
}
