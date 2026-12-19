// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
// Leaf-peeling adaptation of Tromp's Cuckaroo mean solver, copyright (c)
// 2018-2020 Jiri Vadura (photon) and John Tromp. GPL-2.0-or-later option;
// see third_party/README.md. Exact dense control and bounded ID buckets; optional two-bit leaf classification.
#include <cuda_runtime.h> // device builtins only; PTX build does not link cudart
#include "tst/detail/cuda_algorithm.hpp"
using namespace tst::cuda::algorithm;
// One reservation per nonempty warp; no shared memory or block barriers.
__device__ unsigned reserve_live(bool live, unsigned* counter) {
    const unsigned mask = __ballot_sync(0xffffffffu, live);
    unsigned base = 0;
    const unsigned lane = threadIdx.x & 31;
    if (mask && lane == unsigned(__ffs(mask)-1)) base = atomicAdd(counter, __popc(mask));
    if (mask) base = __shfl_sync(0xffffffffu, base, __ffs(mask)-1);
    return base + __popc(mask & ((1u << lane)-1));
}
extern "C" {
// Exact histogram -> prefix ranges -> original-ID scatter. Unlike fixed padded
// buckets, capacity is exactly the histogram population and total capacity is N.
__global__ void tst_bucket_histogram(const Edge* edges, const std::uint8_t* alive,
    unsigned* counts, unsigned side, unsigned begin, unsigned count) {
    unsigned i=blockIdx.x*blockDim.x+threadIdx.x;
    if (i<count && alive[begin+i]) atomicAdd(counts+(endpoint(edges[begin+i],side)>>12),1u);
}
__global__ void tst_bucket_scan(const unsigned* counts, unsigned* offsets,
    unsigned* groups, unsigned buckets) {
    __shared__ unsigned scan[256];
    unsigned t=threadIdx.x, b=blockIdx.x*256+t;
    unsigned value=b<buckets ? counts[b] : 0;
    scan[t]=value; __syncthreads();
    for (unsigned d=1;d<256;d*=2) {
        unsigned add=t>=d ? scan[t-d] : 0;
        __syncthreads(); scan[t]+=add; __syncthreads();
    }
    if (b<buckets) offsets[b]=scan[t]-value;
    if (t==255) groups[blockIdx.x]=scan[t];
}
// At most 512 groups for 29-bit graphs; all 256 lanes execute every barrier.
__global__ void tst_bucket_scan_groups(unsigned* groups, unsigned count, unsigned* status) {
    __shared__ unsigned scan[512];
    unsigned t=threadIdx.x;
    scan[t]=t<count ? groups[t] : 0;
    scan[t+256]=t+256<count ? groups[t+256] : 0;
    __syncthreads();
    unsigned own0=scan[t], own1=scan[t+256];
    for (unsigned d=1;d<512;d*=2) {
        unsigned a=t>=d ? scan[t-d] : 0;
        unsigned b=t+256>=d ? scan[t+256-d] : 0;
        __syncthreads(); scan[t]+=a; scan[t+256]+=b; __syncthreads();
    }
    if (t<count) groups[t]=scan[t]-own0;
    if (t+256<count) groups[t+256]=scan[t+256]-own1;
    if (!t) status[0]=scan[511];
}
__global__ void tst_bucket_offsets(unsigned* offsets, const unsigned* groups,
    const unsigned* status, unsigned buckets) {
    unsigned b=blockIdx.x*blockDim.x+threadIdx.x;
    if (b<buckets) offsets[b]+=groups[b/256];
    if (!b) offsets[buckets]=status[0];
}
__global__ void tst_bucket_scatter(const Edge* edges, const std::uint8_t* alive,
    unsigned* ids, std::uint16_t* nodes, unsigned* cursors, const unsigned* offsets, unsigned* status,
    unsigned size, unsigned side, unsigned begin, unsigned count) {
    unsigned i=blockIdx.x*blockDim.x+threadIdx.x;
    if (i<count && alive[begin+i]) {
        unsigned node=endpoint(edges[begin+i],side);
        unsigned b=node>>12;
        unsigned start=offsets[b], end=offsets[b+1];
        unsigned slot=atomicAdd(cursors+b,1u);
        if (start<=end && end<=size && slot<end-start) {
            ids[start+slot]=begin+i;
            if (nodes) nodes[start+slot]=static_cast<std::uint16_t>(node&4095);
        }
        else atomicExch(status+1,1u); // never write outside the exact bucket range
    }
}
// Tromp-style bucket-local degree table; exact counters retain degree >= 2.
// Global degree atomics disappear. The endpoints remain in their original array.
__global__ void tst_bucket_filter(const Edge* edges, std::uint8_t* alive,
    const unsigned* ids, const unsigned* cursors, const unsigned* offsets,
    unsigned* status, unsigned* removed, unsigned size, unsigned side, unsigned first) {
    __shared__ unsigned degree[4096];
    __shared__ unsigned warp_removed[8];
    unsigned b=first+blockIdx.x, t=threadIdx.x;
    unsigned start=offsets[b], end=offsets[b+1];
    if (start>end || end>size || cursors[b]!=end-start) {
        if (!t) atomicExch(status+1,1u);
        return; // uniform block decision before any barrier
    }
    for (unsigned i=t;i<4096;i+=256) degree[i]=0;
    __syncthreads();
    for (unsigned i=start+t;i<end;i+=256) {
        unsigned id=ids[i];
        atomicAdd(degree+(endpoint(edges[id],side)&4095),1u);
    }
    __syncthreads();
    unsigned local_removed=0;
    for (unsigned i=start+t;i<end;i+=256) {
        unsigned id=ids[i];
        if (!retain(degree[endpoint(edges[id],side)&4095])) { alive[id]=0; ++local_removed; }
    }
    for (unsigned d=16;d;d/=2) local_removed+=__shfl_down_sync(0xffffffffu,local_removed,d);
    if (!(t&31)) warp_removed[t/32]=local_removed;
    __syncthreads();
    if (!t) {
        unsigned total=0;
        for (unsigned i=0;i<8;++i) total+=warp_removed[i];
        if (total) atomicAdd(removed,total);
    }
}

// Direct SoA records: original uint32 ID plus uint16 local endpoint. The bucket
// index carries the high endpoint bits. Normal stage 0 never gathers edges[id].
// Diagnostic stages 1/2/3 split gather, count+classification, and alive filtering.
__global__ void tst_bucket_endpoint(const Edge* edges, std::uint8_t* alive,
    const unsigned* ids, std::uint16_t* nodes, const unsigned* cursors, const unsigned* offsets,
    unsigned* status, unsigned* removed, unsigned size, unsigned side, unsigned first, unsigned stage, unsigned* next_counts) {
    __shared__ unsigned degree[4096];
    __shared__ unsigned warp_removed[8];
    unsigned b=first+blockIdx.x, t=threadIdx.x;
    unsigned start=offsets[b], end=offsets[b+1];
    if (start>end || end>size || cursors[b]!=end-start) {
        if (!t) atomicExch(status+1,1u);
        return;
    }
    if (stage==1) {
        for (unsigned i=start+t;i<end;i+=256)
            nodes[i]=static_cast<std::uint16_t>(endpoint(edges[ids[i]],side)&4095);
        return;
    }
    if (stage!=3) {
        for (unsigned i=t;i<4096;i+=256) degree[i]=0;
        __syncthreads();
        for (unsigned i=start+t;i<end;i+=256) atomicAdd(degree+(nodes[i]&4095),1u);
        __syncthreads();
    }
    if (stage==2) {
        for (unsigned i=start+t;i<end;i+=256) {
            unsigned node=nodes[i]&4095;
            nodes[i]=static_cast<std::uint16_t>(node|(retain(degree[node]) ? 0x8000 : 0));
        }
        return;
    }
    unsigned local_removed=0;
    for (unsigned i=start+t;i<end;i+=256) {
        const auto node=nodes[i];
        const bool keep=stage==3 ? (node&0x8000)!=0 : retain(degree[node&4095]);
        if (!keep) { alive[ids[i]]=0; ++local_removed; }
        // Fuse next rebucket histogram preparation with the survivor decision.
        // Original endpoints/IDs remain immutable; next histogram has no clipping.
        else if (next_counts) atomicAdd(next_counts+(endpoint(edges[ids[i]],side^1)>>12),1u);
    }
    for (unsigned d=16;d;d/=2) local_removed+=__shfl_down_sync(0xffffffffu,local_removed,d);
    if (!(t&31)) warp_removed[t/32]=local_removed;
    __syncthreads();
    if (!t) {
        unsigned total=0;
        for (unsigned i=0;i<8;++i) total+=warp_removed[i];
        if (total) atomicAdd(removed,total);
    }
}

__global__ void tst_active_pack(const std::uint8_t* alive, unsigned* ids, unsigned* counter,
    unsigned capacity, unsigned begin, unsigned count) {
    unsigned i=blockIdx.x*blockDim.x+threadIdx.x;
    bool live=i<count && alive[begin+i];
    unsigned slot=reserve_live(live,counter);
    if(live && slot<capacity) ids[slot]=begin+i;
}
__global__ void tst_active_clear(const Edge* edges, const unsigned* ids, unsigned* degrees,
    unsigned side, unsigned begin, unsigned count) {
    unsigned i=blockIdx.x*blockDim.x+threadIdx.x;
    if(i<count) atomicExch(degrees+endpoint(edges[ids[begin+i]],side),0u);
}
__global__ void tst_active_count(const Edge* edges, const unsigned* ids, unsigned* degrees,
    unsigned side, unsigned begin, unsigned count) {
    unsigned i=blockIdx.x*blockDim.x+threadIdx.x;
    if(i<count) atomicAdd(degrees+endpoint(edges[ids[begin+i]],side),1u);
}
__global__ void tst_active_filter(const Edge* edges, const unsigned* ids, const unsigned* degrees,
    unsigned* output, unsigned* counter, unsigned side, unsigned begin, unsigned count) {
    unsigned i=blockIdx.x*blockDim.x+threadIdx.x;
    unsigned id=i<count ? ids[begin+i] : 0;
    bool live=i<count && retain(degrees[endpoint(edges[id],side)]);
    unsigned slot=reserve_live(live,counter);
    if(live) output[slot]=id; // output capacity >= input population
}
__global__ void tst_active_recover(const Edge* edges, const unsigned* ids, Survivor* output,
    unsigned* counter, unsigned capacity, unsigned begin, unsigned count) {
    unsigned i=blockIdx.x*blockDim.x+threadIdx.x;
    bool live=i<count;
    unsigned slot=reserve_live(live,counter);
    if(live && slot<capacity) { unsigned id=ids[begin+i]; output[slot]={edges[id].u,edges[id].v,id}; }
}

__global__ void tst_generate(std::uint64_t k0, std::uint64_t k1, std::uint64_t k2, std::uint64_t k3,
    unsigned mask, unsigned begin, unsigned count, Edge* edges, std::uint8_t* alive) {
    const unsigned local = (blockIdx.x * blockDim.x + threadIdx.x) * 64;
    if (local >= count) return;
    const unsigned first = begin + local;
    generate_block({{k0,k1,k2,k3}}, first, mask, edges + first);
    for (unsigned i = 0; i < 64; ++i) alive[first + i] = 1;
}
__global__ void tst_count(const Edge* edges, const std::uint8_t* alive, unsigned* degrees,
    unsigned side, unsigned begin, unsigned count) {
    const unsigned local = blockIdx.x * blockDim.x + threadIdx.x;
    if (local < count && alive[begin + local])
        atomicAdd(degrees + endpoint(edges[begin + local], side), 1u);
}
// Two bits per node: seen once and seen at least twice. Atomic OR preserves
// neighboring nodes and cannot overflow. Only degree >= 2 is needed for peeling.
// Both bit planes are interleaved in one word for 16 adjacent node IDs.
__global__ void tst_count_bits(const Edge* edges, const std::uint8_t* alive, unsigned* degrees,
    unsigned side, unsigned begin, unsigned count) {
    const unsigned local = blockIdx.x * blockDim.x + threadIdx.x;
    if (local < count && alive[begin + local]) {
        const unsigned node = endpoint(edges[begin + local], side);
        const unsigned bit = 1u << (2*(node & 15));
        if (atomicOr(degrees + (node >> 4), bit) & bit)
            atomicOr(degrees + (node >> 4), bit << 1);
    }
}
__global__ void tst_filter_bits(const Edge* edges, std::uint8_t* alive, const unsigned* degrees,
    unsigned* removed, unsigned side, unsigned begin, unsigned count) {
    const unsigned local = blockIdx.x * blockDim.x + threadIdx.x;
    if (local >= count) return;
    const unsigned edge = begin + local;
    if (alive[edge]) {
        const unsigned node = endpoint(edges[edge], side);
        if (!(degrees[node >> 4] & (2u << (2*(node & 15))))) {
            alive[edge] = 0; atomicAdd(removed, 1u);
        }
    }
}
__global__ void tst_filter(const Edge* edges, std::uint8_t* alive, const unsigned* degrees,
    unsigned* removed, unsigned side, unsigned begin, unsigned count) {
    const unsigned local = blockIdx.x * blockDim.x + threadIdx.x;
    if (local >= count) return;
    const unsigned edge = begin + local;
    if (alive[edge] && !retain(degrees[endpoint(edges[edge], side)])) {
        alive[edge] = 0; atomicAdd(removed, 1u);
    }
}
__global__ void tst_compact(const Edge* edges, const std::uint8_t* alive, Survivor* survivors,
    unsigned* counter, unsigned capacity, unsigned begin, unsigned count) {
    const unsigned local = blockIdx.x * blockDim.x + threadIdx.x;
    if (local >= count) return;
    const unsigned edge = begin + local;
    if (alive[edge]) {
        const unsigned slot = atomicAdd(counter, 1u);
        if (slot < capacity) survivors[slot] = {edges[edge].u, edges[edge].v, edge};
    }
}
}

#include "v2_kernels.cuh"
