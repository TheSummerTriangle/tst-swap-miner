// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/cuda_execution.hpp"
#include "cuda_fake_driver.hpp"
#include "oracle.hpp"
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
using namespace tst;
using namespace tst::cuda;
using testing::FakeDriver;
extern "C" int tst_reduced_verify10(const std::uint8_t*, std::size_t, std::uint32_t, const std::uint32_t*);
extern "C" int tst_reduced_verify12(const std::uint8_t*, std::size_t, std::uint32_t, const std::uint32_t*);
namespace {
unsigned checks = 0;
void check(bool value, const char* message) { ++checks; if (!value) throw std::runtime_error(message); }
template<class F> void rejects(ErrorCode code, F f) {
    try { f(); } catch (const Error& error) { check(error.code() == code, "wrong solver error"); return; }
    throw std::runtime_error("expected solver error absent");
}
template<class F> void invalid(F f) {
    try { f(); } catch (const std::invalid_argument&) { ++checks; return; }
    throw std::runtime_error("invalid configuration accepted");
}
struct Trace {
    unsigned created = 0, destroyed = 0, generated = 0;
    std::uint32_t remaining = 0;
    bool reverse = true, duplicate = false, bad_endpoint = false, bad_proof = false, fail_launch = false;
    bool cleanup_error = false;
    std::function<void(std::string_view)> hook;
    void call(std::string_view name) { if (hook) hook(name); }
};
// Serial host emulator of GPU operations. Only reduced graphs; never native CUDA.
class EmulatedExecutor final : public Executor {
public:
    EmulatedExecutor(const MemoryPlan& plan, std::shared_ptr<Trace> trace, std::shared_ptr<CleanupStatus> cleanup)
        : plan_(plan), trace_(std::move(trace)), cleanup_(std::move(cleanup)),
          edges_(plan.edges), alive_(plan.edges), degrees_(plan.edges), survivors_(plan.survivor_capacity) {
        if (plan.edges > 4096) throw std::runtime_error("test emulator refuses large graphs");
        ++trace_->created;
    }
    ~EmulatedExecutor() override {
        ++trace_->destroyed;
        if (trace_->cleanup_error) { cleanup_->failures.fetch_add(1); cleanup_->last_native_error.store(700); }
    }
    void generate(const c29s::Keys& keys, std::uint32_t begin, std::uint32_t count) override {
        if (trace_->fail_launch) throw Error(ErrorCode::driver, "emulated launch failure", 700);
        for (auto base = begin; base < begin+count; base += 64)
            algorithm::generate_block({{keys[0],keys[1],keys[2],keys[3]}}, base, plan_.edges-1, edges_.data()+base);
        std::fill_n(alive_.begin()+begin, count, 1);
        ++trace_->generated; trace_->call("generate");
    }
    void clear_degrees(std::uint32_t begin, std::uint32_t count) override {
        std::fill_n(degrees_.begin()+begin, count, 0); trace_->call("clear");
    }
    void count_degrees(unsigned side, std::uint32_t begin, std::uint32_t count) override {
        for (auto e = begin; e < begin+count; ++e) if (alive_[e]) ++degrees_[algorithm::endpoint(edges_[e], side)];
        trace_->call("count");
    }
    void filter(unsigned side, std::uint32_t begin, std::uint32_t count) override {
        for (auto e = begin; e < begin+count; ++e)
            if (alive_[e] && !algorithm::retain(degrees_[algorithm::endpoint(edges_[e], side)])) {
                alive_[e] = 0; ++counter_;
            }
        trace_->call("filter");
    }
    void reset_counter() override { counter_ = 0; }
    std::uint32_t counter() override { return counter_; }
    void compact(std::uint32_t begin, std::uint32_t count) override {
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto e = trace_->reverse ? begin+count-i-1 : begin+i;
            if (alive_[e]) {
                const auto slot = counter_++;
                if (slot < plan_.survivor_capacity) survivors_[slot] = {edges_[e].u, edges_[e].v, e};
            }
        }
        trace_->remaining = counter_; trace_->call("compact");
    }
    void read(std::span<algorithm::Survivor> output) override {
        check(output.size() <= survivors_.size(), "survivor read overflow");
        std::copy_n(survivors_.begin(), output.size(), output.begin());
        if (trace_->duplicate && output.size() > 1) output[1].id = output[0].id;
        if (trace_->bad_endpoint && !output.empty()) output[0].u = plan_.edges;
        if (trace_->bad_proof) {
            // Keep a real reduced cycle's topology but assign unrelated original IDs.
            check(output.size() >= 32, "missing cycle for corruption test");
            for (std::uint32_t i = 0; i < output.size(); ++i)
                output[i] = {i < 32 ? i/2 : i-16, i < 32 ? ((i+1)%32)/2 : i-16, i};
        }
        trace_->call("read");
    }
private:
    MemoryPlan plan_;
    std::shared_ptr<Trace> trace_;
    std::shared_ptr<CleanupStatus> cleanup_;
    std::vector<algorithm::Edge> edges_;
    std::vector<std::uint8_t> alive_;
    std::vector<std::uint32_t> degrees_;
    std::vector<algorithm::Survivor> survivors_;
    std::uint32_t counter_ = 0;
};
struct Harness {
    std::shared_ptr<FakeDriver> driver = std::make_shared<FakeDriver>();
    std::shared_ptr<Trace> trace = std::make_shared<Trace>();
    SolverOptions options{};
    Harness() { options.reuse_resources=false; driver->vram = {512ULL*1024*1024, 1024ULL*1024*1024}; options.reserve_bytes = 1024; options.chunk_edges = 256; }
    CudaSolver solver() {
        return CudaSolver(options, driver, [trace=trace](const Workspace&, const MemoryPlan& plan, auto cleanup) {
            return std::make_unique<EmulatedExecutor>(plan, trace, std::move(cleanup));
        });
    }
    void clean() {
        check(driver->blocks.empty() && driver->retained == driver->released && driver->current == 77 &&
              driver->pushes == driver->pops && trace->created == trace->destroyed, "solver resource leak/context imbalance");
    }
};
void generation() {
    for (auto nonce : {0u, 0x01020304u, 0xffffffffu}) {
        auto job = solver::synthetic_job(0, nonce);
        const auto keys = c29s::derive_keys(job.pre_pow, nonce);
        for (auto bits : {10u, 29u}) {
            const auto mask = (1u << bits)-1;
            for (auto base : {0u, 64u, mask & ~63u}) {
                std::array<algorithm::Edge,64> edges;
                algorithm::generate_block({{keys[0],keys[1],keys[2],keys[3]}}, base, mask, edges.data());
                const auto reference = c29s::sipblock64(keys, base);
                for (unsigned i = 0; i < 64; ++i) {
                    const auto official = oracle::edge(keys, base+i);
                    check(reference[i] == official && edges[i].u == (static_cast<std::uint32_t>(official)&mask) &&
                          edges[i].v == (static_cast<std::uint32_t>(official>>32)&mask), "shared GPU arithmetic differs from Swap");
                }
            }
        }
    }
    check(!algorithm::retain(0) && !algorithm::retain(1) && algorithm::retain(2) && algorithm::retain(0xffffffffu),
          "leaf retention predicate");
}
void solutions() {
    for (auto bits : {10u, 12u}) {
        Harness h;
        auto job = solver::synthetic_job(0, bits == 10 ? 18 : 0, {bits}); job.identity.generation = 7;
        solver::Limits limits; limits.work_steps = 8'000'000;
        auto gpu = h.solver();
        const auto first = gpu.solve(job, limits);
        check(first.status == solver::Status::complete && first.statistics.graphs_completed == 1 &&
              first.statistics.edges_generated == (1u<<bits), "emulated pipeline incomplete");
        const auto reference = solver::CpuReferenceSolver{}.solve(job, limits);
        check(reference.status == solver::Status::complete && first.candidates == reference.candidates,
              "trimming/recovery changed CPU reference solution set");
        if (bits == 10) check(!first.candidates.empty(), "known reduced positive missed");
        for (const auto& candidate : first.candidates) {
            check(candidate.identity == job.identity && candidate.nonce == job.nonce, "stale identity/nonce");
            const auto code = bits == 10 ? tst_reduced_verify10(job.pre_pow.data(), job.pre_pow.size(), job.nonce, candidate.edges.data())
                : tst_reduced_verify12(job.pre_pow.data(), job.pre_pow.size(), job.nonce, candidate.edges.data());
            check(code == 0 && solver::validate_candidate(job,candidate) == c29s::Error::ok, "reduced independent oracle rejected");
        }
        h.trace->reverse = false;
        const auto repeat = gpu.solve(job, limits);
        check(first.candidates == repeat.candidates && first.statistics.work_steps == repeat.statistics.work_steps,
              "atomic ordering changed deterministic output");
        check(first.statistics.trim_passes > 0 && first.statistics.elapsed_seconds > 0 &&
              first.statistics.generation_seconds > 0 && first.statistics.trimming_seconds > 0 &&
              first.statistics.recovery_seconds > 0 && first.statistics.workspace_peak_bytes <= gpu.memory_required(job.graph,limits),
              "bad stage/payload counters");
        h.clean();
    }
}
void bounds() {
    Harness h;
    const auto job = solver::synthetic_job(0,18);
    auto gpu = h.solver();
    solver::Limits limit;
    limit.memory_bytes = gpu.memory_required(job.graph,limit)-1;
    auto r = gpu.solve(job, limit);
    check(r.status == solver::Status::memory_limit && h.driver->initialized == 0, "host/device memory preflight initialized GPU");
    limit = {}; limit.work_steps = 1023; r = gpu.solve(job,limit);
    check(r.status == solver::Status::work_limit && h.driver->initialized == 0, "work preflight initialized GPU");
    r = gpu.solve(solver::synthetic_job(0,0,{29}));
    check(r.status == solver::Status::memory_limit && r.statistics.graphs_started == 0, "full-size preflight ran work");
    const auto plan = memory_plan({29}, {}, {});
    check(plan.device_bytes == 13ULL*(1u<<29)+12ULL*262144+4 && plan.total_bytes() < 8ULL*1024*1024*1024,
          "dense mainnet plan arithmetic");
    limit = {}; limit.work_steps = 1024; r = gpu.solve(job,limit);
    check(r.status == solver::Status::work_limit && r.statistics.edges_generated == 1024 && !r.statistics.graphs_completed,
          "partial generation/trim counted complete"); h.clean();
    SolverOptions bucket_options; bucket_options.bucketed_trimming=true;
    const auto bucket_plan=memory_plan({29},{},bucket_options);
    check(bucket_plan.buckets==131072 && bucket_plan.degree_bytes==4ULL*(1u<<29)+1050636 &&
          bucket_plan.device_bytes==plan.device_bytes+1050636,"bucket memory bound arithmetic");
    bucket_options.endpoint_locality=true; bucket_options.bucketed_trimming=false;
    const auto endpoint_plan=memory_plan({29},{},bucket_options);
    check(endpoint_plan.device_bytes==bucket_plan.device_bytes+2ULL*(1u<<29) && endpoint_plan.total_bytes()<8589934592ULL,
          "direct endpoint plan escaped its 8 GiB payload bound");
    bucket_options.endpoint_locality=false; bucket_options.fused_rebucket=true;
    const auto fused_plan=memory_plan({29},{},bucket_options);
    check(fused_plan.endpoint_locality && fused_plan.fused_rebucket &&
          fused_plan.device_bytes==endpoint_plan.device_bytes+4ULL*endpoint_plan.buckets &&
          fused_plan.total_bytes()<8589934592ULL,"fused histogram memory bound");
    SolverOptions v2; v2.v2=true;
    const auto vp=memory_plan({29},{},v2);
    check(vp.v2 && vp.buckets==32768 && vp.capacity_a==18431 && vp.capacity_b==12287 &&
          vp.edge_bytes==4831576064ULL && vp.alive_bytes==3220963328ULL &&
          vp.total_bytes()<8589934592ULL,"V2 ping-pong memory bound");
    v2.fused_rebucket=true;invalid([&] {memory_plan({29},{},v2);});
    h.options.v2=true;
    limit={};limit.memory_bytes=h.solver().memory_required(job.graph,limit)-1;
    check(h.solver().solve(job,limit).status==solver::Status::memory_limit,"V2 escaped memory preflight");
    h.options.v2=false;
    h.options.endpoint_locality=true;
    limit={}; limit.memory_bytes=h.solver().memory_required(job.graph,limit)-1;
    check(h.solver().solve(job,limit).status==solver::Status::memory_limit,"endpoint plane escaped memory budget");
    h.options.endpoint_locality=false;
    h.options.bucketed_trimming=true;
    limit={}; limit.memory_bytes=h.solver().memory_required(job.graph,limit)-1;
    check(h.solver().solve(job,limit).status==solver::Status::memory_limit,"bucket metadata escaped memory budget");
    h.options.bucketed_trimming=false;
    h.options.survivor_capacity = 1; r = h.solver().solve(job);
    check(r.status == solver::Status::memory_limit && r.statistics.survivors > 1 && !r.statistics.graphs_completed && r.candidates.empty(),
          "survivor overflow silently truncated"); h.clean();
    // Solution limit (supervisor, 2026-12-11): up to max_solutions publish; only more halts.
    h.options.survivor_capacity = 1024; limit = {}; limit.max_solutions = 1;
    r = h.solver().solve(job,limit); // exactly 1 solution
    check(r.status == solver::Status::complete && r.candidates.size() == 1 && r.statistics.graphs_completed,
          "graph with exactly max_solutions solutions did not publish"); h.clean();
    const auto two = solver::synthetic_job(0,80); // exactly 2 solutions (CPU reference)
    r = h.solver().solve(two,limit);
    check(r.status == solver::Status::solution_limit && r.candidates.size() == 2 && !r.statistics.graphs_completed,
          "solution cap counted complete"); h.clean();
    limit.max_solutions = 2; r = h.solver().solve(two,limit);
    check(r.status == solver::Status::complete && r.candidates.size() == 2 && r.statistics.graphs_completed,
          "graph at the solution limit did not publish"); h.clean();
    auto bad = job; bad.pre_pow.resize(252); invalid([&] { gpu.solve(bad); });
    invalid([&] { gpu.memory_required({30}, {}); });
    h.options.chunk_edges = 65; invalid([&] { h.solver(); });
    h.options.chunk_edges = 256; h.options.trim_rounds = 0; invalid([&] { h.solver(); });
}
void cancellation_and_faults() {
    const auto job = solver::synthetic_job(0,18);
    for (const auto* stage : {"before", "generate", "count", "filter", "compact", "read"}) {
        Harness h; std::stop_source stop;
        if (std::string_view(stage) == "before") stop.request_stop();
        h.trace->hook = [&](auto name) { if (name == stage) stop.request_stop(); };
        const auto r = h.solver().solve(job, {}, stop.get_token());
        check(r.status == solver::Status::cancelled && r.candidates.empty() && !r.statistics.graphs_completed,
              "cancel/stale job produced candidates/completion"); h.clean();
    }
    for (unsigned mode = 0; mode < 5; ++mode) {
        Harness h;
        h.trace->fail_launch = mode == 0; h.trace->duplicate = mode == 1;
        h.trace->bad_endpoint = mode == 2; h.trace->cleanup_error = mode == 3; h.trace->bad_proof = mode == 4;
        rejects(ErrorCode::driver, [&] { h.solver().solve(job); }); h.clean();
        h.trace->fail_launch = h.trace->duplicate = h.trace->bad_endpoint = h.trace->cleanup_error = h.trace->bad_proof = false;
        check(h.solver().solve(job).status == solver::Status::complete, "fresh session did not recover after failure"); h.clean();
    }
}
// Pipelined tail: one park per completed solve, bounded depth, host-buffer
// handoff, harvest contract, cancellation, fault reporting and drain behavior.
void pipelined_tail() {
    // Equality with the CPU reference and the synchronous path, positive and
    // solution-free graphs, work accounting merged across the tail.
    for (auto bits : {10u, 12u}) {
        Harness h; h.options.pipelined_tail=true;
        auto gpu=h.solver();
        for (auto nonce : {0u, 1u, bits==10 ? 18u : 0u}) {
            auto job=solver::synthetic_job(0,nonce,{bits}); job.identity.generation=nonce;
            solver::Limits limits; limits.work_steps=8'000'000;
            const auto control=solver::CpuReferenceSolver{}.solve(job,limits);
            const auto result=gpu.solve(job,limits);
            check(result.status==solver::Status::complete && result.candidates.empty() &&
                  result.statistics.graphs_completed==1,
                  "pipelined solve returned synchronous candidates or missed completion");
            auto outcome=gpu.take_pending_tail();
            check(outcome.valid && outcome.identity==job.identity && outcome.nonce==job.nonce,
                  "pipelined tail lost job identity/nonce");
            check(outcome.status==solver::Status::complete && outcome.candidates==control.candidates,
                  "pipelined tail candidates differ from CPU reference");
            check(result.statistics.work_steps+outcome.work_steps>=result.statistics.survivors,
                  "pipelined work accounting lost the search steps");
            check(outcome.cpu_recovery_seconds>0 || !outcome.candidates.empty() || result.statistics.survivors==0,
                  "pipelined tail clock missing");
        }
        gpu.release_resources(); h.clean();
    }
    // Zero-survivor graphs park a trivial completed tail: uniform harvest.
    {
        Harness h; h.options.pipelined_tail=true;
        auto gpu=h.solver();
        bool zero_seen=false;
        for (auto nonce : {0u,1u,2u,3u}) {
            auto job=solver::synthetic_job(0,nonce,{6});
            const auto result=gpu.solve(job);
            check(result.status==solver::Status::complete,"zero-survivor probe graph failed");
            auto outcome=gpu.take_pending_tail();
            check(outcome.valid && outcome.status==solver::Status::complete && outcome.candidates.empty(),
                  "trivial zero-survivor tail not harvestable");
            if (!result.statistics.survivors) {
                zero_seen=true;
                const auto reference=solver::CpuReferenceSolver{}.solve(job);
                check(reference.candidates.empty(),"CPU reference disagreed about a survivor-free graph");
            }
        }
        check(zero_seen,"no survivor-free graph found for the trivial-tail path");
        gpu.release_resources(); h.clean();
    }
    // Harvest contract: pipeline rejections are fail-closed, FIFO invariants hold.
    {
        Harness h; h.options.pipelined_tail=true;
        auto gpu=h.solver();
        check(!gpu.take_pending_tail().valid,"take without a parked tail returned an outcome");
        const auto job=solver::synthetic_job(0,18);
        gpu.solve(job); gpu.solve(job);
        rejects(ErrorCode::invalid_request,[&] { gpu.solve(job); }); // two outcomes unharvested
        auto first=gpu.take_pending_tail();
        auto second=gpu.take_pending_tail();
        check(first.valid && second.valid && first.nonce==job.nonce && second.nonce==job.nonce &&
              first.candidates==second.candidates,"FIFO harvest order or content broke");
        check(!gpu.take_pending_tail().valid,"harvested tails were not removed from the slot");
        gpu.release_resources(); h.clean();
    }
    // Solution limit keeps the found proof and reports the halt status.
    {
        Harness h; h.options.pipelined_tail=true;
        auto gpu=h.solver();
        solver::Limits limits; limits.max_solutions=1;
        const auto job=solver::synthetic_job(0,80); // exactly 2 solutions: one more than the limit
        check(gpu.solve(job,limits).status==solver::Status::complete,"solution-cap pipelined solve incomplete");
        auto outcome=gpu.take_pending_tail();
        check(outcome.valid && outcome.status==solver::Status::solution_limit && outcome.candidates.size()==2,
              "pipelined solution cap did not retain the proofs");
        for (const auto& c : outcome.candidates)
            check(solver::validate_candidate(job,c)==c29s::Error::ok,"solution-capped pipelined proof failed validation");
        gpu.release_resources(); h.clean();
    }
    // Cancellation: pre-fired tokens never park; stops after the park
    // invalidate the search at the worker or at harvest, deterministically.
    {
        Harness h; h.options.pipelined_tail=true;
        auto gpu=h.solver();
        const auto job=solver::synthetic_job(0,18);
        std::stop_source stale; stale.request_stop();
        const auto cancelled=gpu.solve(job,{},stale.get_token());
        check(cancelled.status==solver::Status::cancelled && cancelled.candidates.empty() &&
              !gpu.take_pending_tail().valid,"pre-cancelled pipelined graph parked a tail");
        std::stop_source running;
        check(gpu.solve(job,{},running.get_token()).status==solver::Status::complete,
              "pipelined graph for late cancellation failed");
        running.request_stop();
        auto outcome=gpu.take_pending_tail();
        check(outcome.valid && outcome.status==solver::Status::cancelled && outcome.candidates.empty(),
              "late cancellation did not invalidate the parked tail");
        gpu.release_resources(); h.clean();
    }
    // Deferred driver faults: reported at harvest, no proof published, and the
    // poisoned cache is never reused by a later graph.
    for (unsigned mode=0;mode<3;++mode) {
        Harness h; h.options.pipelined_tail=true; h.options.reuse_resources=true;
        h.trace->duplicate = mode==0; h.trace->bad_endpoint = mode==1; h.trace->bad_proof = mode==2;
        auto gpu=h.solver();
        const auto job=solver::synthetic_job(0,18);
        check(gpu.solve(job).status==solver::Status::complete,"faulted pipelined graph failed its GPU stages");
        auto outcome=gpu.take_pending_tail();
        check(outcome.valid && outcome.driver_error && outcome.candidates.empty() && !outcome.message.empty(),
              "deferred survivor corruption was not reported fail-closed");
        h.trace->duplicate=h.trace->bad_endpoint=h.trace->bad_proof=false;
        const auto fresh=gpu.solve(job);
        check(fresh.status==solver::Status::complete && !fresh.statistics.resources_reused,
              "poisoned resources were reused after a corrupt tail");
        auto clean_outcome=gpu.take_pending_tail();
        check(clean_outcome.valid && !clean_outcome.driver_error &&
              clean_outcome.candidates==solver::CpuReferenceSolver{}.solve(job).candidates,
              "fresh pipelined graph after corruption produced a wrong tail");
        gpu.release_resources(); h.clean();
    }
    // A solve in flight serializes tail harvests exactly like other calls.
    {
        Harness h; h.options.pipelined_tail=true;
        auto gpu=h.solver();
        h.trace->hook=[&](auto stage) {
            if (stage=="filter") rejects(ErrorCode::invalid_request,[&] { gpu.take_pending_tail(); });
        };
        check(gpu.solve(solver::synthetic_job(0,18)).status==solver::Status::complete,
              "concurrent-take guard broke the guarded solve");
        h.trace->hook={}; gpu.release_resources(); h.clean();
    }
    // Destruction with an unharvested tail joins the worker and stays balanced.
    {
        Harness h; h.options.pipelined_tail=true;
        {
            auto gpu=h.solver();
            check(gpu.solve(solver::synthetic_job(0,18)).status==solver::Status::complete,
                  "tail-drain destruction setup failed");
        }
        h.clean();
    }
}
void persistent_resources() {
    Harness h; h.options.reuse_resources=true;
    auto gpu=h.solver();
    auto a=solver::synthetic_job(0,18); a.identity.generation=1;
    auto b=solver::synthetic_job(1,19); b.identity.generation=2;
    const bool reuse=!std::getenv("TST_CUDA_NO_PERSISTENCE");
    for (unsigned i=0;i<3;++i) {
        const auto& job=i==1 ? b : a;
        const auto r=gpu.solve(job);
        check(r.status==solver::Status::complete && r.candidates==solver::CpuReferenceSolver{}.solve(job).candidates,
              "reused emulated graph leaked identity/edge state");
        check(r.statistics.resources_reused==(reuse && i>0),"resource reuse selection failed");
    }
    check(h.trace->created==(reuse ? 1u : 3u) && h.driver->allocations==(reuse ? 5 : 15),"persistent resource allocation count");
    std::stop_source stale; stale.request_stop();
    auto r=gpu.solve(b,{},stale.get_token());
    check(r.status==solver::Status::cancelled && r.candidates.empty(),"cached pre-cancel emitted stale proof");
    h.clean();
    check(!gpu.solve(a).statistics.resources_reused,"pre-cancel cache was retained");
    std::stop_source queued;
    h.trace->hook=[&](auto stage) { if (stage=="count") queued.request_stop(); };
    r=gpu.solve(b,{},queued.get_token());
    check(r.status==solver::Status::cancelled && !r.statistics.graphs_completed && r.candidates.empty(),"queued cached cancellation failed");
    h.trace->hook={}; h.clean();
    r=gpu.solve(a);
    check(r.status==solver::Status::complete && !r.statistics.resources_reused,"cancelled resource state was reused");
    solver::Limits small; small.memory_bytes=1;
    r=gpu.solve(b,small);
    check(r.status==solver::Status::memory_limit && !r.statistics.graphs_started,"cached memory preflight bypassed"); h.clean();
    check(gpu.solve(a).status==solver::Status::complete,"fresh graph failed after cached limit");
    check(gpu.solve(solver::synthetic_job(0,0,{12})).status==solver::Status::complete,"resource resize failed");
    gpu.release_resources(); h.clean();
    h.trace->hook=[&](auto stage) {
        if (stage=="generate") rejects(ErrorCode::invalid_request,[&] { gpu.solve(b); });
    };
    check(gpu.solve(a).status==solver::Status::complete,"single-worker serialization failed");
    h.trace->hook={}; gpu.release_resources(); h.clean();
    if (reuse) {
        check(gpu.solve(a).status==solver::Status::complete,"cached cleanup-error setup failed");
        h.trace->cleanup_error=true;
        rejects(ErrorCode::driver,[&] { gpu.release_resources(); });
        h.trace->cleanup_error=false; h.clean();
        check(gpu.solve(a).status==solver::Status::complete,"fresh session failed after cached cleanup error");
        gpu.release_resources(); h.clean();
        h.trace->hook=[&](auto stage) { if (stage=="read") h.driver->pop_error=700; };
        rejects(ErrorCode::driver,[&] { gpu.solve(a); });
        h.trace->hook={}; h.driver->pop_error=0; h.clean();
    }
}
// Exercise cancellation after completed generation or queued trimming work.
class CancelNativeWork final : public Executor {
public:
    CancelNativeWork(std::unique_ptr<Executor> inner, std::stop_source& stop, unsigned stage, bool& packed, bool* armed=nullptr, std::vector<algorithm::Survivor>* capture=nullptr)
        : inner_(std::move(inner)), stop_(stop), stage_(stage), packed_(packed), armed_(armed), capture_(capture) {}
    void begin_graph() override { inner_->begin_graph(); }
    ExecutionTimings timings() const override { return inner_->timings(); }
    void generate(const c29s::Keys& k, std::uint32_t b, std::uint32_t n) override {
        inner_->generate(k,b,n); if (armed() && stage_ == 0) stop_.request_stop();
    }
    void clear_degrees(std::uint32_t b,std::uint32_t n) override { inner_->clear_degrees(b,n); }
    void count_degrees(unsigned s,std::uint32_t b,std::uint32_t n) override { inner_->count_degrees(s,b,n); if (armed() && (stage_ == 1 || (stage_ == 3 && packed_))) stop_.request_stop(); }
    void filter(unsigned s,std::uint32_t b,std::uint32_t n) override { inner_->filter(s,b,n); if(armed() && stage_==4) stop_.request_stop(); }
    void reset_counter() override { inner_->reset_counter(); }
    std::uint32_t counter() override { return inner_->counter(); }
    void compact(std::uint32_t b,std::uint32_t n) override { inner_->compact(b,n); if(armed() && stage_==5) stop_.request_stop(); }
    std::uint64_t compaction_work(std::uint32_t live) const override { return inner_->compaction_work(live); }
    void trim_round_done(std::uint32_t live, std::uint32_t chunk, std::stop_token stop) override {
        bool packs = inner_->compaction_work(live) != 0;
        inner_->trim_round_done(live,chunk,stop);
        if (packs) { packed_=true; if(armed() && stage_==2) stop_.request_stop(); }
    }
    void read(std::span<algorithm::Survivor> output) override {
        inner_->read(output); if(capture_) capture_->assign(output.begin(),output.end());
    }
private:
    std::unique_ptr<Executor> inner_;
    std::stop_source& stop_;
    unsigned stage_;
    bool& packed_;
    bool* armed_;
    std::vector<algorithm::Survivor>* capture_;
    bool armed() const { return !armed_ || *armed_; }
};
// Inspect exact survivor IDs/endpoints after every native partition, before
// CPU cycle recovery can hide a classification error on an acyclic component.
class DifferentialNative final : public Executor {
public:
    DifferentialNative(std::unique_ptr<Executor> inner, const MemoryPlan& plan, bool overflow=false, bool counts_only=false)
        : inner_(std::move(inner)), edges_(plan.edges), alive_(plan.edges,1), overflow_(overflow), counts_only_(counts_only), v2_(plan.v2) {
        if (plan.edges > (counts_only ? 1u<<21 : 16384u) || (!counts_only && plan.survivor_capacity < plan.edges))
            throw std::runtime_error("differential test requires bounded complete survivor storage");
    }
    void begin_graph() override {
        inner_->begin_graph(); std::fill(alive_.begin(),alive_.end(),1); filtering_=false; side_=0;
    }
    ExecutionTimings timings() const override { return inner_->timings(); }
    void generate(const c29s::Keys& k, std::uint32_t b, std::uint32_t n) override {
        inner_->generate(k,b,n);
        if(v2_ && overflow_ && b+n==edges_.size()) inner_->generate(k,b,n);
        for (auto i=b;i<b+n;i+=64)
            algorithm::generate_block({{k[0],k[1],k[2],k[3]}},i,static_cast<unsigned>(edges_.size()-1),edges_.data()+i);
    }
    void clear_degrees(std::uint32_t b,std::uint32_t n) override { inner_->clear_degrees(b,n); }
    void count_degrees(unsigned s,std::uint32_t b,std::uint32_t n) override {
        inner_->count_degrees(s,b,n);
        if (overflow_ && !v2_ && !s && b+n==edges_.size()) {
            // Duplicate a scatter tail without rebuilding histogram capacity.
            // Every duplicate reservation must be bounded and reported.
            inner_->count_degrees(s,b ? b : 64,b ? n : n-64);
        }
    }
    void filter(unsigned s,std::uint32_t b,std::uint32_t n) override {
        inner_->filter(s,b,n); side_=s; filtering_=true;
    }
    void reset_counter() override { inner_->reset_counter(); }
    std::uint32_t counter() override {
        const auto result=inner_->counter();
        if (!filtering_) return result;
        filtering_=false;
        std::vector<unsigned> degree(edges_.size());
        for (unsigned id=0;id<edges_.size();++id)
            if (alive_[id]) ++degree[algorithm::endpoint(edges_[id],side_)];
        unsigned removed=0;
        for (unsigned id=0;id<edges_.size();++id)
            if (alive_[id] && degree[algorithm::endpoint(edges_[id],side_)]<2) { alive_[id]=0; ++removed; }
        if (counts_only_) {
            check(result==removed,"multi-group bucket scan changed partition population");
            return result;
        }
        inner_->reset_counter();
        inner_->compact(0,static_cast<unsigned>(edges_.size()));
        const auto count=inner_->counter();
        check(result==removed && count==std::count(alive_.begin(),alive_.end(),1),"native partition population differs from exact CPU peeling");
        std::vector<algorithm::Survivor> records(count);
        if (count) inner_->read(records);
        std::sort(records.begin(),records.end(),[](auto a,auto b) { return a.id<b.id; });
        unsigned slot=0;
        bool same=true;
        for (unsigned id=0;id<edges_.size();++id) if (alive_[id]) {
            const auto r=records[slot++];
            same &= r.id==id && r.u==edges_[id].u && r.v==edges_[id].v;
        }
        check(same,"native partition changed exact survivor IDs/endpoints");
        return result;
    }
    void compact(std::uint32_t b,std::uint32_t n) override { inner_->compact(b,n); }
    std::uint64_t compaction_work(std::uint32_t live) const override { return inner_->compaction_work(live); }
    void trim_round_done(std::uint32_t live,std::uint32_t chunk,std::stop_token stop) override {
        inner_->trim_round_done(live,chunk,stop);
    }
    void read(std::span<algorithm::Survivor> output) override { inner_->read(output); }
private:
    std::unique_ptr<Executor> inner_;
    std::vector<algorithm::Edge> edges_;
    std::vector<std::uint8_t> alive_;
    unsigned side_=0;
    bool filtering_=false, overflow_=false, counts_only_=false, v2_=false;
};
// Opt-in native reduced test only. Never registered with CTest, never full-size.
void native_reduced(int ordinal) {
    if (!kernels_built()) throw Error(ErrorCode::not_built, "Native CUDA test requires a toolkit build");
    std::stop_source stop;
    std::jthread deadline([&](std::stop_token token) {
        std::mutex mutex; std::condition_variable_any condition; std::unique_lock lock(mutex);
        condition.wait_for(lock, token, std::chrono::seconds(30), [] { return false; });
        if (!token.stop_requested()) stop.request_stop();
    });
    SolverOptions options; options.v2=std::getenv("TST_CUDA_TEST_V2")!=nullptr; options.ordinal = ordinal; options.fused_rebucket=std::getenv("TST_CUDA_TEST_FUSED")!=nullptr; options.bucketed_trimming=std::getenv("TST_CUDA_TEST_BUCKETED")!=nullptr; options.endpoint_locality=std::getenv("TST_CUDA_TEST_ENDPOINT")!=nullptr; options.chunk_edges = std::getenv("TST_CUDA_TEST_WIDE_CHUNKS") ? 1u << 20 : 256;
    CudaSolver gpu(options,native_driver(),[](const Workspace& w,const MemoryPlan& p,auto cleanup) {
        return std::make_unique<DifferentialNative>(native_executor(w,p,cleanup),p);
    });
    for (auto bits : {10u, 12u, 14u}) for (unsigned seed : {0u, 1u}) {
        auto job = solver::synthetic_job(seed, bits == 10 ? 18 : 0, {bits}); job.identity.generation = 7;
        solver::Limits limits; limits.work_steps = 8'000'000;
        const auto result = gpu.solve(job, limits, stop.get_token());
        const auto reference = solver::CpuReferenceSolver{}.solve(job, limits);
        check(result.status == solver::Status::complete && result.statistics.graphs_completed == 1,
              "native reduced did not complete within bounds/deadline");
        check(result.candidates == reference.candidates, "native reduced result differs from CPU reference");
        check(result.statistics.resources_reused==(seed==1 && !std::getenv("TST_CUDA_NO_PERSISTENCE")),
              "native resource reuse/resize selection failed");
        if (bits == 10 && seed == 0) check(!result.candidates.empty(), "native reduced known positive missed");
        for (const auto& c : result.candidates) {
            const auto code = bits == 10 ? tst_reduced_verify10(job.pre_pow.data(), job.pre_pow.size(), job.nonce, c.edges.data())
                : bits == 12 ? tst_reduced_verify12(job.pre_pow.data(), job.pre_pow.size(), job.nonce, c.edges.data()) : 0;
            check(code == 0 && solver::validate_candidate(job,c) == c29s::Error::ok, "native reduced oracle rejected proof");
        }
    }
    gpu.release_resources();
    if(options.v2) {
        CudaSolver overflow(options,native_driver(),[](const Workspace& w,const MemoryPlan& p,auto cleanup) {
            return std::make_unique<DifferentialNative>(native_executor(w,p,cleanup),p,true);
        });
        rejects(ErrorCode::driver,[&] {overflow.solve(solver::synthetic_job(0,18),{},stop.get_token());});
        overflow.release_resources();
        // Force independent destination and hash failures inside valid larger
        // allocations. Each path must report failure rather than clamp/drop.
        for(bool hash_failure : {false,true}) {
            CudaSolver injected(options,native_driver(),[=](const Workspace& w,const MemoryPlan& p,auto cleanup) {
                auto fault=p;
                if(hash_failure) fault.hash_slots=1; else fault.capacity_b=1;
                return native_executor(w,fault,cleanup);
            });
            rejects(ErrorCode::driver,[&] {injected.solve(solver::synthetic_job(0,18),{},stop.get_token());});
            injected.release_resources();
        }
        auto small=options;small.survivor_capacity=1;
        CudaSolver tail(small);
        const auto r=tail.solve(solver::synthetic_job(0,18));
        check(r.status==solver::Status::memory_limit && r.statistics.survivors>1 &&
              r.candidates.empty() && !r.statistics.graphs_completed,"V2 tail overflow silently lost edges");
        tail.release_resources();
        // Multiple input/output buckets, uneven loop tails and both orientations.
        auto medium=options;medium.trim_rounds=2;medium.survivor_capacity=262144;
        CudaSolver cross(medium,native_driver(),[](const Workspace& w,const MemoryPlan& p,auto cleanup) {
            return std::make_unique<DifferentialNative>(native_executor(w,p,cleanup),p,false,true);
        });
        const auto m=cross.solve(solver::synthetic_job(1,0,{18}),{32ULL*1024*1024,8000000,16},stop.get_token());
        check(m.status==solver::Status::complete && m.statistics.trim_passes==4,"V2 multi-bucket orientations failed");
        cross.release_resources();
    }
    if (options.bucketed_trimming || options.endpoint_locality || options.fused_rebucket) {
        CudaSolver overflow(options,native_driver(),[](const Workspace& w,const MemoryPlan& p,auto cleanup) {
            return std::make_unique<DifferentialNative>(native_executor(w,p,cleanup),p,true);
        });
        rejects(ErrorCode::driver,[&] { overflow.solve(solver::synthetic_job(0,18),{},stop.get_token()); });
        overflow.release_resources();
        // 512 buckets cross a scan-group boundary; both groups are populated.
        // Stop at the explicit survivor cap after two passes, before CPU DFS.
        auto medium_options=options; medium_options.trim_rounds=1; medium_options.survivor_capacity=1;
        medium_options.chunk_edges=1u<<20;
        CudaSolver medium(medium_options,native_driver(),[](const Workspace& w,const MemoryPlan& p,auto cleanup) {
            return std::make_unique<DifferentialNative>(native_executor(w,p,cleanup),p,false,true);
        });
        const auto mid=medium.solve(solver::synthetic_job(0,0,{21}),{64ULL*1024*1024,20000000,16},stop.get_token());
        check(mid.status==solver::Status::memory_limit && mid.statistics.trim_passes==2 && mid.statistics.survivors>1,
              "multi-group scan test failed to reach bounded recovery stop");
        medium.release_resources();
    }
    auto cleanup = std::make_shared<CleanupStatus>();
    auto driver = native_driver();
    {
        Session session(driver,ordinal,{1024,512ULL*1024*1024},{},cleanup);
        auto buffer = session.allocate(1024);
        check(buffer.size()==1024, "native bounded allocation failed");
        rejects(ErrorCode::memory_limit,[&] { session.allocate(1); });
    }
    check(cleanup->failures.load()==0, "native buffer/context cleanup failure");
    for (unsigned stage : (options.v2 ? std::vector<unsigned>{0,1,4,5} : std::vector<unsigned>{0,1,2,3,4})) {
        bool packed=false;
        std::stop_source stale;
        CudaSolver cancellable(options,driver,[&](const Workspace& w,const MemoryPlan& p,auto errors) {
            return std::make_unique<CancelNativeWork>(native_executor(w,p,errors),stale,stage,packed);
        });
        auto cancelled = cancellable.solve(solver::synthetic_job(0,18),{},stale.get_token());
        if((stage==2 || stage==3) && !packed) {
            check(cancelled.status==solver::Status::complete, "control path failed without compaction"); continue;
        }
        check(cancelled.status==solver::Status::cancelled && cancelled.candidates.empty() &&
              cancelled.statistics.edges_generated==(stage ? 1024 : std::min(1024u, options.chunk_edges)) && cancelled.statistics.graphs_completed==0,
              "native stale cancellation did not discard generated work");
        auto fresh=cancellable.solve(solver::synthetic_job(0,18));
        check(fresh.status==solver::Status::complete && !fresh.candidates.empty() && !fresh.statistics.resources_reused,
              "native state survived cancellation or fresh positive failed");
        cancellable.release_resources();
    }
    {
        std::stop_source stale;
        bool packed=false,armed=false;
        CudaSolver cached(options,driver,[&](const Workspace& w,const MemoryPlan& p,auto errors) {
            return std::make_unique<CancelNativeWork>(native_executor(w,p,errors),stale,options.v2 ? 4 : 1,packed,&armed);
        });
        auto job=solver::synthetic_job(0,18);
        check(cached.solve(job).status==solver::Status::complete,"native cache warmup failed");
        armed=true; job.identity.generation=99; job.nonce=19;
        const auto cancelled=cached.solve(job,{},stale.get_token());
        check(cancelled.status==solver::Status::cancelled && cancelled.candidates.empty() &&
              !cancelled.statistics.graphs_completed &&
              cancelled.statistics.resources_reused==!std::getenv("TST_CUDA_NO_PERSISTENCE"),
              "queued reused native graph leaked stale state");
        armed=false; job.nonce=18;
        const auto fresh=cached.solve(job);
        check(fresh.status==solver::Status::complete && !fresh.statistics.resources_reused && !fresh.candidates.empty() &&
              fresh.candidates.front().identity==job.identity,"fresh native graph failed after reused cancellation");
        cached.release_resources();
    }
    if (std::getenv("TST_CUDA_TEST_PIPELINED")) {
        // Pipelined native reduced suite: same graphs as the control loop, the
        // tail harvested after each solve, candidates and work accounting
        // equal to the synchronous native path and the CPU reference.
        auto poptions=options; poptions.pipelined_tail=true;
        auto coptions=options;
        CudaSolver control(coptions,native_driver(),[](const Workspace& w,const MemoryPlan& p,auto cleanup) {
            return std::make_unique<DifferentialNative>(native_executor(w,p,cleanup),p);
        });
        CudaSolver pipelined(poptions,native_driver(),[](const Workspace& w,const MemoryPlan& p,auto cleanup) {
            return std::make_unique<DifferentialNative>(native_executor(w,p,cleanup),p);
        });
        for (auto bits : {10u,12u,14u}) for (unsigned seed : {0u,1u}) {
            auto job=solver::synthetic_job(seed, bits==10 ? 18 : 0, {bits}); job.identity.generation=7;
            solver::Limits limits; limits.work_steps=8'000'000;
            const auto reference=solver::CpuReferenceSolver{}.solve(job,limits);
            const auto direct=control.solve(job,limits,stop.get_token());
            check(direct.status==solver::Status::complete && direct.candidates==reference.candidates,
                  "synchronous native control diverged from CPU reference");
            const auto result=pipelined.solve(job,limits,stop.get_token());
            check(result.status==solver::Status::complete && result.candidates.empty() &&
                  result.statistics.resources_reused==(seed==1 && !std::getenv("TST_CUDA_NO_PERSISTENCE")),
                  "pipelined native solve returned synchronous candidates or wrong reuse state");
            auto outcome=pipelined.take_pending_tail();
            check(outcome.valid && outcome.identity==job.identity && outcome.nonce==job.nonce,
                  "pipelined native tail lost job identity/nonce");
            check(outcome.status==solver::Status::complete && outcome.candidates==reference.candidates,
                  "pipelined native tail differs from CPU reference");
            check(result.statistics.work_steps+outcome.work_steps==direct.statistics.work_steps,
                  "pipelined native accounting lost or added search steps");
            if (bits==10 && seed==0) {
                check(!outcome.candidates.empty(),"native pipelined known positive missed");
                for (const auto& c : outcome.candidates)
                    check(solver::validate_candidate(job,c)==c29s::Error::ok,"pipelined native proof failed validation");
            }
        }
        // Solution cap: the tail keeps the found proof and halts with the status.
        {
            solver::Limits limits; limits.work_steps=8'000'000; limits.max_solutions=1;
            auto job=solver::synthetic_job(0,80); // exactly 2 solutions: one more than the limit
            check(pipelined.solve(job,limits,stop.get_token()).status==solver::Status::complete,
                  "solution-capped pipelined native solve failed");
            auto outcome=pipelined.take_pending_tail();
            check(outcome.valid && outcome.status==solver::Status::solution_limit && outcome.candidates.size()==2 &&
                  solver::validate_candidate(job,outcome.candidates[0])==c29s::Error::ok &&
                  solver::validate_candidate(job,outcome.candidates[1])==c29s::Error::ok,
                  "pipelined native solution cap did not retain the proofs");
        }
        // Pre-cancelled tokens never park; a stop after the park invalidates
        // the tail at the worker or at harvest.
        {
            std::stop_source stale; stale.request_stop();
            const auto cancelled=pipelined.solve(solver::synthetic_job(0,18),{},stale.get_token());
            check(cancelled.status==solver::Status::cancelled && cancelled.candidates.empty() &&
                  !pipelined.take_pending_tail().valid,"pre-cancelled native pipelined graph parked a tail");
            std::stop_source running;
            check(pipelined.solve(solver::synthetic_job(0,18),{},running.get_token()).status==solver::Status::complete,
                  "native pipelined graph for late cancellation failed");
            running.request_stop();
            auto outcome=pipelined.take_pending_tail();
            check(outcome.valid && outcome.status==solver::Status::cancelled && outcome.candidates.empty(),
                  "late native cancellation did not invalidate the parked tail");
        }
        control.release_resources();
        pipelined.release_resources();
    }
    deadline.request_stop();
    std::cout << checks << " native REDUCED assertions passed; no mainnet consensus qualification\n";
}
// One deterministic full-size positive job, both implementations, exact final
// survivor IDs/endpoints and proof equality. No search, network or mainnet gate.
void native_full(int ordinal) {
    std::ifstream in(TST_SYNTHETIC_FIXTURE);
    std::string pre,nonce,proof;
    if(!std::getline(in,pre) || !std::getline(in,nonce) || !std::getline(in,proof))
        throw std::runtime_error("missing retained synthetic fixture");
    auto job=solver::synthetic_job(0,41,{29});
    check(c29s::hex(job.pre_pow)==pre && job.nonce==c29s::parse_u32(nonce),"positive job fixture identity changed");
    const auto expected=c29s::parse_proof(proof);
    std::vector<algorithm::Survivor> control, bucket;
    std::vector<solver::Candidate> candidates;
    std::stop_source stop;
    bool packed=false,armed=false;
    solver::Limits limits{8589934592ULL,300000000000ULL,16};
    for (bool enabled : {false,true}) {
        auto& capture=enabled ? bucket : control;
        const bool pipelined = enabled && std::getenv("TST_CUDA_TEST_PIPELINED")!=nullptr;
        SolverOptions options; options.ordinal=ordinal; options.fused_rebucket=enabled && std::getenv("TST_CUDA_TEST_FUSED"); options.endpoint_locality=enabled && std::getenv("TST_CUDA_TEST_ENDPOINT"); options.v2=enabled && std::getenv("TST_CUDA_TEST_V2"); options.bucketed_trimming=enabled && !options.v2 && !options.endpoint_locality && !options.fused_rebucket; options.pipelined_tail=pipelined;
        CudaSolver gpu(options,native_driver(),[&](const Workspace& w,const MemoryPlan& p,auto cleanup) {
            return std::make_unique<CancelNativeWork>(native_executor(w,p,cleanup),stop,1,packed,&armed,&capture);
        });
        const auto r=gpu.solve(job,limits);
        solver::Status status=r.status;
        std::vector<solver::Candidate> found=r.candidates;
        if (pipelined) {
            check(status==solver::Status::complete && found.empty(),"full-size pipelined solve returned synchronous candidates");
            auto outcome=gpu.take_pending_tail();
            check(outcome.valid && outcome.identity==job.identity && outcome.nonce==job.nonce,
                  "full-size pipelined tail lost identity");
            status=outcome.status; found=outcome.candidates;
        }
        check(status==solver::Status::complete && r.statistics.graphs_completed==1,"full-size differential incomplete");
        check(found.size()==1 && std::equal(expected.begin(),expected.end(),found[0].edges.begin(),found[0].edges.end()),
              "retained full-size positive proof changed/missing");
        c29s::Hash hash{};
        check(oracle::verify(job.pre_pow,job.nonce,found[0].edges,hash)==0,"official Swap rejected recovered proof");
        if (!enabled) candidates=found;
        else check(candidates==found,"full-size proof sets differ");
        gpu.release_resources();
        std::sort(capture.begin(),capture.end(),[](auto a,auto b) { return a.id<b.id; });
    }
    check(control.size()==bucket.size() && std::equal(control.begin(),control.end(),bucket.begin(),[](auto a,auto b) {
        return a.id==b.id && a.u==b.u && a.v==b.v;
    }),"full-size exact survivor differential failed");
    if (std::getenv("TST_CUDA_TEST_PIPELINED")) {
        // Full-size pipelined-specific coverage: overlap batch FIFO identity,
        // deterministic mid-tail cancellation on a long search, and reuse of
        // kept resources after a cancelled tail.
        SolverOptions options; options.ordinal=ordinal;
        options.v2=std::getenv("TST_CUDA_TEST_V2")!=nullptr; options.pipelined_tail=true;
        CudaSolver gpu(options,native_driver(),[](const Workspace& w,const MemoryPlan& p,auto cleanup) {
            return native_executor(w,p,cleanup);
        });
        auto first=solver::synthetic_job(0,41,{29}); first.identity.generation=1;
        auto second=solver::synthetic_job(0,42,{29}); second.identity.generation=2;
        const auto r1=gpu.solve(first,limits);
        const auto r2=gpu.solve(second,limits);
        check(r1.status==solver::Status::complete && r2.status==solver::Status::complete &&
              r1.candidates.empty() && r2.candidates.empty(),"full-size overlap batch incomplete");
        auto tail1=gpu.take_pending_tail();
        auto tail2=gpu.take_pending_tail();
        check(tail1.valid && tail2.valid && tail1.nonce==first.nonce && tail2.nonce==second.nonce &&
              tail1.status==solver::Status::complete && tail2.status==solver::Status::complete,
              "full-size overlap harvest broke FIFO identity");
        check(tail1.candidates.size()==1 && std::equal(expected.begin(),expected.end(),tail1.candidates[0].edges.begin(),tail1.candidates[0].edges.end()) &&
              tail2.candidates.empty(),"full-size overlap batch lost the retained proof or invented one");
        check(r2.statistics.resources_reused,"full-size overlap batch did not reuse the GPU workspace");
        gpu.release_resources();
        std::stop_source running;
        const auto rc=gpu.solve(first,limits,running.get_token());
        check(rc.status==solver::Status::complete && rc.candidates.empty(),"full-size cancellation setup failed");
        running.request_stop(); // lands while the ~60 ms cycle search is running
        auto cancelled=gpu.take_pending_tail();
        check(cancelled.valid && cancelled.status==solver::Status::cancelled && cancelled.candidates.empty(),
              "full-size mid-tail cancellation did not invalidate the search");
        const auto fresh=gpu.solve(second,limits);
        check(fresh.status==solver::Status::complete,"fresh full-size graph after a cancelled tail failed");
        auto fresh_outcome=gpu.take_pending_tail();
        check(fresh_outcome.valid && fresh_outcome.status==solver::Status::complete && fresh_outcome.candidates.empty(),
              "fresh full-size tail after cancellation was wrong");
        gpu.release_resources();
        std::cout << checks << " full-size pipelined assertions appended\n";
    }
    std::cout << checks << " full-size assertions passed; " << control.size()
              << " exact survivors agree; seed 0 nonce 41 proof recovered on both paths; historical gate OPEN\n";
}
}
int main(int argc, char** argv) {
    try {
        if (argc != 1) {
            if ((argc != 3 && argc != 5) || (std::string_view(argv[1]) != "--native" && std::string_view(argv[1]) != "--native-full") || std::string_view(argv[2]) != "--run" ||
                (argc == 5 && std::string_view(argv[3]) != "--device")) {
                std::cerr << "Usage: no arguments for CPU tests; (--native | --native-full) --run [--device N] for opt-in GPU tests\n"; return 2;
            }
            const auto ordinal = argc == 5 ? c29s::parse_u32(argv[4]) : 0;
            if (ordinal > 0x7fffffffu) throw std::invalid_argument("device ordinal too large");
            if (std::string_view(argv[1])=="--native-full") native_full(static_cast<int>(ordinal));
            else native_reduced(static_cast<int>(ordinal));
            return 0;
        }
        generation(); solutions(); bounds(); cancellation_and_faults(); pipelined_tail(); persistent_resources();
        std::cout << checks << " CUDA solver CPU/emulation assertions passed; no native CUDA/mainnet validation\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
