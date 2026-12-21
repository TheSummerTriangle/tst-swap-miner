#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the actual SeedA host wrapper and relay with a deterministic CUDA stand-in.

Pass --source to the pinned, unmodified checkout to demonstrate the failing
regression. Only CUDA runtime calls and the kernel launch are substituted; the
fault writer, host launch/read wrappers, trim capacity check and relay are
compiled from the supplied source tree. This is not physical GPU qualification.
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile


def extract(source, start):
    begin = source.index(start)
    brace = source.index('{', begin)
    depth = 1
    end = brace + 1
    while depth:
        if source[end] == '{':
            depth += 1
        elif source[end] == '}':
            depth -= 1
        end += 1
    return source[begin:end]


def run(source, compiler, workers, variant):
    relay = source / 'research/x10.17-relay'
    tu = (relay / 'rp047/source/rp044_seeda_tu.cu').read_text()
    writer = extract((relay / 'rp047/source/rp042_seeda_kernel.orig.cu').read_text(),
                     '__device__ __forceinline__ void rp042_flag_trim_fault')
    wrappers = tu[tu.index('extern "C"'):]
    checked = relay / 'rp047/source/rp044_seeda_checked_tu.cu'
    if checked.exists():
        extra = checked.read_text()
        wrappers += extra[extra.index('extern "C"'):]
    wrappers, launches = re.subn(r'SeedA_rp044<RP042_MAXOUT><<<[^;]+?>>>\(sipkeys, buffer, indexes\);',
                                'mock_seed(sipkeys, buffer, indexes, stream);', wrappers)
    if not launches:
        raise RuntimeError('SeedA launch anchor missing')
    mean = (relay / 'cuda' / variant).read_text()
    check = extract(mean, 'bool x10_check_capacity()')
    # The real trim function calls the wrapper at this point. Use its exact
    # call expression, including any status assignment in the candidate.
    trim = extract(mean, 'u32 trim()')
    launch = re.search(r'(?:trim_error = )?rp044_launch_seeda(?:_checked)?\(sipkeys,[\s\S]*?\);', trim)
    if not launch:
        raise RuntimeError('trim SeedA call anchor missing')
    program = r'''
#include <iostream>
#include <cstring>
#include <stdexcept>
#include "tail_pipeline.hpp"
using u32 = unsigned;
using cudaStream_t = int;
using cudaError_t = int;
constexpr int cudaSuccess = 0, cudaErrorUnknown = 999, cudaMemcpyHostToDevice = 1, cudaMemcpyDeviceToHost = 2;
struct siphash_keys {};
struct ulonglong4 {};
enum X10Fault { X10_SEEDA_BUCKET = 2 };
unsigned rp042_trim_fault = 0, x10_trim_fault = 0, graph = 0;
bool inject_every = false, fail_clear = false, fail_read = false, fail_sync = false;
#define __device__
#define __forceinline__ inline
void atomicOr(unsigned* value, unsigned bits) { *value |= bits; }
cudaError_t cudaMemcpyToSymbol(unsigned& dst, const void* src, size_t n) { if(fail_clear) return cudaErrorUnknown; std::memcpy(&dst,src,n); return cudaSuccess; }
cudaError_t cudaMemcpyFromSymbol(void* dst, const unsigned& src, size_t n) { if(fail_read) return cudaErrorUnknown; std::memcpy(dst,&src,n); return cudaSuccess; }
cudaError_t cudaGetSymbolAddress(void** dst, unsigned& src) { if(fail_clear) return cudaErrorUnknown; *dst=&src; return cudaSuccess; }
cudaError_t cudaMemsetAsync(void* dst,int value,size_t n,cudaStream_t) { if(fail_clear) return cudaErrorUnknown; std::memset(dst,value,n); return cudaSuccess; }
cudaError_t cudaStreamSynchronize(cudaStream_t) { return fail_sync ? cudaErrorUnknown : cudaSuccess; }
cudaError_t cudaPeekAtLastError() { return cudaSuccess; }
'''+writer+r'''
void mock_seed(const siphash_keys&, ulonglong4*, u32*, cudaStream_t) {
    if(graph == 0 || inject_every) rp042_flag_trim_fault(X10_SEEDA_BUCKET);
}
'''+wrappers+r'''
struct Backend {
    struct Attempt { x10::TailTiming timing; unsigned fault=0, nonce=0; };
    cudaError_t trim_error=cudaSuccess;
    unsigned x10_capacity_fault=0;
    cudaStream_t stream=1;
    siphash_keys sipkeys;
    ulonglong4* bufferAB=nullptr;
    u32* indexesE[2]{};
    struct { struct { unsigned blocks=1, tpb=1; } genA; } tp;
    unsigned retries=0, completed=0;
'''+check+r'''
    Attempt prepare(unsigned index, std::size_t) {
        graph=index; x10_capacity_fault=0; x10_trim_fault=0; trim_error=cudaSuccess;
'''+launch.group(0)+r'''
        if (trim_error != cudaSuccess) throw std::runtime_error("SeedA launch/clear failed");
        x10_check_capacity();
        if (trim_error != cudaSuccess) throw std::runtime_error("capacity read/sync failed");
        Attempt a; a.nonce=index; a.fault=x10_capacity_fault; return a;
    }
    void search(Attempt&, std::stop_token) {}
    void recover(Attempt&) {}
    void retry(Attempt& a, std::stop_token) { if(a.fault != 2) throw std::runtime_error("unexpected fault"); ++retries; }
    void publish(Attempt&) { ++completed; }
};
int main(int argc, char** argv) {
    unsigned workers=std::stoul(argv[1]);
    Backend b;
    auto stats = x10::run_tails(b, std::optional<std::uint64_t>(12), {workers,workers!=0}, {});
    std::cout << "workers=" << workers << " injected_overflows=1 retries=" << b.retries
              << " completed=" << b.completed << " final_external_fault=" << rp042_trim_fault << '\n';
    if (b.retries != 1 || b.completed != 12 || rp042_trim_fault != 0) return 1;
    inject_every=true;
    Backend repeated;
    x10::run_tails(repeated, std::optional<std::uint64_t>(4), {workers,workers!=0}, {});
    if (repeated.retries != 4 || repeated.completed != 4) return 2;
    inject_every=false;
    for (bool* fault : {&fail_clear, &fail_read, &fail_sync}) {
        *fault=true;
        bool caught=false;
        try { Backend failure; x10::run_tails(failure, std::optional<std::uint64_t>(1), {workers,workers!=0}, {}); }
        catch (const std::runtime_error&) { caught=true; }
        *fault=false;
        if (!caught) return 3;
    }
    std::cout << "PASS repeated true faults and checked clear/read/sync errors\n";
    return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix='seeda-lifecycle-') as tmp:
        file = Path(tmp) / 'regression.cpp'
        binary = Path(tmp) / 'regression'
        file.write_text(program)
        subprocess.run([compiler, '-std=c++20', '-pthread', '-I', str(relay), str(file), '-o', str(binary)], check=True)
        completed = subprocess.run([str(binary), str(workers)], check=False)
        return completed.returncode


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument('--compiler', default=os.environ.get('CXX', 'c++'))
    args = parser.parse_args()
    failures = 0
    for variant in ('mean_c29.relay.cu', 'mean_c29.mem8.relay.cu'):
        for workers in (0, 1, 3):
            print(variant, flush=True)
            failures += int(run(args.source.resolve(), args.compiler, workers, variant) != 0)
    return int(failures != 0)


if __name__ == '__main__':
    raise SystemExit(main())
