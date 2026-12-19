// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/cuda_execution.hpp"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <iomanip>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

namespace {
// Wraps V2Executor to capture keys and run validate_gen2d inside with_context.
// on_solve_complete() is called by the solver INSIDE session->with_context() after
// a successful graph, so validate_gen2d runs while the CUDA context is current and
// resources are alive — avoiding the CUDA_ERROR_INVALID_CONTEXT from calling it
// after solve() returns (when the context has been popped or resources destroyed).
class Gen2dCapture final : public tst::cuda::Executor {
public:
    explicit Gen2dCapture(std::unique_ptr<Executor> inner) : inner_(std::move(inner)) {}
    void begin_graph() override { inner_->begin_graph(); first_gen_=true; }
    tst::cuda::ExecutionTimings timings() const override { return inner_->timings(); }
    void generate(const tst::c29s::Keys& k,std::uint32_t b,std::uint32_t n) override {
        if(first_gen_){last_keys_=k;first_gen_=false;}
        inner_->generate(k,b,n);
    }
    void clear_degrees(std::uint32_t b,std::uint32_t n) override {inner_->clear_degrees(b,n);}
    void count_degrees(unsigned s,std::uint32_t b,std::uint32_t n) override {inner_->count_degrees(s,b,n);}
    void filter(unsigned s,std::uint32_t b,std::uint32_t n) override {inner_->filter(s,b,n);}
    void reset_counter() override {inner_->reset_counter();}
    std::uint32_t counter() override {return inner_->counter();}
    void compact(std::uint32_t b,std::uint32_t n) override {inner_->compact(b,n);}
    std::uint64_t compaction_work(std::uint32_t live) const override {return inner_->compaction_work(live);}
    void trim_round_done(std::uint32_t live,std::uint32_t chunk,std::stop_token stop) override {
        inner_->trim_round_done(live,chunk,stop);
    }
    void read(std::span<tst::cuda::algorithm::Survivor> recs) override {inner_->read(recs);}
    void on_solve_complete() override {
        try { gen2d_result_=inner_->validate_gen2d(last_keys_); }
        catch (...) {}
    }
    tst::cuda::Gen2dResult gen2d_result() const { return gen2d_result_; }
private:
    std::unique_ptr<Executor> inner_;
    tst::c29s::Keys last_keys_{};
    tst::cuda::Gen2dResult gen2d_result_{};
    bool first_gen_=true;
};
std::uint64_t number(std::string_view text) {
    std::uint64_t result = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data()+text.size(), result);
    if (text.empty() || error != std::errc{} || end != text.data()+text.size())
        throw std::invalid_argument("expected unsigned decimal integer");
    return result;
}
void help() {
    std::cout << "Usage: tst-cuda-solve (--plan | --run) [--seed N] [--nonce N] [--edge-bits N]\n"
                 "  [--device N] [--memory-bytes N] [--work-steps N] [--max-solutions N]\n"
                 "  [--trim-rounds N] [--survivors N] [--timeout-ms N] [--allow-full-size] [--v2] [--gen2d]\n"
                 "  [--graphs N] [--stop-after-proof] [--bucketed] [--endpoint-locality] [--fused-rebucket]\n"
                 "  [--pipelined-tail]\n"
                 "Defaults: seed/nonce/device 0, bits 10, memory 8388608, work 1000000,\n"
                 "  solutions 16, trim rounds 64, survivors 262144, timeout 5000 ms.\n"
                 "--pipelined-tail defers the CPU cycle search: each solve() returns after its\n"
                 "  GPU stages and prints when its tail completes (one graph later, or at the\n"
                 "  final drain); exactly one tail is parked per completed solve.\n"
                 "Explicit offline synthetic work only, 1..128 consecutive nonces, no network or CPU fallback.\n"
                 "--plan queries no driver. Execution accepts bits 6..14, or 29 with\n"
                 "--allow-full-size and explicit sufficient budgets. Maximum batch timeout 600000 ms; work/memory limits are per graph.\n"
                 "Hardware is unverified. Reduced proofs are not mainnet validation.\n"
                 "Exit: 0 complete/plan, 1 backend error, 2 bad arguments, 3 bounded partial.\n";
}
}
int main(int argc, char** argv) {
    using namespace tst;
    try {
        if (argc == 1 || (argc == 2 && std::string_view(argv[1]) == "--help")) { help(); return 0; }
        bool v2 = false, gen2d = false, pipelined_tail = false;
        bool run = false, plan_only = false, full = false, stop_after_proof = false, bucketed = false, endpoint_locality = false, fused_rebucket = false;
        std::map<std::string_view, std::uint64_t> arguments;
        for (int i = 1; i < argc; ++i) {
            const std::string_view name(argv[i]);
            if (name == "--v2") { if(v2) throw std::invalid_argument("duplicate flag"); v2=true; continue; }
            if (name == "--gen2d") { if(gen2d) throw std::invalid_argument("duplicate flag"); gen2d=true; continue; }
            if (name == "--pipelined-tail") { if(pipelined_tail) throw std::invalid_argument("duplicate flag"); pipelined_tail=true; continue; }
            if (name == "--run" || name == "--plan" || name == "--allow-full-size" || name == "--stop-after-proof" || name == "--bucketed" || name == "--endpoint-locality" || name == "--fused-rebucket") {
                bool& flag = name == "--run" ? run : name == "--plan" ? plan_only : name == "--allow-full-size" ? full : name == "--bucketed" ? bucketed : name == "--endpoint-locality" ? endpoint_locality : name == "--fused-rebucket" ? fused_rebucket : stop_after_proof;
                if (flag) throw std::invalid_argument("duplicate flag"); flag = true; continue;
            }
            if (name != "--seed" && name != "--nonce" && name != "--edge-bits" && name != "--device" &&
                name != "--memory-bytes" && name != "--work-steps" && name != "--max-solutions" &&
                name != "--trim-rounds" && name != "--survivors" && name != "--timeout-ms" && name != "--graphs")
                throw std::invalid_argument("unknown option");
            if (++i == argc) throw std::invalid_argument("missing argument");
            if (!arguments.emplace(name, number(argv[i])).second) throw std::invalid_argument("duplicate option");
        }
        if (run == plan_only) throw std::invalid_argument("select exactly one of --run or --plan");
        const auto get = [&](std::string_view name, std::uint64_t fallback) {
            const auto found = arguments.find(name); return found == arguments.end() ? fallback : found->second;
        };
        const auto small = [&](std::string_view name, std::uint32_t fallback, std::uint64_t maximum) {
            const auto value = get(name, fallback);
            if (value > maximum) throw std::invalid_argument("option exceeds integer/control bound");
            return static_cast<std::uint32_t>(value);
        };
        const auto bits = small("--edge-bits", 10, 29);
        if (bits < 6 || (bits > 14 && bits != 29)) throw std::invalid_argument("bits must be 6..14 or 29");
        if (run && bits == 29 && !full) throw std::invalid_argument("29-bit execution requires --allow-full-size");
        const auto nonce = small("--nonce", 0, 0xffffffffULL);
        const auto graphs=small("--graphs",1,128);
        if (!graphs || std::uint64_t{nonce}+graphs-1>0xffffffffULL)
            throw std::invalid_argument("invalid graph count or nonce range");
        if (gen2d && !v2) throw std::invalid_argument("--gen2d requires --v2");
        cuda::SolverOptions options; options.v2=v2; options.bucketed_trimming=bucketed; options.endpoint_locality=endpoint_locality; options.fused_rebucket=fused_rebucket; options.pipelined_tail=pipelined_tail;
        if (bucketed && (endpoint_locality || fused_rebucket)) throw std::invalid_argument("select one experimental bucket layout");
        options.ordinal = static_cast<int>(small("--device", 0, 0x7fffffff));
        options.trim_rounds = small("--trim-rounds", 64, 256);
        options.survivor_capacity = small("--survivors", 262144, 1u<<20);
        solver::Limits limits{get("--memory-bytes", 8*1024*1024), get("--work-steps", 1'000'000), small("--max-solutions", 16, 64)};
        const auto timeout = small("--timeout-ms", 5000, 600000);
        if (!timeout || !limits.memory_bytes || limits.memory_bytes > 12ULL*1024*1024*1024 || limits.work_steps > (1ULL<<40))
            throw std::invalid_argument("invalid finite timeout, memory or work bound");
        const auto plan = cuda::memory_plan({bits}, limits, options);
        if (plan_only) {
            std::cout << "{\"device_payload_bytes\":" << plan.device_bytes << ",\"host_payload_bound_bytes\":" << plan.host_bytes
                      << ",\"total_payload_bound_bytes\":" << plan.total_bytes()
                      << ",\"driver_overhead_included\":false,\"hardware_verified\":false}\n";
            return 0;
        }
        // Deadline is cooperative: synchronous driver calls cannot be preempted.
        std::stop_source stop;
        std::jthread deadline([&](std::stop_token timer_stop) {
            std::mutex mutex; std::condition_variable_any condition;
            std::unique_lock lock(mutex);
            condition.wait_for(lock, timer_stop, std::chrono::milliseconds(timeout), [] { return false; });
            if (!timer_stop.stop_requested()) stop.request_stop();
        });
        using Clock=std::chrono::steady_clock;
        const auto batch_begin=Clock::now();
        Gen2dCapture* gen2d_capture=nullptr;
        cuda::CudaSolver gpu = gen2d
            ? cuda::CudaSolver(options,cuda::native_driver(),[&](const cuda::Workspace& w,const cuda::MemoryPlan& p,auto c){
                  auto inner=cuda::v2_executor(w,p,std::move(c));
                  auto wrap=std::make_unique<Gen2dCapture>(std::move(inner));
                  gen2d_capture=wrap.get();
                  return wrap;
              })
            : cuda::CudaSolver(options);
        unsigned completed=0,processed=0,candidates=0,steady_completed=0;
        double cold=0,steady=0,steady_trim=0;
        int exit_code=0;
        // One line per graph. tail==nullptr: synchronous result, final at
        // solve() return. tail!=nullptr: pipelined harvest; the deferred cycle
        // search fields merge into the same line so both arms stay comparable.
        auto emit=[&](unsigned index, const solver::Job& job, const solver::Result& result, const cuda::TailOutcome* tail) {
            const auto status = tail ? tail->status : result.status;
            const auto& found = tail ? tail->candidates : result.candidates;
            const auto work = result.statistics.work_steps + (tail ? tail->work_steps : 0);
            const auto cpu = tail ? tail->cpu_recovery_seconds : result.statistics.cpu_recovery_seconds;
            auto graphs_completed = result.statistics.graphs_completed;
            if (tail && status==solver::Status::cancelled) graphs_completed = 0;
            const auto& s = result.statistics;
            completed+=static_cast<unsigned>(graphs_completed);
            candidates+=static_cast<unsigned>(found.size());
            if (!index) cold=s.elapsed_seconds-s.teardown_seconds;
            else if (status==solver::Status::complete) {
                steady+=s.elapsed_seconds; steady_trim+=s.trimming_seconds;
                ++steady_completed;
            }
            std::cout << std::setprecision(12) << "{\"backend\":\"" << gpu.name()
                      << "\",\"synthetic\":true,\"mainnet_validation\":false,\"hardware_verified\":false,\"edge_bits\":" << bits
                      << ",\"bucketed\":" << (bucketed || endpoint_locality || fused_rebucket ? "true" : "false")
                      << ",\"v2\":" << (v2 ? "true" : "false")
                      << ",\"fused_rebucket\":" << (fused_rebucket ? "true" : "false")
                      << ",\"endpoint_locality\":" << (endpoint_locality || fused_rebucket ? "true" : "false")
                      << ",\"pipelined_tail\":" << (pipelined_tail ? "true" : "false")
                      << ",\"graph_index\":" << index << ",\"seed\":" << get("--seed",0) << ",\"nonce\":" << job.nonce
                      << ",\"pre_pow\":\"" << c29s::hex(job.pre_pow) << "\",\"status\":\"" << solver::describe(status) << "\",\"graphs_started\":" << s.graphs_started
                      << ",\"graphs_completed\":" << graphs_completed << ",\"edges_generated\":" << s.edges_generated
                      << ",\"work_steps\":" << work
                      << ",\"elapsed_seconds\":" << s.elapsed_seconds
                      << ",\"resources_reused\":" << (s.resources_reused ? "true" : "false")
                      << ",\"context_seconds\":" << s.context_seconds << ",\"allocation_seconds\":" << s.allocation_seconds
                      << ",\"initialization_seconds\":" << s.initialization_seconds << ",\"teardown_seconds\":" << s.teardown_seconds
                      << ",\"transfer_seconds\":" << s.transfer_seconds << ",\"synchronization_seconds\":" << s.synchronization_seconds
                      << ",\"transfers\":" << s.transfers << ",\"synchronizations\":" << s.synchronizations
                      << ",\"generation_seconds\":" << s.generation_seconds << ",\"trimming_seconds\":" << s.trimming_seconds
                      << ",\"recovery_seconds\":" << s.recovery_seconds
                      << ",\"compaction_seconds\":" << s.compaction_seconds
                      << ",\"cpu_recovery_seconds\":" << cpu << ",\"graphs_per_second\":"
                      << (s.elapsed_seconds > 0 ? static_cast<double>(graphs_completed)/s.elapsed_seconds : 0)
                      << ",\"device_payload_bytes\":" << s.device_payload_bytes << ",\"host_payload_bytes\":" << s.host_payload_bytes
                      << ",\"workspace_peak_bytes\":" << s.workspace_peak_bytes << ",\"survivors\":" << s.survivors
                      << ",\"trim_passes\":" << s.trim_passes << ",\"candidates\":[";
            for (std::size_t i = 0; i < found.size(); ++i) {
                if (i) std::cout << ',';
                const auto& candidate = found[i];
                std::cout << "{\"job_id\":" << candidate.identity.job_id << ",\"generation\":" << candidate.identity.generation
                          << ",\"nonce\":" << candidate.nonce << ",\"edges\":[";
                for (unsigned j = 0; j < 32; ++j) { if (j) std::cout << ','; std::cout << candidate.edges[j]; }
                std::cout << "]}";
            }
            std::cout << "]}\n";
            std::cout.flush();
        };
        auto tail_error=[](const cuda::TailOutcome& tail) {
            std::cerr << cuda::describe(cuda::ErrorCode::driver) << ": " << tail.message << " native=" << tail.native_code << '\n';
        };
        struct Pending { unsigned index; solver::Job job; solver::Result result; };
        std::optional<Pending> pending;
        for (unsigned index=0;index<graphs;++index) {
            auto job=solver::synthetic_job(get("--seed",0),nonce+index,{bits});
            job.identity.generation=index;
            auto result=gpu.solve(job,limits,stop.get_token());
            // gen2d validation runs inside on_solve_complete() (called by solver within
            // with_context), so the CUDA context is current and resources are alive.
            // Retrieve the stored result here; no CUDA calls needed after solve() returns.
            if(gen2d && gen2d_capture && index==0) {
                const auto& gr=gen2d_capture->gen2d_result();
                std::cout << std::setprecision(12)
                    << "{\"gen2d_validate\":true,\"synthetic\":true,\"hardware_verified\":false"
                    << ",\"edge_bits\":" << bits
                    << ",\"supported\":" << (gr.supported ? "true" : "false")
                    << ",\"gen2d_buckets_2d\":" << gr.buckets_2d
                    << ",\"gen2d_cap_2d\":" << gr.cap_2d
                    << ",\"gen2d_vram_bytes\":" << gr.vram_bytes
                    << ",\"gen2d_total_edges\":" << gr.gen2d_total_edges
                    << ",\"v2_total_edges\":" << gr.v2_total_edges
                    << ",\"counts_match\":" << (gr.counts_match ? "true" : "false")
                    << ",\"gen2d_xor_hash\":\"" << std::hex << gr.gen2d_xor_hash << "\""
                    << ",\"v2_xor_hash\":\"" << gr.v2_xor_hash << "\""
                    << std::dec
                    << ",\"hashes_match\":" << (gr.hashes_match ? "true" : "false")
                    << ",\"gen2d_seconds\":" << gr.gen2d_seconds
                    << ",\"v2_gen_seconds\":" << gr.v2_gen_seconds
                    << ",\"gen2d_speedup_ratio\":"
                    << (gr.v2_gen_seconds>0 ? gr.v2_gen_seconds/gr.gen2d_seconds : 0)
                    << "}\n";
                std::cout.flush();
            }
            if (graphs==1 && !gen2d) {
                // The pipelined tail is host-only; GPU resources may drain first.
                const auto cleanup=gpu.release_resources();
                result.statistics.teardown_seconds+=cleanup; result.statistics.elapsed_seconds+=cleanup;
            }
            ++processed;
            if (!pipelined_tail) {
                emit(index,job,result,nullptr);
                if (result.status!=solver::Status::complete) { exit_code=3; break; }
                if (stop_after_proof && !result.candidates.empty()) break;
                continue;
            }
            if (pending) { // the previous graph's tail completed during this solve
                auto tail=gpu.take_pending_tail();
                if (tail.driver_error) { tail_error(tail); exit_code=1; pending.reset(); break; }
                emit(pending->index,pending->job,pending->result,&tail);
                if (tail.status!=solver::Status::complete) {
                    // Batch-level stop: also account the current graph's own tail.
                    auto current=gpu.take_pending_tail();
                    if (current.driver_error) { tail_error(current); exit_code=1; }
                    else {
                        emit(index,job,result,current.valid ? &current : nullptr);
                        if (!current.valid || current.status!=solver::Status::complete) exit_code=3;
                    }
                    pending.reset(); break;
                }
                if (stop_after_proof && !tail.candidates.empty()) {
                    auto discarded=gpu.take_pending_tail(); // drain the current tail; no line for it
                    pending.reset(); break;
                }
            }
            if (result.status!=solver::Status::complete) {
                // GPU-stage failure/cancellation; this solve parked no tail.
                auto tail=gpu.take_pending_tail();
                if (tail.driver_error) { tail_error(tail); exit_code=1; break; }
                emit(index,job,result,tail.valid ? &tail : nullptr);
                exit_code=3; break;
            }
            pending=Pending{index,std::move(job),std::move(result)};
        }
        if (pending) { // final drain: blocks until the last tail completes
            auto tail=gpu.take_pending_tail();
            if (tail.driver_error) { tail_error(tail); exit_code=1; }
            else {
                emit(pending->index,pending->job,pending->result,&tail);
                if (tail.status!=solver::Status::complete) exit_code=3;
            }
        }
        const auto final_cleanup=gpu.release_resources();
        deadline.request_stop();
        const auto wall=std::chrono::duration<double>(Clock::now()-batch_begin).count();
        if (graphs>1) std::cout << "{\"batch_summary\":true,\"synthetic\":true,\"requested_graphs\":" << graphs
            << ",\"processed_graphs\":" << processed << ",\"graphs_completed\":" << completed
            << ",\"candidates\":" << candidates << ",\"cold_start_seconds\":" << cold
            << ",\"steady_graphs_completed\":" << steady_completed
            << ",\"steady_graph_seconds\":" << (steady_completed ? steady/steady_completed : 0)
            << ",\"steady_trimming_seconds\":" << (steady_completed ? steady_trim/steady_completed : 0)
            << ",\"steady_graphs_per_second\":" << (steady ? steady_completed/steady : 0)
            << ",\"final_cleanup_seconds\":" << final_cleanup << ",\"batch_wall_seconds\":" << wall
            << ",\"batch_graphs_per_second\":" << (wall ? completed/wall : 0) << "}\n";
        return exit_code;
    } catch (const std::invalid_argument& error) { std::cerr << error.what() << '\n'; return 2; }
    catch (const cuda::Error& error) {
        std::cerr << cuda::describe(error.code()) << ": " << error.what() << " native=" << error.native_code() << '\n'; return 1;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
