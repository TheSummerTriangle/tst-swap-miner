// SPDX-License-Identifier: GPL-3.0-or-later
#include "tst/stratum.hpp"
#include "tst/supervisor.hpp"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <chrono>
#include "../research/x10.17-relay/tail_pipeline.hpp"
#include <vector>

using namespace tst::stratum;
namespace {
unsigned assertions = 0;
void check(bool ok, const char* why) { ++assertions; if (!ok) throw std::runtime_error(why); }
template<class E = ProtocolError, class F> void rejects(F f) {
    bool threw = false; try { f(); } catch (const E&) { threw = true; }
    check(threw,"expected bounded protocol failure");
}
std::string request_id(const std::string& frame) {
    const auto start = frame.find("\"id\":\"")+6;
    return frame.substr(start,frame.find('"',start)-start);
}
std::string response(std::string id, std::string result, std::string method = "", std::string error = "null") {
    return "{\"jsonrpc\":\"2.0\",\"id\":\""+id+"\",\"method\":\""+method+"\",\"result\":"+result+",\"error\":"+error+"}";
}
std::string job(std::string id = "\"mock-A\"", bool reduced = true) {
    return "{\"algo\":\"cuckaroo\",\"edgebits\":"+std::string(reduced?"10":"29")+
        ",\"proofsize\":32,\"noncebytes\":4,\"job_id\":"+id+
        ",\"height\":9007199254740993,\"difficulty\":340282366920938463463374607431768211455,\"pre_pow\":\""+
        tst::c29s::hex(tst::solver::synthetic_job(0,18).pre_pow)+"\""+
        (reduced?",\"tst_synthetic\":true,\"tst_seed\":0,\"tst_nonce\":18":"")+"}";
}
std::string auth(Protocol& protocol) {
    protocol.connected(0);
    auto out = protocol.outgoing(); check(out.size()==1 && out[0].find("\"method\":\"login\"")!=out[0].npos,"login missing");
    protocol.receive(response(request_id(out[0]),"\"ok\"","login"),1);
    out = protocol.outgoing(); check(out.size()==1,"job request missing");
    return request_id(out[0]);
}
void basics() {
    Statistics stats; Protocol p({},stats);
    const auto id = auth(p);
    p.receive(response(id,job("18446744073709551615",false),"getjobtemplate"),2);
    check(p.authenticated() && stats.authentications==1 && stats.jobs==1,"authentication/job lifecycle");
    check(p.current()->height==9007199254740993ULL,"height lost integer precision");
    check(p.current()->wire_id.numeric && p.current()->wire_id.text=="18446744073709551615","job id lost type/precision");
    check(p.current()->difficulty.words==std::array<std::uint32_t,4>{0xffffffff,0xffffffff,0xffffffff,0xffffffff},"difficulty lost precision");
    check(p.current()->work.graph.edge_bits==29 && !p.current()->work.synthetic,"mainnet metadata relabeled");
    const auto generation = p.current()->work.identity.generation;
    p.receive(response("Stratum",job("18446744073709551615",false),"getjobtemplate"),3);
    check(stats.duplicate_jobs==1 && p.current()->work.identity.generation==generation,"duplicate job restarted");
    p.disconnected(); check(!p.current() && !p.authenticated(),"disconnect retained work/auth");
    Statistics nested; Protocol on_login({},nested);
    on_login.connected(0); auto req = on_login.outgoing();
    on_login.receive(response(request_id(req[0]),job(),"getjobtemplate"),1);
    check(on_login.authenticated() && nested.jobs==1 && on_login.outgoing().empty(),"job-on-login unsupported");
}
void lifecycle() {
    Statistics stats; Protocol p({},stats);
    const auto id = auth(p);
    p.receive(response(id,job(),"getjobtemplate"),2);
    auto work = p.current()->work;
    tst::solver::CpuReferenceSolver solver;
    const auto solved = solver.solve(work);
    check(!solved.candidates.empty(),"deterministic reduced proof missing");
    auto candidate = solved.candidates.front();
    p.receive("{\"method\":\"job\",\"params\":"+job("\"opaque/job-B\"")+"}",3);
    check(stats.replacements==1,"same-height job replacement ignored");
    check(!p.submit(candidate,4) && stats.stale_dropped==1 && p.outgoing().empty(),"stale proof submitted");
    candidate.identity = p.current()->work.identity;
    check(p.submit(candidate,5),"current proof refused");
    auto out = p.outgoing(); auto submit_id = request_id(out[0]);
    check(out[0].find("\"job_id\":\"opaque/job-B\"")!=out[0].npos,"opaque wire job id not preserved");
    check(out[0].find("9007199254740993")!=out[0].npos,"submission height rounded");
    p.receive(response("Stratum",job("\"C\""),"getjobtemplate"),6);
    p.receive(response(submit_id,"\"stale\"","submit"),7);
    check(stats.remote_stale==1 && stats.late_responses==1 && stats.accepted==0,"late old-job reply misattributed");
    candidate.identity = p.current()->work.identity;
    check(p.submit(candidate,8),"current C proof refused"); out = p.outgoing();
    p.receive(response(request_id(out[0]),"null","submit","{\"code\":-32502,\"message\":\"wrong hash\"}"),9);
    check(stats.rejected==1,"rejected submission not counted");
    check(p.submit(candidate,10),"current proof refused"); out = p.outgoing();
    p.receive(response(request_id(out[0]),"\"ok\"","submit"),11);
    check(stats.accepted==1,"accepted submission not counted");
    p.receive(response("unknown","\"ok\"","submit"),12);
    check(stats.ignored_responses==1 && stats.accepted==1,"unmatched response accepted");
    p.submit(candidate,13); out = p.outgoing(); submit_id = request_id(out[0]);
    p.disconnected(); check(stats.lost_submissions==1,"lost in-flight proof not recorded");
    p.connected(14); out = p.outgoing();
    check(out.size()==1 && out[0].find("submit")==out[0].npos && request_id(out[0])!=submit_id,"proof replayed on reconnect");
    p.receive(response(submit_id,"\"ok\"","submit"),15);
    check(stats.accepted==1,"previous-connection response accepted");
}
void drops_queued_shares_on_replacement() {
    Statistics stats; Protocol p({},stats);
    const auto id = auth(p);
    p.receive(response(id,job(),"getjobtemplate"),2);
    auto candidate = tst::solver::CpuReferenceSolver{}.solve(p.current()->work).candidates.at(0);
    check(p.submit(candidate,3),"old-job proof refused before replacement");
    const auto sent = p.next_outgoing();
    check(sent && sent->share_nonce==candidate.nonce,"first share missing from transport queue");
    check(p.submit(candidate,4),"second old-job share failed to queue");
    p.receive(response("Stratum",job(),"getjobtemplate"),5);
    check(stats.duplicate_jobs==1 && stats.stale_dropped==0,"duplicate job discarded queued work");
    p.receive(response("Stratum",job("\"B\""),"getjobtemplate"),6);
    check(!p.next_outgoing() && stats.submissions==1 && stats.stale_dropped==1,
          "unsent old-job share survived a replacement");
    p.receive(response(request_id(sent->text),"\"stale\"","submit"),7);
    check(stats.remote_stale==1 && stats.late_responses==1,"sent old-job share lost its reply");
    candidate.identity = p.current()->work.identity;
    check(p.submit(candidate,8),"replacement share could not reuse an unsent nonce");
    const auto current = p.next_outgoing();
    check(current && current->text.find("\"job_id\":\"B\"")!=std::string::npos,
          "replacement share sent with the wrong job");
}
void malformed() {
    for (const auto& frame : std::vector<std::string>{"{broken}","[]","{\"id\":1,\"id\":2}",std::string(16385,'x'),
          "{\"x\":\"\\uD800\"}","{\"x\":NaN}","{\"a\":[[[[[[[[[[[[[[[[[0]]]]]]]]]]]]]]]]]}"}) {
        Statistics s; Protocol p({},s); rejects([&] { p.receive(frame,0); });
    }
    for (const auto& [from,to] : std::vector<std::pair<std::string,std::string>>{
          {"\"proofsize\":32","\"proofsize\":42"},{"\"noncebytes\":4","\"noncebytes\":8"},
          {"\"edgebits\":10","\"edgebits\":30"},{"\"cuckaroo\"","\"cuckarood\""},
          {"340282366920938463463374607431768211455","340282366920938463463374607431768211456"},
          {"340282366920938463463374607431768211455","1.5"},{"340282366920938463463374607431768211455","0"},
          {"9007199254740993","18446744073709551616"},{"\"tst_synthetic\":true","\"tst_synthetic\":false"}}) {
        Statistics s; Protocol p({},s); auto id = auth(p);
        auto payload = job(); payload.replace(payload.find(from),from.size(),to);
        rejects([&] { p.receive(response(id,payload,"getjobtemplate"),2); });
    }
    Statistics s; Protocol p({},s); p.connected(0); auto out = p.outgoing();
    rejects([&] { p.receive(response(request_id(out[0]),"\"ok\"","submit"),1); });
    rejects([&] { p.receive(response(request_id(out[0]),"\"ok\"","login","{\"code\":-1}"),1); });
    Statistics rejected; Protocol bad({},rejected); bad.connected(0); out = bad.outgoing();
    rejects<AuthenticationError>([&] { bad.receive(response(request_id(out[0]),"null","login","{\"code\":-1}"),1); });
    check(rejected.authentication_failures==1,"failed auth not counted");
}
void timing() {
    check(backoff_ms(0,25,100)==25 && backoff_ms(1,25,100)==50 && backoff_ms(20,25,100)==100,"backoff not bounded");
    rejects<std::invalid_argument>([] { backoff_ms(0,100,50); });
    Statistics s; ProtocolConfig cfg; cfg.response_timeout_ms=50; cfg.keepalive_ms=50;
    Protocol p(cfg,s); p.connected(0); p.tick(49);
    rejects<DeadlineError>([&] { p.tick(50); });
    std::stop_source stop; stop.request_stop();
    RunConfig run; run.port=44444; tst::solver::CpuReferenceSolver solver;
    const auto report=run_local(run,solver,stop.get_token());
    check(report.reason=="cancelled" && report.statistics.connections==0,"pre-cancelled session connected");
    run.port=19950; rejects<std::invalid_argument>([&] { run_local(run,solver); });
}
void swap_pool_keepalive() {
    Statistics stats; ProtocolConfig cfg; cfg.response_timeout_ms=50; cfg.keepalive_ms=50;
    Protocol p(cfg,stats); const auto id=auth(p);
    p.receive(response(id,job(),"getjobtemplate"),2);
    p.tick(53);
    auto out=p.outgoing();
    const std::string expected = R"({"jsonrpc":"2.0","id":"3","method":"keepalived","params":{}})" "\n";
    check(out == std::vector{expected} && stats.keepalives==1,
          "wrong Swap pool heartbeat request");
    p.receive("{\"jsonrpc\":\"2.0\",\"id\":\""+request_id(out[0])+"\",\"result\":{\"status\":\"KEEPALIVED\"}}",54);
    p.tick(103);
    check(p.outgoing().empty() && p.authenticated(),"heartbeat response did not settle the request");
    p.tick(104);
    out=p.outgoing();
    check(out.size()==1,"second heartbeat missing");
    rejects([&] { p.receive(response(request_id(out[0]),"{\"status\":\"UNKNOWN\"}"),105); });
}
void recorded_micropool(const char* transcript, const char* historical_block) {
    std::ifstream capture(transcript), block(historical_block);
    std::array<std::string, 6> wire;
    for (auto& line : wire) check(bool(std::getline(capture, line)), "micropool transcript truncated");
    std::string header, nonce, proof;
    check(bool(std::getline(block, header) && std::getline(block, nonce) && std::getline(block, proof)),
          "historical fixture truncated");

    ProtocolConfig config;
    config.live = true;
    config.credentials = {"tst-wire-fixture.1", "x", "TST-Miner/Swap"};
    std::vector<std::string> events;
    config.log = [&](std::string_view event) { events.emplace_back(event); };
    Statistics stats;
    Protocol protocol(config, stats);
    protocol.connected(0);
    check(protocol.outgoing() == std::vector{wire[0] + "\n"}, "recorded login request mismatch");
    protocol.receive(wire[1], 1);
    check(protocol.outgoing() == std::vector{wire[2] + "\n"}, "recorded getjobtemplate request mismatch");
    protocol.receive(wire[3], 2);
    const auto real_job = *protocol.current();
    check(real_job.height == 16276148 && real_job.wire_id == WireId{"1199556709", false} &&
          real_job.work.pre_pow.size() == 83 && !real_job.work.synthetic &&
          real_job.work.graph.mainnet_parameters(), "recorded live job mismatch");
    protocol.tick(1100);
    check(protocol.outgoing().empty(), "micropool does not implement application keepalives");

    // Keep the captured job wire shape and replace its work with a known real proof.
    auto replay = wire[3];
    const auto original = tst::c29s::hex(real_job.work.pre_pow);
    replay.replace(replay.find(original), original.size(), header);
    protocol.receive(replay, 1101);
    tst::solver::Candidate candidate{protocol.current()->work.identity, 0xffffffffu, {}};
    rejects([&] { protocol.submit(candidate, 1102); });
    check(protocol.outgoing().empty(), "recorded invalid submission passed local validation");
    candidate.nonce = tst::c29s::parse_u32(nonce);
    const auto edges = tst::c29s::parse_proof(proof);
    check(edges.size() == candidate.edges.size(), "historical proof size");
    std::copy(edges.begin(), edges.end(), candidate.edges.begin());

    auto above_target = replay;
    const std::string difficulty = "\"difficulty\":1";
    above_target.replace(above_target.find(difficulty), difficulty.size(),
        "\"difficulty\":340282366920938463463374607431768211455");
    protocol.receive(above_target, 1103);
    candidate.identity = protocol.current()->work.identity;
    check(!protocol.submit(candidate, 1104) && protocol.outgoing().empty(), "above-target proof was submitted");
    protocol.receive(replay, 1105);
    candidate.identity = protocol.current()->work.identity;
    check(protocol.submit(candidate, 1106), "known valid proof was refused");
    auto expected = wire[4];
    expected.replace(expected.find("4294967295"), 10, nonce);
    const auto start = expected.find('[') + 1;
    expected.replace(start, expected.find(']',start) - start, proof);
    check(protocol.outgoing() == std::vector{expected + "\n"}, "submit differs from recorded wire format");
    protocol.receive(wire[5], 1107);
    check(stats.rejected == 1 && stats.accepted == 0 && events.back().find("wrong hash") != std::string::npos,
          "recorded reject outcome or reason lost");

    check(protocol.submit(candidate, 1108), "second replay proof refused");
    const auto sent = protocol.outgoing().at(0);
    rejects([&] { protocol.receive(response(request_id(sent), "{}", "submit"), 1109); });
    protocol.disconnected();
    check(stats.lost_submissions == 1, "malformed matched reply lost submission accounting");

    config.log = {};
    Statistics sustained;
    Protocol bounded(config, sustained);
    bounded.connected(0);
    (void)bounded.outgoing();
    bounded.receive(wire[1], 1);
    (void)bounded.outgoing();
    bounded.receive(replay, 2);
    candidate.identity = bounded.current()->work.identity;
    // Run above the former lifetime ceiling with the maximum in-flight count,
    // recycling the same fixture proof to isolate the request accounting.
    for (std::uint64_t batch = 0; batch < 2100; ++batch) {
        const auto now = 3 + batch * 2;
        for (int i = 0; i < 8; ++i)
            check(bounded.submit(candidate, now), "pending window rejected a share with room available");
        check(!bounded.submit(candidate, now), "pending share window exceeded its bound");
        const auto frames = bounded.outgoing();
        check(frames.size() == 8, "pending window wrote more than eight shares");
        for (const auto& frame : frames)
            bounded.receive(response(request_id(frame), "\"ok\"", "submit"), now + 1);
    }
    check(sustained.accepted == 16800 && sustained.submissions == 16800 &&
          sustained.share_queue_full == 2100, "long-running share accounting failed");
}
void reference_public_pool() {
    ProtocolConfig config;
    config.live = true;
    Statistics stats;
    Protocol protocol(config, stats);
    protocol.connected(0);
    const auto id = request_id(protocol.outgoing().at(0));
    protocol.receive("{\"jsonrpc\":\"2.o\",\"id\":\"1\",\"method\":\"login\",\"result\":\"ok\"}",1);
    check(!protocol.authenticated(), "uncorrelated notification consumed login request");
    protocol.receive(response(id,job("\"pool-A\"",false),"getjobtemplate"),2);
    check(protocol.authenticated() && protocol.outgoing().empty(), "initial public job did not settle login");
    protocol.tick(1002);
    const auto heartbeat = protocol.outgoing().at(0);
    protocol.receive("{\"jsonrpc\":\"2.o\",\"id\":\"2\",\"method\":\"getjobtemplate\",\"result\":" +
        job("123",false) + "}", 1003);
    check(stats.replacements == 1 && protocol.current()->wire_id == WireId{"123",true},
          "public pool job push collided with pending request id");
    protocol.receive(response(request_id(heartbeat),"{\"status\":\"KEEPALIVED\"}"),1004);
    rejects([&] { protocol.receive(response("Stratum",job(),"getjobtemplate"),1005); });
}
void live_transport(std::uint16_t port, bool streaming, bool drop = false) {
    // The server supplies the captured job. Exercise live dispatch with a
    // deterministic recorder in place of the native CUDA backend.
    class Recorder final : public tst::solver::Solver {
    public:
        std::string_view name() const noexcept override { return "record-mainnet-job"; }
        std::uint64_t memory_required(tst::solver::Graph, const tst::solver::Limits&) const override { return 0; }
        tst::solver::Result solve(const tst::solver::Job& work, const tst::solver::Limits&, std::stop_token) const override {
            check(!work.synthetic && work.graph.mainnet_parameters() && work.nonce > 0 &&
                  work.pre_pow.size() == 83, "live dispatch changed the pool graph or initial nonce");
            tst::solver::Result result;
            result.statistics.graphs_started = result.statistics.graphs_completed = 1;
            return result;
        }
    };
    RunConfig config;
    config.pool_host = "127.0.0.1";
    config.port = port;
    config.max_graphs = streaming ? 3 : 1;
    config.max_reconnects = 0;
    config.protocol.credentials = {"tst-wire-fixture.1", "x", "TST-Miner/Swap"};
    std::mutex log_mutex;
    std::vector<std::string> logs;
    config.protocol.log = [&](std::string_view event) {
        std::lock_guard lock(log_mutex);
        logs.emplace_back(event);
    };
    unsigned pipelines = 0;
    const PoolPipeline pipeline = [&](const PoolHooks& hooks, std::optional<unsigned> count, std::stop_token) {
        ++pipelines;
        for (unsigned i = 0; i < count.value(); ++i) {
            auto work = hooks.next();
            check(work.nonce == i+1, "pool pipeline skipped or repeated a nonce");
            auto result = Recorder{}.solve(work, {}, {});
            // A mismatched identity is a verified solution that is not a share:
            // it must count in `solutions` and be refused by the protocol.
            result.candidates.push_back({tst::solver::Identity{work.identity.generation + 100, 0}, work.nonce, {}});
            if (drop && i == 0) hooks.drop(work, result);
            else hooks.publish(work, result);
        }
    };
    const auto result = streaming ? run_pool(config, pipeline) : run_pool(config, Recorder{});
    const unsigned expected = config.max_graphs.value() - (drop ? 1u : 0u);
    check(result.reason == "graph_limit" && result.statistics.jobs == 1 &&
          result.statistics.graphs_completed == expected &&
          (!drop || result.statistics.graphs_superseded == 1) &&
          pipelines == unsigned(streaming), "live socket did not dispatch captured mainnet work");
    check(result.statistics.solutions == (streaming ? expected : 0u), "solution counter lost verified proofs");
    check(result.statistics.submissions == 0 && result.statistics.stale_dropped == result.statistics.solutions,
          "non-share solutions were submitted or not counted as locally stale");
    std::lock_guard lock(log_mutex);
    const auto count_event = [&](std::string_view needle) {
        return std::count_if(logs.begin(), logs.end(), [&](const std::string& line) {
            return line.find(needle) != std::string::npos;
        });
    };
    check(count_event("\"event\":\"stats\"") == 1 && count_event("\"kind\":\"exit\"") == 1,
          "exit statistics event missing");
    check(count_event("\"event\":\"solution\"") == (streaming ? expected : 0u),
          "solution event count does not match verified proofs");
}

void continuous_transport(std::uint16_t port, std::string_view mode) {
    using namespace std::chrono_literals;
    RunConfig config;
    config.pool_host = "127.0.0.1";
    config.port = port;
    config.max_reconnects = 1;
    config.protocol.credentials = {"tst-wire-fixture.1", "x", "TST-Miner/Swap"};
    if (mode == "--test-pool-duration") config.duration_ms = 150;
    if (mode == "--test-pool-day") config.duration_ms = 86400000;

    std::stop_source stop;
    std::uint64_t previous_generation = 0;
    std::uint32_t previous_nonce = 0;
    unsigned generations = 0;
    const PoolPipeline pipeline = [&](const PoolHooks& hooks, std::optional<unsigned> limit, std::stop_token token) {
        check(!limit, "an implicit lifetime graph limit reached the pool relay");
        while (!token.stop_requested()) {
            const auto job = hooks.next();
            const bool new_job = job.identity.generation != previous_generation;
            if (new_job) {
                ++generations;
                previous_generation = job.identity.generation;
                if (mode == "--test-pool-headers")
                    check(job.nonce == 1, "distinct header did not start at nonce one");
            }
            if (mode != "--test-pool-headers")
                check(job.nonce == previous_nonce + 1, "live reconnect reused a nonce");
            previous_nonce = job.nonce;
            tst::solver::Result result;
            result.statistics.graphs_completed = 1;
            hooks.publish(job, result);
            if (new_job && (mode == "--test-pool-headers" || mode == "--test-pool-reconnect"))
                std::cout << "job" << std::endl;
            if ((mode == "--test-pool-reconnect" && generations == 4) ||
                (mode == "--test-pool-headers" && generations == 1100) ||
                (mode == "--test-pool-day" && job.nonce > 24)) stop.request_stop();
            std::this_thread::sleep_for(1ms);
        }
    };
    const auto result = run_pool(config, pipeline, stop.get_token());
    if (mode == "--test-pool-duration") {
        check(result.reason == "duration_limit" && result.statistics.graphs_completed > 0 &&
              result.elapsed_seconds >= 0.15 && result.elapsed_seconds < 2,
              "explicit pool duration did not stop an active session");
    } else {
        check(result.reason == "cancelled" && result.statistics.graphs_completed > 0,
              "unlimited or day-long pool session did not finish by cancellation");
        if (mode == "--test-pool-reconnect")
            check(result.statistics.reconnects == 3, "productive reconnects consumed a lifetime budget");
        if (mode == "--test-pool-headers")
            check(result.statistics.jobs == 1100, "header churn stopped mining");
    }
}

void relay_limits() {
    struct FakeBatch {
        struct Attempt { unsigned fault = 0; x10::TailTiming timing; };
        std::stop_source& source;
        unsigned published = 0;
        bool cancel = false;
        Attempt prepare(std::uint64_t, std::size_t) { return {}; }
        void search(Attempt&, std::stop_token) {}
        void recover(Attempt&) {}
        void retry(Attempt&, std::stop_token) {}
        void publish(Attempt&) { if (++published == 20 && cancel) source.request_stop(); }
    };
    for (const unsigned workers : {0u, 1u, 3u}) {
        std::stop_source source;
        const x10::RelayOptions options{workers, workers != 0};
        FakeBatch bounded{source};
        check(x10::run_tails(bounded, 15, options, source.get_token()).publishes == 15 &&
              bounded.published == 15, "explicit relay graph limit lost work");
        FakeBatch continuous{source, 0, true};
        try {
            x10::run_tails(continuous, std::nullopt, options, source.get_token());
        } catch (const std::runtime_error&) {
            check(source.stop_requested() && continuous.published == 20, "unlimited relay ended early");
            continue;
        }
        throw std::runtime_error("unlimited relay exited without cancellation");
    }
}

void failover_transport(std::uint16_t primary, std::uint16_t backup, bool wrap) {
    RunConfig config;
    config.pools = {{"127.0.0.1", primary}, {"127.0.0.1", backup}};
    config.pool_host = "127.0.0.1";
    config.port = primary;
    config.failover_after = 1;
    config.duration_ms = wrap ? 2000 : 2000;
    config.max_graphs = 1;
    config.max_reconnects = wrap ? 3 : 1;
    config.backoff_initial_ms = 10;
    config.backoff_max_ms = 40;
    config.connect_timeout_ms = 300;
    config.protocol.credentials = {"tst-wire-fixture.1", "x", "TST-Miner/Swap"};
    unsigned switches = 0;
    config.protocol.log = [&](std::string_view event) {
        if (event.find("\"event\":\"pool_switch\"") != std::string_view::npos) ++switches;
    };
    const PoolPipeline pipeline = [](const PoolHooks& hooks, std::optional<unsigned> count, std::stop_token) {
        for (unsigned i = 0; i < count.value(); ++i) {
            const auto work = hooks.next();
            tst::solver::Result result;
            result.statistics.graphs_started = result.statistics.graphs_completed = 1;
            hooks.publish(work, result);
        }
    };
    const auto result = run_pool(config, pipeline);
    if (wrap) {
        check(result.reason == "reconnect_limit" && result.statistics.pool_switches >= 2 &&
              result.statistics.pool_failures >= 3 && switches == result.statistics.pool_switches &&
              result.statistics.connections >= 3, "bounded ordered failover did not wrap or respect its limit");
    } else {
        check(result.reason == "graph_limit" && result.statistics.pool_switches == 1 &&
              result.statistics.pool_failures >= 1 && result.statistics.jobs == 1 &&
              result.statistics.graphs_completed == 1 && result.statistics.submissions == 0 &&
              switches == 1, "backup pool did not take over after the failure threshold");
    }
}
}

// Drives a budget the way a session does and records the pool behind each
// connection until no pool is eligible.
std::string rotation(PoolBudget& budget, std::size_t limit = 64) {
    std::string order;
    std::optional<std::size_t> pool = 0;
    while (pool && order.size() < limit) {
        order += static_cast<char>('0' + *pool);
        budget.connecting(*pool);
        pool = budget.next(*pool, false);
    }
    return order;
}

void pool_budget() {
    {
        PoolBudget budget(2, 2, 3);
        check(rotation(budget) == "000111", "finite limit below the threshold skipped a pool");
    }
    {
        PoolBudget budget(3, 0, 3);
        check(rotation(budget) == "012", "zero retries must still try every pool once");
    }
    {
        PoolBudget budget(2, 4, 3);
        check(rotation(budget) == "0001110011", "remaining retries were not kept per pool");
    }
    {
        PoolBudget budget(1, 2, 3);
        check(rotation(budget) == "000", "single pool limit changed");
    }
    {
        PoolBudget budget(2, {}, 2);
        check(rotation(budget, 9) == "001100110", "unlimited recovery stopped or lost its order");
    }
    {
        PoolBudget budget(3, {}, 3);
        budget.connecting(0);
        check(budget.next(0, true) == 1u, "permanent rejection did not fail over at once");
        budget.connecting(1);
        check(budget.next(1, true) == 2u, "second rejection did not move on");
        budget.connecting(2);
        check(budget.next(2, false) == 2u, "rejected pools became eligible again");
        budget.connecting(2);
        check(!budget.next(2, true), "no eligible pool must end the session");
    }
    {
        PoolBudget budget(2, 1, 3);
        check(rotation(budget) == "0011", "setup");
        budget.productive(1);
        // The productive connection is pool 1's initial one; pool 0 is whole again.
        std::string order;
        std::optional<std::size_t> pool = budget.next(1, false);
        while (pool && order.size() < 16) {
            order += static_cast<char>('0' + *pool);
            budget.connecting(*pool);
            pool = budget.next(*pool, false);
        }
        check(order == "100", "productive session did not restore every budget");
    }
}

void difficulty_update() {
    Statistics stats; Protocol p({},stats);
    const auto id = auth(p);
    const auto base = job();
    p.receive(response(id, base, "getjobtemplate"), 2);
    check(p.current().has_value(), "difficulty baseline job missing");
    const auto generation = p.current()->work.identity.generation;
    auto changed = base;
    changed.replace(changed.find("\"difficulty\":340282366920938463463374607431768211455"),
                    52, "\"difficulty\":2");
    p.receive("{\"method\":\"job\",\"params\":" + changed + "}", 3);
    check(stats.replacements == 1 && stats.jobs == 2, "difficulty change not a replacement");
    check(p.current()->work.identity.generation != generation, "difficulty change kept old generation");
    check(p.current()->difficulty.words == std::array<std::uint32_t,4>{2,0,0,0},
          "difficulty words not updated exactly");
    auto duplicate = changed;
    p.receive("{\"method\":\"job\",\"params\":" + duplicate + "}", 4);
    check(stats.duplicate_jobs == 1 && stats.replacements == 1, "identical difficulty job not a duplicate");
}

void temporary_pool_pause() {
    for (const char* code : {"-32506", "-32508"}) {
        Statistics stats;
        ProtocolConfig cfg;
        cfg.live = true;
        Protocol p(cfg, stats);
        const auto id = auth(p);
        p.receive(response(id, "null", "getjobtemplate",
                           std::string("{\"code\":") + code + ",\"message\":\"temporary\"}"), 2);
        check(p.authenticated() && !p.current(), "temporary pool error dropped auth or installed work");
        check(p.outgoing().empty() && stats.protocol_errors == 0 && stats.authentication_failures == 0,
              "temporary pool error became protocol/auth failure or queued retry");
        p.tick(1000000);
        check(p.outgoing().empty(), "temporary pool wait emitted traffic");
        p.receive("{\"id\":\"Stratum\",\"method\":\"getjobtemplate\",\"params\":" +
                  job("\"resume-A\"", false) + "}", 1000001);
        check(p.current().has_value() && stats.jobs == 1,
              "fresh push did not resume after temporary pool error");
    }
    Statistics login_stats;
    ProtocolConfig login_cfg;
    login_cfg.live = true;
    Protocol login(login_cfg, login_stats);
    login.connected(0);
    const auto out = login.outgoing();
    rejects<PoolCapacityError>([&] {
        login.receive(response(request_id(out[0]), "null", "login",
                               "{\"code\":-32508,\"message\":\"session limit\"}"), 1);
    });
    check(login_stats.authentication_failures == 0 && !login.authenticated(),
          "login capacity error changed classification to auth failure");

    Statistics bad_login_stats;
    ProtocolConfig bad_login_cfg;
    bad_login_cfg.live = true;
    Protocol bad_login(bad_login_cfg, bad_login_stats);
    bad_login.connected(0);
    const auto bad_out = bad_login.outgoing();
    rejects<AuthenticationError>([&] {
        bad_login.receive(response(request_id(bad_out[0]), "null", "login",
                                   "{\"code\":-32504,\"message\":\"invalid login\"}"), 1);
    });
    check(bad_login_stats.authentication_failures == 1,
          "permanent invalid credentials not classified as authentication failure");
}

void stale_work_invalidation() {
    Statistics stats;
    ProtocolConfig cfg;
    cfg.keepalive_ms = 60000;
    Protocol p(cfg, stats);
    const auto id = auth(p);
    p.receive(response(id, job("\"A\""), "getjobtemplate"), 2);
    auto candidate = tst::solver::CpuReferenceSolver{}.solve(p.current()->work).candidates.at(0);
    check(p.submit(candidate, 3), "current-job proof refused");
    const auto sent = p.next_outgoing();
    check(sent && sent->share_nonce == candidate.nonce, "current-job share missing");
    check(p.submit(candidate, 4), "second current-job share refused");
    p.receive(response(request_id(sent->text), "\"stale\"", "submit"), 5);
    check(stats.remote_stale == 1 && stats.late_responses == 0 && !p.current() && p.authenticated(),
          "current stale did not invalidate only active work");
    check(!p.next_outgoing() && stats.submissions == 1 && stats.stale_dropped == 1,
          "unsent share survived current stale invalidation");
    check(!p.submit(candidate, 6), "invalidated work accepted a new candidate");

    p.receive("{\"method\":\"job\",\"params\":" + job("\"B\"") + "}", 7);
    check(p.current() && p.current()->wire_id.text == "B", "fresh job did not resume after stale");

    Statistics late_stats;
    Protocol q(cfg, late_stats);
    const auto qid = auth(q);
    q.receive(response(qid, job("\"A\""), "getjobtemplate"), 2);
    auto old_candidate = tst::solver::CpuReferenceSolver{}.solve(q.current()->work).candidates.at(0);
    check(q.submit(old_candidate, 3), "old-job proof refused");
    const auto old_frame = q.next_outgoing();
    q.receive("{\"method\":\"job\",\"params\":" + job("\"B\"") + "}", 4);
    q.receive(response(request_id(old_frame->text), "\"stale\"", "submit"), 5);
    check(q.current() && q.current()->wire_id.text == "B" &&
          late_stats.remote_stale == 1 && late_stats.late_responses == 1,
          "late stale invalidated newer work");
    auto new_candidate = tst::solver::CpuReferenceSolver{}.solve(q.current()->work).candidates.at(0);
    check(q.submit(new_candidate, 6), "newer work unusable after late stale");

    for (const char* code : {"-32501", "-32502", "-32503"}) {
        Statistics rejected_stats;
        Protocol r(cfg, rejected_stats);
        const auto rid = auth(r);
        r.receive(response(rid, job("\"R\""), "getjobtemplate"), 2);
        auto rejected_candidate = tst::solver::CpuReferenceSolver{}.solve(r.current()->work).candidates.at(0);
        check(r.submit(rejected_candidate, 3), "proof refused before reject");
        const auto frame = r.next_outgoing();
        r.receive(response(request_id(frame->text), "null", "submit",
                           std::string("{\"code\":") + code + ",\"message\":\"rejected\"}"), 4);
        check(r.current() && r.authenticated() && rejected_stats.rejected == 1 &&
              rejected_stats.remote_stale == 0,
              "ordinary rejected share suspended valid work");
        check(r.submit(rejected_candidate, 5), "valid work unusable after ordinary reject");
    }
}

void pool_pause_pipeline(std::uint16_t port) {
    RunConfig config;
    config.pool_host = "127.0.0.1";
    config.port = port;
    config.max_graphs = 1;
    config.max_reconnects = 0;
    config.duration_ms = 3000;
    config.protocol.credentials = {"tst-wire-fixture.1", "x", "TST-Miner/Swap"};
    config.protocol.response_timeout_ms = 300;
    bool started = false;
    const PoolPipeline pipeline = [&](const PoolHooks& hooks, std::optional<unsigned> count, std::stop_token) {
        check(count && *count == 1, "pause pipeline count changed");
        const auto work = hooks.next();
        check(work.nonce == 1, "pause pipeline nonce changed");
        started = true;
        tst::solver::Result result;
        result.statistics.graphs_started = result.statistics.graphs_completed = 1;
        hooks.publish(work, result);
    };
    const auto result = run_pool(config, pipeline);
    check(started && result.reason == "graph_limit" && result.statistics.jobs == 1 &&
          result.statistics.connections == 1 && result.statistics.reconnects == 0 &&
          result.statistics.protocol_errors == 0 && result.statistics.timeouts == 0 &&
          result.statistics.graphs_completed == 1,
          "pool pause did not wait idle and resume on fresh push");
}

void idle_watchdog_child(std::uint16_t port, const char* heartbeat_path) {
    RunConfig config;
    config.pool_host = "127.0.0.1";
    config.port = port;
    config.max_graphs = 1;
    config.max_reconnects = 0;
    config.duration_ms = 6000;
    config.protocol.credentials = {"tst-wire-fixture.1", "x", "TST-Miner/Swap"};
    config.protocol.response_timeout_ms = 300;
    config.watchdog_heartbeat_path = heartbeat_path;
    bool saw_waiting = false;
    config.telemetry = [&](const TelemetrySample& sample) {
        if (sample.pool_state == PoolState::waiting_for_job) saw_waiting = true;
    };
    bool started = false;
    const PoolPipeline pipeline = [&](const PoolHooks& hooks, std::optional<unsigned> count, std::stop_token) {
        check(count && *count == 1, "idle watchdog child count changed");
        const auto work = hooks.next();
        started = true;
        tst::solver::Result result;
        result.statistics.graphs_started = result.statistics.graphs_completed = 1;
        hooks.publish(work, result);
    };
    const auto result = run_pool(config, pipeline);
    check(started && saw_waiting && result.reason == "graph_limit" && result.statistics.jobs == 1 &&
          result.statistics.connections == 1 && result.statistics.reconnects == 0 &&
          result.statistics.protocol_errors == 0 && result.statistics.timeouts == 0 &&
          result.statistics.graphs_completed == 1,
          "idle watchdog child did not wait/resume or report waiting telemetry");
}

void idle_watchdog_parent(std::uint16_t port) {
    const auto stem = (std::filesystem::temp_directory_path() /
        ("tst-mp011c-idle-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))).string();
    const auto heartbeat = stem + ".heartbeat";
    tst::supervisor::Policy policy;
    policy.timeout_ms = 400;
    policy.max_restarts = 0;
    policy.backoff_initial_ms = 10;
    policy.backoff_max_ms = 20;
    const std::vector<std::string> command{tst::supervisor::self_executable(),
        "--test-idle-watchdog-child", std::to_string(port), heartbeat};
    const auto outcome = tst::supervisor::run(command, heartbeat, std::nullopt, "--duration-ms", policy);
    std::error_code ignored;
    std::filesystem::remove(heartbeat, ignored);
    check(outcome.exit_code == 0 && outcome.restarts == 0 && outcome.hangs == 0 &&
          outcome.reason == "worker_exited", "idle pool wait was restarted by watchdog");
}

void active_hang_child(std::uint16_t port, const char* heartbeat_path, const char* marker_path) {
    if (std::filesystem::exists(marker_path)) return;
    {
        std::ofstream marker(marker_path);
        check(bool(marker), "cannot create active hang marker");
    }
    RunConfig config;
    config.pool_host = "127.0.0.1";
    config.port = port;
    config.max_reconnects = 0;
    config.duration_ms = 5000;
    config.protocol.credentials = {"tst-wire-fixture.1", "x", "TST-Miner/Swap"};
    config.protocol.response_timeout_ms = 300;
    config.watchdog_heartbeat_path = heartbeat_path;
    const PoolPipeline pipeline = [](const PoolHooks& hooks, std::optional<unsigned>, std::stop_token token) {
        (void)hooks.next();
        for (int i = 0; i < 200 && !token.stop_requested(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    };
    (void)run_pool(config, pipeline);
}

void active_hang_parent(std::uint16_t port) {
    const auto stem = (std::filesystem::temp_directory_path() /
        ("tst-mp011c-hang-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))).string();
    const auto heartbeat = stem + ".heartbeat";
    const auto marker = stem + ".marker";
    std::error_code ignored;
    std::filesystem::remove(heartbeat, ignored);
    std::filesystem::remove(marker, ignored);
    tst::supervisor::Policy policy;
    policy.timeout_ms = 400;
    policy.max_restarts = 1;
    policy.backoff_initial_ms = 10;
    policy.backoff_max_ms = 20;
    const std::vector<std::string> command{tst::supervisor::self_executable(),
        "--test-active-hang-child", std::to_string(port), heartbeat, marker};
    const auto outcome = tst::supervisor::run(command, heartbeat, std::nullopt, "--duration-ms", policy);
    std::filesystem::remove(heartbeat, ignored);
    std::filesystem::remove(marker, ignored);
    check(outcome.hangs == 1 && outcome.restarts == 1 && outcome.exit_code == 0 &&
          outcome.reason == "worker_exited", "stalled active worker was not recovered by watchdog");
}

void reconnect_recovery_child(std::uint16_t port, const char* heartbeat_path) {
    RunConfig config;
    config.pool_host = "127.0.0.1";
    config.port = port;
    config.max_graphs = 1;
    config.connect_timeout_ms = 300;
    config.duration_ms = 8000;
    config.protocol.credentials = {"tst-wire-fixture.1", "x", "TST-Miner/Swap"};
    config.protocol.response_timeout_ms = 300;
    if (heartbeat_path && *heartbeat_path) config.watchdog_heartbeat_path = heartbeat_path;
    bool started = false;
    const PoolPipeline pipeline = [&](const PoolHooks& hooks, std::optional<unsigned> count, std::stop_token) {
        check(count && *count == 1, "reconnect recovery child count changed");
        const auto work = hooks.next();
        started = true;
        tst::solver::Result result;
        result.statistics.graphs_started = result.statistics.graphs_completed = 1;
        hooks.publish(work, result);
    };
    const auto result = run_pool(config, pipeline);
    check(started && result.reason == "graph_limit" && result.statistics.jobs == 1 &&
          result.statistics.connections >= 4 && result.statistics.reconnects >= 3 &&
          result.statistics.pool_failures >= 3 && result.statistics.protocol_errors == 0 &&
          result.statistics.timeouts == 0,
          "default live reconnect did not recover past the previous finite budget");
}

void supervise_reconnect_parent(std::uint16_t port) {
    const auto stem = (std::filesystem::temp_directory_path() /
        ("tst-mp011c-reconnect-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))).string();
    const auto heartbeat = stem + ".heartbeat";
    tst::supervisor::Policy policy;
    policy.timeout_ms = 400;
    policy.max_restarts = 0;
    policy.backoff_initial_ms = 10;
    policy.backoff_max_ms = 20;
    const std::vector<std::string> command{tst::supervisor::self_executable(),
        "--test-reconnect-recovery-child", std::to_string(port), heartbeat};
    const auto outcome = tst::supervisor::run(command, heartbeat, std::nullopt, "--duration-ms", policy);
    std::error_code ignored;
    std::filesystem::remove(heartbeat, ignored);
    check(outcome.exit_code == 0 && outcome.restarts == 0 && outcome.hangs == 0 &&
          outcome.reason == "worker_exited", "reconnect wait caused watchdog restarts");
}

void permanent_error_child(std::uint16_t port, std::string_view kind) {
    RunConfig config;
    config.pool_host = "127.0.0.1";
    config.port = port;
    config.max_graphs = 1;
    config.connect_timeout_ms = 300;
    config.duration_ms = 2000;
    config.backoff_initial_ms = 10;
    config.backoff_max_ms = 20;
    config.protocol.credentials = {"tst-wire-fixture.1", "x", "TST-Miner/Swap"};
    config.protocol.response_timeout_ms = 300;
    const PoolPipeline pipeline = [](const PoolHooks& hooks, std::optional<unsigned>, std::stop_token) {
        (void)hooks.next();
    };
    const auto result = run_pool(config, pipeline);
    if (kind == "auth") {
        check(result.reason == "authentication_failed" &&
              result.statistics.authentication_failures == 1 &&
              result.statistics.connections == 1 && result.statistics.reconnects == 0,
              "default live retried invalid credentials");
    } else {
        check(result.reason == "protocol_error" && result.statistics.protocol_errors == 1 &&
              result.statistics.connections == 1 && result.statistics.reconnects == 0,
              "default live retried incompatible protocol");
    }
}

void permanent_failover_child(std::uint16_t primary, std::uint16_t backup, std::string_view kind) {
    RunConfig config;
    config.pools = {{"127.0.0.1", primary}, {"127.0.0.1", backup}};
    config.pool_host = "127.0.0.1";
    config.port = primary;
    config.failover_after = 1;
    config.max_graphs = 1;
    config.connect_timeout_ms = 300;
    config.duration_ms = 2000;
    config.backoff_initial_ms = 10;
    config.backoff_max_ms = 20;
    config.protocol.credentials = {"tst-wire-fixture.1", "x", "TST-Miner/Swap"};
    config.protocol.response_timeout_ms = 300;
    const PoolPipeline pipeline = [](const PoolHooks& hooks, std::optional<unsigned>, std::stop_token) {
        (void)hooks.next();
    };
    const auto result = run_pool(config, pipeline);
    if (kind == "auth") {
        check(result.reason == "authentication_failed" &&
              result.statistics.authentication_failures == 2 &&
              result.statistics.connections == 2 && result.statistics.reconnects == 0 &&
              result.statistics.pool_switches == 1,
              "invalid credentials looped across endpoints");
    } else {
        check(result.reason == "protocol_error" && result.statistics.protocol_errors == 2 &&
              result.statistics.connections == 2 && result.statistics.reconnects == 0 &&
              result.statistics.pool_switches == 1,
              "incompatible protocol looped across endpoints");
    }
}

void pool_stale_pipeline(std::uint16_t port, const char* fixture_path) {
    std::ifstream fixture(fixture_path);
    std::string header, nonce_text, proof_text;
    check(bool(std::getline(fixture, header) && std::getline(fixture, nonce_text) &&
               std::getline(fixture, proof_text)), "stale fixture truncated");
    const auto proof_values = tst::c29s::parse_proof(proof_text);
    check(proof_values.size() == 32, "stale fixture proof size");
    const auto nonce = tst::c29s::parse_u32(nonce_text);
    RunConfig config;
    config.pool_host = "127.0.0.1";
    config.port = port;
    config.max_graphs = 2;
    config.max_reconnects = 0;
    config.duration_ms = 3000;
    config.protocol.credentials = {"tst-wire-fixture.1", "x", "TST-Miner/Swap"};
    config.protocol.response_timeout_ms = 300;
    std::uint64_t first_generation = 0;
    unsigned published = 0;
    const PoolPipeline pipeline = [&](const PoolHooks& hooks, std::optional<unsigned> count, std::stop_token) {
        check(count && *count == 2, "stale pipeline count changed");
        const auto first = hooks.next();
        first_generation = first.identity.generation;
        tst::solver::Result result;
        result.statistics.graphs_started = result.statistics.graphs_completed = 1;
        tst::solver::Candidate candidate{first.identity, nonce, {}};
        std::copy(proof_values.begin(), proof_values.end(), candidate.edges.begin());
        result.candidates.push_back(candidate);
        hooks.publish(first, result);
        ++published;
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        const auto second = hooks.next();
        check(second.identity.generation != first_generation,
              "invalidated job restarted before fresh push");
        tst::solver::Result resumed;
        resumed.statistics.graphs_started = resumed.statistics.graphs_completed = 1;
        hooks.publish(second, resumed);
        ++published;
    };
    const auto result = run_pool(config, pipeline);
    check(published == 2 && result.reason == "graph_limit" && result.statistics.jobs == 2 &&
          result.statistics.remote_stale == 1 && result.statistics.late_responses == 0 &&
          result.statistics.reconnects == 0 && result.statistics.connections == 1 &&
          result.statistics.protocol_errors == 0 && result.statistics.graphs_completed == 2,
          "stale invalidation did not suspend and resume on fresh job");
}

int main(int argc, char** argv) {
    try {
        const std::string_view mode = argc >= 2 ? std::string_view(argv[1]) : std::string_view{};
        if (mode == "--test-live-transport" || mode == "--test-live-pipeline" ||
            mode == "--test-live-pipeline-drop") {
            const auto port = tst::c29s::parse_u32(argv[2]);
            check(port <= 65535, "port overflow");
            live_transport(static_cast<std::uint16_t>(port), mode != "--test-live-transport",
                           mode == "--test-live-pipeline-drop");
            return 0;
        }
        if (mode == "--test-pool-duration" || mode == "--test-pool-day" ||
            mode == "--test-pool-reconnect" || mode == "--test-pool-headers") {
            check(argc == 3, "expected pool port");
            const auto port = tst::c29s::parse_u32(argv[2]);
            check(port <= 65535, "port overflow");
            continuous_transport(static_cast<std::uint16_t>(port), mode);
            return 0;
        }
        if (mode == "--test-failover" || mode == "--test-failover-wrap") {
            check(argc == 4, "expected primary and backup ports");
            const auto primary = tst::c29s::parse_u32(argv[2]);
            const auto backup = tst::c29s::parse_u32(argv[3]);
            check(primary <= 65535 && backup <= 65535, "port overflow");
            failover_transport(static_cast<std::uint16_t>(primary), static_cast<std::uint16_t>(backup),
                               mode == "--test-failover-wrap");
            return 0;
        }
        if (mode == "--test-pool-pause-pipeline") {
            const auto port = tst::c29s::parse_u32(argv[2]);
            check(port <= 65535, "port overflow");
            pool_pause_pipeline(static_cast<std::uint16_t>(port));
            return 0;
        }
        if (mode == "--test-pool-stale-pipeline") {
            check(argc == 4, "expected pool port and fixture");
            const auto port = tst::c29s::parse_u32(argv[2]);
            check(port <= 65535, "port overflow");
            pool_stale_pipeline(static_cast<std::uint16_t>(port), argv[3]);
            return 0;
        }
        if (mode == "--test-supervise-idle") {
            const auto port = tst::c29s::parse_u32(argv[2]);
            check(port <= 65535, "port overflow");
            idle_watchdog_parent(static_cast<std::uint16_t>(port));
            return 0;
        }
        if (mode == "--test-idle-watchdog-child") {
            check(argc == 4, "expected idle child heartbeat path");
            const auto port = tst::c29s::parse_u32(argv[2]);
            check(port <= 65535, "port overflow");
            idle_watchdog_child(static_cast<std::uint16_t>(port), argv[3]);
            return 0;
        }
        if (mode == "--test-supervise-active-hang") {
            const auto port = tst::c29s::parse_u32(argv[2]);
            check(port <= 65535, "port overflow");
            active_hang_parent(static_cast<std::uint16_t>(port));
            return 0;
        }
        if (mode == "--test-active-hang-child") {
            check(argc == 5, "expected active hang heartbeat and marker paths");
            const auto port = tst::c29s::parse_u32(argv[2]);
            check(port <= 65535, "port overflow");
            active_hang_child(static_cast<std::uint16_t>(port), argv[3], argv[4]);
            return 0;
        }
        if (mode == "--test-supervise-reconnect") {
            const auto port = tst::c29s::parse_u32(argv[2]);
            check(port <= 65535, "port overflow");
            supervise_reconnect_parent(static_cast<std::uint16_t>(port));
            return 0;
        }
        if (mode == "--test-reconnect-recovery-child") {
            check(argc == 4, "expected recovery child heartbeat path");
            const auto port = tst::c29s::parse_u32(argv[2]);
            check(port <= 65535, "port overflow");
            reconnect_recovery_child(static_cast<std::uint16_t>(port), argv[3]);
            return 0;
        }
        if (mode == "--test-permanent-error-child") {
            check(argc == 4, "expected permanent error kind");
            const auto port = tst::c29s::parse_u32(argv[2]);
            check(port <= 65535, "port overflow");
            permanent_error_child(static_cast<std::uint16_t>(port), argv[3]);
            return 0;
        }
        if (mode == "--test-failover-permanent") {
            check(argc == 5, "expected failover permanent kind and ports");
            const auto primary = tst::c29s::parse_u32(argv[3]);
            const auto backup = tst::c29s::parse_u32(argv[4]);
            check(primary <= 65535 && backup <= 65535, "port overflow");
            permanent_failover_child(static_cast<std::uint16_t>(primary),
                                     static_cast<std::uint16_t>(backup), argv[2]);
            return 0;
        }
        if (mode == "--test-live-pipeline-fault") {
            const auto port = tst::c29s::parse_u32(argv[2]);
            check(port <= 65535, "port overflow");
            RunConfig config;
            config.pool_host = "127.0.0.1";
            config.port = static_cast<std::uint16_t>(port);
            config.max_graphs = 1;
            config.max_reconnects = 0;
            config.protocol.credentials = {"tst-wire-fixture.1", "x", "TST-Miner/Swap"};
            bool fault = false;
            try {
                run_pool(config, [](const PoolHooks& hooks, std::optional<unsigned>, std::stop_token) {
                    (void)hooks.next();
                    throw std::runtime_error("injected GPU fault");
                });
            } catch (const SolverFault& error) {
                fault = std::string(error.what()).find("injected GPU fault") != std::string::npos;
            }
            check(fault, "solver pipeline failure was not classified as SolverFault");
            std::cout << "SOLVER_FAULT\n";
            return 0;
        }
        pool_budget();
        basics(); lifecycle(); drops_queued_shares_on_replacement(); difficulty_update(); temporary_pool_pause(); stale_work_invalidation(); malformed(); timing(); swap_pool_keepalive();
        check(argc == 3, "expected micropool transcript and mainnet fixture");
        recorded_micropool(argv[1], argv[2]);
        reference_public_pool();
        relay_limits();
        std::cout << "PASS: " << assertions << " protocol and replay assertions\n"; return 0; }
    catch (const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
