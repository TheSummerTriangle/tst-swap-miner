// rp042_seeda_kernel.cu - RP-042 isolated SeedA compile/occupancy screen.
// SPDX-License-Identifier: GPL-2.0-or-later
//
// This translation unit contains ONLY the SeedA producer so it can be compiled
// with a per-variant register policy without touching the other production
// kernels.  It is the Phase 1 compile-only screen for TRC-S and the C16 control.
//
// Build (Atlas / CUDA 13.5; production flags except the register policy):
//   Control (C16, production 64-register cap):
//     nvcc -c -O3 -std=c++20 -arch=sm_86 -DXBITS=7 -DIDXSHIFT=9 \
//       -DPROOFSIZE=32 -DSEEDA_TRC_S=0 -DSEEDA_TPB=512 -DSEEDA_BPSM=2 \
//       -maxrregcount=64 -Xptxas -v -o seeda_c16.o rp042_seeda_kernel.cu
//   TRC-40 @2x256 (no global cap; launch bounds in the kernel):
//     nvcc -c -O3 -std=c++20 -arch=sm_86 -DXBITS=7 -DIDXSHIFT=9 \
//       -DPROOFSIZE=32 -DSEEDA_TRC_S=40 -DSEEDA_TPB=256 -DSEEDA_BPSM=2 \
//       -Xptxas -v -o seeda_trc40.o rp042_seeda_kernel.cu
//   TRC-56 @3x128:
//     nvcc -c ... -DSEEDA_TRC_S=56 -DSEEDA_TPB=128 -DSEEDA_BPSM=3 ...
//   TRC-63 @3x128 (expected to fail the 3-CTA register budget):
//     nvcc -c ... -DSEEDA_TRC_S=63 -DSEEDA_TPB=128 -DSEEDA_BPSM=3 ...
//
// Host occupancy check (run on the GPU host):
//     nvcc ... -DRP042_HOST_CHECK -o seeda_check rp042_seeda_kernel.cu
//     ./seeda_check
//
// The compile-only screen must record: registers/thread, stack frame, spill
// stores/loads, local-memory instructions (LDL/STL), static shared, and static
// SASS instruction count.  The control MUST reproduce 64 registers, 8 B stack,
// 8 B spill stores / 16 B spill loads, 47,616 B shared.

#include "gpu_compat.h"
#include "cuckaroo.hpp"
#include "../crypto/siphash.cuh"
#include "seeda_checkpoint.h"
#include "rp042_trc_schedule.h"

#ifndef SEEDA_TRC_S
#define SEEDA_TRC_S 0
#endif
#ifndef SEEDA_TPB
#define SEEDA_TPB 512
#endif
#ifndef SEEDA_BPSM
#define SEEDA_BPSM 2
#endif

#if (SEEDA_TPB != 128) && (SEEDA_TPB != 256) && (SEEDA_TPB != 512)
#error "SEEDA_TPB must be 128, 256 or 512"
#endif

// RP-042 bounded geometries.  The control is the production 512x2 C16 build.
#if !SEEDA_TRC_S && (SEEDA_TPB != 512 || SEEDA_BPSM != 2)
#error "C16 control requires SEEDA_TPB=512, SEEDA_BPSM=2"
#endif
#if (SEEDA_TRC_S == 20 || SEEDA_TRC_S == 22) && (SEEDA_TPB != 512 || SEEDA_BPSM != 2)
#error "TRC-20/22 require SEEDA_TPB=512, SEEDA_BPSM=2"
#endif
#if (SEEDA_TRC_S == 32 || SEEDA_TRC_S == 40 || SEEDA_TRC_S == 44) && (SEEDA_TPB != 256 || SEEDA_BPSM != 2)
#error "TRC-32/40/44 require SEEDA_TPB=256, SEEDA_BPSM=2"
#endif
#if (SEEDA_TRC_S == 56) && (SEEDA_TPB != 128 || SEEDA_BPSM != 3)
#error "TRC-56 requires SEEDA_TPB=128, SEEDA_BPSM=3"
#endif
#if (SEEDA_TRC_S == 63) && !((SEEDA_TPB == 128 && SEEDA_BPSM == 3) || (SEEDA_TPB == 256 && SEEDA_BPSM == 1))
#error "TRC-63 requires 128x3 (conditional) or 256x1 (alternative)"
#endif

// Staging geometry.  512/256 keep the qualified 46-slot row; 128 uses the
// 30-slot row from RP-041 (mean 4 edges/row/flush vs 16 at 512 threads).
#if SEEDA_TPB == 128
#define SEEDA_STAGING_A 30
#define SEEDA_OWNER_LANES 1
#else
#define SEEDA_STAGING_A 46
#if SEEDA_TPB == 512
#define SEEDA_OWNER_LANES 4
#else
#define SEEDA_OWNER_LANES 2
#endif
#endif

#if SEEDA_TRC_S
#define RP042_LAUNCH_BOUNDS __launch_bounds__(SEEDA_TPB, SEEDA_BPSM)
#else
#define RP042_LAUNCH_BOUNDS
#endif

static const u32 RP042_NX = 1 << XBITS;
static const u32 RP042_YZBITS = EDGEBITS - XBITS;
static const int RP042_MAXOUT =
    (int)((1u << (EDGEBITS - 2 * XBITS)) * 133 / 128); // EDGES_A

// Fault protocol: identical values to the production x10_cycle_search.hpp.
enum X10Fault : unsigned {
  X10_SEEDA_SHARED = 1u, X10_SEEDA_BUCKET = 2u,
};

__device__ unsigned rp042_trim_fault;

__device__ __forceinline__ void rp042_flag_trim_fault(X10Fault fault) {
  atomicOr(&rp042_trim_fault, fault);
}

template <int maxOut>
__device__ __forceinline__ void seedAPush(const u64 edge,
                                          uint2 (*tmp)[SEEDA_STAGING_A],
                                          int *counters, const int col,
                                          ulonglong4 *__restrict__ buffer,
                                          u32 *__restrict__ indexes) {
  const u32 node0 = edge & EDGEMASK;
  const u32 node1 = (edge >> 32) & EDGEMASK;
  const int row = node0 >> RP042_YZBITS;
  const int counter = atomicAdd(counters + row, 1);
  if (counter < SEEDA_STAGING_A) {
    tmp[row][counter] = make_uint2(node0, node1);
  } else {
    const u32 grp = row * RP042_NX + col;
    const int cnt = atomicAdd(indexes + grp, 1);
    if (cnt >= maxOut)
      rp042_flag_trim_fault(X10_SEEDA_BUCKET);
    else
      reinterpret_cast<uint2 *>(buffer)[(u64)grp * maxOut + cnt] =
          make_uint2(node0, node1);
  }
}

template <int maxOut>
__device__ __noinline__ void seedAFlush(uint2 (*tmp)[SEEDA_STAGING_A],
                                        int *counters, const int col,
                                        ulonglong4 *__restrict__ buffer,
                                        u32 *__restrict__ indexes,
                                        const int lid) {
  __syncthreads();
#if SEEDA_OWNER_LANES == 4
  const int row = lid >> 2;
  const int sub = lid & 3;
  const int leader = lid & 28;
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
  if (row < RP042_NX) {
    const u32 grp = (u32)row * RP042_NX + col;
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
          rp042_flag_trim_fault(X10_SEEDA_BUCKET);
      } else if (cnt & 1) {
        uint2 *dst2 = reinterpret_cast<uint2 *>(buffer) + (u64)grp * maxOut + cnt;
#pragma unroll 1
        for (int i = sub; i < nflush; i += SEEDA_OWNER_LANES)
          dst2[i] = tmp[row][i];
      } else {
        uint4 *dst4 =
            reinterpret_cast<uint4 *>(buffer) + ((u64)grp * maxOut + cnt) / 2;
        const uint4 *src4 = reinterpret_cast<const uint4 *>(&tmp[row][0]);
#pragma unroll 1
        for (int j = sub; j < (nflush >> 1); j += SEEDA_OWNER_LANES)
          dst4[j] = src4[j];
      }
#if SEEDA_OWNER_LANES > 1
      __syncwarp(owner_mask);
#endif
#pragma unroll 1
      for (int t = sub; t < newCount; t += SEEDA_OWNER_LANES)
        tmp[row][t] = tmp[row][nflush + t];
      if (sub == 0)
        counters[row] = newCount;
    }
  }
  __syncthreads();
}

template <int maxOut>
__global__ void RP042_LAUNCH_BOUNDS
SeedA(const siphash_keys sipkeys, ulonglong4 *__restrict__ buffer,
      u32 *__restrict__ indexes) {
  const int group = blockIdx.x;
  const int dim = blockDim.x;
  const int lid = threadIdx.x;
  const int gid = group * dim + lid;
  const int nthreads = gridDim.x * dim;

  __shared__ TARI_LDS_ALIGN_ULL4 uint2 tmp[RP042_NX][SEEDA_STAGING_A];
  __shared__ int counters[RP042_NX];

  for (int row = lid; row < RP042_NX; row += dim)
    counters[row] = 0;
  __syncthreads();

  const int col = group % RP042_NX;
  const int loops = NEDGES / nthreads;
  int emitted = 0;
  for (int blk = 0; blk < loops; blk += EDGE_BLOCK_SIZE) {
    u32 nonce0 = gid * loops + blk;
    auto emit = [&](const u64 edge) {
      seedAPush<maxOut>(edge, tmp, counters, col, buffer, indexes);
      if (((++emitted) & 3) == 0)
        seedAFlush<maxOut>(tmp, counters, col, buffer, indexes, lid);
    };
#if SEEDA_TRC_S > 0
    rp042::seedaTrcBlock<SEEDA_TRC_S, diphash_state<>>(
        sipkeys, nonce0 & ~EDGE_BLOCK_MASK, emit);
#else
    seedaCheckpointBlock<16, diphash_state<>>(
        sipkeys, nonce0 & ~EDGE_BLOCK_MASK, emit);
#endif
  }

  const uint2 padding = make_uint2(UINT32_MAX, UINT32_MAX);
  __syncthreads();
  for (int row = lid; row < RP042_NX; row += dim) {
    const int localIdx = min(SEEDA_STAGING_A, counters[row]);
    const u32 grp = row * RP042_NX + col;
    if (localIdx == 0)
      continue;
    const int padded = (localIdx + 1) & ~1;
    for (int j = localIdx; j < padded; j++)
      tmp[row][j] = padding;
    const u64 base = (u64)grp * maxOut;
#pragma unroll 1
    for (int i = 0; i < padded; i += 2) {
      const int cnt = atomicAdd(indexes + grp, 2);
      if (cnt > maxOut - 2)
        rp042_flag_trim_fault(X10_SEEDA_BUCKET);
      else if ((cnt & 1) != 0) {
        reinterpret_cast<uint2 *>(buffer)[base + cnt]     = tmp[row][i];
        reinterpret_cast<uint2 *>(buffer)[base + cnt + 1] = tmp[row][i + 1];
      } else {
        reinterpret_cast<uint4 *>(buffer)[(base + cnt) / 2] =
            *reinterpret_cast<const uint4 *>(&tmp[row][i]);
      }
    }
  }
}

#ifdef RP042_HOST_CHECK
#include <cstdio>
int main() {
  cudaFuncAttributes attr{};
  cudaError_t e = cudaFuncGetAttributes(&attr, SeedA<RP042_MAXOUT>);
  if (e != cudaSuccess) {
    std::printf("cudaFuncGetAttributes: %s\n", cudaGetErrorString(e));
    return 1;
  }
  int blocks = 0;
  e = cudaOccupancyMaxActiveBlocksPerMultiprocessor(&blocks, SeedA<RP042_MAXOUT>,
                                                    SEEDA_TPB, 0);
  if (e != cudaSuccess) {
    std::printf("cudaOccupancyMaxActiveBlocksPerMultiprocessor: %s\n",
                cudaGetErrorString(e));
    return 1;
  }
  std::printf("variant S=%d TPB=%d BPSM=%d\n", SEEDA_TRC_S, SEEDA_TPB,
              SEEDA_BPSM);
  std::printf("regs/thread=%d stack=%zu static_shared=%zu local=%zu "
              "maxThreads=%d resident_blocks=%d resident_warps=%d\n",
              attr.numRegs, attr.localSizeBytes, attr.sharedSizeBytes,
              attr.localSizeBytes, attr.maxThreadsPerBlock, blocks,
              blocks * (SEEDA_TPB / 32));
  return 0;
}
#endif
