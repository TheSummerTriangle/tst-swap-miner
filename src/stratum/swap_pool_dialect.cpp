// SPDX-License-Identifier: GPL-3.0-or-later
#include "pool_dialect.hpp"
#include <array>

namespace tst::stratum {
namespace {

PoolJob decode_swap_job(yyjson_val* v, const Coin& coin, const Algo& algo) {
    using namespace json;
    if (!yyjson_is_obj(v)) throw ProtocolError("job must be an object");
    if (auto* name = get(v, "algo"); name && string(name) != "cuckaroo") throw ProtocolError("unsupported algorithm");
    auto number = [&](const char* key, std::uint64_t fallback) { auto* x = get(v,key); return x ? u64(x) : fallback; };
    const auto bits = number("edgebits", algo.edge_bits);
    if (number("proofsize",algo.cycle_length) != algo.cycle_length || number("noncebytes",4) != 4) throw ProtocolError("wrong Swap proof/nonce size");
    bool synthetic = false;
    if (auto* x = get(v, "tst_synthetic")) {
        if (!yyjson_is_bool(x)) throw ProtocolError("invalid synthetic marker");
        synthetic = yyjson_get_bool(x);
    }
    if ((!synthetic && bits != algo.edge_bits) || (synthetic && (bits < 6 || bits > 14))) throw ProtocolError("invalid graph parameters");
    if (auto* status = get(v,"status"); status && string(status) != "OK" && string(status) != "ok")
        throw ProtocolError("non-OK job status");
    PoolJob job;
    job.wire_id = wire_id(get(v,"job_id"));
    job.height = u64(get(v,"height"));
    try {
        job.difficulty = coin.parse_difficulty(decimal(get(v,"difficulty")));
        job.work.pre_pow = c29s::parse_hex(string(get(v,"pre_pow"), 2*coin.max_pre_pow_bytes));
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

constexpr std::string_view method(PoolRequest kind) {
    constexpr std::array<std::string_view, 4> methods{"login", "getjobtemplate", "submit", "keepalived"};
    return methods[static_cast<unsigned>(kind)];
}

class SwapPoolDialect final : public PoolDialect {
public:
    std::string encode(PoolRequest kind, std::string_view id, std::string_view params) const override {
        return "{\"jsonrpc\":\"2.0\",\"id\":"+json::quote(id)+
            ",\"method\":"+json::quote(method(kind))+",\"params\":"+std::string(params)+"}\n";
    }

    std::string login(const Credentials& c) const override {
        return "{\"login\":"+json::quote(c.login)+",\"pass\":"+json::quote(c.password)+",\"agent\":"+json::quote(c.agent)+"}";
    }

    std::string submit(const PoolJob& active, const solver::Candidate& candidate) const override {
        std::string params = "{\"height\":"+std::to_string(active.height)+",\"job_id\":"+json::encode(active.wire_id)+
            ",\"edge_bits\":"+std::to_string(active.work.graph.edge_bits)+",\"nonce\":"+std::to_string(candidate.nonce)+",\"pow\":[";
        for (unsigned i=0; i<candidate.edges.size(); ++i) {
            if (i) params += ',';
            params += std::to_string(candidate.edges[i]);
        }
        return params + "]}";
    }

    PoolReply decode(yyjson_val* root, bool live) const override {
        PoolReply reply;
        if (auto* value = json::get(root,"method")) reply.method = json::string(value);
        if (auto* version = json::get(root,"jsonrpc")) {
            const auto value = json::string(version);
            // The pinned Swap public pool uses a letter 'o' only on server pushes.
            reply.push = live && value == "2.o" && (reply.method == "login" || reply.method == "getjobtemplate");
            if (value != "2.0" && !reply.push) throw ProtocolError("unsupported RPC version");
        }
        if (auto* id = json::get(root,"id"); id && !yyjson_is_null(id)) reply.id = json::wire_id(id).text;
        reply.error = json::get(root,"error");
        reply.failed = reply.error && !yyjson_is_null(reply.error);
        reply.result = json::get(root,"result");
        reply.params = json::get(root,"params");
        if (reply.id.empty() && reply.method.empty()) throw ProtocolError("response missing id/method");
        if (reply.failed && yyjson_is_obj(reply.error)) {
            auto* code = json::get(reply.error,"code");
            if (!yyjson_is_raw(code)) throw ProtocolError("malformed RPC error code");
            const auto value = json::text(code);
            std::int32_t parsed{};
            const auto [end, ec] = std::from_chars(value.data(),value.data()+value.size(),parsed);
            if (ec != std::errc{} || end != value.data()+value.size()) throw ProtocolError("malformed RPC error code");
            reply.error_code = std::to_string(parsed);
            if (auto* message = json::get(reply.error,"message")) reply.error_message = json::string(message,256);
        }
        if (reply.failed && yyjson_is_str(reply.error)) reply.error_message = json::string(reply.error,256);
        if (reply.failed && reply.result && !yyjson_is_null(reply.result)) throw ProtocolError("ambiguous result and error");
        reply.login_notice = reply.push && reply.method == "login";
        return reply;
    }

    bool is_job(const PoolReply& reply, std::optional<PoolRequest> pending, bool live) const override {
        if (pending && !reply.method.empty()) {
            const auto kind = *pending;
            if (reply.method != method(kind) && !(kind == PoolRequest::login && reply.method == "getjobtemplate") &&
                !(live && kind == PoolRequest::login && reply.failed && reply.method == "submit") &&
                !(kind == PoolRequest::job && reply.method == "job")) throw ProtocolError("response method/id mismatch");
        }
        return !reply.failed && (reply.method == "getjobtemplate" || reply.method == "job" ||
            (reply.method.empty() && pending == PoolRequest::job));
    }

    PoolJob job(const PoolReply& reply, const Coin& coin, const Algo& algo, bool live) const override {
        if (reply.result && !yyjson_is_null(reply.result) && reply.params && !yyjson_is_null(reply.params))
            throw ProtocolError("ambiguous job payload");
        auto parsed = decode_swap_job(reply.result && !yyjson_is_null(reply.result) ? reply.result : reply.params, coin, algo);
        if (live && parsed.work.synthetic) throw ProtocolError("synthetic job sent to live pool session");
        return parsed;
    }

    PoolOutcome outcome(const PoolReply& reply, PoolRequest pending) const override {
        if (!reply.result && !reply.failed) throw ProtocolError("response missing result/error");
        if (reply.failed && !yyjson_is_obj(reply.error) && !yyjson_is_str(reply.error))
            throw ProtocolError("malformed RPC error");
        const auto status = !reply.failed && yyjson_is_str(reply.result) ? json::string(reply.result) : std::string{};
        const bool ok = status == "ok" || status == "OK";
        switch (pending) {
        case PoolRequest::login:
            if (ok) return PoolOutcome::accepted;
            if (reply.failed && reply.error_code == "-32508")
                return PoolOutcome::capacity;
            return PoolOutcome::rejected;
        case PoolRequest::submit:
            if (ok) return PoolOutcome::accepted;
            if (status == "stale") return PoolOutcome::stale;
            if (reply.failed) return PoolOutcome::rejected;
            throw ProtocolError("unrecognized submit response");
        case PoolRequest::keepalive: {
            auto* value = yyjson_is_obj(reply.result) ? json::get(reply.result,"status") : nullptr;
            if (reply.failed || !value || json::string(value) != "KEEPALIVED") throw ProtocolError("keepalive rejected");
            return PoolOutcome::accepted;
        }
        case PoolRequest::job:
            if (reply.failed && (reply.error_code == "-32506" || reply.error_code == "-32508"))
                return PoolOutcome::no_work;
            break;
        }
        throw ProtocolError("job request failed");
    }
};

} // namespace

const PoolDialect& swap_pool_dialect() noexcept {
    static const SwapPoolDialect dialect;
    return dialect;
}

} // namespace tst::stratum
