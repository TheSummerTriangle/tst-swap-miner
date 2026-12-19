// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
//
// Standalone nvcc check of alias_trim.cuh outside the pinned X10 tree, which is
// not in this repository. It supplies the two symbols the header takes from
// mean_c29.relay.cu and instantiates every kernel and host path. Build only:
//   nvcc -std=c++20 -arch=sm_86 -maxrregcount=64 -Xptxas -v -c compile_check.cu
//   nvcc ... -DX10_ALIAS_DEVICE_LOOP=1 ...   (CUDA 12.4+)
#include <cuda_runtime.h>
#include <stdint.h>

enum X10Fault : unsigned { X10_ROUND_BUCKET = 1u << 3, X10_TAIL_CAPACITY = 1u << 4 };
__device__ unsigned x10_trim_fault;
__device__ void x10_flag_trim_fault(X10Fault fault) { atomicOr(&x10_trim_fault, (unsigned)fault); }

#include "../cuda/alias_trim.cuh"

int compile_check_entry(const uint2 *r6, const uint32_t *counts, uint64_t *a, uint64_t *b, uint64_t *t) {
  x10a::Trim trim;
  if (trim.init(a, b, t, x10a::kStopEdges, 16384, 5632) != cudaSuccess)
    return 1;
  const cudaError_t rc = trim.run(r6, counts, 0);
  trim.destroy();
  return rc == cudaSuccess ? 0 : 2;
}
