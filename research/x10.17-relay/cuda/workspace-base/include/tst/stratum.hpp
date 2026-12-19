// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once
#include "tst/solver.hpp"
#include <memory>
#include <optional>
#include <stdexcept>

namespace tst::stratum {
inline constexpr std::size_t max_frame_bytes = 16384;
struct ProtocolError : std::runtime_error { using std::runtime_error::runtime_error; };
struct DeadlineError : std::runtime_error { using std::runtime_error::runtime_error; };
struct AuthenticationError : std::runtime_error { using std::runtime_error::runtime_error; };
struct WireId { std::string text; bool numeric = false; bool operator==(const WireId&) const = default; };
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
    std::uint64_t timeouts = 0, protocol_errors = 0, keepalives = 0;
    std::uint64_t graphs_started = 0, graphs_completed = 0, candidates = 0, workspace_peak_bytes = 0;
};
struct ProtocolConfig { Credentials credentials{}; unsigned response_timeout_ms = 500; unsigned keepalive_ms = 1000; };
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
    bool submit(const solver::Candidate& candidate, std::uint64_t now_ms);
    std::vector<std::string> outgoing();
    const std::optional<PoolJob>& current() const;
    bool authenticated() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
struct RunConfig {
    std::uint16_t port = 0; // literal 127.0.0.1 only; never resolves/connects public hosts
    ProtocolConfig protocol{};
    unsigned duration_ms = 2000, connect_timeout_ms = 300;
    unsigned backoff_initial_ms = 25, backoff_max_ms = 200, max_reconnects = 2;
    unsigned max_submissions = 1, max_graphs = 4;
    solver::Limits limits{1024*1024, 100000, 4};
};
struct Report { Statistics statistics{}; std::string reason; double elapsed_seconds = 0; };
unsigned backoff_ms(unsigned failures, unsigned initial, unsigned maximum);
Report run_local(const RunConfig& config, const solver::Solver& solver, std::stop_token stop = {});
} // namespace tst::stratum
