// SPDX-License-Identifier: GPL-3.0-or-later
#include "tst/stratum.hpp"
#include "tst/supervisor.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <list>
#include <mutex>
#include <thread>
#include <utility>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace tst::stratum {
namespace {
using Clock = std::chrono::steady_clock;
std::uint64_t now_ms() { return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count()); }
struct Cancelled : std::exception {};
struct Disconnected : std::exception {};
#if defined(_WIN32)
using Handle = SOCKET;
constexpr Handle invalid = INVALID_SOCKET;
int error() { return WSAGetLastError(); }
bool again(int n) { return n == WSAEWOULDBLOCK || n == WSAEINPROGRESS; }
void close_handle(Handle s) { closesocket(s); }
void initialize() {
    struct Winsock { Winsock() { WSADATA data; if (WSAStartup(MAKEWORD(2,2),&data)) throw Disconnected{}; } ~Winsock() { WSACleanup(); } };
    static Winsock winsock;
}
#else
using Handle = int;
constexpr Handle invalid = -1;
int error() { return errno; }
bool again(int n) { return n == EAGAIN || n == EWOULDBLOCK || n == EINPROGRESS || n == EINTR; }
void close_handle(Handle s) { ::close(s); }
void initialize() {}
#endif
class Socket {
    Handle socket = invalid;
    std::string buffer;
    bool ready(bool write, unsigned timeout) {
        fd_set fds; FD_ZERO(&fds); FD_SET(socket,&fds);
        timeval t{static_cast<long>(timeout / 1000),
                  static_cast<long>(timeout % 1000) * 1000};
        const auto r = select(static_cast<int>(socket+1),write?nullptr:&fds,write?&fds:nullptr,nullptr,&t);
        if (r < 0 && !again(error())) throw Disconnected{};
        return r > 0;
    }
    void wait(bool write, std::uint64_t deadline, std::stop_token stop,
              const std::function<void()>* liveness = nullptr) {
        for (auto now = now_ms(); now < deadline; now = now_ms()) {
            if (stop.stop_requested()) throw Cancelled{};
            if (ready(write,static_cast<unsigned>(std::min<std::uint64_t>(20,deadline-now)))) return;
            if (liveness && *liveness) (*liveness)();
        }
        throw DeadlineError("socket timeout");
    }
public:
    Socket() { initialize(); }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    ~Socket() { if (socket != invalid) close_handle(socket); }
    void connect(const std::string& host, std::uint16_t port, unsigned timeout, std::stop_token stop,
                 const std::function<void()>& liveness = {}) {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        if (host.empty()) {
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        } else {
            addrinfo hints{};
            hints.ai_family = AF_INET;
            hints.ai_socktype = SOCK_STREAM;
            addrinfo* resolved = nullptr;
            if (getaddrinfo(host.c_str(), nullptr, &hints, &resolved) != 0) throw Disconnected{};
            address.sin_addr = reinterpret_cast<const sockaddr_in*>(resolved->ai_addr)->sin_addr;
            freeaddrinfo(resolved);
        }
        if (stop.stop_requested()) throw Cancelled{};
        socket = ::socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
        if (socket == invalid) throw Disconnected{};
#if defined(_WIN32)
        u_long mode = 1; if (ioctlsocket(socket,FIONBIO,&mode)) throw Disconnected{};
#else
        if (socket >= FD_SETSIZE) throw Disconnected{};
        const auto flags = fcntl(socket,F_GETFL,0);
        if (flags < 0 || fcntl(socket,F_SETFL,flags|O_NONBLOCK) < 0) throw Disconnected{};
#endif
        if (::connect(socket,reinterpret_cast<sockaddr*>(&address),sizeof(address)) != 0) {
            if (!again(error())) throw Disconnected{};
            wait(true,now_ms()+timeout,stop,&liveness);
            int status = 0;
#if defined(_WIN32)
            int length = sizeof(status);
#else
            socklen_t length = sizeof(status);
#endif
            if (getsockopt(socket,SOL_SOCKET,SO_ERROR,reinterpret_cast<char*>(&status),&length) || status) throw Disconnected{};
        }
    }
    void send(std::string_view frame, unsigned timeout, std::stop_token stop) {
        const auto deadline = now_ms()+timeout;
        std::size_t offset = 0;
        while (offset < frame.size()) {
            wait(true,deadline,stop);
#if defined(MSG_NOSIGNAL)
            constexpr int flags = MSG_NOSIGNAL;
#else
            constexpr int flags = 0;
#endif
            const auto n = ::send(socket,frame.data()+offset,static_cast<int>(frame.size()-offset),flags);
            if (n > 0) offset += static_cast<std::size_t>(n);
            else if (n == 0 || !again(error())) throw Disconnected{};
        }
    }
    bool has_input() { return !buffer.empty() || ready(false,0); }
    bool writable() { return ready(true,0); }
    void wait_for_input(unsigned wait_ms) {
        if (buffer.find('\n') == buffer.npos) (void)ready(false,wait_ms);
    }
    std::optional<std::string> receive(std::stop_token stop) {
        if (stop.stop_requested()) throw Cancelled{};
        auto newline = buffer.find('\n');
        if (newline == buffer.npos) {
            if (buffer.size() > max_frame_bytes) throw ProtocolError("line exceeds frame bound");
            if (!ready(false,0)) return {};
            char data[4096];
            const auto n = recv(socket,data,sizeof(data),0);
            if (n > 0) buffer.append(data,static_cast<std::size_t>(n));
            else if (n == 0 || !again(error())) throw Disconnected{};
            newline = buffer.find('\n');
        }
        if (newline == buffer.npos) {
            if (buffer.size() > max_frame_bytes) throw ProtocolError("line exceeds frame bound");
            return {};
        }
        if (newline > max_frame_bytes) throw ProtocolError("line exceeds frame bound");
        auto line = buffer.substr(0,newline); buffer.erase(0,newline+1);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        return line;
    }
};
struct Completion { std::optional<solver::Result> result; std::exception_ptr failure; std::atomic<bool> ready{false}; };
std::vector<PoolEndpoint> endpoints_of(const RunConfig& c) {
    if (!c.pools.empty()) return c.pools;
    if (!c.pool_host.empty()) return {{c.pool_host, c.port}};
    return {};
}
void validate_endpoint(const PoolEndpoint& endpoint) {
    if (endpoint.port < 1024 || (endpoint.port >= 19949 && endpoint.port <= 19951))
        throw std::invalid_argument("explicit non-node pool port required");
    if (endpoint.host.size() > 253 ||
        endpoint.host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != std::string::npos)
        throw std::invalid_argument("explicit IPv4 pool host or DNS name required in pool mode");
}
// Recent headers retain their next nonce across job replacements and reconnects.
class PoolNonces {
    struct Header {
        c29s::Bytes pre_pow;
        unsigned edge_bits;
        std::uint64_t next = 1; // Both Swap pools treat zero as missing.
    };
    std::list<Header> recent;
    const unsigned first, stride;
public:
    PoolNonces(unsigned first_, unsigned stride_) : first(first_), stride(stride_) {}
    std::optional<std::uint32_t> next(const solver::Job& job) {
        constexpr std::size_t capacity = 1024;
        const auto found = std::find_if(recent.begin(), recent.end(), [&](const Header& header) {
            return header.edge_bits == job.graph.edge_bits && header.pre_pow == job.pre_pow;
        });
        if (found == recent.end()) {
            if (recent.size() == capacity) recent.pop_back();
            recent.push_front({job.pre_pow, job.graph.edge_bits, first});
        } else {
            recent.splice(recent.begin(), recent, found);
        }
        auto& next = recent.front().next;
        if (next > UINT32_MAX) return {};
        const auto nonce = static_cast<std::uint32_t>(next);
        next += stride;
        return nonce;
    }
};
void validate(const RunConfig& c, bool live) {
    const auto endpoints = endpoints_of(c);
    if (live != !endpoints.empty())
        throw std::invalid_argument("explicit IPv4 pool host or DNS name required in pool mode");
    for (const auto& endpoint : endpoints) validate_endpoint(endpoint);
    if (c.pools.size() > 8) throw std::invalid_argument("at most eight ordered pools are supported");
    (void)backoff_ms(0,c.backoff_initial_ms,c.backoff_max_ms);
    if (c.report_interval_ms < 1000 || c.report_interval_ms > 3600000)
        throw std::invalid_argument("report interval must be 1000 to 3600000 ms");
    if (live) {
        if (!c.nonce_first || c.nonce_first > c.nonce_stride || c.nonce_stride > 21)
            throw std::invalid_argument("invalid pool nonce partition");
        if (c.duration_ms == 0 || c.connect_timeout_ms < 10 ||
            c.connect_timeout_ms > 5000 || (c.max_reconnects && *c.max_reconnects > 10) || c.failover_after < 1 ||
            c.failover_after > 10 || c.max_submissions == 0 ||
            c.max_graphs == 0 || c.limits.max_solutions == 0 ||
            c.limits.max_solutions > 4 || c.limits.work_steps == 0)
            throw std::invalid_argument("pool session bounds exceeded");
        return;
    }
    if (!c.pools.empty() || !c.pool_host.empty() || c.port < 1024 || (c.port >= 19949 && c.port <= 19951))
        throw std::invalid_argument("explicit non-node pool port required");
    if (c.duration_ms < 50 || c.duration_ms > 5000 || c.connect_timeout_ms < 10 || c.connect_timeout_ms > 1000 ||
        (c.max_reconnects && *c.max_reconnects > 3) || c.max_submissions == 0 || c.max_submissions > 4 || c.max_graphs == 0 || c.max_graphs > 8 ||
        c.limits.memory_bytes > 1024*1024 || c.limits.work_steps == 0 || c.limits.work_steps > 1'000'000 ||
        c.limits.max_solutions == 0 || c.limits.max_solutions > 4)
        throw std::invalid_argument("offline session bounds exceeded");
}
Report run(const RunConfig& config, const solver::Solver* solver, const PoolPipeline* pipeline, bool live, std::stop_token stop) {
    validate(config,live);
    Report report;
    ProductiveHealth productive_health;
    std::uint64_t last_health_log_ms = 0, logged_solver_retries = 0;
    auto beat = [&] { if (!config.watchdog_heartbeat_path.empty()) supervisor::heartbeat(config.watchdog_heartbeat_path); };
    beat();
    auto protocol_config = config.protocol;
    protocol_config.live = live;
    Protocol protocol(std::move(protocol_config),report.statistics);
    const auto endpoints = endpoints_of(config);
    std::size_t endpoint_index = 0;
    PoolBudget budget(endpoints.size(), config.max_reconnects, config.failover_after);
    const auto start = Clock::now();
    const auto end = config.duration_ms
        ? start + std::chrono::milliseconds(*config.duration_ms) : Clock::time_point::max();
    unsigned retries = 0;
    std::uint64_t graphs = 0, started_generation = 0, offline_nonce = 0;
    PoolNonces nonces(config.nonce_first, config.nonce_stride);
    struct SentNonce { c29s::Bytes pre_pow; unsigned bits; std::uint32_t nonce; };
    std::vector<SentNonce> offline_sent; // Offline submissions are capped at four.
    const auto graph_limit = [&] { return config.max_graphs && graphs >= *config.max_graphs; };
    const auto submission_limit = [&] {
        return config.max_submissions && report.statistics.submissions >= *config.max_submissions;
    };
    const auto result_limit = [&] {
        const auto& s = report.statistics;
        return config.max_submissions && s.accepted+s.rejected+s.remote_stale >= *config.max_submissions;
    };
    const bool profile = config.protocol.profile && bool(config.protocol.log);
    const unsigned poll_ms = pipeline ? 2u : 20u;
    std::uint64_t switch_at = 0;
    auto trace_graph = [&](const solver::Job& job, const solver::Result& result, bool dropped = false) {
        if (!profile) return;
        const auto& s = result.statistics;
        config.protocol.log("{\"event\":\"graph\",\"generation\":" + std::to_string(job.identity.generation) +
            ",\"nonce\":" + std::to_string(job.nonce) + ",\"completed\":" + std::to_string(s.graphs_completed) +
            ",\"dropped\":" + (dropped ? "true" : "false") +
            ",\"at_ms\":" + std::to_string(now_ms()) +
            ",\"trim_s\":" + std::to_string(s.trimming_seconds) +
            ",\"search_s\":" + std::to_string(s.cpu_recovery_seconds) +
            ",\"recovery_s\":" + std::to_string(s.recovery_seconds) +
            ",\"wait_s\":" + std::to_string(s.synchronization_seconds) +
            ",\"solve_s\":" + std::to_string(s.elapsed_seconds) + ",\"context_s\":" + std::to_string(s.context_seconds) +
            ",\"allocation_s\":" + std::to_string(s.allocation_seconds) +
            ",\"init_s\":" + std::to_string(s.initialization_seconds) +
            ",\"reused\":" + (s.resources_reused ? "true}" : "false}"));
    };
    auto trace_switch = [&](const solver::Job& job, std::uint64_t at) {
        if (profile && at) config.protocol.log("{\"event\":\"job_switch\",\"generation\":" +
            std::to_string(job.identity.generation) + ",\"at_ms\":" + std::to_string(now_ms()) +
            ",\"dispatch_ms\":" + std::to_string(now_ms() - at) + "}");
    };
    struct {
        std::mutex mutex;
        std::condition_variable_any changed;
        std::optional<solver::Job> work;
        std::vector<solver::Candidate> candidates;
        std::exception_ptr failure;
        std::uint64_t started = 0, completed = 0, solver_completed = 0, stale = 0, ready_at = 0;
        std::uint64_t in_flight = 0;
        std::uint64_t solutions = 0;
        std::uint64_t solver_retries = 0, solver_fallbacks = 0;
        unsigned solver_fault_mask = 0;
        std::uint64_t superseded = 0, superseded_completed = 0;
        double superseded_trim = 0, superseded_search = 0, superseded_recovery = 0;
        bool done = false, closing = false;
    } stream;
    auto update_work_locked = [&](std::optional<solver::Job> job) {
        if (job && stream.work && job->identity == stream.work->identity) return;
        if (!job && stream.closing && !stream.work) return;
        stream.closing = !job;
        stream.work = std::move(job);
        stream.ready_at = now_ms();
        stream.changed.notify_all();
    };
    auto assign_work = [&](std::optional<solver::Job> job) {
        std::lock_guard lock(stream.mutex);
        update_work_locked(std::move(job));
    };
    std::jthread producer;
    if (pipeline) producer = std::jthread([&](std::stop_token token) {
        try {
            tst::stratum::PoolHooks hooks;
            hooks.next = [&] {
                std::unique_lock lock(stream.mutex);
                std::optional<std::uint32_t> nonce;
                std::optional<solver::Identity> exhausted;
                while (!nonce) {
                    if (!stream.changed.wait(lock, token, [&] {
                        return stream.work && (!exhausted || stream.work->identity != *exhausted);
                    }) || token.stop_requested()) throw Cancelled{};
                    nonce = nonces.next(*stream.work);
                    exhausted = stream.work->identity;
                }
                auto job = *stream.work;
                job.nonce = *nonce;
                ++stream.started;
                ++stream.in_flight;
                const auto ready_at = std::exchange(stream.ready_at, 0);
                lock.unlock();
                trace_switch(job, ready_at);
                return job;
            };
            hooks.publish = [&](const solver::Job& job, const solver::Result& result) {
                trace_graph(job, result);
                if (config.protocol.log && !result.candidates.empty())
                    config.protocol.log("{\"event\":\"solution\",\"generation\":" +
                        std::to_string(job.identity.generation) + ",\"nonce\":" +
                        std::to_string(job.nonce) + ",\"proofs\":" +
                        std::to_string(result.candidates.size()) + ",\"source\":\"relay\"}");
                std::lock_guard lock(stream.mutex);
                if (stream.in_flight) --stream.in_flight;
                stream.solutions += result.candidates.size();
                stream.solver_completed += result.statistics.graphs_completed;
                if (!stream.work || stream.work->identity != job.identity) {
                    if (!stream.closing) {
                        ++stream.superseded_completed;
                        stream.superseded_trim += result.statistics.trimming_seconds;
                        stream.superseded_search += result.statistics.cpu_recovery_seconds;
                        stream.superseded_recovery += result.statistics.recovery_seconds;
                    }
                    stream.stale += result.candidates.size();
                    return;
                }
                stream.completed += result.statistics.graphs_completed;
                if (stream.candidates.size() + result.candidates.size() > 128)
                    throw std::runtime_error("pool candidate queue overflow");
                stream.candidates.insert(stream.candidates.end(), result.candidates.begin(), result.candidates.end());
            };
            hooks.drop = [&](const solver::Job& job, const solver::Result& result) {
                trace_graph(job, result, true);
                std::lock_guard lock(stream.mutex);
                if (stream.in_flight) --stream.in_flight;
                if (stream.closing) return;
                ++stream.superseded;
                stream.superseded_trim += result.statistics.trimming_seconds;
                stream.superseded_search += result.statistics.cpu_recovery_seconds;
                stream.superseded_recovery += result.statistics.recovery_seconds;
            };
            hooks.is_current = [&](const solver::Job& job) {
                std::lock_guard lock(stream.mutex);
                return stream.work && stream.work->identity == job.identity;
            };
            hooks.recovery = [&](unsigned fault_mask, bool completed) {
                std::lock_guard lock(stream.mutex);
                if (completed) ++stream.solver_fallbacks;
                else ++stream.solver_retries;
                stream.solver_fault_mask = fault_mask;
            };
            (*pipeline)(hooks, config.max_graphs, token);
        } catch (const Cancelled&) {
        } catch (...) {
            std::lock_guard lock(stream.mutex);
            stream.failure = std::current_exception();
        }
        std::lock_guard lock(stream.mutex);
        stream.done = true;
    });
    auto collect = [&](bool emit) {
        std::vector<solver::Candidate> candidates;
        {
            std::lock_guard lock(stream.mutex);
            const bool progressed = stream.completed != report.statistics.graphs_completed ||
                stream.superseded != report.statistics.graphs_superseded ||
                stream.superseded_completed != report.statistics.graphs_superseded_completed;
            candidates.swap(stream.candidates);
            report.statistics.graphs_started = stream.started;
            report.statistics.graphs_completed = stream.completed;
            report.statistics.solver_graphs_completed = stream.solver_completed;
            report.statistics.useful_graphs_completed = stream.completed;
            report.statistics.switched_graphs_dropped = stream.superseded;
            report.statistics.switched_graphs_completed = stream.superseded_completed;
            report.statistics.solutions = stream.solutions;
            report.statistics.solver_retries = stream.solver_retries;
            report.statistics.solver_fallbacks = stream.solver_fallbacks;
            report.statistics.solver_fault_mask = stream.solver_fault_mask;
            report.statistics.graphs_superseded = stream.superseded;
            report.statistics.graphs_superseded_completed = stream.superseded_completed;
            report.statistics.superseded_trim_seconds = stream.superseded_trim;
            report.statistics.superseded_search_seconds = stream.superseded_search;
            report.statistics.superseded_recovery_seconds = stream.superseded_recovery;
            report.statistics.stale_dropped += std::exchange(stream.stale, 0);
            if (progressed) beat();
            if (stream.failure) {
                try { std::rethrow_exception(stream.failure); }
                catch (const Cancelled&) { throw; }
                catch (const SolverFault&) { throw; }
                catch (const std::exception& error) { std::throw_with_nested(SolverFault(error.what())); }
                catch (...) { throw SolverFault("solver pipeline failed"); }
            }
        }
        report.statistics.candidates += candidates.size();
        for (const auto& candidate : candidates) {
            if (emit && !submission_limit()) protocol.submit(candidate, now_ms());
            else ++report.statistics.stale_dropped;
        }
    };
    auto remaining_ms = [&] {
        if (!config.duration_ms) return std::max({config.connect_timeout_ms, config.protocol.response_timeout_ms, poll_ms});
        const auto n = std::chrono::ceil<std::chrono::milliseconds>(end-Clock::now()).count();
        return n > 0 ? static_cast<unsigned>(n) : 0u;
    };
    const auto snapshot = [&](PoolState state, std::string_view reason = {}) {
        const auto elapsed = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            Clock::now() - start).count());
        return TelemetrySample{report.statistics, elapsed, live ? state : PoolState::offline,
                              static_cast<unsigned>(endpoint_index), protocol.pending_submissions(), pipeline != nullptr, reason};
    };
    auto next_telemetry = start;
    const auto telemetry = [&](PoolState state, std::string_view reason = {}, bool force = false) {
        if (!config.telemetry || (!force && Clock::now() < next_telemetry)) return;
        next_telemetry = Clock::now() + std::chrono::seconds(1);
        config.telemetry(snapshot(state, reason));
    };
    auto log_stats = [&](std::string_view kind) {
        if (!config.protocol.log) return;
        const auto sample = snapshot(PoolState::active);
        const auto& s = sample.statistics;
        const double elapsed = std::chrono::duration<double>(Clock::now()-start).count();
        const double gps = elapsed > 0 ? static_cast<double>(s.graphs_completed)/elapsed : 0.0;
        config.protocol.log("{\"event\":\"stats\",\"kind\":\"" + std::string(kind) +
            "\",\"elapsed_seconds\":" + std::to_string(elapsed) +
            ",\"gps\":" + std::to_string(gps) +
            ",\"dev_fee_percent\":0,\"solutions\":" + std::to_string(s.solutions) +
            ",\"shares_submitted\":" + std::to_string(s.submissions) +
            ",\"accepted\":" + std::to_string(s.accepted) +
            ",\"rejected\":" + std::to_string(s.rejected) +
            ",\"remote_stale\":" + std::to_string(s.remote_stale) +
            ",\"stale_dropped\":" + std::to_string(s.stale_dropped) +
            ",\"lost_submissions\":" + std::to_string(s.lost_submissions) +
            ",\"graphs_completed\":" + std::to_string(s.graphs_completed) +
            ",\"graphs_superseded\":" + std::to_string(s.graphs_superseded) +
            (config.protocol.human_events && kind == "exit" ? ",\"reason\":\"" + report.reason + "\"" : "") + "}");
    };
    auto next_checkpoint = start;
    const auto checkpoint = [&](bool mining, std::string_view reason = {}) {
        if (config.checkpoint)
            config.checkpoint(report.statistics, static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count()), mining, reason);
    };
    const auto log_health = [&](bool force = false) {
        const auto& s = report.statistics;
        if (!config.protocol.log) return;
        const auto now = now_ms();
        if (!force && (s.solver_retries == logged_solver_retries || now - last_health_log_ms < 10000)) return;
        last_health_log_ms = now;
        logged_solver_retries = s.solver_retries;
        config.protocol.log("{\"event\":\"solver_health\",\"action\":\"" +
            std::string(productive_state_name(s.productive_health.state)) + "\",\"reason\":\"" +
            std::string(s.productive_health.reason) + "\",\"solver_retries\":" +
            std::to_string(s.solver_retries) + ",\"solver_fallbacks\":" + std::to_string(s.solver_fallbacks) +
            ",\"fault_mask\":" + std::to_string(s.solver_fault_mask) +
            ",\"useful_gps\":" + std::to_string(s.productive_health.useful_gps) +
            ",\"reference_gps\":" + std::to_string(s.productive_health.reference_gps) + "}");
    };
    const auto check_health = [&](bool active) {
        if (!live) return;
        auto& s = report.statistics;
        const auto previous = s.productive_health.state;
        s.productive_health = productive_health.update(now_ms(), active, {s.useful_graphs_completed,
            s.solver_graphs_completed, s.graphs_superseded + s.graphs_superseded_completed,
            s.solver_retries, s.solver_fallbacks}, config.productive_rate_limited && config.productive_rate_limited());
        const bool changed = s.productive_health.state != previous;
        log_health(changed && (active || previous != ProductiveState::starting));
        if (changed && active) checkpoint(true, s.productive_health.reason);
        if (s.productive_health.state == ProductiveState::failed)
            throw ProductiveFault(std::string(s.productive_health.reason));
    };
    auto next_stats_at = Clock::now() + std::chrono::milliseconds(config.report_interval_ms);
    std::jthread worker;
    solver::Job worker_job;
    std::shared_ptr<Completion> completion;
    auto finish = [&](bool emit, bool switched = false) {
        if (!worker.joinable()) return;
        if (!emit) worker.request_stop();
        worker.join();
        if (completion->failure) {
            try { std::rethrow_exception(completion->failure); }
            catch (const Cancelled&) { throw; }
            catch (const SolverFault&) { throw; }
            catch (const std::exception& error) { std::throw_with_nested(SolverFault(error.what())); }
            catch (...) { throw SolverFault("GPU solver failed"); }
        }
        auto& r = *completion->result;
        trace_graph(worker_job, r);
        auto& s = report.statistics;
        s.graphs_started += r.statistics.graphs_started; s.graphs_completed += r.statistics.graphs_completed;
        s.solver_graphs_completed += r.statistics.graphs_completed;
        if (emit) s.useful_graphs_completed += r.statistics.graphs_completed;
        if (switched) {
            if (r.statistics.graphs_completed) s.switched_graphs_completed += r.statistics.graphs_completed;
            else ++s.switched_graphs_dropped;
        }
        s.solutions += r.candidates.size();
        beat();
        s.candidates += r.candidates.size(); s.workspace_peak_bytes = std::max(s.workspace_peak_bytes,r.statistics.workspace_peak_bytes);
        if (live && r.status != solver::Status::complete && r.status != solver::Status::cancelled)
            throw std::runtime_error("pool solver: " + std::string(solver::describe(r.status)));
        for (const auto& c : r.candidates) {
            if (emit && !submission_limit()) {
                protocol.submit(c,now_ms());
            }
            else if (!emit) ++s.stale_dropped;
        }
    };
    auto solver_idle = [&] {
        if (pipeline) {
            std::lock_guard lock(stream.mutex);
            return stream.in_flight == 0 && !stream.failure;
        }
        return !worker.joinable();
    };
    auto idle_wait = [&] {
        return protocol.authenticated() && !protocol.current() && solver_idle();
    };
    auto next_idle_beat = Clock::now();
    auto reconnect_liveness = [&] {
        if (Clock::now() >= next_idle_beat && solver_idle()) {
            beat();
            next_idle_beat = Clock::now() + std::chrono::milliseconds(100);
        }
    };
    auto wait_reconnect = [&](std::chrono::milliseconds delay) {
        const auto until = std::min(end, Clock::now() + delay);
        while (Clock::now() < until && !stop.stop_requested()) {
            reconnect_liveness();
            telemetry(PoolState::reconnecting);
            if (config.checkpoint && Clock::now() >= next_checkpoint) {
                checkpoint(false);
                next_checkpoint = Clock::now() + std::chrono::seconds(5);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    };
    try {
        while (Clock::now() < end && !stop.stop_requested()) {
            bool disconnected = false, authentication_failure = false, protocol_failure = false;
            std::string_view disconnect_cause = "Connection closed";
            const auto graphs_at_connect = report.statistics.graphs_completed;
            try {
                telemetry(PoolState::connecting);
                Socket socket;
                ++report.statistics.connections;
                budget.connecting(endpoint_index);
                const auto connect_budget = remaining_ms();
                if (!connect_budget) break;
                const auto& endpoint = live ? endpoints[endpoint_index] : PoolEndpoint{config.pool_host, config.port};
                socket.connect(endpoint.host,endpoint.port,std::min(config.connect_timeout_ms,connect_budget),stop,
                               reconnect_liveness);
                protocol.connected(now_ms());
                reconnect_liveness();
                while (Clock::now() < end && !stop.stop_requested()) {
                    // Read replacements before handing queued shares to the socket.
                    for (unsigned i=0; i<16; ++i) {
                        auto frame = socket.receive(stop);
                        if (!frame) break;
                        if (pipeline) {
                            std::lock_guard lock(stream.mutex);
                            protocol.receive(*frame,now_ms());
                            if (protocol.current()) update_work_locked(protocol.current()->work);
                            else update_work_locked({});
                        } else {
                            protocol.receive(*frame,now_ms());
                        }
                        if (result_limit()) {
                            report.reason = "submission_limit"; break;
                        }
                        if (protocol.current() && protocol.current()->work.identity.generation != started_generation)
                            switch_at = now_ms();
                        if (pipeline && protocol.current())
                            started_generation = protocol.current()->work.identity.generation;
                        if (worker.joinable() && (!protocol.current() || protocol.current()->work.identity.generation != started_generation))
                            finish(false, true);
                    }
                    if (!report.reason.empty()) break;
                    protocol.tick(now_ms());
                    if (pipeline) collect(true);
                    check_health(protocol.current().has_value());
                    if (Clock::now() >= next_idle_beat && idle_wait()) {
                        beat();
                        next_idle_beat = Clock::now() + std::chrono::milliseconds(100);
                    }
                    telemetry(protocol.current() ? PoolState::active :
                        protocol.authenticated() ? PoolState::waiting_for_job : PoolState::authenticating);
                    if (config.checkpoint && Clock::now() >= next_checkpoint) {
                        checkpoint(protocol.current().has_value());
                        next_checkpoint = Clock::now() + std::chrono::seconds(5);
                    }
                    if (config.protocol.log && Clock::now() >= next_stats_at) {
                        log_stats("periodic");
                        next_stats_at = Clock::now() + std::chrono::milliseconds(config.report_interval_ms);
                    }
                    while (!stop.stop_requested() && socket.writable() && !socket.has_input()) {
                        const auto available = remaining_ms();
                        if (!available) break;
                        auto frame = protocol.next_outgoing();
                        if (!frame) break;
                        if (!live && frame->share_nonce) {
                            const auto& job = protocol.current()->work;
                            offline_sent.push_back({job.pre_pow,job.graph.edge_bits,*frame->share_nonce});
                        }
                        socket.send(frame->text,std::min(config.protocol.response_timeout_ms,available),stop);
                        protocol.sent(*frame,now_ms());
                    }
                    // A read batch can end in the middle of a frame or with more frames ready.
                    if (socket.has_input()) {
                        socket.wait_for_input(std::min(poll_ms,remaining_ms()));
                        continue;
                    }
                    if (worker.joinable() && completion->ready.load(std::memory_order_acquire)) {
                        finish(true);
                        continue;
                    }
                    if (result_limit()) {
                        report.reason = "submission_limit"; break;
                    }
                    if (pipeline) {
                        bool failed = false;
                        {
                            std::lock_guard lock(stream.mutex);
                            failed = bool(stream.failure);
                            if (!failed) {
                                const auto& s = report.statistics;
                                if (stream.done && stream.candidates.empty() &&
                                    s.submissions == s.accepted+s.rejected+s.remote_stale+s.lost_submissions) {
                                    if (!config.max_graphs) throw SolverFault("unlimited pool pipeline exited");
                                    report.reason = "graph_limit"; break;
                                }
                            }
                        }
                        if (failed) {
                            collect(true);
                            continue;
                        }
                    }
                    if (!pipeline && protocol.current()) {
                        auto job = protocol.current()->work;
                        if (!live && (!job.synthetic || job.graph.edge_bits > 12)) {
                            report.reason = "mainnet_execution_disabled"; break;
                        }
                        if (job.identity.generation != started_generation) {
                            started_generation = job.identity.generation;
                            offline_nonce = job.nonce;
                        }
                        if (!worker.joinable() && !graph_limit() && !submission_limit()) {
                            std::optional<std::uint32_t> nonce;
                            if (live) {
                                nonce = nonces.next(job);
                            } else {
                                while (offline_nonce <= UINT32_MAX && std::any_of(offline_sent.begin(), offline_sent.end(),
                                    [&](const SentNonce& sent) {
                                        return sent.bits == job.graph.edge_bits && sent.pre_pow == job.pre_pow &&
                                            sent.nonce == offline_nonce;
                                    })) ++offline_nonce;
                                if (offline_nonce <= UINT32_MAX) nonce = static_cast<std::uint32_t>(offline_nonce++);
                            }
                            if (!nonce) {
                                if (!live) { report.reason = "nonce_exhausted"; break; }
                                socket.wait_for_input(std::min(poll_ms,remaining_ms()));
                                continue;
                            }
                            job.nonce = *nonce;
                            ++graphs;
                            trace_switch(job, std::exchange(switch_at, 0));
                            worker_job = job;
                            completion = std::make_shared<Completion>();
                            auto output = completion;
                            worker = std::jthread([&solver,job,limits=config.limits,output](std::stop_token token) {
                                try {
                                    auto result = solver->solve(job,limits,token);
                                    for (const auto& candidate : result.candidates)
                                        if (candidate.nonce != job.nonce || candidate.identity != job.identity)
                                            throw std::runtime_error("solver returned a candidate from a different graph");
                                    output->result = std::move(result);
                                }
                                catch (...) { output->failure = std::current_exception(); }
                                output->ready.store(true,std::memory_order_release);
                            });
                        }
                        const auto& s = report.statistics;
                        if (!worker.joinable() && graph_limit() &&
                            s.submissions == s.accepted+s.rejected+s.remote_stale+s.lost_submissions) {
                            report.reason = "graph_limit"; break;
                        }
                    }
                    socket.wait_for_input(std::min(poll_ms,remaining_ms()));
                }
            } catch (const PoolCapacityError&) {
                disconnected = true;
                disconnect_cause = "Pool login capacity temporarily exhausted";
            } catch (const AuthenticationError&) {
                authentication_failure = true;
                disconnected = true;
                disconnect_cause = "Authentication rejected";
            } catch (const DeadlineError&) {
                ++report.statistics.timeouts;
                disconnected = true;
                disconnect_cause = "Response or connection timed out";
            } catch (const ProtocolError&) {
                ++report.statistics.protocol_errors;
                protocol_failure = true;
                disconnected = true;
                disconnect_cause = "Pool protocol error";
            } catch (const Disconnected&) { disconnected = true; }
            finish(false);
            if (pipeline) assign_work({});
            protocol.disconnected();
            check_health(false);
            if (!report.reason.empty() || stop.stop_requested() || Clock::now() >= end) break;
            if (!disconnected) break;
            if (live && report.statistics.graphs_completed != graphs_at_connect) {
                retries = 0;
                budget.productive(endpoint_index);
            }
            ++report.statistics.pool_failures;
            telemetry(PoolState::reconnecting);
            const bool permanent = authentication_failure || protocol_failure;
            const auto target = budget.next(endpoint_index, permanent);
            if (!target) {
                report.reason = authentication_failure ? "authentication_failed" :
                    protocol_failure ? "protocol_error" : "reconnect_limit";
                break;
            }
            if (*target != endpoint_index) {
                const auto previous = endpoint_index;
                endpoint_index = *target;
                retries = 0;
                ++report.statistics.pool_switches;
                if (config.protocol.log)
                    config.protocol.log("{\"event\":\"pool_switch\",\"from\":" +
                        std::to_string(previous) + ",\"to\":" + std::to_string(endpoint_index) +
                        ",\"failures\":" + std::to_string(report.statistics.pool_failures) + "}");
                const auto delay = backoff_ms(
                    static_cast<unsigned>(std::min<std::uint64_t>(report.statistics.pool_switches, 10)),
                    config.backoff_initial_ms,config.backoff_max_ms);
                wait_reconnect(std::chrono::milliseconds(delay));
                continue;
            }
            const auto delay = backoff_ms(retries++,config.backoff_initial_ms,config.backoff_max_ms);
            ++report.statistics.reconnects;
            if (config.protocol.human_events && config.protocol.log)
                config.protocol.log("{\"event\":\"reconnect\",\"attempt\":" + std::to_string(retries) +
                    ",\"backoff_ms\":" + std::to_string(delay) + ",\"cause\":\"" +
                    std::string(disconnect_cause) + "\"}");
            wait_reconnect(std::chrono::milliseconds(delay));
        }
    } catch (const Cancelled&) { report.reason = "cancelled"; finish(false); protocol.disconnected(); }
    catch (const ProductiveFault&) {
        auto& health = report.statistics.productive_health;
        if (health.state != ProductiveState::failed)
            health = {ProductiveState::failed, "solver_recovery_exhausted", health.useful_gps, health.reference_gps};
        log_health(true);
        checkpoint(false, "productive_health_failed");
        telemetry(PoolState::stopped, "productive_health_failed", true);
        finish(false);
        protocol.disconnected();
        throw;
    }
    catch (...) { finish(false); protocol.disconnected(); throw; }
    if (pipeline) {
        producer.request_stop();
        producer.join();
        collect(false);
    }
    if (report.reason.empty()) report.reason = stop.stop_requested() ? "cancelled" : "duration_limit";
    report.elapsed_seconds = std::chrono::duration<double>(Clock::now()-start).count();
    checkpoint(false, report.reason);
    telemetry(PoolState::stopped, report.reason, true);
    log_stats("exit");
    return report;
}
} // namespace
Report run_local(const RunConfig& config, const solver::Solver& solver, std::stop_token stop) {
    auto bounded = config;
    bounded.duration_ms = config.duration_ms.value_or(2000);
    bounded.max_submissions = config.max_submissions.value_or(1);
    bounded.max_graphs = config.max_graphs.value_or(4);
    if (!bounded.max_reconnects) bounded.max_reconnects = 2;
    return run(bounded,&solver,nullptr,false,stop);
}
Report run_pool(const RunConfig& config, const solver::Solver& solver, std::stop_token stop) {
    return run(config,&solver,nullptr,true,stop);
}
Report run_pool(const RunConfig& config, const PoolPipeline& pipeline, std::stop_token stop) {
    return run(config,nullptr,&pipeline,true,stop);
}
} // namespace tst::stratum
