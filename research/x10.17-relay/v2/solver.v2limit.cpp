// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
// Leaf peeling + incremental adjacency/DFS adapted from Tromp Cuckaroo mean.cu
// and graph.hpp; (c) 2013-2020 John Tromp, (c) 2018-2020 Jiri Vadura (photon)
// and John Tromp. GPL-2.0-or-later option selected; third_party/README.md.
#include "tst/cuda_execution.hpp"
#include "tst/solution_limit.hpp" // x10.17-relay v2limit: abort only above the limit
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <limits>
#include <mutex>
#include <thread>
#include <utility>

namespace tst::cuda {
namespace {
using Clock = std::chrono::steady_clock;
struct Timer {
    double& seconds;
    Clock::time_point begin = Clock::now();
    ~Timer() { seconds += std::chrono::duration<double>(Clock::now() - begin).count(); }
};
struct Halt { solver::Status status; };
class Control {
public:
    Control(const solver::Limits& limits, std::stop_token stop, solver::Result& result)
        : limits_(limits), stop_(stop), result_(result) {}
    void check() const { if (stop_.stop_requested()) throw Halt{solver::Status::cancelled}; }
    template<class F> void perform(std::uint64_t steps, F operation) {
        check();
        if (steps > limits_.work_steps - result_.statistics.work_steps) throw Halt{solver::Status::work_limit};
        operation(); result_.statistics.work_steps += steps; check();
    }
    void step() { perform(1, [] {}); }
private:
    const solver::Limits& limits_;
    std::stop_token stop_;
    solver::Result& result_;
};
void validate(solver::Graph graph, const solver::Limits& limits, const SolverOptions& options) {
    if (options.v2 && (options.bucketed_trimming || options.endpoint_locality || options.fused_rebucket))
        throw std::invalid_argument("V2 cannot be combined with V1 experiments");
    if (graph.edge_bits < 6 || graph.edge_bits > 29)
        throw std::invalid_argument("CUDA development graph bits must be 6..29");
    if (!limits.work_steps || !limits.max_solutions || limits.max_solutions > 64)
        throw std::invalid_argument("positive work budget and 1..64 solution slots required");
    if (options.ordinal < 0 || !options.trim_rounds || options.trim_rounds > 256 ||
        !options.survivor_capacity || options.survivor_capacity > (1u << 20) ||
        options.chunk_edges < 64 || options.chunk_edges > (1u << 20) || options.chunk_edges % 64)
        throw std::invalid_argument("invalid CUDA device, trim, survivor or aligned chunk options");
}
constexpr auto nil = std::numeric_limits<std::uint32_t>::max();
struct Link { std::uint32_t next, to; };
// One search core, two monitors. The synchronous monitor reproduces the exact
// inline semantics (Control accounting, direct result emission, solution cap);
// the tail monitor runs the identical search on a worker thread against a
// private budget, stop token and outcome accumulator. Candidate discovery,
// validation and emission ordering are shared, not duplicated.
struct SearchSink {
    virtual ~SearchSink() = default;
    virtual void check() const = 0;
    virtual void step() = 0;
    virtual void emit(const solver::Candidate&) = 0;
};
class DirectSink final : public SearchSink {
public:
    DirectSink(const solver::Limits& limits, solver::Result& result, Control& control)
        : limits_(limits), result_(result), control_(control) {}
    void check() const override { control_.check(); }
    void step() override { control_.step(); }
    void emit(const solver::Candidate& candidate) override {
        result_.candidates.push_back(candidate);
        if (solver::exceeds_solution_limit(result_.candidates.size(), limits_.max_solutions)) throw Halt{solver::Status::solution_limit};
    }
private:
    const solver::Limits& limits_;
    solver::Result& result_;
    Control& control_;
};
// Sorted original IDs make discovery independent of GPU compaction scheduling.
// Exact endpoint compression (no hashing collisions) bounds host storage by survivors.
class Recovery {
public:
    Recovery(algorithm::Survivor* records, std::uint32_t count, const solver::Job& job,
             SearchSink& sink, std::uint32_t* labels, std::uint32_t* heads, Link* links, std::uint8_t* visited)
        : records_(records), count_(count), job_(job), sink_(sink),
          labels_(labels), heads_(heads), links_(links), visited_(visited) {}
    void run() {
        sink_.check();
        std::sort(records_, records_ + count_, [](auto a, auto b) { return a.id < b.id; });
        const auto n = std::uint32_t{1} << job_.graph.edge_bits;
        for (std::uint32_t i = 0; i < count_; ++i) {
            sink_.step();
            const auto& edge = records_[i];
            if (edge.id >= n || edge.u >= n || edge.v >= n || (i && edge.id == records_[i-1].id))
                throw Error(ErrorCode::driver, "GPU returned invalid/duplicate survivor IDs or endpoints");
            labels_[2ULL*i] = edge.u; labels_[2ULL*i+1] = edge.v + n;
        }
        std::sort(labels_, labels_ + 2ULL*count_);
        const auto end = std::unique(labels_, labels_ + 2ULL*count_);
        const auto nodes = static_cast<std::uint32_t>(end - labels_);
        // The search must be self-contained over reused working arrays: an
        // aborted DFS (fault, halt) can leave stale visited marks behind.
        std::fill_n(visited_, 2ULL*count_, 0);
        std::fill_n(heads_, 2ULL*count_, nil);
        for (std::uint32_t i = 0; i < count_; ++i) {
            sink_.step();
            const auto& edge = records_[i];
            const auto u = static_cast<std::uint32_t>(std::lower_bound(labels_, end, edge.u) - labels_);
            const auto v = static_cast<std::uint32_t>(std::lower_bound(labels_, end, edge.v+n) - labels_);
            if (u >= nodes || v >= nodes) throw Error(ErrorCode::driver, "Endpoint compression failed");
            if (heads_[u] != nil && heads_[v] != nil) {
                path_[0] = edge.id;
                search(1, u, v);
            }
            links_[2ULL*i] = {heads_[u], v}; heads_[u] = 2*i;
            links_[2ULL*i+1] = {heads_[v], u}; heads_[v] = 2*i+1;
        }
    }
private:
    void search(unsigned length, std::uint32_t u, std::uint32_t destination) {
        sink_.step();
        if (visited_[u]) return;
        if (u == destination) {
            if (length == solver::Graph::cycle_size) {
                solver::Candidate candidate{job_.identity, job_.nonce, path_};
                std::sort(candidate.edges.begin(), candidate.edges.end());
                if (solver::validate_candidate(job_, candidate) != c29s::Error::ok ||
                    (job_.graph.mainnet_parameters() && !c29s::verify(job_.pre_pow, job_.nonce, candidate.edges)))
                    throw Error(ErrorCode::driver, "Recovered GPU proof failed independent CPU verification");
                sink_.emit(candidate);
            }
            return;
        }
        if (length == solver::Graph::cycle_size) return;
        visited_[u] = 1;
        for (auto link = heads_[u]; link != nil; link = links_[link].next) {
            path_[length] = records_[link/2].id;
            search(length+1, links_[link].to, destination);
        }
        visited_[u] = 0;
    }
    algorithm::Survivor* records_;
    std::uint32_t count_;
    const solver::Job& job_;
    SearchSink& sink_;
    std::uint32_t* labels_, * heads_;
    Link* links_;
    std::uint8_t* visited_;
    c29s::Proof path_{};
};
// Deferred-tail state. One searching worker maximum; completed outcomes queue
// FIFO with a hard bound of two unharvested entries (park rejects the third).
struct TailState {
    solver::Identity identity{};
    std::uint32_t nonce = 0;
    solver::Status status = solver::Status::complete;
    std::vector<solver::Candidate> candidates;
    double cpu_recovery_seconds = 0;
    std::uint64_t work_steps = 0;
    bool driver_error = false;
    int native_code = 0;
    std::string message;
    std::stop_token watch; // the parked graph's cancellation token, rechecked at harvest
};
class TailSink final : public SearchSink {
public:
    TailSink(std::stop_token stop, std::uint64_t& budget, unsigned max_solutions, TailState& outcome)
        : stop_(stop), budget_(budget), max_solutions_(max_solutions), outcome_(outcome) {}
    void check() const override { if (stop_.stop_requested()) throw Halt{solver::Status::cancelled}; }
    void step() override {
        if (stop_.stop_requested()) throw Halt{solver::Status::cancelled};
        if (!budget_) throw Halt{solver::Status::work_limit};
        --budget_; ++outcome_.work_steps;
    }
    void emit(const solver::Candidate& candidate) override {
        outcome_.candidates.push_back(candidate);
        if (solver::exceeds_solution_limit(outcome_.candidates.size(), max_solutions_)) throw Halt{solver::Status::solution_limit};
    }
private:
    std::stop_token stop_;
    std::uint64_t& budget_;
    unsigned max_solutions_;
    TailState& outcome_;
};
// Host-only pipelined tail storage: the compact survivor records copied out of
// the GPU workspace plus the search working arrays, all bounded by the plan's
// documented host payload bound (46 bytes per survivor capacity slot). The
// GPU workspace stays free for the next graph while the search runs here.
struct TailSlot {
    mutable std::mutex mutex;
    mutable std::condition_variable done;
    std::jthread worker;
    bool searching = false;
    std::deque<TailState> outcomes; // completed, unharvested, FIFO, hard bound two
    std::unique_ptr<algorithm::Survivor[]> records;
    std::unique_ptr<std::uint32_t[]> labels, heads;
    std::unique_ptr<Link[]> links;
    std::unique_ptr<std::uint8_t[]> visited;
    unsigned capacity = 0;
    // Park context: consumed only by the searching worker; the next park joins
    // that worker before overwriting any of these fields.
    solver::Job job{};
    solver::Limits limits{};
    std::stop_token stop{};
    std::uint64_t budget = 0;
    std::uint32_t count = 0;
    void reallocate(unsigned survivor_capacity) {
        records = std::make_unique<algorithm::Survivor[]>(survivor_capacity);
        labels = std::make_unique<std::uint32_t[]>(2ULL*survivor_capacity);
        heads = std::make_unique<std::uint32_t[]>(2ULL*survivor_capacity);
        links = std::make_unique<Link[]>(2ULL*survivor_capacity);
        visited = std::make_unique<std::uint8_t[]>(2ULL*survivor_capacity);
        capacity = survivor_capacity;
    }
};
void run_tail(TailSlot& slot) {
    TailState outcome;
    outcome.identity = slot.job.identity;
    outcome.nonce = slot.job.nonce;
    outcome.watch = slot.stop;
    const auto begin = Clock::now();
    try {
        TailSink sink(slot.stop, slot.budget, slot.limits.max_solutions, outcome);
        Recovery search(slot.records.get(), slot.count, slot.job, sink,
                        slot.labels.get(), slot.heads.get(), slot.links.get(), slot.visited.get());
        search.run();
        // Cancellation also invalidates any candidates found just before job
        // replacement, mirroring the synchronous post-solve rule.
        if (outcome.watch.stop_requested()) { outcome.status = solver::Status::cancelled; outcome.candidates.clear(); }
    } catch (const Halt& halted) {
        outcome.status = halted.status;
        if (halted.status == solver::Status::cancelled) outcome.candidates.clear();
    } catch (const Error& error) {
        outcome.driver_error = true; outcome.native_code = error.native_code();
        outcome.message = error.what(); outcome.candidates.clear();
    } catch (...) {
        outcome.driver_error = true; outcome.message = "unknown pipelined tail failure"; outcome.candidates.clear();
    }
    outcome.cpu_recovery_seconds = std::chrono::duration<double>(Clock::now()-begin).count();
    {
        std::lock_guard lock(slot.mutex);
        slot.searching = false;
        slot.outcomes.push_back(std::move(outcome));
    }
    slot.done.notify_all();
}
}
MemoryPlan memory_plan(solver::Graph graph, const solver::Limits& limits, const SolverOptions& options) {
    validate(graph, limits, options);
    MemoryPlan plan;
    plan.edges = std::uint32_t{1} << graph.edge_bits;
    plan.survivor_capacity = std::min(plan.edges, options.survivor_capacity);
    plan.edge_bytes=8ULL*plan.edges; plan.alive_bytes=plan.edges;
    // Device: endpoints 8N + live bytes N + one partition's degree array 4N.
    plan.fused_rebucket=options.fused_rebucket;
    plan.endpoint_locality=options.endpoint_locality || options.fused_rebucket;
    plan.buckets = (options.bucketed_trimming || plan.endpoint_locality) ? std::max(1u, plan.edges >> 12) : 0;
    // Reuse 4N degree bytes for bucket IDs; direct layout adds a 2N-byte endpoint
    // plane. Counts, exact offsets, scan groups and total/overflow status add
    // 1,050,636 metadata bytes at 29 bits.
    plan.degree_bytes = (plan.endpoint_locality ? 6ULL : 4ULL)*plan.edges;
    if (plan.fused_rebucket) plan.degree_bytes += 4ULL*plan.buckets;
    if (plan.buckets) plan.degree_bytes += 4ULL*(2*plan.buckets+1+(plan.buckets+255)/256+2);
    plan.device_bytes = 9ULL*plan.edges + plan.degree_bytes + 12ULL*plan.survivor_capacity + 4;
    // Host: records 12C + labels 8C + heads 8C + links 16C + visited 2C.
    plan.host_bytes = 46ULL*plan.survivor_capacity + solver::solution_slots(limits.max_solutions)*sizeof(solver::Candidate);
    if (options.v2) {
        plan.v2=true;
        plan.local_bits=std::min(graph.edge_bits,14u);
        const auto nodes=1u<<plan.local_bits;
        plan.buckets=plan.edges>>plan.local_bits;
        // Subtract one slot when multi-bucket to create odd uint2 strides, breaking
        // L2 cache partition aliasing (1152×128 and 768×128 byte strides map all
        // bucket-row starts to the same L2 slice when capacity is a round multiple).
        // Mirrors AMD Phase 3C.2 odd-stride fix; tested on reduced graphs only.
        const bool odd_stride=plan.buckets>1;
#if X10_MEM8
        // 8 GB fallback. Generation needs ~nodes per bucket (+8 sigma here);
        // one trim pass keeps ~0.632*nodes, so 2/3 nodes is ~9 sigma. The two
        // arrays total 13.83N = 7,083 MiB: under the 7,168 MiB ballast.
        plan.capacity_a=nodes+nodes/16-(odd_stride?1:0);
        plan.capacity_b=2*nodes/3-(odd_stride?1:0);
#else
        plan.capacity_a=nodes+nodes/8-(odd_stride?1:0);
        plan.capacity_b=3*nodes/4-(odd_stride?1:0);
#endif
        plan.edge_bytes=8ULL*plan.buckets*plan.capacity_a;
        plan.alive_bytes=8ULL*plan.buckets*plan.capacity_b;
        plan.hash_slots=1;
        while (plan.hash_slots<2*plan.survivor_capacity) plan.hash_slots*=2;
        plan.degree_bytes=8ULL*plan.hash_slots+8ULL*plan.buckets+4;
        plan.device_bytes=plan.edge_bytes+plan.alive_bytes+plan.degree_bytes+12ULL*plan.survivor_capacity+4;
    }
    return plan;
}
namespace {
struct Resources {
    MemoryPlan plan{};
    std::shared_ptr<CleanupStatus> cleanup = std::make_shared<CleanupStatus>();
    std::unique_ptr<Session> session;
    Buffer edges, alive, degrees, survivors, counter;
    std::unique_ptr<Executor> executor;
    ~Resources() {
        // Executor must drain its stream under the owning context before buffers die.
        if (executor) {
            try { session->with_context([&] { executor.reset(); }); }
            catch (...) { cleanup->failures.fetch_add(1); executor.reset(); }
        }
    }
    void initialize(const MemoryPlan& p, const SolverOptions& options, std::shared_ptr<Driver> driver,
                    const ExecutorFactory& factory, std::stop_token stop, solver::Statistics& stats) {
        plan=p;
        { Timer timer{stats.context_seconds};
          session=std::make_unique<Session>(std::move(driver),options.ordinal,
              AllocationPolicy{p.device_bytes,options.reserve_bytes},stop,cleanup); }
        { Timer timer{stats.allocation_seconds};
          edges=session->allocate(p.edge_bytes,stop); alive=session->allocate(p.alive_bytes,stop);
          degrees=session->allocate(p.degree_bytes,stop);
          survivors=session->allocate(12ULL*p.survivor_capacity,stop); counter=session->allocate(4,stop); }
        { Timer timer{stats.initialization_seconds};
          session->with_context([&] {
              Workspace w{edges.address(),alive.address(),degrees.address(),survivors.address(),counter.address()};
              executor=factory(w,p,cleanup);
              if (!executor) throw Error(ErrorCode::driver,"CUDA executor factory returned null");
          },stop); }
    }
};
void check_cleanup(const std::shared_ptr<CleanupStatus>& cleanup) {
    if (cleanup->failures.load())
        throw Error(ErrorCode::driver,"CUDA cleanup failure; session discarded",cleanup->last_native_error.load());
}
}
struct CudaSolver::Configuration {
    SolverOptions options;
    std::shared_ptr<Driver> driver;
    ExecutorFactory factory;
    mutable std::mutex mutex;
    mutable std::unique_ptr<Resources> resources;
    mutable TailSlot tail; // pipelined-tail host storage; bounded, depth-limited
    // Set when a harvested tail reported invalid survivor data or a failed
    // proof verification: cached GPU resources are never reused afterwards.
    mutable std::atomic<bool> poisoned{false};
    Configuration(SolverOptions o,std::shared_ptr<Driver> d,ExecutorFactory f)
        : options(o),driver(std::move(d)),factory(std::move(f)) {
        if (std::getenv("TST_CUDA_NO_PERSISTENCE")) options.reuse_resources=false;
    }
    ~Configuration() {
        // A searching worker references tail-owned memory and cannot publish
        // while this destructor holds no lock; move the handle out and let the
        // local scope join it before the members below are destroyed.
        std::jthread worker;
        { std::lock_guard lock(tail.mutex); worker = std::move(tail.worker); }
    }
};
CudaSolver::CudaSolver() : CudaSolver(SolverOptions{}) {}
CudaSolver::CudaSolver(const SolverOptions& options) : CudaSolver(options, {}, native_executor) {}
CudaSolver::CudaSolver(const SolverOptions& options, std::shared_ptr<Driver> driver, ExecutorFactory factory)
    : configuration_(std::make_shared<Configuration>(options, std::move(driver), std::move(factory))) {
    validate({10}, {}, options);
    if (!configuration_->factory) throw std::invalid_argument("CUDA executor factory required");
}
CudaSolver::~CudaSolver() = default;
double CudaSolver::release_resources() const {
    std::unique_lock lock(configuration_->mutex,std::try_to_lock);
    if (!lock.owns_lock()) throw Error(ErrorCode::invalid_request,"CUDA solver is already executing");
    const auto begin=Clock::now();
    if (configuration_->resources) {
        auto cleanup=configuration_->resources->cleanup;
        configuration_->resources.reset(); check_cleanup(cleanup);
    }
    return std::chrono::duration<double>(Clock::now()-begin).count();
}
std::uint64_t CudaSolver::memory_required(solver::Graph graph, const solver::Limits& limits) const {
    return memory_plan(graph, limits, configuration_->options).total_bytes();
}
solver::Result CudaSolver::solve(const solver::Job& job, const solver::Limits& limits, std::stop_token stop) const {
    std::unique_lock lock(configuration_->mutex,std::try_to_lock);
    if (!lock.owns_lock()) throw Error(ErrorCode::invalid_request,"CUDA solver is already executing");
    auto& resources=configuration_->resources;
    const auto& options = configuration_->options;
    const auto plan = memory_plan(job.graph, limits, options);
    if (job.pre_pow.size() > c29s::max_pre_pow_bytes) throw std::invalid_argument("pre_pow exceeds verifier bound");
    solver::Result result;
    const auto begin = Clock::now();
    auto cleanup = std::make_shared<CleanupStatus>();
    bool graph_began=false;
    try {
        Control control(limits, stop, result);
        control.check();
        if (plan.total_bytes() > limits.memory_bytes || plan.total_bytes() > std::numeric_limits<std::size_t>::max())
            throw Halt{solver::Status::memory_limit};
        if (plan.edges > limits.work_steps) throw Halt{solver::Status::work_limit};
        result.candidates.reserve(solver::solution_slots(limits.max_solutions));
        const auto slots = result.candidates.capacity()*sizeof(solver::Candidate);
        if (slots > solver::solution_slots(limits.max_solutions)*sizeof(solver::Candidate) &&
            slots - solver::solution_slots(limits.max_solutions)*sizeof(solver::Candidate) > limits.memory_bytes-plan.total_bytes())
            throw Halt{solver::Status::memory_limit};
        if (resources && (configuration_->poisoned.load() || resources->plan.v2!=plan.v2 || resources->plan.edges!=plan.edges || resources->plan.survivor_capacity!=plan.survivor_capacity || resources->plan.buckets!=plan.buckets || resources->plan.endpoint_locality!=plan.endpoint_locality || resources->plan.fused_rebucket!=plan.fused_rebucket)) {
            Timer timer{result.statistics.teardown_seconds};
            auto previous=resources->cleanup; resources.reset(); check_cleanup(previous);
        }
        result.statistics.resources_reused=bool(resources);
        if (!resources) {
            resources=std::make_unique<Resources>(); cleanup=resources->cleanup;
            auto driver = configuration_->driver ? configuration_->driver : native_driver();
            resources->initialize(plan,options,std::move(driver),configuration_->factory,stop,result.statistics);
        }
        cleanup=resources->cleanup;
        resources->session->with_context([&] {
                if (resources->session->memory(stop).free_bytes < options.reserve_bytes)
                    throw Error(ErrorCode::memory_limit,"Insufficient free VRAM reserve for next graph");
                auto& executor=resources->executor;
                { Timer timer{result.statistics.initialization_seconds}; graph_began=true; executor->begin_graph(); }
                result.statistics.device_payload_bytes = plan.device_bytes;
                result.statistics.host_payload_bytes = slots;
                result.statistics.workspace_peak_bytes = plan.device_bytes + slots;
                control.check();
                const auto chunks = [&](auto operation) {
                    for (std::uint32_t base = 0; base < plan.edges;) {
                        const auto count = std::min(options.chunk_edges, plan.edges-base);
                        control.perform(count, [&] { operation(base, count); });
                        base += count;
                    }
                };
                result.statistics.graphs_started = 1;
                {
                    Timer timer{result.statistics.generation_seconds};
                    const auto keys = c29s::derive_keys(job.pre_pow, job.nonce);
                    chunks([&](auto base, auto count) {
                        executor->generate(keys, base, count); result.statistics.edges_generated += count;
                    });
                }
                {
                    Timer timer{result.statistics.trimming_seconds};
                    std::uint32_t live = plan.edges;
                    for (unsigned round = 0; round < options.trim_rounds; ++round) {
                        std::uint64_t removed = 0;
                        for (unsigned side = 0; side < 2; ++side) {
                            chunks([&](auto base, auto count) { executor->clear_degrees(base, count); });
                            chunks([&](auto base, auto count) { executor->count_degrees(side, base, count); });
                            control.check(); executor->reset_counter();
                            chunks([&](auto base, auto count) { executor->filter(side, base, count); });
                            control.check();
                            const auto changed = executor->counter();
                            if (changed > plan.edges) throw Error(ErrorCode::driver, "Invalid trim counter");
                            if (changed > live) throw Error(ErrorCode::driver, "Trim count exceeds live population");
                            live -= changed;
                            removed += changed; ++result.statistics.trim_passes;
                        }
                        if (std::getenv("TST_CUDA_POPULATION")) std::cerr << "ACTIVE round=" << round+1 << " edges=" << live << '\n';
                        if (!removed) break;
                        { Timer compact_timer{result.statistics.compaction_seconds};
                          control.perform(executor->compaction_work(live), [&] {
                              executor->trim_round_done(live, options.chunk_edges, stop); }); }
                        control.check();
                    }
                }
                {
                    Timer timer{result.statistics.recovery_seconds};
                    control.check(); executor->reset_counter();
                    chunks([&](auto base, auto count) { executor->compact(base, count); });
                    control.check();
                    const auto count = executor->counter();
                    if (count > plan.edges) throw Error(ErrorCode::driver, "Invalid survivor counter");
                    result.statistics.survivors = count;
                    if (count > plan.survivor_capacity) throw Halt{solver::Status::memory_limit};
                    if (options.pipelined_tail) {
                        auto& slot = configuration_->tail;
                        {
                            // Bounded depth: one searching worker; at most two
                            // unharvested outcomes. The join never blocks at full
                            // size because GPU stages outlast the deferred search.
                            std::unique_lock slot_lock(slot.mutex);
                            slot.done.wait(slot_lock, [&slot] { return !slot.searching; });
                            if (slot.outcomes.size() >= 2)
                                throw Error(ErrorCode::invalid_request, "pipelined tails not harvested; two outcomes already pending");
                        }
                        if (slot.worker.joinable()) slot.worker.join();
                        if (count) {
                            // Compact survivor data crosses into solver-owned host
                            // buffers; the GPU workspace is immediately reusable
                            // for the next graph while the search runs.
                            if (slot.capacity != plan.survivor_capacity) slot.reallocate(plan.survivor_capacity);
                            control.perform(count, [&] { executor->read({slot.records.get(), count}); });
                            result.statistics.host_payload_bytes = 46ULL*count + slots;
                            result.statistics.workspace_peak_bytes = plan.device_bytes + result.statistics.host_payload_bytes;
                            slot.job = job; slot.limits = limits; slot.stop = stop;
                            slot.budget = limits.work_steps - result.statistics.work_steps; slot.count = count;
                            { std::lock_guard slot_lock(slot.mutex); slot.searching = true; }
                            slot.worker = std::jthread([&slot] { run_tail(slot); });
                        } else {
                            // Zero survivors: nothing to search. Park a trivial
                            // completed tail so one park per solve stays uniform.
                            TailState state;
                            state.identity = job.identity; state.nonce = job.nonce; state.watch = stop;
                            state.status = stop.stop_requested() ? solver::Status::cancelled : solver::Status::complete;
                            { std::lock_guard slot_lock(slot.mutex); slot.outcomes.push_back(std::move(state)); }
                        }
                    } else if (count) {
                        auto records = std::make_unique<algorithm::Survivor[]>(count);
                        control.perform(count, [&] { executor->read({records.get(), count}); });
                        Timer cpu_timer{result.statistics.cpu_recovery_seconds};
                        auto labels = std::make_unique<std::uint32_t[]>(2ULL*count);
                        auto heads = std::make_unique<std::uint32_t[]>(2ULL*count);
                        auto links = std::make_unique<Link[]>(2ULL*count);
                        auto visited = std::make_unique<std::uint8_t[]>(2ULL*count);
                        DirectSink sink(limits, result, control);
                        Recovery recovery(records.get(), count, job, sink, labels.get(), heads.get(), links.get(), visited.get());
                        result.statistics.host_payload_bytes = 46ULL*count + slots;
                        result.statistics.workspace_peak_bytes = plan.device_bytes + result.statistics.host_payload_bytes;
                        recovery.run();
                    }
                }
                control.check(); result.statistics.graphs_completed = 1;
                executor->on_solve_complete();
            }, stop);
    } catch (const Halt& halted) { result.status = halted.status; }
    catch (const Error& error) {
        if (error.code() == ErrorCode::cancelled) result.status = solver::Status::cancelled;
        else {
            if (resources) { cleanup=resources->cleanup; resources.reset(); }
            check_cleanup(cleanup); throw;
        }
    } catch (const std::bad_alloc&) { result.status = solver::Status::memory_limit; }
    catch (...) {
        if (resources) { cleanup=resources->cleanup; resources.reset(); }
        check_cleanup(cleanup); throw;
    }
    if (graph_began && resources && resources->executor) {
        const auto t=resources->executor->timings();
        result.statistics.transfer_seconds=t.transfer_seconds;
        result.statistics.synchronization_seconds=t.synchronization_seconds;
        result.statistics.transfers=t.transfers; result.statistics.synchronizations=t.synchronizations;
    }
    // Partial/cancelled/failed graphs never leave reusable state behind.
    if (resources && (!options.reuse_resources || result.status!=solver::Status::complete || stop.stop_requested())) {
        Timer timer{result.statistics.teardown_seconds};
        cleanup=resources->cleanup; resources.reset();
    }
    if (cleanup->failures.load() && resources) {
        Timer timer{result.statistics.teardown_seconds}; resources.reset();
    }
    check_cleanup(cleanup);
    // Cancellation also invalidates any candidates found just before job replacement.
    if (stop.stop_requested()) result.status = solver::Status::cancelled;
    if (result.status == solver::Status::cancelled) {
        if (resources) {
            Timer timer{result.statistics.teardown_seconds};
            cleanup=resources->cleanup; resources.reset(); check_cleanup(cleanup);
        }
        result.candidates.clear(); result.statistics.graphs_completed = 0;
    }
    result.statistics.elapsed_seconds = std::chrono::duration<double>(Clock::now()-begin).count();
    return result;
}
TailOutcome CudaSolver::take_pending_tail() const {
    std::unique_lock lock(configuration_->mutex,std::try_to_lock);
    if (!lock.owns_lock()) throw Error(ErrorCode::invalid_request,"CUDA solver is already executing");
    auto& slot = configuration_->tail;
    std::unique_lock slot_lock(slot.mutex);
    if (slot.outcomes.empty() && !slot.searching) return {};
    // Harvest the oldest completed outcome as soon as one exists. A searching
    // worker is the *next* graph's tail (park joins the previous one before
    // spawning it), so waiting for !searching here would needlessly serialize
    // the harvest behind the current graph and destroy the overlap. Only block
    // when nothing has completed yet and a worker is still running (or about to
    // run) — e.g. a cancellation drain of the in-flight tail.
    slot.done.wait(slot_lock, [&slot] { return !slot.outcomes.empty() || !slot.searching; });
    if (slot.outcomes.empty()) return {};
    auto state = std::move(slot.outcomes.front());
    slot.outcomes.pop_front();
    slot_lock.unlock();
    if (state.driver_error) configuration_->poisoned.store(true);
    else if (state.status == solver::Status::complete && state.watch.stop_requested()) {
        // Cancellation between completion and harvest invalidates the proof
        // search exactly as the synchronous post-solve rule does.
        state.status = solver::Status::cancelled;
        state.candidates.clear();
    }
    TailOutcome outcome;
    outcome.valid = true;
    outcome.identity = std::move(state.identity);
    outcome.nonce = state.nonce;
    outcome.status = state.status;
    outcome.candidates = std::move(state.candidates);
    outcome.cpu_recovery_seconds = state.cpu_recovery_seconds;
    outcome.work_steps = state.work_steps;
    outcome.driver_error = state.driver_error;
    outcome.native_code = state.native_code;
    outcome.message = std::move(state.message);
    return outcome;
}
#ifndef TST_HAS_CUDA
bool kernels_built() noexcept { return false; }
std::unique_ptr<Executor> native_executor(const Workspace&, const MemoryPlan&, std::shared_ptr<CleanupStatus>) {
    throw Error(ErrorCode::not_built, "CUDA kernels were not built");
}
// The v2 factory is declared in the header and referenced by the CLI regardless
// of the build configuration; a disabled build must still link tst-cuda-solve.
std::unique_ptr<Executor> v2_executor(const Workspace&, const MemoryPlan&, std::shared_ptr<CleanupStatus>) {
    throw Error(ErrorCode::not_built, "CUDA kernels were not built");
}
#endif
} // namespace tst::cuda
