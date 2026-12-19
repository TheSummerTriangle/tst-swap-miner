// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "node_monitor.hpp"
#include "yyjson.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace tst::node {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr std::size_t max_response = 65536;
constexpr std::size_t max_request = 1024;
using Parsed = std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)>;

struct Endpoint {
    std::string host;
    std::uint16_t port = 0;
};

bool parse_endpoint(std::string_view endpoint, bool allow_lan, Endpoint& out, std::string& reason) {
    constexpr std::string_view prefix = "http://";
    if (!endpoint.starts_with(prefix)) { reason = "node endpoint must use http://"; return false; }
    endpoint.remove_prefix(prefix.size());
    if (endpoint.empty() || endpoint.find_first_of("@?#") != std::string_view::npos) {
        reason = "node endpoint must not contain credentials, query or fragment";
        return false;
    }
    auto slash = endpoint.find('/');
    auto authority = endpoint;
    if (slash != std::string_view::npos) {
        if (endpoint.substr(slash) != "/json_rpc") {
            reason = "node endpoint path must be /json_rpc";
            return false;
        }
        authority = endpoint.substr(0, slash);
    }
    const auto colon = authority.rfind(':');
    if (colon == std::string_view::npos || colon == 0 || colon + 1 >= authority.size()) {
        reason = "node endpoint must include HOST:PORT";
        return false;
    }
    const auto host = authority.substr(0, colon);
    const auto port_text = authority.substr(colon + 1);
    if (port_text.size() > 5 ||
        port_text.find_first_not_of("0123456789") != std::string_view::npos) {
        reason = "node endpoint port is invalid";
        return false;
    }
    const auto port = std::stoul(std::string(port_text));
    if (port < 1024 || port > 65535) { reason = "node endpoint port must be 1024-65535"; return false; }
    if (host == "localhost") {
        out = {"127.0.0.1", static_cast<std::uint16_t>(port)};
        return true;
    }
    std::array<unsigned, 4> octets{};
    std::size_t start = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        const auto dot = host.find('.', start);
        if ((i < 3 && dot == std::string_view::npos) || (i == 3 && dot != std::string_view::npos)) {
            reason = "node endpoint host must be localhost or an IPv4 address";
            return false;
        }
        const auto part = host.substr(start, (dot == std::string_view::npos ? host.size() : dot) - start);
        if (part.empty() || part.size() > 3 ||
            part.find_first_not_of("0123456789") != std::string_view::npos) {
            reason = "node endpoint host must be localhost or an IPv4 address";
            return false;
        }
        octets[i] = static_cast<unsigned>(std::stoul(std::string(part)));
        if (octets[i] > 255) { reason = "node endpoint IPv4 octet out of range"; return false; }
        start = dot == std::string_view::npos ? host.size() : dot + 1;
    }
    const bool loopback = octets[0] == 127;
    const bool private_lan = octets[0] == 10 ||
        (octets[0] == 172 && octets[1] >= 16 && octets[1] <= 31) ||
        (octets[0] == 192 && octets[1] == 168);
    if (!loopback && !(private_lan && allow_lan)) {
        reason = private_lan ? "private node endpoints require node.allow_lan=true" :
            "node endpoint must be loopback or an explicitly allowed private IPv4 address";
        return false;
    }
    out = {std::string(host), static_cast<std::uint16_t>(port)};
    return true;
}

#ifdef _WIN32
using Handle = SOCKET;
constexpr Handle invalid_socket = INVALID_SOCKET;
void close_socket(Handle s) { closesocket(s); }
#else
using Handle = int;
constexpr Handle invalid_socket = -1;
void close_socket(Handle s) { close(s); }
#endif

class Socket {
public:
    explicit Socket(Handle handle) : handle_(handle) {}
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    ~Socket() { if (handle_ != invalid_socket) close_socket(handle_); }
    Handle get() const { return handle_; }
private:
    Handle handle_;
};

struct Network {
#ifdef _WIN32
    Network() {
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) throw std::runtime_error("cannot initialize node sockets");
    }
    ~Network() { WSACleanup(); }
#endif
};

bool nonblocking(Handle s) {
#ifdef _WIN32
    u_long mode = 1;
    return ioctlsocket(s, FIONBIO, &mode) == 0;
#else
    const auto flags = fcntl(s, F_GETFL);
    const auto desc_flags = fcntl(s, F_GETFD);
    return flags >= 0 && desc_flags >= 0 && fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0 &&
        fcntl(s, F_SETFD, desc_flags | FD_CLOEXEC) == 0;
#endif
}

bool ready(Handle s, bool write, std::chrono::milliseconds timeout) {
#ifdef _WIN32
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(s, &fds);
    timeval tv{static_cast<long>(timeout.count() / 1000),
               static_cast<long>((timeout.count() % 1000) * 1000)};
    return select(0, write ? nullptr : &fds, write ? &fds : nullptr, nullptr, &tv) > 0;
#else
    pollfd fd{s, static_cast<short>(write ? POLLOUT : POLLIN), 0};
    return poll(&fd, 1, static_cast<int>(timeout.count())) > 0;
#endif
}

bool wait_ready(Handle s, bool write, Clock::time_point deadline, std::stop_token stop) {
    while (!stop.stop_requested()) {
        const auto now = Clock::now();
        if (now >= deadline) return false;
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        if (ready(s, write, std::min(remaining, 50ms))) return true;
    }
    return false;
}

struct RpcResult {
    bool ok = false;
    std::string error;
    std::string body;
};

std::string lower(std::string_view text) {
    std::string result(text);
    for (auto& c : result)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    return result;
}

RpcResult http_rpc(const Endpoint& endpoint, std::string_view method,
                   std::string_view params, std::stop_token stop) {
    RpcResult result;
    const auto deadline = Clock::now() + 2500ms;
#ifdef _WIN32
    Socket sock(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
#else
    Socket sock(::socket(AF_INET, SOCK_STREAM, 0));
#endif
    if (sock.get() == invalid_socket || !nonblocking(sock.get())) {
        result.error = "socket_error";
        return result;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(endpoint.port);
    if (inet_pton(AF_INET, endpoint.host.c_str(), &address.sin_addr) != 1) {
        result.error = "invalid_endpoint";
        return result;
    }
    const int connected = connect(sock.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address));
    if (connected != 0) {
#ifdef _WIN32
        const auto err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK && err != WSAEINPROGRESS) {
            result.error = "connect_failed";
            return result;
        }
#else
        if (errno != EINPROGRESS) {
            result.error = errno == ECONNREFUSED ? "connection_refused" : "connect_failed";
            return result;
        }
#endif
        if (!wait_ready(sock.get(), true, deadline, stop)) {
            result.error = stop.stop_requested() ? "stopped" : "connect_timeout";
            return result;
        }
        int error = 0;
        socklen_t length = sizeof(error);
        if (getsockopt(sock.get(), SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) != 0 || error != 0) {
            result.error = "connect_failed";
            return result;
        }
    }
    const auto body = "{\"jsonrpc\":\"2.0\",\"id\":\"tst-observatory\",\"method\":\"" +
        std::string(method) + "\",\"params\":" + std::string(params) + "}";
    if (body.size() > max_request) { result.error = "request_too_large"; return result; }
    const auto request = "POST /json_rpc HTTP/1.1\r\nHost: 127.0.0.1:" +
        std::to_string(endpoint.port) + "\r\nContent-Type: application/json\r\n"
        "Accept: application/json\r\nConnection: close\r\nContent-Length: " +
        std::to_string(body.size()) + "\r\n\r\n" + body;
    std::size_t offset = 0;
    while (offset < request.size()) {
        if (!wait_ready(sock.get(), true, deadline, stop)) {
            result.error = stop.stop_requested() ? "stopped" : "send_timeout";
            return result;
        }
#ifdef MSG_NOSIGNAL
        constexpr int flags = MSG_NOSIGNAL;
#else
        constexpr int flags = 0;
#endif
        const auto sent = send(sock.get(), request.data() + offset,
                               static_cast<int>(request.size() - offset), flags);
        if (sent <= 0) {
            result.error = "send_failed";
            return result;
        }
        offset += static_cast<std::size_t>(sent);
    }
    std::string response;
    response.reserve(4096);
    std::array<char, 4096> buffer{};
    while (response.size() < max_response) {
        if (!wait_ready(sock.get(), false, deadline, stop)) {
            if (!response.empty()) break;
            result.error = stop.stop_requested() ? "stopped" : "receive_timeout";
            return result;
        }
        const auto read = recv(sock.get(), buffer.data(), static_cast<int>(buffer.size()), 0);
        if (read <= 0) break;
        response.append(buffer.data(), static_cast<std::size_t>(read));
        const auto header_end = response.find("\r\n\r\n");
        if (header_end != std::string::npos) {
            const auto headers = response.substr(0, header_end);
            std::size_t content_length = 0;
            bool has_length = false;
            std::size_t start = headers.find("\r\n");
            while (start != std::string::npos) {
                start += 2;
                const auto next = headers.find("\r\n", start);
                const auto line = headers.substr(start, next == std::string::npos ? std::string::npos : next - start);
                const auto colon = line.find(':');
                if (colon != std::string::npos && lower(line.substr(0, colon)) == "content-length") {
                    try { content_length = std::stoul(line.substr(colon + 1)); has_length = true; }
                    catch (...) { has_length = false; }
                }
                start = next;
            }
            if (has_length && response.size() >= header_end + 4 + content_length) break;
        }
    }
    if (response.size() > max_response) { result.error = "response_too_large"; return result; }
    const auto header_end = response.find("\r\n\r\n");
    if (header_end == std::string::npos) { result.error = "invalid_response"; return result; }
    const auto status_end = response.find("\r\n");
    const auto status_line = response.substr(0, status_end);
    if (status_line.find(" 200 ") == std::string::npos &&
        !status_line.ends_with(" 200")) {
        result.error = "http_status";
        return result;
    }
    result.body = response.substr(header_end + 4);
    result.ok = true;
    return result;
}

std::optional<std::uint64_t> uint_field(yyjson_val* object, const char* key) {
    if (!yyjson_is_obj(object)) return {};
    auto* value = yyjson_obj_get(object, key);
    if (yyjson_is_uint(value)) return yyjson_get_uint(value);
    if (yyjson_is_sint(value) && yyjson_get_sint(value) >= 0)
        return static_cast<std::uint64_t>(yyjson_get_sint(value));
    return {};
}
std::optional<std::string> string_field(yyjson_val* object, const char* key) {
    if (!yyjson_is_obj(object)) return {};
    auto* value = yyjson_obj_get(object, key);
    if (!yyjson_is_str(value)) return {};
    return std::string(yyjson_get_str(value), yyjson_get_len(value));
}
bool bool_field(yyjson_val* object, const char* key, bool fallback = false) {
    if (!yyjson_is_obj(object)) return fallback;
    auto* value = yyjson_obj_get(object, key);
    return yyjson_is_bool(value) ? yyjson_get_bool(value) : fallback;
}

struct BlockHeader {
    std::uint64_t height = 0;
    std::string hash, timestamp, difficulty, difficulty_top64, pow_hash;
    bool orphan = false;
    std::uint64_t observed_at_ms = 0;
};

struct NodeState {
    bool available = false, reachable = false, fresh = false, stale = false;
    std::string state = "unknown", last_error;
    std::int64_t sampled_unix_ms = 0, attempt_unix_ms = 0, last_success_unix_ms = 0;
    unsigned consecutive_failures = 0, recoveries = 0;
    std::string nettype, version, top_block_hash;
    bool offline = false;
    std::optional<std::uint64_t> height, target_height, difficulty, difficulty_top64;
    std::optional<std::string> wide_difficulty;
    std::optional<std::uint64_t> tx_count, tx_pool_size, alt_blocks_count;
    std::optional<std::uint64_t> outgoing_peers, incoming_peers;
    std::uint64_t observed_total = 0, reorgs = 0;
    std::vector<BlockHeader> blocks;
};

std::string difficulty_text(const std::optional<std::uint64_t>& difficulty,
                            const std::optional<std::string>& wide) {
    if (wide && !wide->empty()) return *wide;
    if (difficulty) return std::to_string(*difficulty);
    return {};
}

struct Json {
    std::unique_ptr<yyjson_mut_doc, decltype(&yyjson_mut_doc_free)> doc{
        yyjson_mut_doc_new(nullptr), yyjson_mut_doc_free};
    yyjson_mut_val* root = yyjson_mut_obj(doc.get());
    Json() {
        if (!root) throw std::bad_alloc();
        yyjson_mut_doc_set_root(doc.get(), root);
    }
    yyjson_mut_val* object(yyjson_mut_val* parent, const char* key) const {
        auto* value = yyjson_mut_obj(doc.get());
        yyjson_mut_obj_add_val(doc.get(), parent, key, value);
        return value;
    }
    void number(yyjson_mut_val* parent, const char* key, std::optional<double> value) const {
        if (value && std::isfinite(*value)) yyjson_mut_obj_add_real(doc.get(), parent, key, *value);
        else yyjson_mut_obj_add_null(doc.get(), parent, key);
    }
    void count(yyjson_mut_val* parent, const char* key, const std::optional<std::uint64_t>& value) const {
        if (value) yyjson_mut_obj_add_uint(doc.get(), parent, key, *value);
        else yyjson_mut_obj_add_null(doc.get(), parent, key);
    }
    void string(yyjson_mut_val* parent, const char* key, const std::string& value) const {
        if (value.empty()) yyjson_mut_obj_add_null(doc.get(), parent, key);
        else yyjson_mut_obj_add_strcpy(doc.get(), parent, key, value.c_str());
    }
    void boolean(yyjson_mut_val* parent, const char* key, bool value) const {
        yyjson_mut_obj_add_bool(doc.get(), parent, key, value);
    }
    std::string finish() const {
        const std::unique_ptr<char, decltype(&std::free)> data(
            yyjson_mut_write(doc.get(), 0, nullptr), std::free);
        if (!data) throw std::bad_alloc();
        return data.get();
    }
};

std::string state_json(const NodeState& state, const Options& options) {
    Json out;
    out.count(out.root, "schema_version", 1);
    out.boolean(out.root, "enabled", true);
    out.string(out.root, "source", "swap_node_json_rpc");
    out.boolean(out.root, "read_only", true);
    out.boolean(out.root, "available", state.available);
    out.boolean(out.root, "reachable", state.reachable);
    out.boolean(out.root, "fresh", state.fresh);
    out.boolean(out.root, "stale", state.stale);
    out.string(out.root, "state", state.state.empty() ? "unknown" : state.state);
    out.count(out.root, "poll_interval_ms", options.poll_interval_ms);
    out.count(out.root, "confirmation_threshold", options.confirmation_threshold);
    if (state.sampled_unix_ms > 0) out.count(out.root, "sampled_unix_ms", static_cast<std::uint64_t>(state.sampled_unix_ms));
    else yyjson_mut_obj_add_null(out.doc.get(), out.root, "sampled_unix_ms");
    if (state.attempt_unix_ms > 0) out.count(out.root, "attempt_unix_ms", static_cast<std::uint64_t>(state.attempt_unix_ms));
    else yyjson_mut_obj_add_null(out.doc.get(), out.root, "attempt_unix_ms");
    if (state.last_success_unix_ms > 0) out.count(out.root, "last_success_unix_ms", static_cast<std::uint64_t>(state.last_success_unix_ms));
    else yyjson_mut_obj_add_null(out.doc.get(), out.root, "last_success_unix_ms");
    if (state.last_error.empty()) yyjson_mut_obj_add_null(out.doc.get(), out.root, "last_error");
    else out.string(out.root, "last_error", state.last_error);
    out.count(out.root, "consecutive_failures", state.consecutive_failures);
    out.count(out.root, "recoveries", state.recoveries);
    auto* network = out.object(out.root, "network");
    out.string(network, "nettype", state.nettype);
    out.string(network, "version", state.version);
    out.string(network, "top_block_hash", state.top_block_hash);
    out.boolean(network, "offline", state.offline);
    out.count(out.root, "height", state.height);
    out.count(out.root, "target_height", state.target_height);
    out.boolean(out.root, "synchronized", state.state == "synced");
    out.string(out.root, "difficulty", difficulty_text(state.difficulty, state.wide_difficulty));
    out.count(out.root, "difficulty_top64", state.difficulty_top64);
    out.count(out.root, "tx_count", state.tx_count);
    out.count(out.root, "tx_pool_size", state.tx_pool_size);
    out.count(out.root, "alt_blocks_count", state.alt_blocks_count);
    auto* peers = out.object(out.root, "peers");
    out.count(peers, "outgoing", state.outgoing_peers);
    out.count(peers, "incoming", state.incoming_peers);
    auto* blocks = out.object(out.root, "blocks");
    auto* candidates = out.object(blocks, "candidates");
    out.string(candidates, "status", "unavailable");
    yyjson_mut_obj_add_null(out.doc.get(), candidates, "count");
    out.string(candidates, "reason",
        "MicroPool and Swap node read-only interfaces do not report per-share block candidate status; ordinary accepted shares are never promoted to candidates");
    auto* accepted = out.object(blocks, "node_accepted");
    out.string(accepted, "status", "observed_chain_blocks");
    out.string(accepted, "source", "node_read_only");
    out.string(accepted, "attribution", "unavailable");
    out.count(accepted, "observed_total", state.observed_total);
    out.count(accepted, "reorgs", state.reorgs);
    auto* observed = yyjson_mut_obj_add_arr(out.doc.get(), blocks, "observed");
    for (const auto& block : state.blocks) {
        auto* item = yyjson_mut_obj(out.doc.get());
        yyjson_mut_arr_append(observed, item);
        out.count(item, "height", block.height);
        out.string(item, "hash", block.hash);
        out.string(item, "timestamp", block.timestamp);
        out.string(item, "difficulty", block.difficulty);
        out.string(item, "difficulty_top64", block.difficulty_top64);
        out.string(item, "pow_hash", block.pow_hash);
        out.boolean(item, "orphan_status", block.orphan);
        out.boolean(item, "accepted_by_node", !block.orphan);
        out.string(item, "source", "node_read_only");
        out.string(item, "attribution", "unavailable");
        std::uint64_t confirmations = 0;
        if (state.height && *state.height > block.height)
            confirmations = *state.height - block.height;
        out.count(item, "confirmations", confirmations);
        out.boolean(item, "confirmed", !block.orphan && confirmations >= options.confirmation_threshold);
    }
    auto* pool = out.object(out.root, "pool_integration");
    out.string(pool, "status", "unavailable");
    out.string(pool, "reason", "MicroPool exposes no read-only status, connected-worker or pool-wide performance API");
    auto* unavailable = yyjson_mut_obj_add_arr(out.doc.get(), out.root, "unavailable");
    for (const auto* value : {"pool_worker_statistics", "pool_wide_performance", "block_candidate_status", "miner_block_attribution"})
        yyjson_mut_arr_append(unavailable, yyjson_mut_strcpy(out.doc.get(), value));
    return out.finish();
}

Parsed parse_document(const std::string& body, std::string& error) {
    yyjson_read_err err{};
    Parsed doc(yyjson_read_opts(const_cast<char*>(body.data()), body.size(), 0, nullptr, &err), yyjson_doc_free);
    if (!doc) { error = "invalid_json"; return Parsed(nullptr, yyjson_doc_free); }
    auto* root = yyjson_doc_get_root(doc.get());
    if (!yyjson_is_obj(root)) { error = "invalid_json"; return Parsed(nullptr, yyjson_doc_free); }
    auto* rpc_error = yyjson_obj_get(root, "error");
    if (rpc_error && !yyjson_is_null(rpc_error)) { error = "rpc_error"; return Parsed(nullptr, yyjson_doc_free); }
    if (!yyjson_is_obj(yyjson_obj_get(root, "result"))) { error = "rpc_error"; return Parsed(nullptr, yyjson_doc_free); }
    return doc;
}

bool rpc_call(const Endpoint& endpoint, std::string_view method, std::string_view params,
              Parsed& doc, std::string& error, std::stop_token stop) {
    const auto response = http_rpc(endpoint, method, params, stop);
    if (!response.ok) { error = response.error; return false; }
    doc = parse_document(response.body, error);
    return bool(doc);
}

std::optional<BlockHeader> parse_header(yyjson_val* header, std::uint64_t observed_at) {
    if (!yyjson_is_obj(header)) return {};
    BlockHeader block;
    block.height = uint_field(header, "height").value_or(0);
    block.hash = string_field(header, "hash").value_or("");
    block.timestamp = string_field(header, "timestamp").value_or("");
    if (block.timestamp.empty())
        block.timestamp = uint_field(header, "timestamp") ? std::to_string(*uint_field(header, "timestamp")) : "";
    block.orphan = bool_field(header, "orphan_status", false);
    block.pow_hash = string_field(header, "pow_hash").value_or("");
    const auto wide = string_field(header, "wide_difficulty");
    const auto difficulty = uint_field(header, "difficulty");
    block.difficulty = difficulty_text(difficulty, wide);
    block.difficulty_top64 = uint_field(header, "difficulty_top64") ?
        std::to_string(*uint_field(header, "difficulty_top64")) : "";
    block.observed_at_ms = observed_at;
    if (block.hash.empty()) return {};
    return block;
}
}

bool validate_endpoint(std::string_view endpoint, bool allow_lan, std::string& reason) {
    Endpoint parsed;
    return parse_endpoint(endpoint, allow_lan, parsed, reason);
}

std::string disabled_json(std::string_view reason) {
    NodeState state;
    state.state = "disabled";
    state.last_error = std::string(reason);
    Options options;
    auto text = state_json(state, options);
    // Replace enabled=true from state_json with false for the disabled document.
    const auto key = text.find("\"enabled\":true");
    if (key != std::string::npos) text.replace(key, std::strlen("\"enabled\":true"), "\"enabled\":false");
    return text;
}

struct Monitor::Impl {
    Options options;
    Consumer consumer;
    Endpoint endpoint;
    NodeState state;
    Network network;
    std::jthread thread;

    Impl(Options opt, Consumer consume) : options(std::move(opt)), consumer(std::move(consume)) {
        std::string reason;
        if (!options.enabled || !parse_endpoint(options.endpoint, options.allow_lan, endpoint, reason)) {
            throw std::invalid_argument(reason.empty() ? "node monitor disabled" : reason);
        }
        thread = std::jthread([this](std::stop_token stop) { run(stop); });
    }

    void publish() {
        if (consumer) consumer(state_json(state, options));
    }

    void fail(std::string error, std::int64_t now_ms) {
        if (state.consecutive_failures) ++state.consecutive_failures;
        else state.consecutive_failures = 1;
        state.attempt_unix_ms = now_ms;
        state.available = false;
        state.reachable = false;
        state.fresh = false;
        state.stale = true;
        state.state = "unreachable";
        state.last_error = std::move(error);
    }

    void update_blocks(std::uint64_t height, std::optional<std::uint64_t> previous_height,
                       std::int64_t now_ms, std::stop_token stop, std::string& block_error) {
        // Top block height is blockchain height - 1. Query only the latest
        // bounded window; never backfill unbounded history.
        Parsed last_doc(nullptr, yyjson_doc_free);
        if (!rpc_call(endpoint, "get_last_block_header", "{\"fill_pow_hash\":false}",
                      last_doc, block_error, stop)) return;
        auto* last_root = yyjson_doc_get_root(last_doc.get());
        auto* last_result = yyjson_obj_get(last_root, "result");
        auto header = parse_header(yyjson_obj_get(last_result, "block_header"),
                                   static_cast<std::uint64_t>(now_ms));
        if (!header) { block_error = "invalid_header"; return; }
        if (previous_height && height < *previous_height) {
            ++state.reorgs;
            state.blocks.erase(std::remove_if(state.blocks.begin(), state.blocks.end(),
                [&](const BlockHeader& block) { return block.height >= height; }), state.blocks.end());
        }
        auto existing = std::find_if(state.blocks.begin(), state.blocks.end(),
            [&](const BlockHeader& block) { return block.height == header->height; });
        if (existing != state.blocks.end()) {
            if (existing->hash != header->hash) {
                ++state.reorgs;
                state.blocks.erase(std::remove_if(state.blocks.begin(), state.blocks.end(),
                    [&](const BlockHeader& block) { return block.height >= header->height; }), state.blocks.end());
            } else {
                existing->observed_at_ms = header->observed_at_ms;
                existing->difficulty = header->difficulty;
                existing->pow_hash = header->pow_hash;
                return;
            }
        }
        state.blocks.push_back(*header);
        ++state.observed_total;
        std::stable_sort(state.blocks.begin(), state.blocks.end(),
            [](const BlockHeader& a, const BlockHeader& b) { return a.height < b.height; });
        if (state.blocks.size() > 32)
            state.blocks.erase(state.blocks.begin(), state.blocks.begin() + (state.blocks.size() - 32));
    }

    void poll(std::stop_token stop) {
        const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        Parsed info_doc(nullptr, yyjson_doc_free);
        std::string error;
        if (!rpc_call(endpoint, "get_info", "{}", info_doc, error, stop)) {
            if (error == "stopped") return;
            fail(std::move(error), now_ms);
            publish();
            return;
        }
        auto* root = yyjson_doc_get_root(info_doc.get());
        auto* result = yyjson_obj_get(root, "result");
        if (auto status = string_field(result, "status"); status && !status->empty() && *status != "OK") {
            fail("rpc_status", now_ms);
            publish();
            return;
        }
        const auto previous_failures = state.consecutive_failures;
        state.available = true;
        state.reachable = true;
        state.fresh = true;
        state.stale = false;
        state.last_error.clear();
        state.consecutive_failures = 0;
        state.last_success_unix_ms = now_ms;
        state.sampled_unix_ms = now_ms;
        state.attempt_unix_ms = now_ms;
        if (previous_failures > 0) ++state.recoveries;
        const auto previous_height = state.height;
        state.height = uint_field(result, "height");
        state.target_height = uint_field(result, "target_height");
        state.difficulty = uint_field(result, "difficulty");
        state.difficulty_top64 = uint_field(result, "difficulty_top64");
        state.wide_difficulty = string_field(result, "wide_difficulty");
        state.tx_count = uint_field(result, "tx_count");
        state.tx_pool_size = uint_field(result, "tx_pool_size");
        state.alt_blocks_count = uint_field(result, "alt_blocks_count");
        state.outgoing_peers = uint_field(result, "outgoing_connections_count");
        state.incoming_peers = uint_field(result, "incoming_connections_count");
        state.nettype = string_field(result, "nettype").value_or("");
        state.version = string_field(result, "version").value_or("");
        state.top_block_hash = string_field(result, "top_block_hash").value_or("");
        state.offline = bool_field(result, "offline", false);
        const bool synced = !state.offline && state.height && *state.height > 0 &&
            (!state.target_height || *state.target_height == 0 || *state.height >= *state.target_height);
        state.state = state.offline ? "offline" : synced ? "synced" : "syncing";
        if (state.height && *state.height > 0) {
            std::string block_error;
            update_blocks(*state.height, previous_height, now_ms, stop, block_error);
            if (!block_error.empty()) state.last_error = "blocks_" + block_error;
        }
        publish();
    }

    void run(std::stop_token stop) {
        while (!stop.stop_requested()) {
            try { poll(stop); }
            catch (const std::exception&) {
                const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count();
                fail("internal_error", now_ms);
                publish();
            }
            const auto interval = std::chrono::milliseconds(options.poll_interval_ms ? options.poll_interval_ms : 10000);
            const auto until = Clock::now() + interval;
            while (!stop.stop_requested() && Clock::now() < until) {
                const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(until - Clock::now());
                std::this_thread::sleep_for(std::min(remaining, 50ms));
            }
        }
    }
};

Monitor::Monitor(Options options, Consumer consumer)
    : impl_(std::make_unique<Impl>(std::move(options), std::move(consumer))) {}
Monitor::~Monitor() = default;
} // namespace tst::node
