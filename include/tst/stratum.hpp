// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once
#include "tst/solver.hpp"
#include "tst/productive_health.hpp"
#include "tst/coin_registry.hpp"
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <vector>

namespace tst::stratum {
inline constexpr std::size_t max_frame_bytes = 16384;
struct ProtocolError : std::runtime_error { using std::runtime_error::runtime_error; };
struct DeadlineError : std::runtime_error { using std::runtime_error::runtime_error; };
struct AuthenticationError : std::runtime_error { using std::runtime_error::runtime_error; };
// The pool is temporarily unable to open another authenticated session. This
// is distinct from a permanent credential rejection and is recoverable with
// bounded reconnect backoff.
struct PoolCapacityError : std::runtime_error { using std::runtime_error::runtime_error; };
// A GPU/solver-pipeline failure. The release supervisor restarts the child on
// this exit path; configuration and protocol failures are not retried here.
struct SolverFault : std::runtime_error { using std::runtime_error::runtime_error; };
// Terminal productive-health exhaustion: retain diagnostic evidence and stop
// instead of using the ordinary crash-restart budget.
struct ProductiveFault : SolverFault { using SolverFault::SolverFault; };
struct WireId { std::string text; bool numeric = false; bool operator==(const WireId&) const = default; };
struct PoolEndpoint {
    std::string host;
    std::uint16_t port = 0;
    bool operator==(const PoolEndpoint&) const = default;
};
struct PoolJob {
    WireId wire_id;
    std::uint64_t height = 0;
    c29s::Difficulty difficulty{};
    solver::Job work;
};
struct Credentials { std::string login = "offline", password = "test-only", agent = "TST-Miner/offline-1c"; };
struct Statistics {
    std::uint64_t connections = 0, reconnects = 0, authentications = 0, authentication_failures = 0;
    std::uint64_t jobs = 0, replacements = 0, duplicate_jobs = 0, submissions = 0;
    std::uint64_t accepted = 0, rejected = 0, remote_stale = 0, stale_dropped = 0;
    std::uint64_t late_responses = 0, lost_submissions = 0, ignored_responses = 0;
    std::uint64_t share_queue_full = 0;
    std::uint64_t timeouts = 0, protocol_errors = 0, keepalives = 0;
    // Ordered-pool health. A switch resets the per-endpoint failure count.
    std::uint64_t pool_switches = 0, pool_failures = 0;
    std::uint64_t graphs_started = 0, graphs_completed = 0, candidates = 0, workspace_peak_bytes = 0;
    // Verified proofs found by the solver. `submissions` counts shares actually
    // queued to the pool, so solutions >= submissions and a stale or refused
    // proof is still a solution but never a share.
    std::uint64_t solutions = 0;
    // Pool mode only: graphs abandoned because the pool replaced the job.
    // `graphs_superseded` counts drops at a trim/search boundary; the
    // `_completed` variant counts ones that reached publication first.
    std::uint64_t graphs_superseded = 0, graphs_superseded_completed = 0;
    std::uint64_t solver_graphs_completed = 0, useful_graphs_completed = 0;
    std::uint64_t switched_graphs_dropped = 0, switched_graphs_completed = 0;
    std::uint64_t solver_retries = 0, solver_fallbacks = 0;
    unsigned solver_fault_mask = 0;
    ProductiveDecision productive_health;
    std::optional<std::uint64_t> share_latency_ms;
    double superseded_trim_seconds = 0, superseded_search_seconds = 0, superseded_recovery_seconds = 0;
};
enum class PoolState { offline, connecting, authenticating, waiting_for_job, active, reconnecting, stopped };
struct TelemetrySample {
    Statistics statistics;
    std::uint64_t elapsed_ms = 0;
    PoolState pool_state = PoolState::offline;
    unsigned pool_index = 0, pending_submissions = 0;
    bool job_switch_timings = false;
    std::string_view reason;
};

enum class ShareOutcome { accepted, rejected, stale, lost, discarded };
struct ProtocolConfig {
    Credentials credentials{};
    unsigned response_timeout_ms = 500, keepalive_ms = 1000;
    bool live = false;
    std::function<void(std::string_view)> log;
    // Optional attribution callback for a queued share's lifecycle. `origin`
    // is the opaque caller tag passed to submit(); request_id is the pool RPC id.
    std::function<void(ShareOutcome, std::string_view request_id, std::string_view origin, bool late)>
        on_share_result;
    bool profile = false;
    bool human_events = false;
    CoinId coin = default_coin.id;
};
struct OutgoingFrame {
    std::string text;
    std::optional<std::uint32_t> share_nonce;
    std::string request_id;
};
// Transport-independent state machine. All calls run on the owner/event-loop thread.
class Protocol {
public:
    Protocol(ProtocolConfig config, Statistics& statistics);
    ~Protocol();
    Protocol(const Protocol&) = delete;
    Protocol& operator=(const Protocol&) = delete;
    void connected(std::uint64_t now_ms);
    void disconnected();
    void receive(std::string_view frame, std::uint64_t now_ms);
    void tick(std::uint64_t now_ms);
    bool submit(const solver::Candidate& candidate, std::uint64_t now_ms,
                std::string_view origin = {});
    std::optional<OutgoingFrame> next_outgoing();
    void sent(const OutgoingFrame&, std::uint64_t now_ms);
    std::vector<std::string> outgoing();
    const std::optional<PoolJob>& current() const;
    bool authenticated() const;
    unsigned pending_submissions() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
struct RunConfig {
    std::uint16_t port = 0;
    std::string pool_host; // empty selects the offline loopback runner
    // Ordered endpoints for live pool sessions. The first entry is primary;
    // the last wraps back to the primary. Empty uses pool_host/port.
    std::vector<PoolEndpoint> pools;
    unsigned failover_after = 3; // consecutive failures before switching
    ProtocolConfig protocol{};
    // Omitted limits are unlimited in pool mode and use safe defaults offline.
    std::optional<unsigned> duration_ms, max_submissions, max_graphs;
    unsigned connect_timeout_ms = 300;
    unsigned report_interval_ms = 10000;
    // Non-overlapping nonce classes for supervised Guardian worker attempts.
    unsigned nonce_first = 1, nonce_stride = 1;
    std::function<void(const Statistics&, std::uint64_t elapsed_ms, bool mining, std::string_view reason)> checkpoint;
    std::function<void(const TelemetrySample&)> telemetry;
    // Fresh read-only device telemetry indicating an external rate constraint.
    std::function<bool()> productive_rate_limited;
    unsigned backoff_initial_ms = 250, backoff_max_ms = 2000;
    std::optional<unsigned> max_reconnects;
    // Search-relay CPU workers. Three is the qualified default; one is the
    // bit-identical fallback. The generic offline simulator does not use it.
    unsigned cpu_workers = 3;
    // Child-side watchdog heartbeat file. Empty in an unsupervised run.
    std::string watchdog_heartbeat_path;
    solver::Limits limits{1024*1024, 100000, 4};
};
struct Report { Statistics statistics{}; std::string reason; double elapsed_seconds = 0; };
unsigned backoff_ms(unsigned failures, unsigned initial, unsigned maximum);
// Reconnect accounting and ordered failover for one session. A finite limit
// gives every configured pool one initial connection plus that many retries of
// its own; no limit retries transient failures indefinitely. A permanent
// rejection removes the pool for the rest of the session.
class PoolBudget {
public:
    PoolBudget(std::size_t pools, std::optional<unsigned> max_reconnects, unsigned failover_after);
    // A connection to this pool is about to be attempted.
    void connecting(std::size_t pool);
    // The session on this pool completed graphs, so every budget is restored.
    void productive(std::size_t pool);
    // The pool to connect to after the session on `current` ended, or nothing
    // when no configured pool is eligible any more.
    std::optional<std::size_t> next(std::size_t current, bool permanent);
private:
    std::vector<unsigned> connections_;
    std::vector<bool> unusable_;
    std::optional<unsigned> max_reconnects_;
    unsigned failover_after_, failures_ = 0;
};
// Public --cpu-workers parser. Accepts exactly 1, 2 or 3. --workers remains a
// deprecated alias for the release ship build.
unsigned parse_cpu_workers(std::string_view text);
inline PoolEndpoint parse_pool_endpoint(std::string_view text) {
    const auto colon = text.find(':');
    if (colon == 0 || colon == std::string_view::npos || text.find(':', colon + 1) != std::string_view::npos)
        throw std::invalid_argument("expected --pool HOST:PORT");
    const auto host = text.substr(0, colon);
    const auto alnum = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    };
    if (host.empty() || host.size() > 253 || !alnum(host.front()) || !alnum(host.back()) ||
        host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != std::string_view::npos)
        throw std::invalid_argument("explicit IPv4 pool host or DNS name required");
    const auto port_text = text.substr(colon + 1);
    if (port_text.empty() || port_text.size() > 5)
        throw std::invalid_argument("invalid pool port");
    unsigned port = 0;
    for (const char c : port_text) {
        if (c < '0' || c > '9') throw std::invalid_argument("invalid pool port");
        port = port * 10 + static_cast<unsigned>(c - '0');
    }
    if (port < 1024 || port > 65535 || (port >= 19949 && port <= 19951))
        throw std::invalid_argument("explicit non-node pool port required");
    return {std::string(host), static_cast<std::uint16_t>(port)};
}
unsigned parse_failover_after(std::string_view text);
Report run_local(const RunConfig& config, const solver::Solver& solver, std::stop_token stop = {});
Report run_pool(const RunConfig& config, const solver::Solver& solver, std::stop_token stop = {});
using NextWork = std::function<solver::Job()>;
using PublishGraph = std::function<void(const solver::Job&, const solver::Result&)>;
using DropGraph = std::function<void(const solver::Job&, const solver::Result&)>;
using IsCurrentGraph = std::function<bool(const solver::Job&)>;
struct PoolHooks {
    NextWork next;
    PublishGraph publish;
    DropGraph drop;
    IsCurrentGraph is_current;
    // Called by the ordered solver owner at fallback start and completion.
    // Kept outside solver::Result to preserve the pinned V2 workspace ABI.
    std::function<void(unsigned fault_mask, bool completed)> recovery;
};
using PoolPipeline = std::function<void(const PoolHooks&, std::optional<unsigned>, std::stop_token)>;
Report run_pool(const RunConfig& config, const PoolPipeline& pipeline, std::stop_token stop = {});
} // namespace tst::stratum
