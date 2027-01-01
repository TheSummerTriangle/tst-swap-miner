#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Generate a small CUDA regression from the actual SeedA spill and host wrappers.

No miner, network, full graph, or production configuration is used. The test
sets the real bucket reservation to capacity once, then within capacity on
three subsequent graphs. New workspaces use the same CUDA context and stream.
"""
import argparse
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_seeda_fault_lifecycle import extract


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--check-status-errors', action='store_true',
                        help='exercise checked read and synchronization API errors after the physical fault fixture')
    args = parser.parse_args()
    relay = args.source / 'research/x10.17-relay'
    seed = (relay / 'rp047/source/rp042_seeda_kernel.orig.cu').read_text()
    writer = extract(seed, '__device__ __forceinline__ void rp042_flag_trim_fault')
    push = extract(seed, 'template <int maxOut>\n__device__ __forceinline__ void seedAPush')
    flush = extract(seed, 'template <int maxOut>\n__device__ __noinline__ void seedAFlush')
    kernel = extract(seed, 'template <int maxOut>\n__global__ void RP042_LAUNCH_BOUNDS')
    drain = kernel[kernel.index('  const uint2 padding ='):kernel.rfind('}')]
    drain = drain.replace('maxOut', '8')
    tu = (relay / 'rp047/source/rp044_seeda_tu.cu').read_text()
    wrappers = tu[tu.index('extern "C"'):]
    checked = relay / 'rp047/source/rp044_seeda_checked_tu.cu'
    if checked.exists():
        extra = checked.read_text()
        wrappers += extra[extra.index('extern "C"'):]
    wrappers = re.sub(r'SeedA_rp044<RP042_MAXOUT><<<[^;]+?>>>\(sipkeys, buffer, indexes\);',
                      'probe<<<1,32,0,stream>>>(sipkeys, buffer, indexes);', wrappers)
    mean = (relay / 'cuda/mean_c29.relay.cu').read_text()
    check = extract(mean, 'bool x10_check_capacity()')
    trim = extract(mean, 'u32 trim()')
    launch = re.search(r'(?:trim_error = )?rp044_launch_seeda(?:_checked)?\(sipkeys,[\s\S]*?\);', trim).group(0)
    args.output.write_text(r'''
#include <cuda_runtime.h>
#include <cstdio>
#include <stdexcept>
using u32=unsigned; using u64=unsigned long long;
constexpr u32 RP042_NX=8, RP042_YZBITS=26, EDGEMASK=(1u<<29)-1;
constexpr int SEEDA_STAGING_A=4;
#define SEEDA_OWNER_LANES 4
enum X10Fault { X10_SEEDA_BUCKET=2 };
struct siphash_keys { bool inject; unsigned site; };
__device__ unsigned rp042_trim_fault;
__device__ unsigned x10_trim_fault;
'''+writer+'\n'+push+'\n'+flush+r'''
__global__ void probe(siphash_keys keys, ulonglong4* buffer, u32* indexes) {
  __shared__ __align__(16) uint2 tmp[RP042_NX][SEEDA_STAGING_A];
  __shared__ int counters[RP042_NX];
  const int lid=threadIdx.x, dim=blockDim.x, col=0;
  if(lid < RP042_NX) {
    counters[lid]=lid==0 ? (keys.site==2 ? 1 : SEEDA_STAGING_A) : 0;
    for(unsigned i=0;i<SEEDA_STAGING_A;++i) tmp[lid][i]=make_uint2(i,i);
    unsigned need=keys.site==0 ? 1 : keys.site==1 ? 4 : 2;
    indexes[lid*RP042_NX]=lid==0 ? 8-need+unsigned(keys.inject) : 0;
  }
  __syncthreads();
  if(keys.site==0) {
    if(lid==0) seedAPush<8>(0,tmp,counters,col,buffer,indexes);
  } else if(keys.site==1) {
    seedAFlush<8>(tmp,counters,col,buffer,indexes,lid);
  } else {
'''+drain+r'''
  }
}
'''+wrappers+r'''
void ensure(cudaError_t err) { if(err!=cudaSuccess) throw std::runtime_error(cudaGetErrorString(err)); }
struct Trimmer {
  cudaStream_t stream;
  cudaError_t trim_error=cudaSuccess;
  unsigned x10_capacity_fault=0;
  siphash_keys sipkeys{};
  ulonglong4* bufferAB=nullptr;
  u32* indexesE[2]{};
  struct { struct { unsigned blocks=1, tpb=1; } genA; } tp;
'''+check+r'''
  unsigned graph(bool inject, unsigned site) {
    sipkeys.inject=inject; sipkeys.site=site; trim_error=cudaSuccess; x10_capacity_fault=0;
    ensure(cudaMalloc(&bufferAB,RP042_NX*RP042_NX*8*sizeof(uint2)));
    ensure(cudaMalloc(&indexesE[1],RP042_NX*RP042_NX*sizeof(u32)));
'''+launch+r'''
    ensure(trim_error); ensure(cudaStreamSynchronize(stream));
    x10_check_capacity(); ensure(trim_error);
    ensure(cudaFree(indexesE[1])); ensure(cudaFree(bufferAB));
    return x10_capacity_fault;
  }
};
int main() {
  try {
    Trimmer t; ensure(cudaSetDevice(0)); ensure(cudaStreamCreateWithFlags(&t.stream,cudaStreamNonBlocking));
    bool ok=true;
    for(unsigned site=0;site<3;++site) {
      unsigned zero=0;
      // Test-fixture setup only: isolate each capacity site from the previous
      // subtest. Production must clear at each graph boundary independently.
      ensure(cudaMemcpyToSymbol(rp042_trim_fault,&zero,sizeof(zero)));
      for(unsigned i=0;i<5;++i) {
        const bool inject=i%2!=0;
        unsigned mask=t.graph(inject,site);
        std::printf("site=%u graph=%u injected=%u fault=%u\n",site,i,inject,mask);
        ok &= mask==(inject ? 2u : 0u);
      }
    }
    ensure(cudaStreamDestroy(t.stream));
    return ok ? 0 : 1;
  } catch(const std::exception& e) { std::fprintf(stderr,"CUDA error: %s\n",e.what()); return 2; }
}
''')

    if args.check_status_errors:
        if not checked.exists():
            raise RuntimeError('status-error check requires checked candidate wrapper')
        code = args.output.read_text()
        marker = '    ensure(cudaStreamDestroy(t.stream));\n    return ok ? 0 : 1;'
        error_checks = r'''    // These are deliberate host API argument/resource errors, not device
    // memory faults. Keep them out of the clean memcheck/racecheck run.
    const auto read_error = rp044_seeda_read_fault_checked(nullptr);
    std::printf("checked_read_error=%d\n", static_cast<int>(read_error));
    ok &= read_error != cudaSuccess;
    (void)cudaGetLastError();
    ensure(cudaStreamDestroy(t.stream));
    // The destroyed handle must fail through the checked stream sync before
    // the symbol reads; no kernel work is issued on the invalid handle.
    t.trim_error=cudaSuccess;
    const bool accepted=t.x10_check_capacity();
    std::printf("checked_sync_error=%d capacity_accepted=%u fault=%u\n", static_cast<int>(t.trim_error), unsigned(accepted), t.x10_capacity_fault);
    ok &= !accepted && t.trim_error != cudaSuccess && t.x10_capacity_fault == 0;
    (void)cudaGetLastError();
    ensure(cudaStreamCreateWithFlags(&t.stream,cudaStreamNonBlocking));
    ok &= t.graph(false,0)==0;
    ensure(cudaStreamDestroy(t.stream));
    return ok ? 0 : 1;'''
        if marker not in code:
            raise RuntimeError('probe status check insertion point missing')
        args.output.write_text(code.replace(marker, error_checks))


if __name__ == '__main__':
    main()
