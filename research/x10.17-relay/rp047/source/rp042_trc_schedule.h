// rp042_trc_schedule.h - RP-042 Tail-Resident Checkpoint (TRC-S) device schedule.
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Exact Swap Cuckaroo29s 64-edge block schedule:
//   S_e = hash24(S_{e-1}, edge0 + e),  h_e = xor_lanes(S_e),
//   E_e = h_e ^ h_63 (e < 63),  E_63 = h_63.
//
// TRC-S stores the last S h values of the block and replays the head from the
// FREE initial state.  It needs no saved checkpoint state and no shift queue.
// Hash calls = 64 + (63 - S) = 127 - S.
//
// IMPLEMENTATION CONSTRAINT (important):
//   To keep the S tail values in registers, the S forward tail hashes and the
//   S tail emits MUST be compile-time unrolled.  A rolled loop with a dynamic
//   tail index makes `tail[]` a local-memory array on SM86 (there is no indexed
//   register operand in SASS).  This is the intended implementation: the head
//   replay loop stays rolled; only the S tail hashes and S tail emits unroll.
//   Static code size is therefore O(151*S) for the unrolled tail hash bodies.
//   Do not replace this with `u64 tail[S]` indexed by a runtime loop variable.

#pragma once

#include <stdint.h>

namespace rp042 {

template <int S, typename State, typename Keys, typename Emit>
__device__ __forceinline__ void seedaTrcBlock(const Keys &keys, uint32_t edge0,
                                              Emit &emit) {
  static_assert(S >= 0 && S < 64, "TRC tail size must be in [0,63]");
  uint64_t tail[S > 0 ? S : 1];
  const int head = 63 - S; // replayed head length; tail is e = head .. 62

  State f(keys);
  // Head: rolled; produces S_0 .. S_{head-1}; no h storage.
  #pragma unroll 1
  for (int e = 0; e < head; ++e)
    f.hash24(edge0 + e);

  // Tail: unrolled; h_e for e = 63-S .. 62 stored at fixed indices.
  #pragma unroll
  for (int j = 0; j < S; ++j) {
    f.hash24(edge0 + head + j);
    tail[j] = f.xor_lanes();
  }

  // Final hash e = 63 gives h_63 = last.  It is never stored.
  f.hash24(edge0 + 63);
  const uint64_t last = f.xor_lanes();

  // Replay head from the free initial state; emits E_0 .. E_{head-1}.
  State r(keys);
  #pragma unroll 1
  for (int e = 0; e < head; ++e) {
    r.hash24(edge0 + e);
    emit(r.xor_lanes() ^ last);
  }

  // Stored tail in order; fixed indices, zero moves.
  #pragma unroll
  for (int j = 0; j < S; ++j)
    emit(tail[j] ^ last);

  // E_63 = h_63.
  emit(last);
}

// Reference alternative used only for the code-size/dynamic-instruction trade
// study.  It keeps a rolling tail queue with fixed indices (no local memory),
// but pays (S-1) u64 moves per forward hash.  Dynamic cost is roughly
//   64*151 + 64*2*(S-1) + (63-S)*209 + S*58
// which cancels most of the hash saving at S>=40.  Not selected.
template <int S, typename State, typename Keys, typename Emit>
__device__ __forceinline__ void seedaTrcShiftBlock(const Keys &keys,
                                                   uint32_t edge0, Emit &emit) {
  static_assert(S > 0 && S < 64, "shift variant needs S>0");
  uint64_t tail[S] = {};
  State f(keys);
  #pragma unroll 1
  for (int e = 0; e < 64; ++e) {
    f.hash24(edge0 + e);
    if (e >= 63 - S && e < 63) {
      #pragma unroll
      for (int i = 0; i < S - 1; ++i)
        tail[i] = tail[i + 1];
      tail[S - 1] = f.xor_lanes();
    }
  }
  const uint64_t last = f.xor_lanes();
  State r(keys);
  #pragma unroll 1
  for (int e = 0; e < 63 - S; ++e) {
    r.hash24(edge0 + e);
    emit(r.xor_lanes() ^ last);
  }
  #pragma unroll
  for (int j = 0; j < S; ++j)
    emit(tail[j] ^ last);
  emit(last);
}

} // namespace rp042
