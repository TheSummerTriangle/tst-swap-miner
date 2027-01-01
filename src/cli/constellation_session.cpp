// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "constellation_session.hpp"

#include "console_panels.hpp"
#include "coordinator.hpp"
#include "hardware.hpp"
#include "keyboard.hpp"
#include "monitor_api.hpp"
#include "observatory.hpp"
#include "tst/constellation_c2.hpp"
#include "tst/device_selection.hpp"
#include "tst/coin_registry.hpp"
#include "tst/supervisor.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <syncstream>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace tst::constellation::session {
namespace {
using Clock = std::chrono::steady_clock;

std::uint64_t now_ms() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        Clock::now().time_since_epoch()).count());
}

std::string json_escape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (const char c : text) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) < 32) out += '?';
            else out += c;
        }
    }
    return out;
}

std::string state_name(DeviceState state) {
    switch (state) {
    case DeviceState::admitted: return "idle";
    case DeviceState::ready: return "idle";
    case DeviceState::mining: return "active";
    case DeviceState::paused: return "paused";
    case DeviceState::restarting: return "recovering";
    case DeviceState::quarantined: return "quarantined";
    case DeviceState::removed: return "removed";
    case DeviceState::orphaned: return "orphaned";
    }
    return "unknown";
}

std::string barrier_action(tst::supervisor::Action action) {
    switch (action) {
    case tst::supervisor::Action::run: return "run";
    case tst::supervisor::Action::pause: return "pause";
    case tst::supervisor::Action::stop: return "stop";
    }
    return "unknown";
}

void ensure_directory(const std::filesystem::path& path) {
    if (path.empty()) throw std::invalid_argument("state directory is unavailable");
    std::error_code ec;
    std::filesystem::create_directories(path, ec);
    if (ec) throw std::runtime_error("cannot create state directory: " + ec.message());
#ifndef _WIN32
    std::filesystem::permissions(path, std::filesystem::perms::owner_all,
        std::filesystem::perm_options::replace, ec);
    if (ec) throw std::runtime_error("cannot restrict state directory: " + ec.message());
#endif
}

struct PoolSocket {
#if defined(_WIN32)
    using Handle = SOCKET;
    static constexpr Handle invalid = INVALID_SOCKET;
    static int last_error() { return WSAGetLastError(); }
    static bool would_block(int error) { return error == WSAEWOULDBLOCK || error == WSAEINPROGRESS; }
    static void close_handle(Handle handle) { closesocket(handle); }
#else
    using Handle = int;
    static constexpr Handle invalid = -1;
    static int last_error() { return errno; }
    static bool would_block(int error) {
        return error == EAGAIN || error == EWOULDBLOCK || error == EINPROGRESS || error == EINTR;
    }
    static void close_handle(Handle handle) { ::close(handle); }
#endif
    Handle handle = invalid;
    std::string buffer;
    PoolSocket() = default;
    PoolSocket(const PoolSocket&) = delete;
    PoolSocket& operator=(const PoolSocket&) = delete;
    ~PoolSocket() { if (handle != invalid) close_handle(handle); }

    bool ready(bool write, unsigned timeout_ms) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(handle, &fds);
        timeval timeout{static_cast<long>(timeout_ms / 1000),
                        static_cast<long>(timeout_ms % 1000) * 1000};
        const auto result = select(static_cast<int>(handle + 1), write ? nullptr : &fds,
            write ? &fds : nullptr, nullptr, &timeout);
        if (result < 0 && !would_block(last_error())) throw std::runtime_error("socket select failed");
        return result > 0;
    }
    void wait(bool write, std::uint64_t deadline, std::stop_token stop) {
        for (auto current = now_ms(); current < deadline; current = now_ms()) {
            if (stop.stop_requested()) throw std::runtime_error("cancelled");
            if (ready(write, static_cast<unsigned>(
                    std::min<std::uint64_t>(20, deadline - current)))) return;
        }
        throw std::runtime_error("socket timeout");
    }
    void connect(const std::string& host, std::uint16_t port, unsigned timeout_ms,
                 std::stop_token stop) {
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
            if (getaddrinfo(host.c_str(), nullptr, &hints, &resolved) != 0)
                throw std::runtime_error("pool DNS resolution failed");
            address.sin_addr = reinterpret_cast<const sockaddr_in*>(resolved->ai_addr)->sin_addr;
            freeaddrinfo(resolved);
        }
        if (stop.stop_requested()) throw std::runtime_error("cancelled");
        handle = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (handle == invalid) throw std::runtime_error("cannot create pool socket");
#if defined(_WIN32)
        u_long mode = 1;
        if (ioctlsocket(handle, FIONBIO, &mode) != 0) throw std::runtime_error("cannot set nonblocking socket");
#else
        if (handle >= FD_SETSIZE) throw std::runtime_error("pool socket descriptor out of range");
        const auto flags = fcntl(handle, F_GETFL, 0);
        if (flags < 0 || fcntl(handle, F_SETFL, flags | O_NONBLOCK) < 0)
            throw std::runtime_error("cannot set nonblocking socket");
#endif
        if (::connect(handle, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
            if (!would_block(last_error())) throw std::runtime_error("pool connection failed");
            wait(true, now_ms() + timeout_ms, stop);
            int status = 0;
#if defined(_WIN32)
            int length = sizeof(status);
#else
            socklen_t length = sizeof(status);
#endif
            if (getsockopt(handle, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&status), &length) ||
                status) throw std::runtime_error("pool connection failed");
        }
    }
    void send(std::string_view frame, unsigned timeout_ms, std::stop_token stop) {
        const auto deadline = now_ms() + timeout_ms;
        std::size_t offset = 0;
        while (offset < frame.size()) {
            wait(true, deadline, stop);
#if defined(MSG_NOSIGNAL)
            constexpr int flags = MSG_NOSIGNAL;
#else
            constexpr int flags = 0;
#endif
            const auto n = ::send(handle, frame.data() + offset,
                static_cast<int>(frame.size() - offset), flags);
            if (n > 0) offset += static_cast<std::size_t>(n);
            else if (n == 0 || !would_block(last_error()))
                throw std::runtime_error("pool send failed");
        }
    }
    bool has_input() { return !buffer.empty() || ready(false, 0); }
    bool writable() { return ready(true, 0); }
    void wait_for_input(unsigned wait_ms) {
        if (buffer.find('\n') == buffer.npos) (void)ready(false, wait_ms);
    }
    std::optional<std::string> receive(std::stop_token stop) {
        if (stop.stop_requested()) throw std::runtime_error("cancelled");
        auto newline = buffer.find('\n');
        if (newline == buffer.npos) {
            if (buffer.size() > stratum::max_frame_bytes) throw std::runtime_error("pool frame too large");
            if (!ready(false, 0)) return {};
            char data[4096];
            const auto n = ::recv(handle, data, sizeof(data), 0);
            if (n > 0) buffer.append(data, static_cast<std::size_t>(n));
            else if (n == 0 || !would_block(last_error()))
                throw std::runtime_error("pool connection closed");
            newline = buffer.find('\n');
        }
        if (newline == buffer.npos) {
            if (buffer.size() > stratum::max_frame_bytes) throw std::runtime_error("pool frame too large");
            return {};
        }
        if (newline > stratum::max_frame_bytes) throw std::runtime_error("pool frame too large");
        auto line = buffer.substr(0, newline);
        buffer.erase(0, newline + 1);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        return line;
    }
};

struct GuardianState {
    std::string device_id;
    std::unique_ptr<console::BoardMonitor> monitor;
    std::unique_ptr<guardian::ThermalGate> gate;
    tst::supervisor::Action action = tst::supervisor::Action::run;
    std::string reason;
    std::string state = "armed";
    std::string last_vram_key;
    bool initialised = false;
    std::uint64_t last_graphs = 0;
    Clock::time_point last_floor_check{};
    unsigned floor_failures = 0;
};

void append_journal(const std::filesystem::path& path, std::string_view event) {
    if (path.empty()) return;
    try {
        std::ofstream file(path, std::ios::app);
        file << event << '\n';
    } catch (...) {}
}

std::vector<deviceselect::ResolvedDevice> resolved_devices_from_environment() {
    const char* raw = std::getenv("TST_CONSTELLATION_DEVICES");
    if (!raw || !*raw) return {};
    std::vector<deviceselect::ResolvedDevice> result;
    std::string_view text(raw);
    while (!text.empty()) {
        const auto comma = text.find(',');
        const auto token = text.substr(0, comma == std::string_view::npos ? text.size() : comma);
        if (token.empty()) throw std::invalid_argument("resolved constellation device list is malformed");
        const auto colon = token.rfind(':');
        if (colon == std::string_view::npos || colon == 0 || colon + 1 >= token.size())
            throw std::invalid_argument("resolved constellation device entry is malformed");
        deviceselect::ResolvedDevice entry;
        entry.uuid = std::string(token.substr(0, colon));
        const auto layout_text = token.substr(colon + 1);
        entry.layout = tst::memory::parse_layout(layout_text);
        if (entry.layout == tst::memory::LayoutPreference::auto_select)
            throw std::invalid_argument("resolved constellation device layout must be 8g or 12g");
        result.push_back(std::move(entry));
        if (comma == std::string_view::npos) break;
        text.remove_prefix(comma + 1);
    }
    if (result.size() > 32)
        throw std::invalid_argument("resolved constellation device list exceeds 32 entries");
    return result;
}

#if defined(_WIN32)
struct WinsockSession {
    WinsockSession() {
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0)
            throw std::runtime_error("cannot initialize pool sockets");
    }
    ~WinsockSession() { WSACleanup(); }
};
#endif

} // namespace

Result run(Options options, std::stop_token external_stop) {
#if defined(_WIN32)
    WinsockSession winsock_session;
#endif
    using namespace tst::constellation;
    using namespace tst::constellation::c2;
    Result result;
    const auto start = Clock::now();

    const auto probe = tst::hardware::probe();
    deviceselect::Plan plan;
    std::string error;
    const auto resolved_devices = resolved_devices_from_environment();
    if (!deviceselect::plan_selection(probe, options.settings, options.mem_mode, plan, error,
                                      resolved_devices))
        throw std::invalid_argument(error);

    const auto& memory_plan = tst::default_coin.algo.memory;
    std::optional<tst::memory::Mib> cap;
    try { cap = tst::hardware::vram_cap_mib(); } catch (const std::invalid_argument&) {}
    std::vector<DeviceRecord> records;
    for (const auto& selected : plan.devices) {
        const auto& gpu = *selected.gpu;
        const auto budget = tst::hardware::budget_for(gpu, memory_plan, cap);
        DeviceRecord record;
        record.id = selected.id;
        record.backend = Backend::cuda;
        record.uuid = gpu.uuid;
        record.pci = gpu.pci;
        record.model = gpu.name;
        record.architecture = tst::hardware::architecture_name(gpu.compute_major, gpu.compute_minor);
        record.compute_capability = static_cast<unsigned>(gpu.compute_major * 10 + gpu.compute_minor);
        record.total_vram_mib = gpu.total_memory_measured ? gpu.total_memory_bytes >> 20 : 0;
        record.usable_vram_mib = budget.usable_mib ? *budget.usable_mib : 0;
        record.layout = selected.compact ? Layout::compact : Layout::standard;
        record.qualified = true;
        record.cpu_workers = options.run.cpu_workers;
        records.push_back(std::move(record));
    }

    // Durable state is mandatory for proof verification and recovery.
    std::filesystem::path state_path = options.state_path;
    if (state_path.empty()) {
        const auto directory = tst::config::state_directory();
        if (directory.empty())
            throw std::runtime_error("Constellation requires a usable per-user state directory");
        ensure_directory(directory);
        state_path = directory / "constellation.state";
    } else {
        ensure_directory(state_path.parent_path().empty() ? std::filesystem::path(".") : state_path.parent_path());
    }

    RuntimeConfig runtime_config;
    runtime_config.ownership = options.ownership;
    runtime_config.state_path = state_path;
    runtime_config.worker_executable = options.worker_executable.empty()
        ? tst::supervisor::self_executable() : options.worker_executable;
    runtime_config.worker_base_args = options.worker_base_args;
    runtime_config.worker_base_args.push_back("--constellation-worker");
    runtime_config.worker_base_args.push_back("--cpu-workers");
    runtime_config.worker_base_args.push_back(std::to_string(options.run.cpu_workers));
    runtime_config.heartbeat_timeout_ms = options.settings.watchdog.timeout_ms
        ? options.settings.watchdog.timeout_ms : 30000;
    runtime_config.verify_proofs = true;
    runtime_config.allow_unverified_mock = false;

    std::unique_ptr<RuntimeSupervisor> runtime;
    std::string journal_directory;
    if (options.guardian_requested) {
        if (options.guardian.directory.empty())
            throw std::invalid_argument("Guardian requires a directory for multi-device supervision");
        const auto stamp = std::chrono::system_clock::now().time_since_epoch().count();
        journal_directory = (options.guardian.directory / ("constellation-" + std::to_string(stamp))).string();
        ensure_directory(journal_directory);
    }

    if (std::filesystem::exists(state_path)) {
        std::size_t orphaned = 0;
        std::unique_ptr<RuntimeSupervisor> recovered;
        if (!RuntimeSupervisor::recover(runtime_config, recovered, orphaned, error))
            throw std::runtime_error("Constellation recovery failed closed: " + error);
        runtime = std::move(recovered);
        const auto recovered_tel = runtime->telemetry();
        for (const auto& record : records) {
            const auto* existing = runtime->supervisor().device(record.id);
            if (!existing) {
                if (runtime->admit_device(record) != AddStatus::added)
                    throw std::runtime_error("Constellation recovery could not re-admit " + record.id);
                continue;
            }
            const DeviceState state = [&] {
                for (const auto& row : recovered_tel.devices)
                    if (row.device_id == record.id) return row.state;
                return DeviceState::admitted;
            }();
            if (state == DeviceState::quarantined)
                throw std::runtime_error(
                    "persisted Constellation device " + record.id +
                    " is quarantined; resolve the persisted state before restarting");
            if (runtime->readmit_recovered_device(record) != AddStatus::added)
                throw std::runtime_error("Constellation recovery could not re-admit " + record.id);
        }
    } else {
        runtime = std::make_unique<RuntimeSupervisor>(runtime_config);
        for (const auto& record : records) {
            if (runtime->admit_device(record) != AddStatus::added)
                throw std::runtime_error("Constellation could not admit " + record.id);
        }
    }

    // Console / Observatory / telemetry wiring.
    std::vector<observatory::Device> device_identities;
    std::map<std::string, observatory::Device> device_base;
    for (std::size_t index = 0; index < plan.devices.size(); ++index) {
        const auto& selected = plan.devices[index];
        const auto& record = records[index];
        observatory::Device device;
        device.name = tst::hardware::short_gpu_name(record.model);
        device.architecture = tst::hardware::architecture_name(
            selected.gpu->compute_major, selected.gpu->compute_minor);
        device.pci = record.pci;
        device.layout = selected.compact ? "8G" : "12G";
        device.backend = "cuda";
        device.id = record.id;
        device.engine = "sch1-64k";
        device.state = "active";
        device.uuid = record.uuid;
        device.guardian_state = options.guardian_requested ? "armed" : "disabled";
        device.vram_protection_state = options.guardian_requested ? "checking" : "disabled";
        device.vram_protection_mode = "auto";
        device.vram_protection_reason = options.guardian_requested
            ? "waiting_for_telemetry" : "guardian_disabled";
        device_identities.push_back(device);
        device_base[device.id] = device;
    }

    std::unique_ptr<console::Display> display;
    if (options.human) {
        console::Startup startup;
        startup.engine = "SWAP / CUCKAROO29S / SCH1-64K (Constellation)";
        const auto& pools = options.run.pools;
        if (!pools.empty()) startup.pool = pools.front().host + ":" + std::to_string(pools.front().port);
        startup.worker = options.run.protocol.credentials.login;
        startup.cpu_workers = options.run.cpu_workers;
        startup.profile = options.settings.profile;
        startup.config_path = options.config_path;
        startup.config_summary = tst::config::redacted_banner_summary(options.settings, nullptr);
        startup.memory_layout = options.mem_mode;
        startup.guardian_state = options.guardian_requested ? "Armed" : "Off";
        startup.guardian_hysteresis_c = options.guardian.hysteresis;
        if (options.guardian_requested) {
            startup.guardian_limits = {options.guardian.limits[0],
                options.guardian.limits[1], options.guardian.limits[2]};
            startup.guardian_memory_junction_limit_c =
                options.guardian.memory_junction_auto()
                    ? tst::guardian::default_memory_junction_c
                    : options.guardian.memory_junction_c;
        }
        startup.observatory_state = options.monitor_port
            ? "127.0.0.1:" + std::to_string(options.monitor_port) : "Off";
        startup.advanced_thermal_state = options.advanced_thermal
            ? "Enabled (optional, display-only)" : "Disabled (optional)";
        try {
            const auto probe = tst::hardware::probe();
            startup.driver_compatibility = tst::hardware::driver_api_compatibility_text(probe);
            if (const auto* gpu = tst::hardware::primary_gpu(probe)) {
                startup.gpu = gpu->name;
                startup.architecture = "sm_" + std::to_string(gpu->compute_major) +
                    std::to_string(gpu->compute_minor);
                const auto compatibility = tst::hardware::evaluate_launch_compatibility(probe, *gpu);
                const auto qualification = tst::hardware::physical_qualification_text(
                    probe, *gpu);
                startup.qualification = compatibility.kernel + "; " + qualification;
                if (!compatibility.compatible && !compatibility.action.empty())
                    startup.qualification += "; " + compatibility.action;
            } else {
                startup.qualification = probe.detail.empty()
                    ? "physical qualification not established" : probe.detail;
            }
        } catch (const std::exception& error) {
            startup.driver_compatibility = "unavailable (" + std::string(error.what()) + ")";
            startup.qualification = "physical qualification not established";
        }
        display = std::make_unique<console::Display>(options.console, startup, false);
        for (const auto& device : device_identities) display->device(device);
    }

    auto store = std::make_unique<observatory::Store>(false, options.guardian_requested);
    store->metadata(std::string("{\"mode\":\"constellation\",\"engine\":\"sch1\",\"profile\":\"") +
        json_escape(options.settings.profile) + "\",\"device_count\":" +
        std::to_string(records.size()) + "}");
    std::unique_ptr<observatory::MonitorApi> monitor;
    if (options.monitor_port) {
        observatory::ApiOptions api;
        api.electricity_rate_per_kwh = options.settings.statistics.electricity_rate_per_kwh;
        api.currency = options.settings.statistics.currency;
        api.coordinator_json = [&store]() {
            return tst::coordinator::json(store->response(), tst::coordinator::Info{});
        };
        monitor = std::make_unique<observatory::MonitorApi>(
            options.monitor_port, *store, std::filesystem::path{}, std::move(api));
    }

    std::unique_ptr<observatory::Feed> feed;
    feed = std::make_unique<observatory::Feed>(options.run.report_interval_ms,
        [&](const observatory::Snapshot& snapshot, bool report) {
            auto json = observatory::json(snapshot);
            if (report && display) display->stats(snapshot);
            store->worker(json);
        }, options.advanced_thermal);
    feed->devices(device_identities);
    if (options.guardian_requested) feed->guardian("armed");
    else feed->guardian("disabled");

    // Per-device Guardian thermal gates (independent pause/stop per GPU).
    std::vector<std::unique_ptr<GuardianState>> guardians;
    if (options.guardian_requested) {
        if (!options.guardian.pci.empty()) {
            bool matched = false;
            const auto configured_pci = tst::guardian::canonical_pci(options.guardian.pci);
            for (const auto& selected : plan.devices)
                if (tst::guardian::canonical_pci(selected.gpu->pci) == configured_pci)
                    matched = true;
            if (!matched)
                throw std::invalid_argument("Guardian PCI does not match any selected device");
        }
        for (const auto& selected : plan.devices) {
            guardian::Options per = options.guardian;
            per.pci = selected.gpu->pci;
            per.validate();
            auto state = std::make_unique<GuardianState>();
            state->device_id = "cuda:" + selected.gpu->uuid;
            state->monitor = std::make_unique<console::BoardMonitor>(
                selected.gpu->pci, true, std::chrono::milliseconds(500), true);
            state->gate = std::make_unique<guardian::ThermalGate>(per);
            guardians.push_back(std::move(state));
        }
    }
    const auto journal_path = journal_directory.empty() ? std::filesystem::path{} :
        std::filesystem::path(journal_directory) / "diagnostics.jsonl";

    auto emit_event = [&](std::string_view action, std::string_view detail,
                          std::string_view device_id = {}) {
        std::string frame = "{\"event\":\"constellation\",\"action\":\"" +
            json_escape(action) + "\",\"detail\":\"" + json_escape(detail) + "\"";
        if (!device_id.empty()) frame += ",\"device_id\":\"" + json_escape(device_id) + "\"";
        frame += "}";
        if (display) display->event(frame);
        store->event(frame);
        append_journal(journal_path, frame);
    };
    runtime->on_event([&](std::string_view event) {
        emit_event("worker", event);
    });
    runtime->on_rejected([&](const Candidate& candidate, CandidateStatus status, std::string_view reason) {
        emit_event("candidate_rejected", reason.empty() ? "rejected" : reason, candidate.device_id);
        (void)status;
    });

    std::stop_source local_stop;
    std::stop_source session_stop_source;
    std::jthread stop_watcher([&](std::stop_token token) {
        while (!token.stop_requested()) {
            if (external_stop.stop_requested() || local_stop.stop_requested()) {
                session_stop_source.request_stop();
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
    });
    auto stop_token = session_stop_source.get_token();

    tst::stratum::Statistics stats;
    auto& run_config = options.run;
    run_config.limits = {tst::default_coin.algo.memory.native_workspace_limit, 1ULL << 40, 4};
    std::vector<stratum::PoolEndpoint> endpoints = run_config.pools;
    if (endpoints.empty() && !run_config.pool_host.empty() && run_config.port != 0)
        endpoints.push_back({run_config.pool_host, run_config.port});
    if (endpoints.empty()) throw std::invalid_argument("Constellation live mining requires a pool endpoint");

    struct DeviceShareStats {
        std::uint64_t submitted = 0, pending = 0, accepted = 0, rejected = 0;
        std::uint64_t stale = 0, lost = 0, discarded = 0;
    };
    std::map<std::string, DeviceShareStats> device_shares;

    stratum::ProtocolConfig protocol_config = run_config.protocol;
    protocol_config.live = true;
    if (protocol_config.credentials.login.empty())
        throw std::invalid_argument("pool mode requires a login");
    if (protocol_config.credentials.password.empty()) protocol_config.credentials.password = "x";
    if (protocol_config.response_timeout_ms < 10 || protocol_config.response_timeout_ms > 2000)
        protocol_config.response_timeout_ms = 2000;
    if (protocol_config.keepalive_ms < 50) protocol_config.keepalive_ms = 30000;
    protocol_config.human_events = options.human;
    auto base_log = protocol_config.log;
    protocol_config.log = [&](std::string_view event) {
        if (!options.human && base_log) base_log(event);
        store->event(event);
        if (display) display->event(event);
    };
    protocol_config.on_share_result = [&](stratum::ShareOutcome outcome,
                                          std::string_view request_id,
                                          std::string_view origin, bool late) {
        (void)request_id;
        (void)late;
        if (origin.empty()) return;
        auto& row = device_shares[std::string(origin)];
        const auto finish_pending = [&] { if (row.pending != 0) --row.pending; };
        switch (outcome) {
        case stratum::ShareOutcome::accepted:
            ++row.accepted;
            finish_pending();
            break;
        case stratum::ShareOutcome::rejected:
            ++row.rejected;
            finish_pending();
            break;
        case stratum::ShareOutcome::stale:
            ++row.stale;
            finish_pending();
            break;
        case stratum::ShareOutcome::lost:
            ++row.lost;
            finish_pending();
            break;
        case stratum::ShareOutcome::discarded:
            ++row.discarded;
            finish_pending();
            if (row.submitted != 0) --row.submitted;
            break;
        }
    };
    stratum::Protocol protocol(std::move(protocol_config), stats);

    struct RuntimeDeviceState {
        std::string id;
        std::string state = "idle";
        std::string guardian_state = "disabled";
        std::string guardian_reason;
        std::string vram_state = "disabled";
        std::string vram_mode = "auto";
        unsigned vram_limit_c = 0;
        std::string vram_sensor;
        std::string vram_qualification;
        std::string vram_reason = "guardian_disabled";
    };
    std::map<std::string, RuntimeDeviceState> runtime_states;
    for (const auto& record : records) {
        RuntimeDeviceState runtime_state;
        runtime_state.id = record.id;
        runtime_state.guardian_state = options.guardian_requested ? "armed" : "disabled";
        runtime_state.vram_state = options.guardian_requested ? "checking" : "disabled";
        runtime_state.vram_reason = options.guardian_requested
            ? "waiting_for_telemetry" : "guardian_disabled";
        runtime_states[record.id] = std::move(runtime_state);
    }

    std::optional<stratum::PoolJob> active_job;
    std::string active_header;
    bool reconnecting_state = false;
    std::atomic<bool> operator_pause_requested{false};
    std::atomic<bool> operator_resume_requested{false};
    auto apply_operator_requests = [&]() {
        if (operator_pause_requested.exchange(false)) {
            (void)runtime->restrict_all(Restriction::operator_pause);
            if (display) display->message("CONTROL", "Operator pause requested");
        }
        if (operator_resume_requested.exchange(false)) {
            (void)runtime->release_all(Restriction::operator_pause);
            if (display) display->message("CONTROL", "Operator resume requested");
        }
    };

    auto apply_aggregate_telemetry = [](tst::stratum::Statistics& out,
                                        const tst::constellation::Telemetry& telemetry) {
        const auto total_graphs = telemetry.aggregate_graphs;
        const auto useful_graphs = std::min(telemetry.aggregate_useful_graphs, total_graphs);
        const auto stale_completed = total_graphs - useful_graphs;
        const auto discarded = telemetry.aggregate_discarded_graphs;
        std::uint64_t started = total_graphs;
        if (!tst::constellation::checked_add(total_graphs, discarded, started))
            started = std::numeric_limits<std::uint64_t>::max();
        out.graphs_started = started;
        out.graphs_completed = total_graphs;
        out.solver_graphs_completed = total_graphs;
        out.useful_graphs_completed = useful_graphs;
        out.switched_graphs_completed = stale_completed;
        out.switched_graphs_dropped = discarded;
        out.graphs_superseded = discarded;
        out.graphs_superseded_completed = stale_completed;
        out.candidates = telemetry.aggregate_candidates;
        out.solutions = telemetry.aggregate_shares;
    };

    auto feed_update = [&](std::string_view exit_reason = {}) {
        const auto telemetry = runtime->telemetry();
        tst::stratum::Statistics snapshot_stats = stats;
        apply_aggregate_telemetry(snapshot_stats, telemetry);
        for (const auto& row : telemetry.devices) {
            auto it = runtime_states.find(row.device_id);
            if (it == runtime_states.end()) continue;
            it->second.state = state_name(row.state);
            auto base = device_base.find(row.device_id);
            if (base != device_base.end()) {
                auto device = base->second;
                device.state = it->second.state;
                device.attempt = row.attempt;
                device.guardian_state = it->second.guardian_state;
                device.guardian_reason = it->second.guardian_reason;
                device.vram_protection_state = it->second.vram_state;
                device.vram_protection_mode = it->second.vram_mode;
                device.vram_protection_limit_c = it->second.vram_limit_c;
                device.vram_protection_sensor = it->second.vram_sensor;
                device.vram_protection_qualification = it->second.vram_qualification;
                device.vram_protection_reason = it->second.vram_reason;
                feed->update_device(device);
            }
            observatory::Feed::DeviceProgress progress;
            progress.graphs_completed = row.graphs;
            progress.useful_graphs_completed = row.useful_graphs;
            progress.discarded_graphs = row.discarded_graphs;
            progress.candidates = row.candidates;
            progress.verified_solutions = row.shares;
            progress.shares_known = true;
            const auto shares = device_shares.find(row.device_id);
            if (shares != device_shares.end()) {
                progress.submitted = shares->second.submitted;
                progress.pending = shares->second.pending;
                progress.accepted = shares->second.accepted;
                progress.rejected = shares->second.rejected;
                progress.stale = shares->second.stale;
                progress.lost = shares->second.lost;
                progress.shares_discarded = shares->second.discarded;
            }
            feed->device_progress(row.device_id, progress);
        }
        stratum::TelemetrySample sample;
        sample.statistics = snapshot_stats;
        sample.elapsed_ms = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            Clock::now() - start).count());
        sample.pool_state = reconnecting_state ? stratum::PoolState::reconnecting :
            protocol.current() ? stratum::PoolState::active :
            (protocol.authenticated() ? stratum::PoolState::waiting_for_job :
             stratum::PoolState::authenticating);
        sample.pending_submissions = protocol.pending_submissions();
        sample.pool_index = 0;
        sample.reason = exit_reason;
        feed->submit(sample);
    };

    auto apply_job = [&](const stratum::PoolJob& job) {
        const auto hash = tst::c29s::hex(tst::c29s::blake2b256(job.work.pre_pow));
        if (runtime->supervisor().header() == hash) {
            const auto status = runtime->start_epoch(hash, job.work.pre_pow, job.difficulty);
            if (status != BeginStatus::existing)
                throw std::runtime_error(
                    "pool changed pre-pow or difficulty for the same header; refusing ambiguous ownership");
            (void)runtime->release_all(Restriction::pool_disconnect);
            active_header = hash;
            active_job = job;
            return;
        }
        if (!runtime->supervisor().header().empty()) runtime->end_epoch();
        const auto status = runtime->start_epoch(hash, job.work.pre_pow, job.difficulty);
        if (status != BeginStatus::started && status != BeginStatus::existing)
            throw std::runtime_error("Constellation epoch transition rejected by ownership policy");
        (void)runtime->release_all(Restriction::pool_disconnect);
        active_header = hash;
        active_job = job;
        emit_event("epoch_started", hash);
    };

    runtime->on_accepted([&](const AcceptedProof& proof) {
        if (!active_job) return;
        const auto current = protocol.current();
        if (!current) return;
        const auto hash = tst::c29s::hex(tst::c29s::blake2b256(current->work.pre_pow));
        if (hash != proof.candidate.header_hash || hash != active_header) return;
        tst::solver::Candidate candidate;
        candidate.identity = current->work.identity;
        candidate.nonce = static_cast<std::uint32_t>(proof.candidate.nonce);
        if (proof.edges.size() != candidate.edges.size()) return;
        std::copy(proof.edges.begin(), proof.edges.end(), candidate.edges.begin());
        candidate.identity.job_id = current->work.identity.job_id;
        if (protocol.submit(candidate, now_ms(), proof.candidate.device_id)) {
            auto& row = device_shares[proof.candidate.device_id];
            ++row.submitted;
            ++row.pending;
        }
    });

    auto pause_for_disconnect = [&]() {
        (void)runtime->restrict_all(Restriction::pool_disconnect);
    };

    auto guardian_poll = [&]() {
        if (guardians.empty()) return;
        const auto now = Clock::now();
        const auto telemetry = runtime->telemetry();
        for (auto& guardian_state : guardians) {
            auto sample = guardian_state->monitor->read();
            auto gate = guardian_state->gate->check(sample, now);
            const auto& vram = guardian_state->gate->vram_protection();
            const auto vram_key = vram.state + "|" + vram.mode + "|" +
                std::to_string(vram.limit_c) + "|" + vram.sensor + "|" +
                vram.qualification + "|" + vram.reason;
            if (vram.state != "checking" &&
                (guardian_state->last_vram_key.empty() ||
                 vram_key != guardian_state->last_vram_key)) {
                guardian_state->last_vram_key = vram_key;
                auto frame = std::string("{\"event\":\"guardian\",\"action\":\"vram_protection\"");
                frame += ",\"device_id\":\"" + json_escape(guardian_state->device_id) + "\"";
                if (auto base = device_base.find(guardian_state->device_id);
                    base != device_base.end()) {
                    frame += ",\"pci\":\"" + json_escape(base->second.pci) + "\"";
                    frame += ",\"uuid\":\"" + json_escape(base->second.uuid) + "\"";
                }
                frame += ",\"state\":\"" + json_escape(vram.state) + "\"";
                frame += ",\"mode\":\"" + json_escape(vram.mode) + "\"";
                frame += ",\"limit_c\":" + std::to_string(vram.limit_c);
                frame += ",\"sensor\":\"" + json_escape(vram.sensor) + "\"";
                frame += ",\"qualification\":\"" + json_escape(vram.qualification) + "\"";
                frame += ",\"reason\":\"" + json_escape(vram.reason) + "\"}";
                if (display) display->event(frame);
                store->event(frame);
                append_journal(journal_path, frame);
            }
            auto runtime_it = runtime_states.find(guardian_state->device_id);
            if (runtime_it != runtime_states.end()) {
                runtime_it->second.vram_state = vram.state;
                runtime_it->second.vram_mode = vram.mode;
                runtime_it->second.vram_limit_c = vram.limit_c;
                runtime_it->second.vram_sensor = vram.sensor;
                runtime_it->second.vram_qualification = vram.qualification;
                runtime_it->second.vram_reason = vram.reason;
            }
            // Independent per-GPU graph-rate floor, evaluated over bounded
            // active windows only. Intentional pauses, quarantine, job waits
            // and watchdog recovery must never look like a performance fault.
            if (gate.action == tst::supervisor::Action::run && options.guardian.minimum_gps) {
                std::uint64_t graphs = 0;
                bool actively_mining = false;
                for (const auto& row : telemetry.devices) {
                    if (row.device_id != guardian_state->device_id) continue;
                    graphs = row.graphs;
                    actively_mining = row.state == DeviceState::mining &&
                        runtime->supervisor().execution_permitted(row.device_id);
                }
                if (!actively_mining) {
                    guardian_state->last_floor_check = {};
                    guardian_state->last_graphs = graphs;
                    guardian_state->floor_failures = 0;
                } else if (!guardian_state->last_floor_check.time_since_epoch().count()) {
                    guardian_state->last_floor_check = now;
                    guardian_state->last_graphs = graphs;
                    guardian_state->floor_failures = 0;
                } else {
                    const auto elapsed = std::chrono::duration<double>(
                        now - guardian_state->last_floor_check).count();
                    if (elapsed >= 5.0) {
                        const double rate = graphs >= guardian_state->last_graphs
                            ? static_cast<double>(graphs - guardian_state->last_graphs) / elapsed : 0.0;
                        guardian_state->last_graphs = graphs;
                        guardian_state->last_floor_check = now;
                        if (rate < static_cast<double>(options.guardian.minimum_gps)) {
                            if (++guardian_state->floor_failures >= 3)
                                gate = {tst::supervisor::Action::pause, "graphs_per_second_floor"};
                        } else {
                            guardian_state->floor_failures = 0;
                        }
                    }
                }
            } else if (gate.action != tst::supervisor::Action::run) {
                guardian_state->last_floor_check = {};
                guardian_state->last_graphs = 0;
                guardian_state->floor_failures = 0;
            }
            if (!guardian_state->initialised || gate.action != guardian_state->action ||
                guardian_state->reason != gate.reason) {
                guardian_state->initialised = true;
                guardian_state->action = gate.action;
                guardian_state->reason = gate.reason;
                guardian_state->state = gate.action == tst::supervisor::Action::run ? "armed" :
                    (gate.action == tst::supervisor::Action::pause ? "paused" : "stopped");
                (void)runtime->apply_guardian_gate(guardian_state->device_id, gate);
                auto it = runtime_states.find(guardian_state->device_id);
                if (it != runtime_states.end()) {
                    it->second.guardian_state = guardian_state->state;
                    it->second.guardian_reason = guardian_state->reason;
                }
                emit_event("guardian_" + barrier_action(gate.action), gate.reason,
                           guardian_state->device_id);
            }
        }
        feed_update();
    };

    std::unique_ptr<console::Keyboard> keyboard;
    if (options.human) {
        keyboard = std::make_unique<console::Keyboard>([&](console::Key key) {
            switch (key) {
            case console::Key::pause:
                operator_pause_requested.store(true);
                break;
            case console::Key::resume:
                operator_resume_requested.store(true);
                break;
            case console::Key::quit:
                local_stop.request_stop();
                if (display) display->message("CONTROL", "Graceful shutdown requested");
                break;
            case console::Key::graph:
                if (display) display->dashboard();
                break;
            case console::Key::gpu:
            case console::Key::energy:
            case console::Key::shares:
            case console::Key::network:
            case console::Key::tuning:
            case console::Key::help: {
                if (!display) break;
                char character = '?';
                const char* title = "HELP";
                switch (key) {
                case console::Key::gpu: character = 'G'; title = "GPU"; break;
                case console::Key::energy: character = 'E'; title = "ENERGY"; break;
                case console::Key::shares: character = 'S'; title = "SHARES"; break;
                case console::Key::network: character = 'N'; title = "NETWORK"; break;
                case console::Key::tuning: character = 'T'; title = "ENGINE"; break;
                default: break;
                }
                console::PanelContext context;
                context.engine = "sch1";
                context.profile = options.settings.profile;
                context.config_path = options.config_path;
                context.cpu_workers = options.run.cpu_workers;
                if (!options.run.pools.empty())
                    context.endpoint = options.run.pools.front().host + ":" +
                        std::to_string(options.run.pools.front().port);
                context.worker = options.run.protocol.credentials.login;
                context.memory_layout = options.mem_mode;
                context.guardian_enabled = options.guardian_requested;
                context.guardian_limits = {options.guardian.limits[0], options.guardian.limits[1], options.guardian.limits[2]};
                context.guardian_memory_junction_limit_c = options.guardian_requested
                    ? (options.guardian.memory_junction_auto()
                        ? tst::guardian::default_memory_junction_c
                        : options.guardian.memory_junction_c) : 0;
                context.guardian_hysteresis_c = options.guardian.hysteresis;
                context.watchdog_enabled = true;
                context.interactive = true;
                context.supervised = true;
                context.width = console::style::terminal_width();
                context.unicode = console::style::use_unicode(options.console.unicode);
                context.accepted_notifications = options.console.accepted_notifications;
                context.job_notifications = options.console.job_notifications;
                context.compact = options.console.compact;
                context.verbosity = options.console.verbosity == console::Verbosity::quiet ? "quiet" :
                    options.console.verbosity == console::Verbosity::verbose ? "verbose" : "normal";
                display->panel(title, console::render_panel(
                    character, store->response(), context, options.console));
                break;
            }
            case console::Key::accepted_toggle:
            case console::Key::job_toggle: {
                const bool accepted = key == console::Key::accepted_toggle;
                bool& value = accepted ? options.console.accepted_notifications :
                    options.console.job_notifications;
                value = !value;
                if (display) {
                    if (accepted) display->set_accepted_notifications(value);
                    else display->set_job_notifications(value);
                    display->message("CONSOLE", std::string(accepted ? "Accepted shares " : "New jobs ") +
                        (value ? "On" : "Off"));
                }
                if (!options.preferences_path.empty()) {
                    tst::config::Preferences prefs;
                    prefs.profile = options.settings.profile;
                    prefs.output = options.console.output;
                    prefs.color = options.console.color;
                    prefs.unicode = options.console.unicode;
                    prefs.verbosity = options.console.verbosity == console::Verbosity::quiet ? "quiet" :
                        options.console.verbosity == console::Verbosity::verbose ? "verbose" : "normal";
                    prefs.event_verbosity = options.console.event_verbosity == console::Verbosity::quiet ? "quiet" :
                        options.console.event_verbosity == console::Verbosity::verbose ? "verbose" : "normal";
                    prefs.compact = options.console.compact;
                    prefs.accepted_notifications = options.console.accepted_notifications;
                    prefs.job_notifications = options.console.job_notifications;
                    std::string error;
                    if (!tst::config::write_preferences(options.preferences_path, prefs, error) && display)
                        display->message("WARNING", "Preferences could not be saved: " + error);
                }
                break;
            }
            case console::Key::verbosity_cycle:
                options.console.verbosity = options.console.verbosity == console::Verbosity::quiet
                    ? console::Verbosity::normal
                    : options.console.verbosity == console::Verbosity::normal
                        ? console::Verbosity::verbose
                        : console::Verbosity::quiet;
                options.console.event_verbosity = options.console.verbosity;
                if (display) {
                    display->set_event_verbosity(options.console.verbosity);
                    display->message("CONSOLE", std::string("Verbosity ") +
                        (options.console.verbosity == console::Verbosity::quiet ? "quiet" :
                         options.console.verbosity == console::Verbosity::normal ? "normal" : "verbose"));
                }
                if (!options.preferences_path.empty()) {
                    tst::config::Preferences prefs;
                    prefs.profile = options.settings.profile;
                    prefs.output = options.console.output;
                    prefs.color = options.console.color;
                    prefs.unicode = options.console.unicode;
                    prefs.verbosity = options.console.verbosity == console::Verbosity::quiet ? "quiet" :
                        options.console.verbosity == console::Verbosity::verbose ? "verbose" : "normal";
                    prefs.event_verbosity = options.console.event_verbosity == console::Verbosity::quiet ? "quiet" :
                        options.console.event_verbosity == console::Verbosity::verbose ? "verbose" : "normal";
                    prefs.compact = options.console.compact;
                    prefs.accepted_notifications = options.console.accepted_notifications;
                    prefs.job_notifications = options.console.job_notifications;
                    std::string error;
                    if (!tst::config::write_preferences(options.preferences_path, prefs, error) && display)
                        display->message("WARNING", "Preferences could not be saved: " + error);
                }
                break;
            case console::Key::compact_toggle:
                options.console.compact = !options.console.compact;
                if (display) {
                    display->set_compact(options.console.compact);
                    display->message("CONSOLE", std::string("Display ") +
                        (options.console.compact ? "compact" : "detailed"));
                }
                if (!options.preferences_path.empty()) {
                    tst::config::Preferences prefs;
                    prefs.profile = options.settings.profile;
                    prefs.output = options.console.output;
                    prefs.color = options.console.color;
                    prefs.unicode = options.console.unicode;
                    prefs.verbosity = options.console.verbosity == console::Verbosity::quiet ? "quiet" :
                        options.console.verbosity == console::Verbosity::verbose ? "verbose" : "normal";
                    prefs.event_verbosity = options.console.event_verbosity == console::Verbosity::quiet ? "quiet" :
                        options.console.event_verbosity == console::Verbosity::verbose ? "verbose" : "normal";
                    prefs.compact = options.console.compact;
                    prefs.accepted_notifications = options.console.accepted_notifications;
                    prefs.job_notifications = options.console.job_notifications;
                    std::string error;
                    if (!tst::config::write_preferences(options.preferences_path, prefs, error) && display)
                        display->message("WARNING", "Preferences could not be saved: " + error);
                }
                break;
            default: break;
            }
        });
        keyboard->start();
    }

    const bool has_duration = run_config.duration_ms.has_value();
    const auto end_time = has_duration ? start + std::chrono::milliseconds(*run_config.duration_ms)
                                       : Clock::time_point::max();
    const auto remaining_ms = [&]() -> unsigned {
        if (!has_duration) return std::max({run_config.connect_timeout_ms,
            run_config.protocol.response_timeout_ms, 20u});
        const auto n = std::chrono::ceil<std::chrono::milliseconds>(end_time - Clock::now()).count();
        return n > 0 ? static_cast<unsigned>(n) : 0u;
    };
    const auto limit_reason = [&]() -> std::string {
        if (stop_token.stop_requested()) return "cancelled";
        if (has_duration && Clock::now() >= end_time) return "duration_limit";
        if (run_config.max_graphs &&
            runtime->telemetry().aggregate_graphs >= *run_config.max_graphs)
            return "graph_limit";
        if (run_config.max_submissions &&
            stats.accepted + stats.rejected + stats.remote_stale >= *run_config.max_submissions)
            return "submission_limit";
        return {};
    };

    const unsigned poll_ms = 10;
    std::size_t endpoint_index = 0;
    unsigned retries = 0;
    stratum::PoolBudget budget(endpoints.size(), run_config.max_reconnects, run_config.failover_after);
    std::string reason;
    std::uint64_t last_job_generation = 0;
    bool work_unavailable_paused = false;
    std::optional<std::string> disconnect_cause;

    auto wait_reconnect = [&](std::chrono::milliseconds delay) {
        const auto until = std::min(end_time, Clock::now() + delay);
        while (Clock::now() < until && !stop_token.stop_requested()) {
            apply_operator_requests();
            // Keep draining worker channels. A worker whose writes stall
            // stops itself, so an unread channel would lose it in a long outage.
            runtime->poll_once();
            guardian_poll();
            feed_update();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    };

    auto drain_outgoing = [&](PoolSocket& socket) {
        while (!stop_token.stop_requested() && socket.writable() && !socket.has_input()) {
            const auto available = remaining_ms();
            if (!available) break;
            auto frame = protocol.next_outgoing();
            if (!frame) break;
            socket.send(frame->text, std::min(run_config.protocol.response_timeout_ms, available),
                        stop_token);
            protocol.sent(*frame, now_ms());
        }
    };

    while (!stop_token.stop_requested() && Clock::now() < end_time) {
        reconnecting_state = false;
        bool disconnected = false;
        bool authentication_failure = false;
        bool protocol_failure = false;
        disconnect_cause.reset();
        const auto graphs_at_connect = stats.graphs_completed;
        try {
            feed_update();
            PoolSocket socket;
            ++stats.connections;
            budget.connecting(endpoint_index);
            const auto connect_budget = remaining_ms();
            if (!connect_budget) break;
            const auto endpoint = endpoints[endpoint_index];
            socket.connect(endpoint.host, endpoint.port,
                           std::min(run_config.connect_timeout_ms, connect_budget), stop_token);
            protocol.connected(now_ms());
            drain_outgoing(socket);
            while (!stop_token.stop_requested() && Clock::now() < end_time) {
                for (unsigned i = 0; i < 16; ++i) {
                    auto frame = socket.receive(stop_token);
                    if (!frame) break;
                    protocol.receive(*frame, now_ms());
                    if (protocol.current()) {
                        (void)apply_job_transition(
                            protocol.current()->work.identity.generation, last_job_generation,
                            [&] { apply_job(*protocol.current()); },
                            [&] { runtime->poll_once(); });
                        work_unavailable_paused = false;
                    } else {
                        if (!work_unavailable_paused) {
                            if (active_job || !runtime->supervisor().header().empty())
                                pause_for_disconnect();
                            active_job.reset();
                            active_header.clear();
                            work_unavailable_paused = true;
                        }
                        last_job_generation = 0;
                    }
                    if (const auto limited = limit_reason(); !limited.empty()) {
                        reason = limited;
                        break;
                    }
                }
                if (!reason.empty()) break;
                protocol.tick(now_ms());
                apply_operator_requests();
                runtime->poll_once();
                guardian_poll();
                feed_update();
                if (const auto limited = limit_reason(); !limited.empty()) {
                    reason = limited;
                    break;
                }
                drain_outgoing(socket);
                socket.wait_for_input(std::min(poll_ms, remaining_ms()));
            }
        } catch (const stratum::PoolCapacityError&) {
            disconnected = true;
            disconnect_cause = "Pool login capacity temporarily exhausted";
        } catch (const stratum::AuthenticationError&) {
            ++stats.authentication_failures;
            authentication_failure = true;
            disconnected = true;
            disconnect_cause = "Authentication rejected";
        } catch (const stratum::DeadlineError&) {
            ++stats.timeouts;
            disconnected = true;
            disconnect_cause = "Response or connection timed out";
        } catch (const stratum::ProtocolError&) {
            ++stats.protocol_errors;
            protocol_failure = true;
            disconnected = true;
            disconnect_cause = "Pool protocol error";
        } catch (const std::runtime_error& exception) {
            if (stop_token.stop_requested()) {
                disconnect_cause = exception.what();
            } else {
                disconnected = true;
                disconnect_cause = exception.what();
            }
        }
        pause_for_disconnect();
        protocol.disconnected();
        active_job.reset();
        active_header.clear();
        last_job_generation = 0;
        work_unavailable_paused = true;
        if (!reason.empty() || stop_token.stop_requested() || Clock::now() >= end_time) break;
        if (!disconnected) break;
        if (stats.graphs_completed != graphs_at_connect) {
            retries = 0;
            budget.productive(endpoint_index);
        }
        ++stats.pool_failures;
        const bool permanent = authentication_failure || protocol_failure;
        const auto target = budget.next(endpoint_index, permanent);
        if (!target) {
            reason = authentication_failure ? "authentication_failed" :
                protocol_failure ? "protocol_error" : "reconnect_limit";
            break;
        }
        if (*target != endpoint_index) {
            endpoint_index = *target;
            retries = 0;
            ++stats.pool_switches;
            emit_event("pool_switch", endpoints[endpoint_index].host);
            const auto delay = stratum::backoff_ms(
                static_cast<unsigned>(std::min<std::uint64_t>(stats.pool_switches, 10)),
                run_config.backoff_initial_ms, run_config.backoff_max_ms);
            reconnecting_state = true;
            wait_reconnect(std::chrono::milliseconds(delay));
            continue;
        }
        const auto delay = stratum::backoff_ms(retries++, run_config.backoff_initial_ms,
                                               run_config.backoff_max_ms);
        ++stats.reconnects;
        if (options.human && display) {
            display->event("{\"event\":\"reconnect\",\"attempt\":" + std::to_string(retries) +
                ",\"backoff_ms\":" + std::to_string(delay) + ",\"cause\":\"" +
                json_escape(disconnect_cause.value_or("")) + "\"}");
        }
        reconnecting_state = true;
        wait_reconnect(std::chrono::milliseconds(delay));
    }

    if (reason.empty())
        reason = stop_token.stop_requested() ? "cancelled" :
            (has_duration && Clock::now() >= end_time ? "duration_limit" : "connection_closed");
    if (keyboard) keyboard->stop();

    // Stop all supervised worker processes and persist the ownership ledger.
    // Keeping the current header active lets a recovered session resume the
    // same pool job without violating C1's retired-header fail-closed rule;
    // recovery retires old assignments and allocates fresh non-overlapping
    // classes before re-admitting devices.
    runtime->shutdown();
    feed_update(reason);
    const double elapsed_seconds = std::chrono::duration<double>(Clock::now() - start).count();
    apply_aggregate_telemetry(stats, runtime->telemetry());
    result.report.statistics = stats;
    result.report.reason = reason;
    result.report.elapsed_seconds = elapsed_seconds;
    result.reason = reason;
    const bool completed = stats.jobs && stats.graphs_completed > 0 &&
        (reason == "duration_limit" || reason == "graph_limit" || reason == "submission_limit");
    result.exit_code = reason == "cancelled" ? 130 : (completed ? 0 : 3);
    if (!options.human) {
        std::cout << std::setprecision(9)
                  << "{\"offline\":false,\"mode\":\"constellation\",\"reason\":\"" << reason
                  << "\",\"devices\":" << records.size()
                  << ",\"elapsed_seconds\":" << elapsed_seconds
                  << ",\"dev_fee_percent\":0"
                  << ",\"accepted\":" << stats.accepted
                  << ",\"rejected\":" << stats.rejected
                  << ",\"submissions\":" << stats.submissions
                  << ",\"graphs_completed\":" << stats.graphs_completed
                  << ",\"useful_graphs_completed\":" << stats.useful_graphs_completed
                  << ",\"stale_graphs\":" << stats.switched_graphs_completed
                  << ",\"discarded_graphs\":" << stats.switched_graphs_dropped
                  << ",\"candidates\":" << stats.candidates
                  << ",\"solutions\":" << stats.solutions
                  << ",\"pending_submissions\":" << protocol.pending_submissions() << "}\n";
    }
    if (monitor) monitor.reset();
    store->stopped(reason);
    if (display && reason != "cancelled" && result.exit_code != 0)
        display->message("ERROR", "Constellation session stopped: " + reason);
    return result;
}

} // namespace tst::constellation::session
