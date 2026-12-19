// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/cuda_execution.hpp"
#include <cuda.h>
#include <algorithm>
#include <bit>
#include <chrono>
#include <utility>
#include "tst_cuda_ptx.hpp"
namespace tst::cuda {
namespace {
void checked(CUresult r,const char* op) {
    if(r==CUDA_SUCCESS) return;
    const char* name=nullptr; cuGetErrorName(r,&name);
    throw Error(r==CUDA_ERROR_OUT_OF_MEMORY ? ErrorCode::memory_limit : ErrorCode::driver,
                std::string(op)+": "+(name ? name : "CUDA error"),static_cast<int>(r));
}
class V2Executor final : public Executor {
public:
    V2Executor(const Workspace& w,const MemoryPlan& p,std::shared_ptr<CleanupStatus> c)
        : w_(w),p_(p),cleanup_(std::move(c)) {
        CUdevice dev{};int major=0,minor=0;
        checked(cuCtxGetDevice(&dev),"V2 device");
        checked(cuDeviceGetAttribute(&major,CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MAJOR,dev),"V2 major");
        checked(cuDeviceGetAttribute(&minor,CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MINOR,dev),"V2 minor");
        if(major!=8 || minor!=6 || major*10+minor<TST_CUDA_PTX_ARCH)
            throw Error(ErrorCode::invalid_device,"V2 feasibility prototype requires SM 8.6");
        checked(cuCtxGetCurrent(&context_),"V2 get context");
        if(!context_) throw Error(ErrorCode::driver,"V2 no current context at construction");
        try {
            checked(cuModuleLoadData(&module_,tst_cuda_ptx),"V2 module");
            checked(cuModuleGetFunction(&generate_,module_,"tst_v2_generate"),"V2 generate");
            checked(cuModuleGetFunction(&trim_,module_,"tst_v2_trim"),"V2 trim");
            checked(cuModuleGetFunction(&trim_warp_,module_,"tst_v2_trim_warp"),"V2 trim warp");
            checked(cuModuleGetFunction(&hash_,module_,"tst_v2_hash"),"V2 hash");
            checked(cuModuleGetFunction(&recover_,module_,"tst_v2_recover"),"V2 recover");
            checked(cuModuleGetFunction(&gen2d_sweep_,module_,"tst_v2_gen2d_sweep"),"V2 gen2d sweep");
            checked(cuModuleGetFunction(&gen2d_xhash_,module_,"tst_v2_xor_hash"),"V2 xor hash");
            checked(cuStreamCreate(&stream_,CU_STREAM_NON_BLOCKING),"V2 stream");
        } catch(...) { close();throw; }
        hash_table_=w_.degrees;
        counts_a_=hash_table_+8ULL*p_.hash_slots;
        counts_b_=counts_a_+4ULL*p_.buckets;
        error_=counts_b_+4ULL*p_.buckets;
    }
    ~V2Executor() override {close();}
    ExecutionTimings timings() const override {return timings_;}
    void begin_graph() override {
        sync();timings_={};
        src_=w_.edges;dst_=w_.alive;in_counts_=counts_a_;out_counts_=counts_b_;
        in_cap_=p_.capacity_a;out_cap_=p_.capacity_b;side_=0;live_=p_.edges;
        filtering_=recovering_=short_recovery_=deferred_trim_=false;
        checked(cuMemsetD32Async(counts_a_,0,2ULL*p_.buckets+1,stream_),"V2 reset counts/status");
    }
    void generate(const c29s::Keys& keys,unsigned begin,unsigned count) override {
        range(begin,count); keys_=keys;unsigned mask=p_.edges-1;
        void* args[]={&keys_[0],&keys_[1],&keys_[2],&keys_[3],&mask,&begin,&count,
                      &src_,&in_counts_,&in_cap_,&p_.local_bits,&error_};
        launch(generate_,(count/64+255)/256,args);
    }
    // Endpoint records already reside in the correct buckets. No dense array,
    // separate histogram, prefix scan, original-ID gather or alive map is needed.
    void clear_degrees(unsigned b,unsigned n) override {range(b,n);}
    void count_degrees(unsigned s,unsigned b,unsigned n) override {range(b,n);partition(s);}
    // Accumulate the full trim range across all chunks; issue one batched launch in counter().
    // The out_counts_ clear is issued eagerly so it precedes the deferred trim on the stream.
    void filter(unsigned s,unsigned begin,unsigned count) override {
        range(begin,count);partition(s);
        if(!begin) {
            checked(cuMemsetD32Async(out_counts_,0,p_.buckets,stream_),"V2 clear destination counts");
            filtering_=true;deferred_trim_=false;
        }
        unsigned width=1u<<p_.local_bits;
        unsigned first=(begin+width-1)/width,end=(begin+count+width-1)/width;
        if(first==end) return;
        deferred_trim_=true; // at least one non-empty range accumulated
    }
    void reset_counter() override {
        check_status();filtering_=recovering_=short_recovery_=deferred_trim_=false;
        checked(cuMemsetD32Async(w_.counter,0,1,stream_),"V2 reset counter");
    }
    unsigned counter() override {
        // Issue deferred trim: all buckets in one launch, avoiding empty late-bucket overhead.
        if(filtering_ && deferred_trim_) {
            // Tail passes (average live bucket population <=256): one warp per bucket.
            if(static_cast<unsigned long long>(live_)<=256ULL*p_.buckets) {
                void* args[]={&src_,&dst_,&in_counts_,&out_counts_,&in_cap_,&out_cap_,
                              &p_.local_bits,&side_,&p_.buckets,&error_,&w_.counter};
                launch(trim_warp_,(p_.buckets+7)/8,args);
            } else {
                unsigned zero=0;
                void* args[]={&src_,&dst_,&in_counts_,&out_counts_,&in_cap_,&out_cap_,
                              &p_.local_bits,&side_,&zero,&error_,&w_.counter};
                launch(trim_,p_.buckets,args);
            }
            deferred_trim_=false;
        }
        // Issue deferred hash build + full-range recover in two ordered stream launches.
        // Clear recovering_ before sync so a redundant counter() call cannot re-fire.
        bool do_recover=recovering_ && !short_recovery_;
        if(do_recover) {
            unsigned zero=0;
            void* hargs[]={&src_,&in_counts_,&in_cap_,&zero,&hash_table_,&p_.hash_slots,&error_};
            launch(hash_,p_.buckets,hargs);
            unsigned mask=p_.edges-1,all=p_.edges;
            void* rargs[]={&keys_[0],&keys_[1],&keys_[2],&keys_[3],&mask,&zero,&all,
                           &hash_table_,&p_.hash_slots,&w_.survivors,&p_.survivor_capacity,
                           &w_.counter,&error_};
            launch(recover_,(p_.edges/64+255)/256,rargs);
            recovering_=false;
        }
        check_status();unsigned count=0;copy(&count,w_.counter,4);
        if(filtering_) {
            if(count>live_) throw Error(ErrorCode::driver,"V2 trim population mismatch");
            live_-=count;std::swap(src_,dst_);std::swap(in_counts_,out_counts_);std::swap(in_cap_,out_cap_);
            side_^=1;filtering_=false;
        } else if(do_recover && count!=live_)
            throw Error(ErrorCode::driver,"V2 deferred recovery population mismatch");
        return count;
    }
    // On begin=0: set up recovery state and clear the hash table asynchronously.
    // Hash build and full-range recover are deferred to counter() as ordered stream launches.
    void compact(unsigned begin,unsigned count) override {
        range(begin,count);
        if(!begin) {
            recovering_=true;short_recovery_=live_>p_.survivor_capacity;
            if(short_recovery_) {
                checked(cuMemcpyHtoDAsync(w_.counter,&live_,4,stream_),"V2 oversized tail count");sync();return;
            }
            checked(cuMemsetD8Async(hash_table_,255,8ULL*p_.hash_slots,stream_),"V2 clear endpoint hash");
        }
        // All subsequent compact() chunks are no-ops; counter() issues hash+recover.
    }
    void read(std::span<algorithm::Survivor> records) override {
        if(records.size()>p_.survivor_capacity) throw Error(ErrorCode::invalid_request,"V2 survivor copy bound");
        check_status();copy(records.data(),w_.survivors,records.size_bytes());
    }
    // Run V2.2 1D generation and 2D sweep generation on the same keys; compare
    // XOR-hash fingerprints and total edge counts.  Uses w_.edges as the output
    // buffer for both passes (sequential, not simultaneous).
    // counts_b_ layout during gen2d: [0..buckets_2d*4) counts, [buckets_2d*4..+8) xor_accum.
    Gen2dResult validate_gen2d(const c29s::Keys& keys) override {
        // Phase 2F.1: two-dimensional 64×64 layout. Requires ≥4096 edges.
        // Push context only if not already current (called inside with_context from
        // on_solve_complete, so context is already set; push only for standalone callers).
        CUcontext current_ctx=nullptr; cuCtxGetCurrent(&current_ctx);
        const bool need_push=(current_ctx!=context_);
        if(need_push) checked(cuCtxPushCurrent(context_),"gen2d push context");
        struct CtxGuard { bool push; ~CtxGuard() noexcept { if(push){CUcontext c;cuCtxPopCurrent(&c);} } } ctx_guard{need_push};
        static constexpr unsigned U_BKTS = 64u, V_BKTS = 64u, BKTS2D = U_BKTS * V_BKTS;
        // shared mem = GEN2D_V_BKTS * GEN2D_MAG * 8 (Edges) + GEN2D_V_BKTS * 4 (counts)
        static constexpr unsigned SHMEM = 64u * 24u * 8u + 64u * 4u; // 12544 bytes
        if(p_.edges < BKTS2D) return {};
        unsigned edge_bits = static_cast<unsigned>(std::countr_zero(p_.edges));
        if(edge_bits < 6) return {};
        unsigned u_local_bits = edge_bits - 6; // u_bucket = u >> u_local_bits
        unsigned v_local_bits = edge_bits - 6;
        unsigned cap_2d = p_.edges / BKTS2D + p_.edges / BKTS2D / 8;
        if(static_cast<unsigned long long>(BKTS2D) * cap_2d * 8 > p_.edge_bytes) return {};
        // counts_b_ region: BKTS2D unsigned counts + 1 ull xor accumulator
        if(4ULL * BKTS2D + 8 > 4ULL * p_.buckets) return {}; // counts_b_ safety
        Address counts_2d = counts_b_;
        Address xor_accum = counts_b_ + 4ULL * BKTS2D;
        Gen2dResult r; r.supported = true; r.buckets_2d = BKTS2D; r.cap_2d = cap_2d;
        r.vram_bytes = static_cast<unsigned long long>(BKTS2D) * cap_2d * 8;
        // Keys copy: cuLaunchKernel args must not point to const data (MSVC).
        c29s::Keys k = keys;
        unsigned mask = p_.edges - 1;
        unsigned blocks_per_sweep = p_.edges / 64 / 256;
        // ---- Pass 1: 2D generation ----
        checked(cuMemsetD32Async(counts_2d,0,BKTS2D+2,stream_),"gen2d clear 2d counts+accum");
        checked(cuMemsetD32Async(error_,0,1,stream_),"gen2d clear error");
        sync();
        auto t0 = std::chrono::steady_clock::now();
        for(unsigned ub=0;ub<U_BKTS;++ub) {
            void* args[]={&k[0],&k[1],&k[2],&k[3],
                          &mask,&p_.edges,&w_.edges,&counts_2d,&cap_2d,
                          &u_local_bits,&v_local_bits,&ub,&error_};
            checked(cuLaunchKernel(gen2d_sweep_,blocks_per_sweep,1,1,256,1,1,
                                   SHMEM,stream_,args,nullptr),"gen2d sweep");
            if((ub & 15)==15) sync(); // sync every 16 sweeps (~1.6s) to stay under Windows TDR
        }
        // XOR-hash 2D output (256 threads per bucket-block)
        void* hargs[]={&w_.edges,&counts_2d,&cap_2d,&xor_accum};
        launch(gen2d_xhash_,BKTS2D,hargs);
        sync(); r.gen2d_seconds = std::chrono::duration<double>(
            std::chrono::steady_clock::now()-t0).count();
        // Read back 2D counts and hash
        {unsigned error=0;copy(&error,error_,4);
         if(error) throw Error(ErrorCode::driver,"gen2d overflow; graph discarded");}
        std::vector<unsigned> cnt2d(BKTS2D);
        copy(cnt2d.data(),counts_2d,4ULL*BKTS2D);
        for(auto c:cnt2d) r.gen2d_total_edges+=c;
        copy(&r.gen2d_xor_hash,xor_accum,8);
        // ---- Pass 2: V2.2 1D generation ----
        // w_.edges need not be cleared; V2.2 gen only reads slots it wrote via atomicAdd-ordered cursors.
        checked(cuMemsetD32Async(counts_a_,0,p_.buckets,stream_),"gen2d clear 1d counts");
        checked(cuMemsetD32Async(xor_accum,0,2,stream_),"gen2d clear xor accum v2");
        checked(cuMemsetD32Async(error_,0,1,stream_),"gen2d clear error v2");
        sync();
        t0 = std::chrono::steady_clock::now();
        {unsigned begin=0,count=p_.edges;
         void* args[]={&k[0],&k[1],&k[2],&k[3],
                       &mask,&begin,&count,
                       &w_.edges,&counts_a_,&p_.capacity_a,&p_.local_bits,&error_};
         launch(generate_,(count/64+255)/256,args);}
        // XOR-hash V2.2 1D output
        void* hargs2[]={&w_.edges,&counts_a_,&p_.capacity_a,&xor_accum};
        launch(gen2d_xhash_,p_.buckets,hargs2);
        sync(); r.v2_gen_seconds = std::chrono::duration<double>(
            std::chrono::steady_clock::now()-t0).count();
        {unsigned error=0;copy(&error,error_,4);
         if(error) throw Error(ErrorCode::driver,"gen2d V2.2 pass overflow; graph discarded");}
        std::vector<unsigned> cnt1d(p_.buckets);
        copy(cnt1d.data(),counts_a_,4ULL*p_.buckets);
        for(auto c:cnt1d) r.v2_total_edges+=c;
        copy(&r.v2_xor_hash,xor_accum,8);
        r.hashes_match = r.gen2d_xor_hash == r.v2_xor_hash;
        r.counts_match = r.gen2d_total_edges == r.v2_total_edges;
        return r;
    }
private:
    void range(unsigned b,unsigned n) const {
        if(!n || b>p_.edges || n>p_.edges-b || b%64 || n%64)
            throw Error(ErrorCode::invalid_request,"V2 aligned range required");
    }
    void partition(unsigned s) const {
        if(s!=side_) throw Error(ErrorCode::invalid_request,"V2 endpoint orientation mismatch");
    }
    void sync() {
        auto start=std::chrono::steady_clock::now();
        checked(cuStreamSynchronize(stream_),"V2 synchronize");pending_=0;++timings_.synchronizations;
        timings_.synchronization_seconds+=std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
    }
    void copy(void* dst,Address src,std::size_t size) {
        auto start=std::chrono::steady_clock::now();
        checked(cuMemcpyDtoH(dst,src,size),"V2 host copy");++timings_.transfers;
        timings_.transfer_seconds+=std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
    }
    void check_status() {
        sync();unsigned error=0;copy(&error,error_,4);
        if(error) throw Error(ErrorCode::driver,"V2 bucket/hash overflow; graph discarded");
    }
    void launch(CUfunction fn,unsigned blocks,void** args) {
        checked(cuLaunchKernel(fn,blocks,1,1,256,1,1,0,stream_,args,nullptr),"V2 launch");
        if(++pending_==32) sync();
    }
    void record(CUresult r) noexcept {
        if(r!=CUDA_SUCCESS) {cleanup_->last_native_error.store(static_cast<int>(r));cleanup_->failures.fetch_add(1);}
    }
    void close() noexcept {
        if(stream_) {record(cuStreamSynchronize(stream_));record(cuStreamDestroy(stream_));stream_=nullptr;}
        if(module_) {record(cuModuleUnload(module_));module_=nullptr;}
    }
    Workspace w_;MemoryPlan p_;std::shared_ptr<CleanupStatus> cleanup_;
    CUcontext context_=nullptr;
    CUmodule module_=nullptr;CUstream stream_=nullptr;
    CUfunction generate_{},trim_{},trim_warp_{},hash_{},recover_{},gen2d_sweep_{},gen2d_xhash_{};
    Address src_=0,dst_=0,in_counts_=0,out_counts_=0,counts_a_=0,counts_b_=0,error_=0,hash_table_=0;
    unsigned in_cap_=0,out_cap_=0,side_=0,live_=0,pending_=0;
    bool filtering_=false,recovering_=false,short_recovery_=false,deferred_trim_=false;
    c29s::Keys keys_{};ExecutionTimings timings_{};
};
}
std::unique_ptr<Executor> v2_executor(const Workspace& w,const MemoryPlan& p,std::shared_ptr<CleanupStatus> c) {
    return std::make_unique<V2Executor>(w,p,std::move(c));
}
}
