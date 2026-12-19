// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
//
// Track A S2 (DRAFT, DO NOT MERGE until S2-P0 passes): aliased late-round trim.
//
// Replaces dship2's exact late rounds R7..R49 and its Tail with
//   AliasRound<true>   R7, reading R6's 16,384 v>>15 rows (stride EDGES_B/4)
//   AliasRound<false>  R8 on, reading the previous AliasRound's owner buckets
//   AliasTail          compaction of the stop round's output (<= 2^19 edges)
// The rule is in alias_rules.h; a host reference is ../alias/alias_ref.cpp.
//
// Exactness: an edge is removed only when its two-bit counter reads exactly 1.
// Every edge of a node is routed to the node's owner, counters only over-count
// (several nodes may share a slot), and an owner above the 16,384-edge window
// passes through unfiltered, so no edge of degree >= 2 is ever removed and the
// 2-core (every cycle) survives. A destination owner over 16,384 records is a
// capacity fault: the graph takes the exact V2 fallback, nothing is dropped.
// More than X10_ALIAS_MAX_ROUND rounds without reaching 2^19 is also a fault.
// The residue is never truncated.
//
// Per-round fixed cost: one launch per round, no host synchronisation between
// rounds. All geometry (owners, destinations, plane, buffers) is read from a
// device control block, so the round number is not a launch parameter:
//   * the last CTA of a round publishes the next round's input count, owner
//     count and the stop decision (no extra planning launch);
//   * persistent CTAs (one per SM) take owners from an atomic work queue, so the
//     grid does not depend on the owner count;
//   * after the stop every remaining launch is a no-op that exits on one load;
//   * the destination counts are triple-buffered and zeroed one round ahead
//     inside the kernel (no memset per round).
// The host launches a fixed sequence up to X10_ALIAS_SEQ_END and the tail, then
// reads one status record with the surviving-edge count (the single blocking
// read per graph that dship2 already has). Only if the graph has not stopped by
// then does it launch X10_ALIAS_EXTRA more rounds and read again.
// X10_ALIAS_DEVICE_LOOP=1 instead runs the rounds as a CUDA graph WHILE node
// that the last CTA ends at the stop: no no-op launches and no continuation.
// It needs a CUDA 12.4+ toolkit and driver (compile-checked with 13.5 only).
#pragma once
#include <cuda_runtime.h>
#include <stdint.h>
#include "alias_rules.h"

#ifndef X10_ALIAS_SEQ_END
// Rounds R7 .. X10_ALIAS_SEQ_END-1 are queued before the first status read.
// #113 stopped at R63-R65 on its seven graphs; S2 must set this from the stop
// round distribution of its own 10,000-graph host replay (alias_ref.cpp), not
// from these seven.
#define X10_ALIAS_SEQ_END 67
#endif
#ifndef X10_ALIAS_EXTRA
#define X10_ALIAS_EXTRA 4
#endif
#ifndef X10_ALIAS_MAX_ROUND
// Hard cap: a graph not at 2^19 after this many rounds faults to V2. #117's
// 16 KiB plane stopped by R74; this is far above every modelled stop.
#define X10_ALIAS_MAX_ROUND 160
#endif
#ifndef X10_ALIAS_DEVICE_LOOP
#define X10_ALIAS_DEVICE_LOOP 0
#endif
#ifndef X10_ALIAS_TEST_BUCKET_CAP
// Test hook for the predeclared forced-fault run: a destination owner above
// this many records faults the graph to V2 (the buffers keep kBucketCap).
// 0 = kBucketCap. Never set in a timing arm.
#define X10_ALIAS_TEST_BUCKET_CAP 0
#endif
#ifndef X10_ALIAS_FAULT_BUCKET
#define X10_ALIAS_FAULT_BUCKET X10_ROUND_BUCKET
#endif
#ifndef X10_ALIAS_FAULT_TAIL
#define X10_ALIAS_FAULT_TAIL X10_TAIL_CAPACITY
#endif
#if X10_ALIAS_DEVICE_LOOP && (!defined(CUDART_VERSION) || CUDART_VERSION < 12040)
#error "X10_ALIAS_DEVICE_LOOP needs CUDA 12.4 or later (graph WHILE nodes, cudaGraphSetConditional)"
#endif
static_assert(X10_ALIAS_SEQ_END > (int)x10a::kFirstRound && X10_ALIAS_SEQ_END <= X10_ALIAS_MAX_ROUND,
              "the first sequence must run R7 and stay under the hard cap");

namespace x10a {

enum : u32 {
  kFaultBucket = 1u, // a destination owner exceeded kBucketCap
  kFaultRounds = 2u, // not at kStopEdges after X10_ALIAS_MAX_ROUND rounds
  kFaultTail = 4u,   // the stop residue exceeded the tail capacity
};
enum : u32 { kTailPending = 0u, kTailDone = 1u, kTailFault = 2u };

// The host reads these eight words after the tail.
struct Status {
  u32 tail_count;  // edges compacted to the tail buffer
  u32 tail_status; // kTailPending, kTailDone or kTailFault
  u32 round;       // round the next AliasRound executes
  u32 final_round; // last executed round once stopped
  u32 fault;       // kFault* bits
  u32 rounds;      // executed rounds (R7 included)
  u32 pass_owners; // owners passed through unfiltered (diagnostic)
  u32 live_r7;     // input edges of R7 (diagnostic)
};

struct Ctl {
  Status s;
  u32 stopped;     // 1 once a round left <= kStopEdges edges (or a fault)
  u32 live_in;     // input edges of s.round
  u32 owners_in;   // owners of s.round's input
  u32 final_owners;
  u32 live_out;    // output edges of the running round (atomic)
  u32 next_owner;  // work queue of the running round
  u32 done;        // CTAs finished with the running round
  u32 pad;
  u32 counts[3][kMaxOwners]; // destination counts of round r in [(r + 1) % 3]
};

struct Args {
  const u64 *r6;          // R6 output rows (uint2 {u, v} records)
  const u32 *r6Counts;    // R6 per-row counts
  u32 r6Rows;             // 16384
  u32 r6Stride;           // EDGES_B / 4
  u64 *buf0;              // output of odd rounds,  kMaxOwners * kBucketCap records
  u64 *buf1;              // output of even rounds, kMaxOwners * kBucketCap records
  u64 *tail;              // compacted residue, tailCap records
  u32 tailCap;
  Ctl *ctl;
#if X10_ALIAS_DEVICE_LOOP
  cudaGraphConditionalHandle loop;
#endif
};

constexpr u32 kBucketLimit = X10_ALIAS_TEST_BUCKET_CAP ? X10_ALIAS_TEST_BUCKET_CAP : kBucketCap;
static_assert(kBucketLimit <= kBucketCap, "the test cap may only lower the limit");
constexpr u32 kNone = 0xffffffffu;   // rank of a removed or missing edge
constexpr u32 kNoBase = 0xffffffffu; // run whose reservation overflowed
constexpr u32 kRunTableBytes = 2 * kMaxOwners * 4;
constexpr u32 kSmemBytes = kTileBytes + kRunTableBytes + 33 * 4;

__device__ __forceinline__ u64 *round_out(const Args &a, u32 r) { return (r & 1) ? a.buf0 : a.buf1; }

__device__ __forceinline__ u32 warp_inclusive_scan(u32 x) {
#pragma unroll
  for (u32 t = 1; t < 32; t *= 2) {
    const u32 y = __shfl_up_sync(0xffffffffu, x, t);
    if ((threadIdx.x & 31) >= t)
      x += y;
  }
  return x;
}

__device__ __forceinline__ u32 block_sum(u32 x, u32 *scratch) {
#pragma unroll
  for (u32 t = 16; t; t >>= 1)
    x += __shfl_xor_sync(0xffffffffu, x, t);
  if ((threadIdx.x & 31) == 0)
    scratch[threadIdx.x >> 5] = x;
  __syncthreads();
  if (threadIdx.x < 32) {
    x = scratch[threadIdx.x];
#pragma unroll
    for (u32 t = 16; t; t >>= 1)
      x += __shfl_xor_sync(0xffffffffu, x, t);
    if (threadIdx.x == 0)
      scratch[32] = x;
  }
  __syncthreads();
  x = scratch[32];
  __syncthreads();
  return x;
}

// One trim round over every owner. FIRST is R7, which reads the R6 rows.
template <bool FIRST>
__global__ void __launch_bounds__(kThreads, 1) AliasRound(const Args a) {
  extern __shared__ __align__(16) unsigned char x10a_smem[];
  u64 *const tile = reinterpret_cast<u64 *>(x10a_smem);
  u32 *const plane = reinterpret_cast<u32 *>(x10a_smem); // dead before the tile is used
  u32 *const hist = reinterpret_cast<u32 *>(x10a_smem + kTileBytes);
  u32 *const base = hist + kMaxOwners;
  u32 *const warpSum = base + kMaxOwners; // 33 words
  __shared__ u32 s_round, s_owners, s_live, s_stopped, s_owner, s_n, s_last;
  __shared__ u32 s_rows[9]; // R7: prefix of the owner's eight row counts

  Ctl *const ctl = a.ctl;
  const u32 tid = threadIdx.x;
  if (tid == 0) {
    s_stopped = ctl->stopped;
    s_round = FIRST ? kFirstRound : ctl->s.round;
    s_owners = FIRST ? kR7Owners : ctl->owners_in;
    s_live = ctl->live_in;
  }
  __syncthreads();
  if (s_stopped) {
#if X10_ALIAS_DEVICE_LOOP
    if constexpr (!FIRST) {
      if (blockIdx.x == 0 && tid == 0)
        cudaGraphSetConditional(a.loop, 0);
    }
#endif
    return; // the graph already stopped: a no-op launch
  }
  const u32 r = s_round;
  const u32 b = s_owners;
  u32 live = s_live;
  if (FIRST) {
    u32 sum = 0;
    for (u32 i = tid; i < a.r6Rows; i += kThreads)
      sum += min(a.r6Counts[i], a.r6Stride);
    live = block_sum(sum, warpSum);
  }
  const Plan p = plan(live);
  const u32 d = p.dests;
  const u32 slots = p.plane_bytes * 4;
  const u32 planeWords = p.plane_bytes / 4;
  const u64 *const in = FIRST ? a.r6 : round_out(a, r - 1);
  const u32 *const inCounts = FIRST ? a.r6Counts : ctl->counts[r % 3];
  u32 *const outCounts = ctl->counts[(r + 1) % 3];
  u64 *const out = round_out(a, r);

  // Round r + 1 writes counts[(r + 2) % 3]; round r - 1 was its last reader.
  for (u32 i = blockIdx.x * kThreads + tid; i < kMaxOwners; i += gridDim.x * kThreads)
    ctl->counts[(r + 2) % 3][i] = 0;

  for (;;) {
    if (tid == 0) {
      const u32 o = atomicAdd(&ctl->next_owner, 1u);
      s_owner = o;
      if (o < b) {
        if (FIRST) {
          u32 acc = 0;
          s_rows[0] = 0;
#pragma unroll
          for (u32 k = 0; k < 8; ++k) {
            acc += min(inCounts[8 * o + k], a.r6Stride);
            s_rows[k + 1] = acc;
          }
          s_n = acc;
        } else {
          s_n = min(inCounts[o], kBucketCap);
        }
      }
    }
    __syncthreads();
    const u32 o = s_owner;
    if (o >= b)
      break;
    const u32 n = s_n;
    const bool pass = n > kWindow; // unfiltered, like the #113 capacity rule
    if (pass && tid == 0)
      atomicAdd(&ctl->s.pass_owners, 1u);

    for (u32 c0 = 0; c0 < n; c0 += kWindow) {
      u64 e[kPerThread];
#pragma unroll
      for (u32 j = 0; j < kPerThread; ++j) {
        const u32 i = c0 + tid + j * kThreads;
        e[j] = kMissing;
        if (i < n) {
          if (FIRST) {
            u32 k = 0;
#pragma unroll
            for (u32 q = 1; q < 8; ++q)
              k += i >= s_rows[q];
            e[j] = __ldg(in + (size_t)(8 * o + k) * a.r6Stride + (i - s_rows[k]));
          } else {
            e[j] = __ldg(in + (size_t)o * kBucketCap + i);
          }
        }
      }
      if (!pass)
        for (u32 i = tid; i < planeWords; i += kThreads)
          plane[i] = 0;
      for (u32 i = tid; i < d; i += kThreads)
        hist[i] = 0;
      __syncthreads();

      // Count: two bits per slot, 00 -> 01 -> 11, saturating.
      if (!pass) {
#pragma unroll
        for (u32 j = 0; j < kPerThread; ++j) {
          if (e[j] != kMissing) {
            const u32 k = slot(side(e[j], r), r, slots);
            const u32 bit = 1u << (2 * (k & 15));
            const u32 old = atomicOr(plane + (k >> 4), bit);
            if (old & bit)
              atomicOr(plane + (k >> 4), bit << 1);
          }
        }
      }
      __syncthreads();

      // Filter: keep an edge unless its counter reads exactly 1, and rank it
      // within its destination run.
      u32 rank[kPerThread];
#pragma unroll
      for (u32 j = 0; j < kPerThread; ++j) {
        bool keep = e[j] != kMissing;
        if (keep && !pass) {
          const u32 k = slot(side(e[j], r), r, slots);
          keep = (plane[k >> 4] >> (2 * (k & 15) + 1)) & 1;
        }
        rank[j] = keep ? atomicAdd(hist + group(side(e[j], r ^ 1), d), 1u) : kNone;
      }
      __syncthreads();

      // One reservation per nonempty (owner, destination) run; the exclusive
      // scan places the run inside this window's tile.
      const u32 c = 2 * tid;
      const u32 left = c < d ? hist[c] : 0;
      const u32 right = c + 1 < d ? hist[c + 1] : 0;
      const u32 incl = warp_inclusive_scan(left + right);
      if ((tid & 31) == 31)
        warpSum[tid >> 5] = incl;
      __syncthreads();
      if (tid < 32) {
        const u32 x = warpSum[tid];
        const u32 y = warp_inclusive_scan(x);
        warpSum[tid] = y - x;
        if (tid == 31)
          warpSum[32] = y;
      }
      __syncthreads();
      u32 first = warpSum[tid >> 5] + incl - left - right;
#pragma unroll
      for (u32 part = 0; part < 2; ++part) {
        const u32 col = c + part;
        const u32 len = part ? right : left;
        if (len) {
          const u32 pos = atomicAdd(outCounts + col, len);
          if (pos + len > kBucketLimit) {
            atomicOr(&ctl->s.fault, (u32)kFaultBucket);
            base[col] = kNoBase;
          } else {
            base[col] = col * kBucketCap + pos - first;
          }
          hist[col] = first;
        }
        first += len;
      }
      const u32 total = warpSum[32];
      if (tid == 0 && total)
        atomicAdd(&ctl->live_out, total);
      __syncthreads();
#pragma unroll
      for (u32 j = 0; j < kPerThread; ++j)
        if (rank[j] != kNone)
          rank[j] += hist[group(side(e[j], r ^ 1), d)];

      // Stage each run contiguously in the tile, then write runs coalesced.
      for (u32 offset = 0; offset < total; offset += kTileRecords) {
#pragma unroll
        for (u32 j = 0; j < kPerThread; ++j)
          if (rank[j] - offset < kTileRecords) // kNone wraps above the tile
            tile[rank[j] - offset] = e[j];
        __syncthreads();
        for (u32 i = tid; i < kTileRecords && i + offset < total; i += kThreads) {
          const u64 edge = tile[i];
          const u32 at = base[group(side(edge, r ^ 1), d)];
          if (at != kNoBase)
            out[at + i + offset] = edge; // u32: at may wrap below 0, the sum does not
        }
        __syncthreads();
      }
    }
  }

  // The last CTA to finish publishes the next round and the stop decision.
  __syncthreads();
  if (tid == 0) {
    __threadfence();
    s_last = atomicAdd(&ctl->done, 1u) == gridDim.x - 1;
  }
  __syncthreads();
  if (s_last && tid == 0) {
    __threadfence();
    const u32 survivors = *reinterpret_cast<volatile u32 *>(&ctl->live_out);
    ctl->live_out = 0;
    ctl->next_owner = 0;
    ctl->done = 0;
    ctl->live_in = survivors;
    ctl->owners_in = d;
    ctl->s.round = r + 1;
    ctl->s.rounds += 1;
    if (FIRST)
      ctl->s.live_r7 = live;
    bool stop = false;
    if (*reinterpret_cast<volatile u32 *>(&ctl->s.fault)) {
      stop = true; // a capacity fault already decides the graph
    } else if (survivors <= kStopEdges) {
      ctl->s.final_round = r;
      ctl->final_owners = d;
      stop = true;
    } else if (r + 1 >= X10_ALIAS_MAX_ROUND) {
      ctl->s.fault |= kFaultRounds;
      stop = true;
    }
    if (stop)
      ctl->stopped = 1;
    __threadfence();
#if X10_ALIAS_DEVICE_LOOP
    if constexpr (!FIRST)
      cudaGraphSetConditional(a.loop, stop ? 0 : 1);
#endif
  }
}

// Compacts the stop round's owner buckets into a.tail. Before the stop it only
// reports kTailPending, so the host can queue more rounds.
__global__ void __launch_bounds__(kThreads) AliasTail(const Args a) {
  __shared__ u32 s_stopped, s_fault, s_final, s_owners, s_base;
  Ctl *const ctl = a.ctl;
  const u32 tid = threadIdx.x;
  if (tid == 0) {
    s_stopped = ctl->stopped;
    s_fault = ctl->s.fault;
    s_final = ctl->s.final_round;
    s_owners = ctl->final_owners;
  }
  __syncthreads();
  if (!s_stopped) {
    if (blockIdx.x == 0 && tid == 0)
      ctl->s.tail_status = kTailPending;
    return;
  }
  if (s_fault) {
    if (blockIdx.x == 0 && tid == 0) {
      if (s_fault & kFaultBucket)
        x10_flag_trim_fault(X10_ALIAS_FAULT_BUCKET);
      if (s_fault & (kFaultRounds | kFaultTail))
        x10_flag_trim_fault(X10_ALIAS_FAULT_TAIL);
      ctl->s.tail_status = kTailFault;
    }
    return;
  }
  const u32 f = s_final;
  const u64 *const src = round_out(a, f);
  const u32 *const counts = ctl->counts[(f + 1) % 3];
  for (u32 o = blockIdx.x; o < s_owners; o += gridDim.x) {
    const u32 n = min(counts[o], kBucketCap);
    if (tid == 0)
      s_base = atomicAdd(&ctl->s.tail_count, n);
    __syncthreads();
    const u32 at = s_base;
    if (at + n > a.tailCap) {
      if (tid == 0) {
        atomicOr(&ctl->s.fault, (u32)kFaultTail);
        x10_flag_trim_fault(X10_ALIAS_FAULT_TAIL);
      }
    } else {
      for (u32 i = tid; i < n; i += kThreads)
        a.tail[at + i] = src[(size_t)o * kBucketCap + i];
    }
    __syncthreads();
  }
  if (blockIdx.x == 0 && tid == 0)
    ctl->s.tail_status = kTailDone; // a tail fault also flagged the trim fault word
}

// Host side: device buffers, launch geometry and the per-graph sequence.
struct Trim {
  Ctl *ctl = nullptr;
  Status *status = nullptr; // pinned
  u64 *tail = nullptr;      // borrowed: inside the trimmer's bufferA
  Args args{};
  unsigned grid = 0;
  bool ready = false;
#if X10_ALIAS_DEVICE_LOOP
  cudaGraph_t loopGraph = nullptr;
  cudaGraphExec_t loopExec = nullptr;
#endif

  // buf0, buf1 and tail must not overlap each other or the R6 rows, and each
  // of buf0/buf1 needs kMaxOwners * kBucketCap records (256 MiB).
  cudaError_t init(u64 *buf0, u64 *buf1, u64 *tailBuf, u32 tailCap, u32 r6Rows, u32 r6Stride) {
    int dev = 0, sms = 0, optin = 0, perBlock = 0;
    cudaError_t rc = cudaGetDevice(&dev);
    if (rc == cudaSuccess)
      rc = cudaDeviceGetAttribute(&sms, cudaDevAttrMultiProcessorCount, dev);
    if (rc == cudaSuccess)
      rc = cudaDeviceGetAttribute(&optin, cudaDevAttrMaxSharedMemoryPerBlockOptin, dev);
    if (rc != cudaSuccess)
      return rc;
    if ((u32)optin < kSmemBytes + 256 || r6Rows != 8 * kR7Owners)
      return cudaErrorInvalidConfiguration;
    rc = cudaFuncSetAttribute(AliasRound<true>, cudaFuncAttributeMaxDynamicSharedMemorySize, (int)kSmemBytes);
    if (rc == cudaSuccess)
      rc = cudaFuncSetAttribute(AliasRound<false>, cudaFuncAttributeMaxDynamicSharedMemorySize, (int)kSmemBytes);
    if (rc == cudaSuccess)
      rc = cudaOccupancyMaxActiveBlocksPerMultiprocessor(&perBlock, AliasRound<false>, kThreads, kSmemBytes);
    if (rc != cudaSuccess)
      return rc;
    if (perBlock < 1)
      return cudaErrorInvalidConfiguration;
    grid = (unsigned)(sms * perBlock);
    rc = cudaMalloc((void **)&ctl, sizeof(Ctl));
    if (rc == cudaSuccess)
      rc = cudaMallocHost((void **)&status, sizeof(Status));
    if (rc != cudaSuccess)
      return rc;
    tail = tailBuf;
    args.r6Rows = r6Rows;
    args.r6Stride = r6Stride;
    args.buf0 = buf0;
    args.buf1 = buf1;
    args.tail = tailBuf;
    args.tailCap = tailCap;
    args.ctl = ctl;
#if X10_ALIAS_DEVICE_LOOP
    rc = build_loop();
    if (rc != cudaSuccess)
      return rc;
#endif
    ready = true;
    return cudaSuccess;
  }

#if X10_ALIAS_DEVICE_LOOP
  // One WHILE node whose body is one AliasRound<false>. The handle's default
  // value 1 is applied at every launch; the last CTA of each round sets it to
  // 0 at the stop (or a fault). The body reads the R6 pointers from args only
  // in R7, which runs outside the graph, so the fixed parameters are valid for
  // every graph.
  cudaError_t build_loop() {
    cudaError_t rc = cudaGraphCreate(&loopGraph, 0);
    if (rc != cudaSuccess)
      return rc;
    rc = cudaGraphConditionalHandleCreate(&args.loop, loopGraph, 1, cudaGraphCondAssignDefault);
    if (rc != cudaSuccess)
      return rc;
    cudaGraphNodeParams cond = {};
    cond.type = cudaGraphNodeTypeConditional;
    cond.conditional.handle = args.loop;
    cond.conditional.type = cudaGraphCondTypeWhile;
    cond.conditional.size = 1;
    cudaGraphNode_t node = nullptr;
    rc = cudaGraphAddNode(&node, loopGraph, nullptr,
#if CUDART_VERSION >= 13000
                          nullptr,
#endif
                          0, &cond);
    if (rc != cudaSuccess)
      return rc;
    cudaGraph_t body = cond.conditional.phGraph_out[0];
    void *params[] = {&args};
    cudaKernelNodeParams kp = {};
    kp.func = reinterpret_cast<void *>(AliasRound<false>);
    kp.gridDim = dim3(grid);
    kp.blockDim = dim3(kThreads);
    kp.sharedMemBytes = kSmemBytes;
    kp.kernelParams = params;
    cudaGraphNode_t kn = nullptr;
    rc = cudaGraphAddKernelNode(&kn, body, nullptr, 0, &kp);
    if (rc == cudaSuccess)
      rc = cudaGraphInstantiate(&loopExec, loopGraph, 0);
    return rc;
  }
#endif

  cudaError_t queue_rounds(u32 count, cudaStream_t stream) {
    for (u32 k = 0; k < count; ++k) {
      AliasRound<false><<<grid, kThreads, kSmemBytes, stream>>>(args);
      const cudaError_t rc = cudaPeekAtLastError();
      if (rc != cudaSuccess)
        return rc;
    }
    return cudaSuccess;
  }

  cudaError_t read_status(cudaStream_t stream) {
    AliasTail<<<grid, kThreads, 0, stream>>>(args);
    cudaError_t rc = cudaPeekAtLastError();
    if (rc == cudaSuccess)
      rc = cudaMemcpyAsync(status, &ctl->s, sizeof(Status), cudaMemcpyDeviceToHost, stream);
    if (rc == cudaSuccess)
      rc = cudaStreamSynchronize(stream);
    return rc;
  }

  // R7 to the stop and the tail, after R6 on `stream`. On return status holds
  // the result; status->tail_status is kTailDone with tail_count edges in
  // `tail`, or kTailFault with the trim fault word already set.
  cudaError_t run(const uint2 *r6, const u32 *r6Counts, cudaStream_t stream) {
    if (!ready)
      return cudaErrorNotReady;
    args.r6 = reinterpret_cast<const u64 *>(r6);
    args.r6Counts = r6Counts;
    cudaError_t rc = cudaMemsetAsync(ctl, 0, sizeof(Ctl), stream);
    if (rc != cudaSuccess)
      return rc;
    AliasRound<true><<<grid, kThreads, kSmemBytes, stream>>>(args);
    rc = cudaPeekAtLastError();
#if X10_ALIAS_DEVICE_LOOP
    if (rc == cudaSuccess)
      rc = cudaGraphLaunch(loopExec, stream);
#else
    if (rc == cudaSuccess)
      rc = queue_rounds(X10_ALIAS_SEQ_END - kFirstRound - 1, stream);
#endif
    if (rc == cudaSuccess)
      rc = read_status(stream);
    // Rare long tail: continue from the device state, never truncate. The
    // kernel faults at X10_ALIAS_MAX_ROUND, so this loop is bounded.
    while (rc == cudaSuccess && status->tail_status == kTailPending) {
      rc = queue_rounds(X10_ALIAS_EXTRA, stream);
      if (rc == cudaSuccess)
        rc = read_status(stream);
    }
    return rc;
  }

  void destroy() {
#if X10_ALIAS_DEVICE_LOOP
    if (loopExec)
      cudaGraphExecDestroy(loopExec);
    if (loopGraph)
      cudaGraphDestroy(loopGraph);
    loopExec = nullptr;
    loopGraph = nullptr;
#endif
    if (ctl)
      cudaFree(ctl);
    if (status)
      cudaFreeHost(status);
    ctl = nullptr;
    status = nullptr;
    ready = false;
  }
};

} // namespace x10a
