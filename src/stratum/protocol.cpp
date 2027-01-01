// SPDX-License-Identifier: GPL-3.0-or-later
#include "tst/stratum.hpp"
#include "pool_dialect.hpp"
#include <algorithm>
#include <charconv>
#include <deque>
#include <map>

namespace tst::stratum {
namespace {
std::string difficulty_text(c29s::Difficulty difficulty) {
    std::string digits;
    do {
        std::uint64_t remainder = 0;
        for (auto it = difficulty.words.rbegin(); it != difficulty.words.rend(); ++it) {
            const auto word = (remainder << 32) | *it;
            *it = static_cast<std::uint32_t>(word / 10);
            remainder = word % 10;
        }
        digits += static_cast<char>('0' + remainder);
    } while (std::any_of(difficulty.words.begin(), difficulty.words.end(), [](auto word) { return word != 0; }));
    std::reverse(digits.begin(), digits.end());
    return digits;
}

bool same_job(const PoolJob& a, const PoolJob& b) {
    return a.wire_id == b.wire_id && a.height == b.height && a.difficulty.words == b.difficulty.words &&
        a.work.pre_pow == b.work.pre_pow && a.work.graph.edge_bits == b.work.graph.edge_bits &&
        a.work.nonce == b.work.nonce && a.work.synthetic == b.work.synthetic;
}
}
struct Protocol::Impl {
    using Kind = PoolRequest;
    static constexpr std::size_t max_pending = 8;
    static constexpr std::size_t max_writes = 16;
    bool has_room() const { return pending.size() < max_pending && writes.size() < max_writes; }
    struct Pending {
        Kind kind;
        std::uint64_t deadline, generation, sent_at = 0;
        std::string origin;
    };
    struct Write { std::string id; OutgoingFrame frame; };
    ProtocolConfig config;
    Statistics& stats;
    const PoolPlugin plugin;
    std::optional<PoolJob> active;
    std::map<std::string, Pending> pending;
    std::deque<Write> writes;
    std::uint64_t sequence = 0, generation = 0, last_activity = 0;
    bool auth = false, heartbeat_supported = false;
    Impl(ProtocolConfig c, Statistics& s) : config(std::move(c)), stats(s), plugin(pool_plugin(config.coin)) {
        if (config.response_timeout_ms < 10 || config.response_timeout_ms > 2000 || config.keepalive_ms < 50 ||
            config.credentials.login.empty() || config.credentials.login.size() > 128 ||
            config.credentials.password.size() > 128 || config.credentials.agent.size() > 128)
            throw std::invalid_argument("invalid protocol bounds");
    }
    void request(Kind kind, std::string_view params, std::uint64_t now,
                 std::uint64_t gen = 0, std::optional<std::uint32_t> share_nonce = {},
                 std::string_view origin = {}) {
        if (!has_room()) throw ProtocolError("outstanding request bound exceeded");
        if (sequence == UINT64_MAX) throw ProtocolError("request id exhausted");
        const auto id = std::to_string(++sequence);
        writes.push_back({id, {plugin.dialect.encode(kind,id,params), share_nonce, id}});
        pending.emplace(id, Pending{kind, now+config.response_timeout_ms, gen, 0,
                                    std::string(origin)});
        last_activity = now;
    }
    void notify(ShareOutcome outcome, std::string_view request_id,
                std::string_view origin, bool late = false) const {
        if (!config.on_share_result) return;
        try {
            config.on_share_result(outcome, request_id, origin, late);
        } catch (...) {
        }
    }
    void authenticate() { if (!auth) { auth = true; ++stats.authentications; } }
    void log(std::string message) const { if (config.log) config.log(message); }
    void discard_unsent_shares() {
        std::erase_if(writes, [&](const Write& write) {
            if (!write.frame.share_nonce) return false;
            const auto found = pending.find(write.id);
            const std::string origin = found == pending.end() ? std::string{} : found->second.origin;
            if (found != pending.end()) pending.erase(found);
            --stats.submissions;
            ++stats.stale_dropped;
            notify(ShareOutcome::discarded, write.id, origin, false);
            return true;
        });
    }
    void install(PoolJob job) {
        if (active && same_job(*active,job)) { ++stats.duplicate_jobs; return; }
        if (active) {
            ++stats.replacements;
            discard_unsent_shares();
        }
        job.work.identity = {++generation, generation};
        active = std::move(job); ++stats.jobs;
        if (config.log) log("{\"event\":\"job\",\"height\":" + std::to_string(active->height) +
            ",\"job_id\":" + json::encode(active->wire_id) + ",\"generation\":" + std::to_string(generation) +
            (config.human_events ? ",\"difficulty\":" + json::quote(difficulty_text(active->difficulty)) : "") +
            "}");
    }
};
Protocol::Protocol(ProtocolConfig c, Statistics& s) : impl(std::make_unique<Impl>(std::move(c),s)) {}
Protocol::~Protocol() = default;
void Protocol::connected(std::uint64_t now) {
    disconnected();
    auto& p = *impl;
    p.last_activity = now;
    p.stats.share_latency_ms.reset();
    p.request(Impl::Kind::login,p.plugin.dialect.login(p.config.credentials),now);
}
void Protocol::disconnected() {
    auto& p = *impl;
    p.discard_unsent_shares();
    for (const auto& [id,v] : p.pending) {
        if (v.kind != Impl::Kind::submit) continue;
        ++p.stats.lost_submissions;
        p.notify(ShareOutcome::lost, id, v.origin, false);
    }
    p.pending.clear(); p.writes.clear(); p.active.reset(); p.auth = false;
    p.heartbeat_supported = !p.config.live; ++p.generation;
}
const std::optional<PoolJob>& Protocol::current() const { return impl->active; }
bool Protocol::authenticated() const { return impl->auth; }
unsigned Protocol::pending_submissions() const {
    return static_cast<unsigned>(std::count_if(impl->pending.begin(), impl->pending.end(), [](const auto& entry) {
        return entry.second.kind == Impl::Kind::submit;
    }));
}
std::optional<OutgoingFrame> Protocol::next_outgoing() {
    auto& writes = impl->writes;
    if (writes.empty()) return {};
    auto frame = std::move(writes.front().frame);
    writes.pop_front();
    return frame;
}
std::vector<std::string> Protocol::outgoing() {
    std::vector<std::string> lines;
    while (auto frame = next_outgoing()) lines.push_back(std::move(frame->text));
    return lines;
}
void Protocol::sent(const OutgoingFrame& frame, std::uint64_t now) {
    if (frame.share_nonce) impl->pending.at(frame.request_id).sent_at = now;
}
void Protocol::receive(std::string_view frame, std::uint64_t now) {
    auto& p = *impl;
    json::Document document(frame);
    const auto reply = p.plugin.dialect.decode(document.root(),p.config.live);
    auto found = reply.push ? p.pending.end() : p.pending.find(reply.id);
    p.last_activity = now;
    if (reply.login_notice) return;
    const auto kind = found == p.pending.end() ? std::optional<PoolRequest>{} : found->second.kind;
    if (p.plugin.dialect.is_job(reply,kind,p.config.live)) {
        auto job = p.plugin.dialect.job(reply,p.plugin.coin,p.plugin.algo,p.config.live);
        if (!p.auth) {
            if (found == p.pending.end() || found->second.kind != Impl::Kind::login) {
                if (p.config.live && found == p.pending.end()) { ++p.stats.ignored_responses; return; }
                throw ProtocolError("job before authentication");
            }
            p.authenticate();
            p.heartbeat_supported = true;
        }
        if (found != p.pending.end()) {
            if (found->second.kind != Impl::Kind::job && found->second.kind != Impl::Kind::login)
                throw ProtocolError("job response id belongs to another request");
            p.pending.erase(found);
        }
        p.install(std::move(job)); return;
    }
    if (found == p.pending.end()) { ++p.stats.ignored_responses; return; }
    const auto pending = found->second;
    const auto disposition = p.plugin.dialect.outcome(reply,pending.kind);
    if (pending.kind == Impl::Kind::login) {
        if (disposition == PoolOutcome::rejected) {
            ++p.stats.authentication_failures;
            throw AuthenticationError("pool authentication rejected");
        }
        if (disposition == PoolOutcome::capacity) {
            p.pending.erase(found);
            throw PoolCapacityError("pool login capacity temporarily exhausted");
        }
        p.pending.erase(found);
        p.authenticate(); p.request(Impl::Kind::job,"{}",now);
        return;
    }
    if (pending.kind == Impl::Kind::job) {
        if (disposition != PoolOutcome::no_work) throw ProtocolError("job request failed");
        p.pending.erase(found);
        return;
    }
    if (pending.kind == Impl::Kind::submit) {
        if (pending.sent_at) p.stats.share_latency_ms = now - pending.sent_at;
        std::string_view outcome;
        ShareOutcome share_outcome = ShareOutcome::rejected;
        switch (disposition) {
        case PoolOutcome::accepted:
            ++p.stats.accepted; outcome = "accepted"; share_outcome = ShareOutcome::accepted; break;
        case PoolOutcome::stale:
            ++p.stats.remote_stale; outcome = "stale"; share_outcome = ShareOutcome::stale; break;
        case PoolOutcome::rejected:
            ++p.stats.rejected; outcome = "rejected"; share_outcome = ShareOutcome::rejected; break;
        case PoolOutcome::no_work:
            throw ProtocolError("unexpected no-work submit response");
        }
        const bool late = !p.active || pending.generation != p.active->work.identity.generation;
        if (late) ++p.stats.late_responses;
        p.notify(share_outcome, reply.id, pending.origin, late);
        if (p.config.log) p.log("{\"event\":\"share_result\",\"id\":" + json::quote(reply.id) +
            ",\"outcome\":" + json::quote(outcome) + ",\"code\":" + reply.error_code +
            ",\"message\":" + json::quote(reply.error_message) +
            ((p.config.profile || p.config.human_events) && pending.sent_at ? ",\"submit_ms\":" + std::to_string(now-pending.sent_at) : "") + "}");
        if (disposition == PoolOutcome::stale && !late) {
            p.discard_unsent_shares();
            p.active.reset();
            ++p.generation;
        }
    }
    p.pending.erase(found);
}
void Protocol::tick(std::uint64_t now) {
    auto& p = *impl;
    for (const auto& [id,v] : p.pending) if (now >= v.deadline) throw DeadlineError("RPC response timeout");
    if (p.auth && p.heartbeat_supported && p.has_room() && now-p.last_activity >= p.config.keepalive_ms) {
        p.request(Impl::Kind::keepalive,"{}",now); ++p.stats.keepalives;
    }
}
bool Protocol::submit(const solver::Candidate& candidate, std::uint64_t now,
                      std::string_view origin) {
    auto& p = *impl;
    if (!p.auth || !p.active || !(candidate.identity == p.active->work.identity)) {
        ++p.stats.stale_dropped; return false;
    }
    if (p.config.live && candidate.nonce == 0) return false;
    const auto& coin = p.plugin.coin;
    auto work = p.active->work; work.nonce = candidate.nonce;
    if (solver::validate_candidate(work,candidate) != c29s::Error::ok) throw ProtocolError("invalid local candidate");
    if (p.active->work.graph.edge_bits == p.plugin.algo.edge_bits &&
        !coin.verify_share(p.active->work.pre_pow,candidate.nonce,candidate.edges,p.active->difficulty)) return false;
    if (p.config.live && !p.has_room()) {
        ++p.stats.share_queue_full;
        return false;
    }
    p.request(Impl::Kind::submit,p.plugin.dialect.submit(*p.active,candidate),now,
              candidate.identity.generation,candidate.nonce,origin);
    ++p.stats.submissions;
    if (p.config.log) p.log("{\"event\":\"share_queued\",\"id\":" + json::quote(std::to_string(p.sequence)) +
        ",\"height\":" + std::to_string(p.active->height) + ",\"nonce\":" + std::to_string(candidate.nonce) +
        ",\"pow_hash\":" + json::quote(c29s::hex(coin.node_proof_hash(candidate.edges))) + "}");
    return true;
}
unsigned backoff_ms(unsigned failures, unsigned initial, unsigned maximum) {
    if (!initial || initial > maximum || maximum > 2000) throw std::invalid_argument("invalid reconnect bounds");
    unsigned value = initial;
    while (failures-- && value < maximum) value = value > maximum/2 ? maximum : value*2;
    return value;
}
PoolBudget::PoolBudget(std::size_t pools, std::optional<unsigned> max_reconnects, unsigned failover_after)
    : connections_(std::max<std::size_t>(pools, 1)), unusable_(connections_.size()),
      max_reconnects_(max_reconnects), failover_after_(failover_after) {}
void PoolBudget::connecting(std::size_t pool) { ++connections_.at(pool); }
void PoolBudget::productive(std::size_t pool) {
    std::fill(connections_.begin(), connections_.end(), 0u);
    // The productive connection was this pool's initial attempt.
    connections_.at(pool) = 1;
    failures_ = 0;
}
std::optional<std::size_t> PoolBudget::next(std::size_t current, bool permanent) {
    if (permanent) unusable_.at(current) = true;
    ++failures_;
    const auto eligible = [&](std::size_t pool) {
        return !unusable_[pool] && (!max_reconnects_ || connections_[pool] <= *max_reconnects_);
    };
    if (eligible(current) && failures_ < failover_after_) return current;
    for (std::size_t step = 1; step <= connections_.size(); ++step) {
        const auto pool = (current + step) % connections_.size();
        if (!eligible(pool)) continue;
        failures_ = 0;
        return pool;
    }
    return std::nullopt;
}
unsigned parse_cpu_workers(std::string_view text) {
    if (text.size() != 1 || text[0] < '1' || text[0] > '3')
        throw std::invalid_argument("cpu workers must be 1, 2 or 3");
    return static_cast<unsigned>(text[0] - '0');
}
unsigned parse_failover_after(std::string_view text) {
    unsigned value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || value < 1 || value > 10)
        throw std::invalid_argument("pool failover threshold must be 1 to 10");
    return value;
}
} // namespace
