// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
// Bucket-local two-plane classification and alternating endpoint rebucketing
// adapted from mean.cu, (c) 2018-2020 Jiri Vadura (photon) and John Tromp.
// GPL-2.0-or-later alternative selected; see third_party/README.md.
// Unlike upstream's clamped writes, any capacity failure invalidates the graph.
__device__ unsigned long long v2_key(Edge e) {
    return static_cast<unsigned long long>(e.u) | (static_cast<unsigned long long>(e.v)<<32);
}
__device__ unsigned v2_hash(unsigned long long x, unsigned mask) {
    x^=x>>33; x*=0xff51afd7ed558ccdULL; x^=x>>33;
    return static_cast<unsigned>(x)&mask;
}
__device__ void v2_append(Edge e, Edge* dst, unsigned* counts, unsigned cap,
    unsigned bits, unsigned side, unsigned* error) {
    unsigned b=endpoint(e,side)>>bits;
    unsigned slot=atomicAdd(counts+b,1u);
    if(slot<cap) dst[static_cast<unsigned long long>(b)*cap+slot]=e;
    else atomicExch(error,1u);
}
extern "C" {
__global__ void tst_v2_generate(unsigned long long k0,unsigned long long k1,
    unsigned long long k2,unsigned long long k3,unsigned mask,unsigned begin,unsigned count,
    Edge* dst,unsigned* counts,unsigned cap,unsigned bits,unsigned* error) {
    unsigned i=blockIdx.x*blockDim.x+threadIdx.x;
    if(i>=count/64) return;
    unsigned first=begin+64*i;
    // Two-pass streaming: advance the SipHash chain twice rather than storing
    // a 64-entry register/local-memory array.  Pass 1 collects the final XOR
    // correction value; pass 2 computes each edge on the fly and appends it.
    // Halves register pressure (~128 regs freed), raising occupancy from one
    // block per SM (register-limited) to the warp-slot ceiling.
    unsigned last_u,last_v;
    {
        Keys st={{k0,k1,k2,k3}};unsigned long long raw=0;
        for(unsigned j=0;j<64;++j) raw=advance(st,static_cast<unsigned long long>(first)+j);
        last_u=static_cast<unsigned>(raw);last_v=static_cast<unsigned>(raw>>32);
    }
    {
        Keys st={{k0,k1,k2,k3}};
        for(unsigned j=0;j<64;++j) {
            unsigned long long raw=advance(st,static_cast<unsigned long long>(first)+j);
            unsigned u=static_cast<unsigned>(raw),v=static_cast<unsigned>(raw>>32);
            if(j<63){u^=last_u;v^=last_v;}
            v2_append({u&mask,v&mask},dst,counts,cap,bits,0,error);
        }
    }
}
__global__ void tst_v2_trim(const Edge* src,Edge* dst,const unsigned* src_counts,
    unsigned* dst_counts,unsigned in_cap,unsigned out_cap,unsigned bits,unsigned side,
    unsigned first,unsigned* error,unsigned* removed) {
    // Up to 16384 exact node classifications: seen and degree>=2 bit planes.
    __shared__ unsigned state[1024];
    __shared__ unsigned reduction[8];
    unsigned b=first+blockIdx.x,t=threadIdx.x,n=src_counts[b];
    if(n>in_cap) { if(!t) atomicExch(error,1u); return; }
    if(!n) return; // uniform before barriers
    unsigned words=(1u<<bits)/32,mask=(1u<<bits)-1;
    for(unsigned j=t;j<2*words;j+=256) state[j]=0;
    __syncthreads();
    for(unsigned j=t;j<n;j+=256) {
        Edge e=src[static_cast<unsigned long long>(b)*in_cap+j];
        unsigned node=endpoint(e,side)&mask,bit=1u<<(node&31),word=node>>5;
        if(atomicOr(state+word,bit)&bit) atomicOr(state+words+word,bit);
    }
    __syncthreads();
    unsigned dead=0;
    for(unsigned j=t;j<n;j+=256) {
        Edge e=src[static_cast<unsigned long long>(b)*in_cap+j];
        unsigned node=endpoint(e,side)&mask;
        if((state[words+(node>>5)]>>(node&31))&1)
            v2_append(e,dst,dst_counts,out_cap,bits,side^1,error);
        else ++dead;
    }
    for(unsigned d=16;d;d/=2) dead+=__shfl_down_sync(0xffffffffu,dead,d);
    if(!(t&31)) reduction[t/32]=dead;
    __syncthreads();
    if(!t) {unsigned sum=0;for(unsigned j=0;j<8;++j) sum+=reduction[j];atomicAdd(removed,sum);}
}
// Phase 2G.2 tail variant: one warp per bucket, eight buckets per block. Same
// exact two-plane classification and checked append as tst_v2_trim; used only
// when the average live bucket population is small, where the one-block-per-
// bucket form is bound by per-bucket latency with six buckets in flight per SM.
__global__ void tst_v2_trim_warp(const Edge* src,Edge* dst,const unsigned* src_counts,
    unsigned* dst_counts,unsigned in_cap,unsigned out_cap,unsigned bits,unsigned side,
    unsigned buckets,unsigned* error,unsigned* removed) {
    __shared__ unsigned planes[8][1024];
    unsigned l=threadIdx.x&31,b=blockIdx.x*8+(threadIdx.x>>5),dead=0;
    unsigned n=b<buckets?src_counts[b]:0;
    if(n>in_cap) { if(!l) atomicExch(error,1u); n=0; }
    if(n) { // warp-uniform
        unsigned* state=planes[threadIdx.x>>5];
        unsigned words=(1u<<bits)/32,mask=(1u<<bits)-1;
        for(unsigned j=l;j<2*words;j+=32) state[j]=0;
        __syncwarp();
        for(unsigned j=l;j<n;j+=32) {
            Edge e=src[static_cast<unsigned long long>(b)*in_cap+j];
            unsigned node=endpoint(e,side)&mask,bit=1u<<(node&31),word=node>>5;
            if(atomicOr(state+word,bit)&bit) atomicOr(state+words+word,bit);
        }
        __syncwarp();
        for(unsigned j=l;j<n;j+=32) {
            Edge e=src[static_cast<unsigned long long>(b)*in_cap+j];
            unsigned node=endpoint(e,side)&mask;
            if((state[words+(node>>5)]>>(node&31))&1)
                v2_append(e,dst,dst_counts,out_cap,bits,side^1,error);
            else ++dead;
        }
    }
    for(unsigned d=16;d;d/=2) dead+=__shfl_down_sync(0xffffffffu,dead,d);
    if(!l && dead) atomicAdd(removed,dead);
}
__global__ void tst_v2_hash(const Edge* src,const unsigned* counts,unsigned cap,
    unsigned first,unsigned long long* table,unsigned slots,unsigned* error) {
    unsigned b=first+blockIdx.x,n=counts[b];
    if(n>cap) {if(!threadIdx.x) atomicExch(error,1u);return;}
    for(unsigned j=threadIdx.x;j<n;j+=256) {
        unsigned long long key=v2_key(src[static_cast<unsigned long long>(b)*cap+j]);
        unsigned h=v2_hash(key,slots-1),probe=0;
        for(;probe<slots;++probe,h=(h+1)&(slots-1)) {
            auto old=atomicCAS(table+h,~0ULL,key);
            if(old==~0ULL || old==key) break; // duplicate endpoint pairs share one key
        }
        if(probe==slots) atomicExch(error,1u);
    }
}
__global__ void tst_v2_recover(unsigned long long k0,unsigned long long k1,
    unsigned long long k2,unsigned long long k3,unsigned mask,unsigned begin,unsigned count,
    const unsigned long long* table,unsigned slots,Survivor* dst,unsigned capacity,
    unsigned* counter,unsigned* error) {
    unsigned i=blockIdx.x*blockDim.x+threadIdx.x;
    if(i>=count/64) return;
    unsigned base=begin+64*i;
    // Two-pass streaming: same register-pressure reduction as tst_v2_generate.
    unsigned last_u,last_v;
    {
        Keys st={{k0,k1,k2,k3}};unsigned long long raw=0;
        for(unsigned j=0;j<64;++j) raw=advance(st,static_cast<unsigned long long>(base)+j);
        last_u=static_cast<unsigned>(raw);last_v=static_cast<unsigned>(raw>>32);
    }
    {
        Keys st={{k0,k1,k2,k3}};
        for(unsigned j=0;j<64;++j) {
        unsigned long long raw=advance(st,static_cast<unsigned long long>(base)+j);
        unsigned u=static_cast<unsigned>(raw),v=static_cast<unsigned>(raw>>32);
        if(j<63){u^=last_u;v^=last_v;}
        auto e=Edge{u&mask,v&mask};auto key=v2_key(e);unsigned h=v2_hash(key,slots-1),probe=0;
        for(;probe<slots;++probe,h=(h+1)&(slots-1)) {
            auto old=table[h];
            if(old==~0ULL) break;
            if(old==key) {
                unsigned index=atomicAdd(counter,1u);
                if(index<capacity) dst[index]={e.u,e.v,base+j};
                else atomicExch(error,1u);
                break;
            }
        }
        if(probe==slots) atomicExch(error,1u);
        }
    }
}
} // extern "C"

// Two-dimensional bucket generation constants.
// 64 U-buckets × 64 V-buckets = 4096 total 2D buckets.
// Magazine depth ≤ 32 so warp-0 can flush each magazine in one pass.
static constexpr unsigned GEN2D_U_BKTS = 64u;
static constexpr unsigned GEN2D_V_BKTS = 64u;
static constexpr unsigned GEN2D_MAG    = 24u;

extern "C" {
// Sweep all nonces for one U-bucket (u_target), staging matching edges by
// V-subbucket in shared-memory magazines before a coalesced global flush.
// Output: flat dst[bucket_2d * cap_2d + slot] where bucket_2d = u_target * GEN2D_V_BKTS + vb.
__global__ void tst_v2_gen2d_sweep(
    unsigned long long k0,unsigned long long k1,
    unsigned long long k2,unsigned long long k3,
    unsigned mask,unsigned edge_count,
    Edge* dst,unsigned* counts,unsigned cap_2d,
    unsigned u_local_bits,unsigned v_local_bits,
    unsigned u_target,unsigned* error)
{
    __shared__ Edge mags[GEN2D_V_BKTS][GEN2D_MAG];
    __shared__ unsigned mag_n[GEN2D_V_BKTS];
    unsigned t=threadIdx.x;
    for(unsigned vb=t;vb<GEN2D_V_BKTS;vb+=blockDim.x) mag_n[vb]=0;
    __syncthreads();

    unsigned nblock=blockIdx.x*blockDim.x+t;
    if(nblock<edge_count/64) {
        unsigned first=64*nblock;
        unsigned last_u,last_v;
        {Keys st={{k0,k1,k2,k3}};unsigned long long raw=0;
         for(unsigned j=0;j<64;++j) raw=advance(st,(unsigned long long)first+j);
         last_u=(unsigned)raw;last_v=(unsigned)(raw>>32);}
        {Keys st={{k0,k1,k2,k3}};
         for(unsigned j=0;j<64;++j) {
             unsigned long long raw=advance(st,(unsigned long long)first+j);
             unsigned u=(unsigned)raw,v=(unsigned)(raw>>32);
             if(j<63){u^=last_u;v^=last_v;}
             u&=mask;v&=mask;
             if((u>>u_local_bits)==u_target) {
                 unsigned vb=v>>v_local_bits;
                 unsigned slot=atomicAdd(mag_n+vb,1u);
                 if(slot<GEN2D_MAG) {
                     mags[vb][slot]={u,v};
                 } else {
                     // Magazine overflow: direct global write
                     unsigned b2d=u_target*GEN2D_V_BKTS+vb;
                     unsigned gs=atomicAdd(counts+b2d,1u);
                     if(gs<cap_2d) dst[(unsigned long long)b2d*cap_2d+gs]={u,v};
                     else atomicExch(error,1u);
                 }
             }
         }}
    }
    __syncthreads();

    // Warp 0 flushes each magazine to global memory in GEN2D_MAG-entry bursts.
    if(t<32) {
        for(unsigned vb=0;vb<GEN2D_V_BKTS;++vb) {
            unsigned n=mag_n[vb]<GEN2D_MAG ? mag_n[vb] : GEN2D_MAG;
            if(!n) continue;
            unsigned b2d=u_target*GEN2D_V_BKTS+vb;
            unsigned base=0;
            if(!t) base=atomicAdd(counts+b2d,n);
            base=__shfl_sync(0xffffffffu,base,0);
            if(t<n) {
                unsigned gs=base+t;
                if(gs<cap_2d) dst[(unsigned long long)b2d*cap_2d+gs]=mags[vb][t];
                else atomicExch(error,1u);
            }
        }
    }
}

// XOR-hash of all bucket-resident edges; launched with one block per bucket.
// Order-independent set fingerprint; accum must be pre-cleared to zero.
__global__ void tst_v2_xor_hash(const Edge* src,const unsigned* counts,
    unsigned cap,unsigned long long* accum)
{
    unsigned b=blockIdx.x;
    unsigned n=counts[b];if(n>cap) n=cap;
    for(unsigned j=threadIdx.x;j<n;j+=blockDim.x)
        atomicXor(accum,v2_key(src[(unsigned long long)b*cap+j]));
}
} // extern "C"
