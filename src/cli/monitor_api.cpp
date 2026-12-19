// SPDX-License-Identifier: GPL-3.0-or-later
#include "monitor_api.hpp"
#include "coordinator.hpp"
#include "dashboard_assets.hpp"
#include "observatory.hpp"
#include "yyjson.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <stdexcept>
#include <thread>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <poll.h>
#include <unistd.h>
#endif

namespace tst::observatory {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
#ifdef _WIN32
using Handle = SOCKET;
constexpr Handle invalid = INVALID_SOCKET;
Handle listener_socket() { return WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_NO_HANDLE_INHERIT); }
void close_socket(Handle s) { closesocket(s); }
bool nonblocking(Handle s) {
    u_long mode = 1;
    return SetHandleInformation(reinterpret_cast<HANDLE>(s), HANDLE_FLAG_INHERIT, 0) &&
        ioctlsocket(s, FIONBIO, &mode) == 0;
}
bool ready(Handle s, bool write) {
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(s, &fds);
    timeval timeout{0, 50000};
    return select(0, write ? nullptr : &fds, write ? &fds : nullptr, nullptr, &timeout) > 0;
}
#else
using Handle = int;
constexpr Handle invalid = -1;
Handle listener_socket() { return socket(AF_INET, SOCK_STREAM, IPPROTO_TCP); }
void close_socket(Handle s) { close(s); }
bool nonblocking(Handle s) {
    const auto flags = fcntl(s, F_GETFL);
    const auto desc_flags = fcntl(s, F_GETFD);
    return flags >= 0 && desc_flags >= 0 && fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0 &&
        fcntl(s, F_SETFD, desc_flags | FD_CLOEXEC) == 0;
}
bool ready(Handle s, bool write) {
    pollfd fd{s, static_cast<short>(write ? POLLOUT : POLLIN), 0};
    return poll(&fd, 1, 50) > 0;
}
#endif
class Socket {
public:
    explicit Socket(Handle handle) : handle_(handle) {}
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    ~Socket() { if (handle_ != invalid) close_socket(handle_); }
    Handle get() const { return handle_; }
private:
    Handle handle_;
};

struct Network {
#ifdef _WIN32
    Network() {
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) throw std::runtime_error("cannot initialize monitoring sockets");
    }
    ~Network() { WSACleanup(); }
#endif
};

std::string lower(std::string_view text) {
    std::string result(text);
    for (auto& c : result)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    return result;
}

struct Response {
    std::string_view status;
    std::string body;
    std::string_view content_type = "application/json";
    std::string_view extra_headers;
    bool head = false;
};

std::string default_history_json(const ApiOptions& options) {
    std::unique_ptr<yyjson_mut_doc, decltype(&yyjson_mut_doc_free)> doc(
        yyjson_mut_doc_new(nullptr), yyjson_mut_doc_free);
    if (!doc) throw std::bad_alloc();
    auto* root = yyjson_mut_obj(doc.get());
    yyjson_mut_doc_set_root(doc.get(), root);
    yyjson_mut_obj_add_uint(doc.get(), root, "schema_version", 1);
    yyjson_mut_obj_add_bool(doc.get(), root, "enabled", false);
    yyjson_mut_obj_add_bool(doc.get(), root, "available", false);
    yyjson_mut_obj_add_strcpy(doc.get(), root, "reason", "historical telemetry disabled");
    yyjson_mut_obj_add_uint(doc.get(), root, "sample_interval_ms", 0);
    yyjson_mut_obj_add_uint(doc.get(), root, "retention_ms", 0);
    yyjson_mut_obj_add_uint(doc.get(), root, "max_samples", 0);
    auto* electricity = yyjson_mut_obj(doc.get());
    yyjson_mut_obj_add_val(doc.get(), root, "electricity", electricity);
    yyjson_mut_obj_add_bool(doc.get(), electricity, "rate_configured", options.electricity_rate_per_kwh.has_value());
    if (options.electricity_rate_per_kwh && std::isfinite(*options.electricity_rate_per_kwh))
        yyjson_mut_obj_add_real(doc.get(), electricity, "rate_per_kwh", *options.electricity_rate_per_kwh);
    else yyjson_mut_obj_add_null(doc.get(), electricity, "rate_per_kwh");
    yyjson_mut_obj_add_strcpy(doc.get(), electricity, "currency", options.currency.c_str());
    yyjson_mut_obj_add_null(doc.get(), electricity, "energy_joules");
    yyjson_mut_obj_add_null(doc.get(), electricity, "energy_kwh");
    yyjson_mut_obj_add_null(doc.get(), electricity, "board_energy_joules");
    yyjson_mut_obj_add_null(doc.get(), electricity, "board_energy_kwh");
    yyjson_mut_obj_add_null(doc.get(), electricity, "estimated_cost");
    yyjson_mut_obj_add_bool(doc.get(), electricity, "energy_complete", false);
    yyjson_mut_obj_add_strcpy(doc.get(), electricity, "energy_coverage", "unavailable");
    yyjson_mut_obj_add_strcpy(doc.get(), electricity, "energy_source", "unavailable");
    yyjson_mut_obj_add_strcpy(doc.get(), electricity, "cost_coverage", "unavailable");
    yyjson_mut_obj_add_bool(doc.get(), electricity, "cost_is_estimate", true);
    yyjson_mut_obj_add_uint(doc.get(), electricity, "covered_samples", 0);
    yyjson_mut_obj_add_uint(doc.get(), electricity, "total_samples", 0);
    yyjson_mut_obj_add_null(doc.get(), electricity, "system_energy_joules");
    auto* coverage = yyjson_mut_obj(doc.get());
    yyjson_mut_obj_add_val(doc.get(), root, "coverage", coverage);
    yyjson_mut_obj_add_uint(doc.get(), coverage, "samples", 0);
    auto* samples = yyjson_mut_arr(doc.get());
    yyjson_mut_obj_add_val(doc.get(), root, "samples", samples);
    const std::unique_ptr<char, decltype(&std::free)> data(yyjson_mut_write(doc.get(), 0, nullptr), std::free);
    if (!data) throw std::bad_alloc();
    return data.get();
}

std::string default_statistics_json() {
    return R"({"schema_version":1,"enabled":false,"available":false,"reason":"persistent statistics disabled","lifetime":{"sessions":0,"graphs_completed":0,"solver_completed":0,"accepted":0,"rejected":0,"stale":0,"lost":0,"submissions":0,"mining_uptime_ms":0,"energy_joules":null,"energy_complete":false,"energy_covered_joules":null,"energy_measured_joules":null,"energy_estimated_joules":null,"energy_source":"unavailable","energy_coverage":"unavailable","energy_missing_sessions":0},"open_session":null,"worker_attempt":null,"sessions":[]})";
}

std::string safe_call(const std::function<std::string()>& callback, std::string fallback) {
    if (!callback) return fallback;
    try {
        auto value = callback();
        return value.empty() ? fallback : value;
    } catch (const std::exception&) { return fallback; }
}

std::string default_export_json(const Store& store, const std::filesystem::path& worker_file,
                                const ApiOptions& options) {
    std::unique_ptr<yyjson_mut_doc, decltype(&yyjson_mut_doc_free)> doc(
        yyjson_mut_doc_new(nullptr), yyjson_mut_doc_free);
    if (!doc) throw std::bad_alloc();
    auto* root = yyjson_mut_obj(doc.get());
    yyjson_mut_doc_set_root(doc.get(), root);
    yyjson_mut_obj_add_uint(doc.get(), root, "schema_version", 1);
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    yyjson_mut_obj_add_sint(doc.get(), root, "exported_unix_ms", now);
    yyjson_mut_obj_add_bool(doc.get(), root, "read_only", true);
    auto add_parsed = [&](const char* key, const std::string& text) {
        yyjson_read_err err{};
        std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> parsed(
            yyjson_read(text.data(), text.size(), 0), yyjson_doc_free);
        if (parsed) yyjson_mut_obj_add_val(doc.get(), root, key,
            yyjson_val_mut_copy(doc.get(), yyjson_doc_get_root(parsed.get())));
        else yyjson_mut_obj_add_null(doc.get(), root, key);
    };
    add_parsed("telemetry", store.response(worker_file));
    add_parsed("history", safe_call(options.history_json, default_history_json(options)));
    add_parsed("statistics", safe_call(options.statistics_json, default_statistics_json()));
    const std::unique_ptr<char, decltype(&std::free)> data(yyjson_mut_write(doc.get(), 0, nullptr), std::free);
    if (!data) throw std::bad_alloc();
    return data.get();
}

Response route(std::string_view request, unsigned port, const Store& store,
               const std::filesystem::path& worker_file, const ApiOptions& options) {
    const auto error = [](std::string_view status, std::string_view reason) {
        return Response{status, "{\"error\":\"" + std::string(reason) + "\"}"};
    };
    const auto end = request.find("\r\n");
    if (end == request.npos) return error("400 Bad Request", "bad_request");
    auto first = request.substr(0, end);
    const auto method_end = first.find(' ');
    if (method_end == first.npos || method_end > 16) return error("400 Bad Request", "bad_request");
    const auto method = first.substr(0, method_end);
    first.remove_prefix(method_end + 1);
    const auto path_end = first.find(' ');
    if (path_end == first.npos || first.substr(path_end + 1) != "HTTP/1.1" || path_end > 256)
        return error("400 Bad Request", "http_1_1_required");
    const auto path = first.substr(0, path_end);
    request.remove_prefix(end + 2);

    const auto port_text = ":" + std::to_string(port);
    bool host = false;
    unsigned header_count = 0;
    for (;;) {
        const auto line_end = request.find("\r\n");
        if (line_end == request.npos) return error("400 Bad Request", "bad_request");
        if (!line_end) break;
        if (++header_count > 64) return error("400 Bad Request", "too_many_headers");
        const auto line = request.substr(0, line_end);
        const auto colon = line.find(':');
        if (colon == line.npos || colon == 0) return error("400 Bad Request", "bad_header");
        const auto key = lower(line.substr(0, colon));
        auto value = line.substr(colon + 1);
        while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
        while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) value.remove_suffix(1);
        if (key == "host") {
            const auto name = lower(value);
            if (host || (name != "127.0.0.1" + port_text && name != "localhost" + port_text))
                return error("403 Forbidden", "loopback_host_required");
            host = true;
        }
        if (key == "origin") return error("403 Forbidden", "browser_origin_not_allowed");
        if (key == "transfer-encoding" || (key == "content-length" && value != "0"))
            return error("400 Bad Request", "request_body_not_allowed");
        request.remove_prefix(line_end + 2);
    }
    if (!host) return error("400 Bad Request", "host_required");
    if (method != "GET" && method != "HEAD") return error("405 Method Not Allowed", "read_only");
    const bool head = method == "HEAD";
    if (path == "/" || path == "/index.html")
        return {"200 OK", std::string(dashboard::html()), "text/html; charset=utf-8",
                "Content-Security-Policy: default-src 'none'; style-src 'self'; script-src 'self'; img-src 'self' data:; connect-src 'self'; base-uri 'none'; form-action 'none'; frame-ancestors 'none'\r\n", head};
    if (path == "/app.css")
        return {"200 OK", std::string(dashboard::css()), "text/css; charset=utf-8", {}, head};
    if (path == "/app.js")
        return {"200 OK", std::string(dashboard::javascript()), "text/javascript; charset=utf-8", {}, head};
    if (path == "/favicon.svg")
        return {"200 OK", std::string(dashboard::favicon_svg()), "image/svg+xml", {}, head};
    if (path == "/v1/telemetry")
        return {"200 OK", store.response(worker_file), "application/json", {}, head};
    if (path == "/v1/history")
        return {"200 OK", safe_call(options.history_json, default_history_json(options)), "application/json", {}, head};
    if (path == "/v1/statistics")
        return {"200 OK", safe_call(options.statistics_json, default_statistics_json()), "application/json", {}, head};
    if (path == "/v1/coordinator") {
        const auto body = safe_call(options.coordinator_json,
            coordinator::json(store.response(worker_file), coordinator::Info{}));
        return {"200 OK", body, "application/json", {}, head};
    }
    if (path == "/v1/export.csv") {
        const auto fallback = "t_unix_ms,session_id,sample_count,downsampled,uptime_ms,useful_gps,solver_gps,rolling_seconds,accepted,rejected,stale,lost,submissions,power_watts,core_temperature_c,hotspot_temperature_c,memory_temperature_c,efficiency_g_per_joule,share_latency_ms,energy_joules,energy_delta_joules,energy_complete,pool_state,worker_active,worker_fresh,device_count\n";
        return {"200 OK", safe_call(options.history_csv, fallback), "text/csv; charset=utf-8",
                "Content-Disposition: attachment; filename=\"tst-observatory-history.csv\"\r\n", head};
    }
    if (path == "/v1/export.json") {
        const auto body = safe_call(options.export_json,
            default_export_json(store, worker_file, options));
        return {"200 OK", body, "application/json",
                "Content-Disposition: attachment; filename=\"tst-observatory-export.json\"\r\n", head};
    }
    return error("404 Not Found", "unknown_resource");
}

void serve_client(Handle handle, unsigned port, const Store& store,
                  const std::filesystem::path& worker_file, const ApiOptions& options,
                  std::stop_token stop) {
    const auto deadline = Clock::now() + 750ms;
    std::array<char, 4096> request{};
    std::size_t length = 0;
    while (!stop.stop_requested() && Clock::now() < deadline && length < request.size()) {
        if (!ready(handle, false)) continue;
        const auto read = recv(handle, request.data() + length, static_cast<int>(request.size() - length), 0);
        if (read <= 0) return;
        length += static_cast<std::size_t>(read);
        const std::string_view frame(request.data(), length);
        if (frame.find("\r\n\r\n") == frame.npos) continue;
        const auto response = route(frame, port, store, worker_file, options);
        std::string wire = "HTTP/1.1 " + std::string(response.status) +
            "\r\nContent-Type: " + std::string(response.content_type) +
            "\r\nCache-Control: no-store\r\nConnection: close"
            "\r\nX-Content-Type-Options: nosniff\r\nReferrer-Policy: no-referrer"
            "\r\nX-Frame-Options: DENY\r\nCross-Origin-Resource-Policy: same-origin"
            "\r\nX-Min-Poll-Interval-Ms: 1000\r\n";
        if (!response.extra_headers.empty()) wire += std::string(response.extra_headers);
        wire += "Content-Length: " + std::to_string(response.body.size()) + "\r\n";
        if (response.status.starts_with("405")) wire += "Allow: GET, HEAD\r\n";
        wire += "\r\n";
        if (!response.head && !frame.starts_with("HEAD ")) wire += response.body;
        std::size_t offset = 0;
        while (!stop.stop_requested() && Clock::now() < deadline && offset < wire.size()) {
            if (!ready(handle, true)) continue;
#ifdef MSG_NOSIGNAL
            constexpr int flags = MSG_NOSIGNAL;
#else
            constexpr int flags = 0;
#endif
            const auto sent = send(handle, wire.data() + offset, static_cast<int>(wire.size() - offset), flags);
            if (sent <= 0) return;
            offset += static_cast<std::size_t>(sent);
        }
#ifdef _WIN32
        // A Windows close with unread request bytes resets the connection and
        // can discard the response. Half-close and drain any remaining input.
        shutdown(handle, SD_SEND);
        char drain[1024];
        const auto drain_until = Clock::now() + 200ms;
        while (Clock::now() < drain_until) {
            if (!ready(handle, false)) continue;
            const auto got = recv(handle, drain, static_cast<int>(sizeof(drain)), 0);
            if (got <= 0) break;
        }
#endif
        return;
    }
}
}

struct MonitorApi::Impl {
    [[maybe_unused]] Network network;
    Socket listener{listener_socket()};
    ApiOptions options;
    std::jthread acceptor;

    Impl(unsigned port, const Store& store, std::filesystem::path worker_file, ApiOptions opts)
        : options(std::move(opts)) {
        if (port < 1024 || port > 65535) throw std::invalid_argument("invalid monitoring port");
        const auto fd = listener.get();
        if (fd == invalid || !nonblocking(fd)) throw std::runtime_error("cannot open monitoring socket");
        const int yes = 1;
#ifdef _WIN32
        if (setsockopt(fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&yes), sizeof(yes)) != 0)
            throw std::runtime_error("cannot reserve monitoring socket");
#else
        if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes)) != 0)
            throw std::runtime_error("cannot configure monitoring socket");
#endif
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons(static_cast<std::uint16_t>(port));
        if (bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 || listen(fd, 8) != 0)
            throw std::runtime_error("cannot bind monitoring API to 127.0.0.1:" + std::to_string(port));
        acceptor = std::jthread([fd, port, &store, worker_file = std::move(worker_file), options = this->options](std::stop_token stop) {
            while (!stop.stop_requested()) {
                if (!ready(fd, false)) continue;
                Socket client(accept(fd, nullptr, nullptr));
                if (client.get() == invalid || !nonblocking(client.get())) continue;
                try { serve_client(client.get(), port, store, worker_file, options, stop); }
                catch (const std::exception&) {}
            }
        });
    }
};
MonitorApi::MonitorApi(unsigned port, const Store& store, std::filesystem::path worker,
                       ApiOptions options)
    : impl_(std::make_unique<Impl>(port, store, std::move(worker), std::move(options))) {}
MonitorApi::~MonitorApi() = default;
} // namespace tst::observatory
