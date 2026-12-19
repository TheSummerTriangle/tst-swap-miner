// SPDX-License-Identifier: GPL-3.0-or-later
#include "tst/stratum.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <exception>
#include <mutex>
#include <thread>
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
        timeval t{0, static_cast<long>(timeout)*1000};
        const auto r = select(static_cast<int>(socket+1),write?nullptr:&fds,write?&fds:nullptr,nullptr,&t);
        if (r < 0 && !again(error())) throw Disconnected{};
        return r > 0;
    }
    void wait(bool write, std::uint64_t deadline, std::stop_token stop) {
        while (now_ms() < deadline) {
            if (stop.stop_requested()) throw Cancelled{};
            if (ready(write,static_cast<unsigned>(std::min<std::uint64_t>(20,deadline-now_ms())))) return;
        }
        throw DeadlineError("socket timeout");
    }
public:
    Socket() { initialize(); }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    ~Socket() { if (socket != invalid) close_handle(socket); }
    void connect(std::uint16_t port, unsigned timeout, std::stop_token stop) {
        socket = ::socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
        if (socket == invalid) throw Disconnected{};
#if defined(_WIN32)
        u_long mode = 1; if (ioctlsocket(socket,FIONBIO,&mode)) throw Disconnected{};
#else
        if (socket >= FD_SETSIZE) throw Disconnected{};
        const auto flags = fcntl(socket,F_GETFL,0);
        if (flags < 0 || fcntl(socket,F_SETFL,flags|O_NONBLOCK) < 0) throw Disconnected{};
#endif
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK); // never DNS or public endpoints
        if (::connect(socket,reinterpret_cast<sockaddr*>(&address),sizeof(address)) != 0) {
            if (!again(error())) throw Disconnected{};
            wait(true,now_ms()+timeout,stop);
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
    std::optional<std::string> receive(unsigned wait_ms, std::stop_token stop) {
        if (stop.stop_requested()) throw Cancelled{};
        auto newline = buffer.find('\n');
        if (newline == buffer.npos) {
            if (buffer.size() > max_frame_bytes) throw ProtocolError("line exceeds frame bound");
            if (!ready(false,wait_ms)) return {};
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
void validate(const RunConfig& c) {
    if (c.port < 1024 || (c.port >= 19949 && c.port <= 19951))
        throw std::invalid_argument("explicit non-node localhost pool port required");
    if (c.duration_ms < 50 || c.duration_ms > 5000 || c.connect_timeout_ms < 10 || c.connect_timeout_ms > 1000 ||
        c.max_reconnects > 3 || c.max_submissions == 0 || c.max_submissions > 4 || c.max_graphs == 0 || c.max_graphs > 8 ||
        c.limits.memory_bytes > 1024*1024 || c.limits.work_steps == 0 || c.limits.work_steps > 1'000'000 ||
        c.limits.max_solutions == 0 || c.limits.max_solutions > 4)
        throw std::invalid_argument("offline session bounds exceeded");
    (void)backoff_ms(0,c.backoff_initial_ms,c.backoff_max_ms);
}
}
Report run_local(const RunConfig& config, const solver::Solver& solver, std::stop_token stop) {
    validate(config);
    Report report;
    Protocol protocol(config.protocol,report.statistics);
    const auto start = Clock::now(), end = start+std::chrono::milliseconds(config.duration_ms);
    unsigned retries = 0, graphs = 0;
    std::uint64_t started_generation = 0, next_nonce = 0;
    struct SentNonce { c29s::Bytes pre_pow; unsigned bits; std::uint32_t nonce; };
    std::vector<SentNonce> sent_nonces; // bounded by max_submissions; survives reconnect
    auto remaining_ms = [&] {
        const auto n = std::chrono::duration_cast<std::chrono::milliseconds>(end-Clock::now()).count();
        return n > 0 ? static_cast<unsigned>(n) : 0u;
    };
    std::jthread worker;
    std::shared_ptr<Completion> completion;
    auto finish = [&](bool emit) {
        if (!worker.joinable()) return;
        if (!emit) worker.request_stop();
        worker.join();
        if (completion->failure) std::rethrow_exception(completion->failure);
        auto& r = *completion->result;
        auto& s = report.statistics;
        s.graphs_started += r.statistics.graphs_started; s.graphs_completed += r.statistics.graphs_completed;
        s.candidates += r.candidates.size(); s.workspace_peak_bytes = std::max(s.workspace_peak_bytes,r.statistics.workspace_peak_bytes);
        for (const auto& c : r.candidates) {
            if (emit && s.submissions < config.max_submissions) {
                if (protocol.submit(c,now_ms())) {
                    const auto& job = protocol.current()->work;
                    sent_nonces.push_back({job.pre_pow,job.graph.edge_bits,c.nonce});
                }
            }
            else if (!emit) ++s.stale_dropped;
        }
    };
    try {
        while (Clock::now() < end && !stop.stop_requested()) {
            bool disconnected = false;
            try {
                Socket socket;
                ++report.statistics.connections;
                const auto available = remaining_ms();
                if (!available) break;
                socket.connect(config.port,std::min(config.connect_timeout_ms,available),stop);
                protocol.connected(now_ms());
                while (Clock::now() < end && !stop.stop_requested()) {
                    for (const auto& frame : protocol.outgoing()) {
                        const auto available = remaining_ms();
                        if (!available) break;
                        socket.send(frame,std::min(config.protocol.response_timeout_ms,available),stop);
                    }
                    // Drain coalesced replacements before starting a solver for superseded work.
                    for (unsigned i=0; i<16; ++i) {
                        auto frame = socket.receive(i?0:20,stop);
                        if (!frame) break;
                        protocol.receive(*frame,now_ms());
                        if (report.statistics.accepted+report.statistics.rejected+report.statistics.remote_stale >= config.max_submissions) {
                            report.reason = "submission_limit"; break;
                        }
                        if (worker.joinable() && (!protocol.current() || protocol.current()->work.identity.generation != started_generation))
                            finish(false);
                    }
                    if (!report.reason.empty()) break;
                    protocol.tick(now_ms());
                    if (worker.joinable() && completion->ready.load(std::memory_order_acquire)) finish(true);
                    if (report.statistics.accepted+report.statistics.rejected+report.statistics.remote_stale >= config.max_submissions) {
                        report.reason = "submission_limit"; break;
                    }
                    if (protocol.current()) {
                        auto job = protocol.current()->work;
                        if (!job.synthetic || job.graph.edge_bits > 12) { report.reason = "mainnet_execution_disabled"; break; }
                        if (job.identity.generation != started_generation) {
                            started_generation = job.identity.generation; next_nonce = job.nonce;
                        }
                        if (!worker.joinable() && graphs < config.max_graphs && report.statistics.submissions < config.max_submissions) {
                            while (next_nonce <= 0xffffffffULL && std::any_of(sent_nonces.begin(),sent_nonces.end(),[&](const SentNonce& sent) {
                                return sent.bits == job.graph.edge_bits && sent.pre_pow == job.pre_pow && sent.nonce == next_nonce;
                            })) ++next_nonce;
                            if (next_nonce > 0xffffffffULL) { report.reason = "nonce_exhausted"; break; }
                            job.nonce = static_cast<std::uint32_t>(next_nonce++); ++graphs;
                            completion = std::make_shared<Completion>();
                            auto output = completion;
                            worker = std::jthread([&solver,job,limits=config.limits,output](std::stop_token token) {
                                try { output->result = solver.solve(job,limits,token); }
                                catch (...) { output->failure = std::current_exception(); }
                                output->ready.store(true,std::memory_order_release);
                            });
                        }
                        const auto& s = report.statistics;
                        if (!worker.joinable() && graphs == config.max_graphs &&
                            s.submissions == s.accepted+s.rejected+s.remote_stale+s.lost_submissions) {
                            report.reason = "graph_limit"; break;
                        }
                    }
                }
            } catch (const AuthenticationError&) { report.reason = "authentication_failed"; }
              catch (const DeadlineError&) { ++report.statistics.timeouts; disconnected = true; }
              catch (const ProtocolError&) { ++report.statistics.protocol_errors; disconnected = true; }
              catch (const Disconnected&) { disconnected = true; }
            finish(false);
            protocol.disconnected();
            if (!report.reason.empty() || stop.stop_requested() || Clock::now() >= end) break;
            if (!disconnected) break;
            if (retries == config.max_reconnects) { report.reason = "reconnect_limit"; break; }
            const auto delay = backoff_ms(retries++,config.backoff_initial_ms,config.backoff_max_ms);
            ++report.statistics.reconnects;
            const auto until = std::min(end,Clock::now()+std::chrono::milliseconds(delay));
            while (Clock::now() < until && !stop.stop_requested()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    } catch (const Cancelled&) { report.reason = "cancelled"; finish(false); protocol.disconnected(); }
    catch (...) { finish(false); protocol.disconnected(); throw; }
    if (report.reason.empty()) report.reason = stop.stop_requested() ? "cancelled" : "duration_limit";
    report.elapsed_seconds = std::chrono::duration<double>(Clock::now()-start).count();
    return report;
}
} // namespace
