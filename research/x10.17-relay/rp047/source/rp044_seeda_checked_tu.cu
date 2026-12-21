// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
// Keep the qualified reference translation unit byte-identical. The live
// pool uses this checked entry point with one SeedA producer per CUDA context.
#include "rp044_seeda_tu.cu"

extern "C" cudaError_t rp044_launch_seeda_checked(const siphash_keys& sipkeys,
                                                 ulonglong4* buffer, u32* indexes,
                                                 unsigned blocks, unsigned tpb,
                                                 cudaStream_t stream) {
  // Device symbols outlive the fast workspace. Order the per-graph clear on
  // the producer stream, after its previous work and before the new launch.
  // Search/recovery lanes never write this symbol. Do not cache the device
  // address across context destruction or device changes.
  void* fault = nullptr;
  cudaError_t status = cudaGetSymbolAddress(&fault, rp042_trim_fault);
  if (status != cudaSuccess) return status;
  status = cudaMemsetAsync(fault, 0, sizeof(unsigned), stream);
  if (status != cudaSuccess) return status;
  SeedA_rp044<RP042_MAXOUT><<<blocks, tpb, 0, stream>>>(sipkeys, buffer, indexes);
  return cudaPeekAtLastError();
}

extern "C" cudaError_t rp044_seeda_read_fault_checked(unsigned* fault) {
  // Caller has synchronized the producer stream and checked its status.
  return cudaMemcpyFromSymbol(fault, rp042_trim_fault, sizeof(*fault));
}
