// SPDX-License-Identifier: GPL-3.0-or-later
#include "tst/stratum.hpp"
#include "json.hpp"
#include <algorithm>
#include <map>

namespace tst::stratum {
namespace {
PoolJob decode_job(yyjson_val* v) {
    using namespace json;
    if (!yyjson_is_obj(v)) throw ProtocolError("job must be an object");
    if (auto* algo = get(v, "algo"); algo && string(algo) != "cuckaroo") throw ProtocolError("unsupported algorithm");
    auto number = [&](const char* key, std::uint64_t fallback) { auto* x = get(v,key); return x ? u64(x) : fallback; };
    const auto bits = number("edgebits", 29);
    if (number("proofsize",32) != 32 || number("noncebytes",4) != 4) throw ProtocolError("wrong Swap proof/nonce size");
    bool synthetic = false;
    if (auto* x = get(v, "tst_synthetic")) {
        if (!yyjson_is_bool(x)) throw ProtocolError("invalid synthetic marker");
        synthetic = yyjson_get_bool(x);
    }
    if ((!synthetic && bits != 29) || (synthetic && (bits < 6 || bits > 14))) throw ProtocolError("invalid graph parameters");
    if (auto* status = get(v,"status"); status && string(status) != "OK" && string(status) != "ok")
        throw ProtocolError("non-OK job status");
    PoolJob job;
    job.wire_id = wire_id(get(v,"job_id"));
    job.height = u64(get(v,"height"));
    try {
        job.difficulty = c29s::parse_difficulty(decimal(get(v,"difficulty")));
        job.work.pre_pow = c29s::parse_hex(string(get(v,"pre_pow"), 2*c29s::max_pre_pow_bytes));
    } catch (const std::invalid_argument&) { throw ProtocolError("invalid job bytes or difficulty"); }
    if (job.work.pre_pow.empty()) throw ProtocolError("empty pre_pow");
    job.work.graph.edge_bits = static_cast<unsigned>(bits);
    job.work.synthetic = synthetic;
    if (synthetic) {
        const auto seed = number("tst_seed",0), nonce = number("tst_nonce",18);
        if (nonce > 0xffffffffULL) throw ProtocolError("synthetic nonce overflow");
        job.work.nonce = static_cast<std::uint32_t>(nonce);
        if (solver::synthetic_job(seed, job.work.nonce, job.work.graph).pre_pow != job.work.pre_pow)
            throw ProtocolError("synthetic domain mismatch");
    }
    return job;
}
bool same_job(const PoolJob& a, const PoolJob& b) {
    return a.wire_id == b.wire_id && a.height == b.height && a.difficulty.words == b.difficulty.words &&
        a.work.pre_pow == b.work.pre_pow && a.work.graph.edge_bits == b.work.graph.edge_bits &&
        a.work.nonce == b.work.nonce && a.work.synthetic == b.work.synthetic;
}
}
struct Protocol::Impl {
    enum class Kind { login, job, submit, keepalive };
    struct Pending { Kind kind; std::uint64_t deadline, generation; };
    ProtocolConfig config;
    Statistics& stats;
    std::optional<PoolJob> active;
    std::map<std::string, Pending> pending;
    std::vector<std::string> writes;
    std::uint64_t sequence = 0, generation = 0, last_activity = 0;
    bool auth = false;
    Impl(ProtocolConfig c, Statistics& s) : config(std::move(c)), stats(s) {
        if (config.response_timeout_ms < 10 || config.response_timeout_ms > 2000 || config.keepalive_ms < 50 ||
            config.credentials.login.empty() || config.credentials.login.size() > 128 ||
            config.credentials.password.size() > 128 || config.credentials.agent.size() > 128)
            throw std::invalid_argument("invalid protocol bounds");
    }
    void request(Kind kind, std::string_view method, std::string params, std::uint64_t now, std::uint64_t gen = 0) {
        if (pending.size() >= 8 || writes.size() >= 16) throw ProtocolError("outstanding request bound exceeded");
        if (sequence == UINT64_MAX) throw ProtocolError("request id exhausted");
        const auto id = std::to_string(++sequence);
        writes.push_back("{\"jsonrpc\":\"2.0\",\"id\":"+json::quote(id)+",\"method\":"+json::quote(method)+",\"params\":"+params+"}\n");
        pending.emplace(id, Pending{kind, now+config.response_timeout_ms, gen});
        last_activity = now;
    }
    void authenticate() { if (!auth) { auth = true; ++stats.authentications; } }
    void install(PoolJob job) {
        if (active && same_job(*active,job)) { ++stats.duplicate_jobs; return; }
        if (active) ++stats.replacements;
        job.work.identity = {++generation, generation};
        active = std::move(job); ++stats.jobs;
    }
};
Protocol::Protocol(ProtocolConfig c, Statistics& s) : impl(std::make_unique<Impl>(std::move(c),s)) {}
Protocol::~Protocol() = default;
void Protocol::connected(std::uint64_t now) {
    disconnected();
    auto& p = *impl;
    p.last_activity = now;
    const auto& c = p.config.credentials;
    p.request(Impl::Kind::login,"login","{\"login\":"+json::quote(c.login)+",\"pass\":"+json::quote(c.password)+",\"agent\":"+json::quote(c.agent)+"}",now);
}
void Protocol::disconnected() {
    auto& p = *impl;
    for (const auto& [id,v] : p.pending) if (v.kind == Impl::Kind::submit) ++p.stats.lost_submissions;
    p.pending.clear(); p.writes.clear(); p.active.reset(); p.auth = false; ++p.generation;
}
const std::optional<PoolJob>& Protocol::current() const { return impl->active; }
bool Protocol::authenticated() const { return impl->auth; }
std::vector<std::string> Protocol::outgoing() { auto lines = std::move(impl->writes); impl->writes.clear(); return lines; }
void Protocol::receive(std::string_view frame, std::uint64_t now) {
    auto& p = *impl;
    json::Document document(frame);
    auto* root = document.root();
    if (auto* version = json::get(root,"jsonrpc"); version && json::string(version) != "2.0") throw ProtocolError("unsupported RPC version");
    const auto method = json::get(root,"method") ? json::string(json::get(root,"method")) : std::string{};
    std::string id;
    if (auto* x = json::get(root,"id"); x && !yyjson_is_null(x)) id = json::wire_id(x).text;
    auto found = p.pending.find(id);
    auto* error = json::get(root,"error");
    const bool failed = error && !yyjson_is_null(error);
    auto* result = json::get(root,"result");
    auto* params = json::get(root,"params");
    if (id.empty() && method.empty()) throw ProtocolError("response missing id/method");
    if (failed && yyjson_is_obj(error)) {
        auto* code = json::get(error,"code");
        if (!yyjson_is_raw(code)) throw ProtocolError("malformed RPC error code");
        const auto value = json::text(code);
        std::int32_t parsed{};
        const auto [end, ec] = std::from_chars(value.data(),value.data()+value.size(),parsed);
        if (ec != std::errc{} || end != value.data()+value.size()) throw ProtocolError("malformed RPC error code");
        if (auto* message = json::get(error,"message")) (void)json::string(message,256);
    }
    if (failed && result && !yyjson_is_null(result)) throw ProtocolError("ambiguous result and error");
    p.last_activity = now;
    if (found != p.pending.end() && !method.empty()) {
        const auto kind = found->second.kind;
        const std::string_view expected = kind == Impl::Kind::login ? "login" : kind == Impl::Kind::job ? "getjobtemplate" :
            kind == Impl::Kind::submit ? "submit" : "keepalive";
        if (method != expected && !(kind == Impl::Kind::login && method == "getjobtemplate") &&
            !(kind == Impl::Kind::job && method == "job")) throw ProtocolError("response method/id mismatch");
    }
    const bool job_message = method == "getjobtemplate" || method == "job" ||
        (method.empty() && found != p.pending.end() && found->second.kind == Impl::Kind::job);
    if (job_message && !failed) {
        if (result && !yyjson_is_null(result) && params && !yyjson_is_null(params)) throw ProtocolError("ambiguous job payload");
        auto* payload = (method == "job" || !result) ? params : result;
        auto job = decode_job(payload);
        if (!p.auth) {
            if (found == p.pending.end() || found->second.kind != Impl::Kind::login)
                throw ProtocolError("job before authentication");
            p.authenticate();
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
    p.pending.erase(found);
    if (!result && !failed) throw ProtocolError("response missing result/error");
    if (failed && !yyjson_is_obj(error) && !yyjson_is_str(error)) throw ProtocolError("malformed RPC error");
    const auto success = !failed && yyjson_is_str(result) ? json::string(result) : std::string{};
    if (pending.kind == Impl::Kind::login) {
        if (failed || (success != "ok" && success != "OK")) { ++p.stats.authentication_failures; throw AuthenticationError("pool authentication rejected"); }
        p.authenticate(); p.request(Impl::Kind::job,"getjobtemplate","{}",now);
    } else if (pending.kind == Impl::Kind::submit) {
        if (!p.active || pending.generation != p.active->work.identity.generation) ++p.stats.late_responses;
        if (!failed && (success == "ok" || success == "OK")) ++p.stats.accepted;
        else if (!failed && success == "stale") ++p.stats.remote_stale;
        else if (failed) ++p.stats.rejected;
        else throw ProtocolError("unrecognized submit response");
    } else if (pending.kind == Impl::Kind::keepalive) {
        if (failed || (success != "ok" && success != "OK")) throw ProtocolError("keepalive rejected");
    } else throw ProtocolError("job request failed");
}
void Protocol::tick(std::uint64_t now) {
    auto& p = *impl;
    for (const auto& [id,v] : p.pending) if (now >= v.deadline) throw DeadlineError("RPC response timeout");
    if (p.auth && now-p.last_activity >= p.config.keepalive_ms) {
        p.request(Impl::Kind::keepalive,"keepalive","{}",now); ++p.stats.keepalives;
    }
}
bool Protocol::submit(const solver::Candidate& candidate, std::uint64_t now) {
    auto& p = *impl;
    if (!p.auth || !p.active || !(candidate.identity == p.active->work.identity)) {
        ++p.stats.stale_dropped; return false;
    }
    auto work = p.active->work; work.nonce = candidate.nonce;
    if (solver::validate_candidate(work,candidate) != c29s::Error::ok) throw ProtocolError("invalid local candidate");
    if (p.active->work.graph.mainnet_parameters() &&
        !c29s::verify(p.active->work.pre_pow,candidate.nonce,candidate.edges,p.active->difficulty)) return false;
    std::string params = "{\"height\":"+std::to_string(p.active->height)+",\"job_id\":"+json::encode(p.active->wire_id)+
        ",\"edge_bits\":"+std::to_string(p.active->work.graph.edge_bits)+",\"nonce\":"+std::to_string(candidate.nonce)+",\"pow\":[";
    for (unsigned i=0; i<32; ++i) { if (i) params += ','; params += std::to_string(candidate.edges[i]); }
    params += "]}";
    p.request(Impl::Kind::submit,"submit",params,now,candidate.identity.generation); ++p.stats.submissions;
    return true;
}
unsigned backoff_ms(unsigned failures, unsigned initial, unsigned maximum) {
    if (!initial || initial > maximum || maximum > 2000) throw std::invalid_argument("invalid reconnect bounds");
    unsigned value = initial;
    while (failures-- && value < maximum) value = value > maximum/2 ? maximum : value*2;
    return value;
}
} // namespace
