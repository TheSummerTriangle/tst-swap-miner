// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/constellation_worker.hpp"

#include "tst/constellation_c2.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace tst::constellation {
namespace {

std::string option_value(int argc, char** argv, std::string_view name, std::string fallback = {}) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string_view(argv[i]) == name) return argv[i + 1];
    }
    return fallback;
}

bool has_flag(int argc, char** argv, std::string_view name) {
    for (int i = 1; i < argc; ++i)
        if (std::string_view(argv[i]) == name) return true;
    return false;
}

std::int64_t current_pid() {
#ifdef _WIN32
    return static_cast<std::int64_t>(_getpid());
#else
    return static_cast<std::int64_t>(::getpid());
#endif
}

struct SharedState {
    std::mutex mutex;
    std::condition_variable changed;
    std::mutex write_mutex;
#ifdef _WIN32
    std::shared_ptr<c2::WorkerIpcChannel> channel;
#else
    int ipc_fd = -1;
#endif
    std::string device_id, uuid, token;
    std::uint32_t attempt = 0;

    bool active = false;
    bool paused = false;
    std::atomic<bool> stop{false};
    std::atomic<bool> faulted{false};
    unsigned liveness_interval_ms = 5000;
    std::uint64_t sequence = 0;
    std::string header_hash;
    std::vector<std::uint8_t> pre_pow;
    std::uint64_t epoch = 0;
    std::uint64_t job_generation = 0;
    std::uint32_t assigned_attempt = 0;
    std::uint64_t first = 0, stride = 0, limit = 0, next = 0;
    bool exhausted_notified = false;
    bool have_epoch = false;
    std::uint64_t graphs_completed = 0;
    std::uint64_t discarded_graphs = 0;
    std::stop_source stop_source;

    bool write_line(std::string_view line) {
        std::lock_guard lock(write_mutex);
        if (line.size() > c2::kMaxIpcFrameBytes) return false;
#ifdef _WIN32
        if (!channel) return false;
        return channel->write_line(line, 500, [this] { return stop.load(); });
#else
        if (ipc_fd < 0) return false;
        std::string framed(line);
        framed.push_back('\n');
        std::size_t offset = 0;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        while (offset < framed.size()) {
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now()).count();
            if (remaining <= 0) return false;
            pollfd pfd{ipc_fd, POLLOUT, 0};
            const int ready = ::poll(&pfd, 1, static_cast<int>(std::min<long long>(remaining, 100)));
            if (ready <= 0) {
                if (ready < 0 && errno == EINTR) continue;
                continue;
            }
            if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) return false;
            const ssize_t n = ::write(ipc_fd, framed.data() + offset, framed.size() - offset);
            if (n > 0) { offset += static_cast<std::size_t>(n); continue; }
            if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
            return false;
        }
        return true;
#endif
    }

    void send(const c2::IpcMessage& message) {
        const auto line = c2::encode_ipc(message);
        if (!line.empty() && !write_line(line)) {
            request_stop();
        }
    }

    void request_stop() {
        stop.store(true);
#ifdef _WIN32
        if (channel) channel->cancel();
#endif
        stop_source.request_stop();
        changed.notify_all();
    }
};

std::string layout_mem_mode(int argc, char** argv) {
    const auto layout = option_value(argc, argv, "--device-layout", "standard");
    return layout == "compact" ? "8g" : "12g";
}

} // namespace

int run_solver_worker(int argc, char** argv, const WorkerPipelineFactory& factory,
                      const WorkerIdentityVerifier& verify_identity) {
    std::vector<std::string> wide_args;
    std::vector<char*> wide_argv;
    int effective_argc = argc;
    char** effective_argv = argv;
#ifdef _WIN32
    wide_args = c2::windows_command_line_utf8();
    if (!wide_args.empty()) {
        wide_argv.reserve(wide_args.size());
        for (auto& argument : wide_args) wide_argv.push_back(argument.data());
        effective_argc = static_cast<int>(wide_argv.size());
        effective_argv = wide_argv.data();
    }
#endif
    if (!has_flag(effective_argc, effective_argv, "--constellation-worker")) return 2;
    const auto device_id = option_value(effective_argc, effective_argv, "--device-id");
    const auto uuid = option_value(effective_argc, effective_argv, "--device-uuid");
    const auto device_pci = option_value(effective_argc, effective_argv, "--device-pci");
    const auto token = option_value(effective_argc, effective_argv, "--worker-token");
    std::uint32_t attempt = 0;
    try {
        const auto text = option_value(effective_argc, effective_argv, "--attempt", "0");
        const auto value = std::stoull(text);
        if (value > 0xffffffffULL) return 2;
        attempt = static_cast<std::uint32_t>(value);
    } catch (...) {
        return 2;
    }
    unsigned cpu_workers = 3;
    try {
        const auto text = option_value(effective_argc, effective_argv, "--cpu-workers", "3");
        const auto value = std::stoul(text);
        if (value < 1 || value > 3) return 2;
        cpu_workers = static_cast<unsigned>(value);
    } catch (...) {
        return 2;
    }
    unsigned liveness_interval_ms = 5000;
    try {
        const auto text = option_value(effective_argc, effective_argv, "--liveness-interval-ms", "5000");
        const auto value = std::stoul(text);
        if (value < 20 || value > 60000) return 2;
        liveness_interval_ms = static_cast<unsigned>(value);
    } catch (...) {
        return 2;
    }
    if (device_id.empty() || uuid.empty() || token.empty() || !factory || !verify_identity) return 2;

    auto state = std::make_shared<SharedState>();
    state->device_id = device_id;
    state->uuid = uuid;
    state->token = token;
    state->attempt = attempt;
    state->liveness_interval_ms = liveness_interval_ms;

#ifdef _WIN32
    auto channel = std::make_shared<c2::WorkerIpcChannel>();
    std::string channel_error;
    if (!c2::WorkerIpcChannel::attach_inherited(*channel, channel_error)) return 4;
    state->channel = channel;
#else
    // Dedicated private descriptor for IPC; solver/stdio printing is redirected
    // away from stdout so diagnostic lines can never corrupt framed IPC.
    const int ipc_fd = ::dup(STDOUT_FILENO);
    if (ipc_fd < 0) return 1;
    ::fcntl(ipc_fd, F_SETFD, FD_CLOEXEC);
    const int null_fd = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
    if (null_fd >= 0) {
        ::dup2(null_fd, STDOUT_FILENO);
        ::close(null_fd);
    }
    state->ipc_fd = ipc_fd;
#endif
    auto close_channel = [&] {
#ifdef _WIN32
        if (state->channel) state->channel->close();
#else
        if (state->ipc_fd >= 0) {
            ::close(state->ipc_fd);
            state->ipc_fd = -1;
        }
#endif
    };

    std::string identity_error;
    if (!verify_identity(uuid, device_pci, identity_error)) {
        c2::IpcMessage fault;
        fault.kind = c2::IpcKind::fault;
        fault.device_id = device_id;
        fault.worker_token = token;
        fault.code = "device_identity_mismatch";
        fault.message = identity_error.empty()
            ? "worker device identity verification failed" : identity_error;
        state->send(fault);
        state->request_stop();
        close_channel();
        return 3;
    }

    c2::IpcMessage hello;
    hello.kind = c2::IpcKind::hello;
    hello.device_id = device_id;
    hello.uuid = uuid;
    hello.worker_token = token;
    hello.attempt = attempt;
    hello.pid = current_pid();
    state->send(hello);

    // Bounded liveness channel independent of solver graph progress. It is
    // deliberately not gated on active/paused so a healthy paused or waiting
    // worker remains live without pretending to make graph progress.
    std::thread liveness([state] {
        const auto interval = std::chrono::milliseconds(state->liveness_interval_ms);
        std::unique_lock lock(state->mutex);
        while (!state->stop.load() && !state->stop_source.get_token().stop_requested()) {
            const auto deadline = std::chrono::steady_clock::now() + interval;
            state->changed.wait_until(lock, deadline, [&] {
                return state->stop.load() || state->stop_source.get_token().stop_requested();
            });
            if (state->stop.load() || state->stop_source.get_token().stop_requested()) break;
            lock.unlock();
            c2::IpcMessage msg;
            msg.kind = c2::IpcKind::liveness;
            msg.device_id = state->device_id;
            msg.worker_token = state->token;
            msg.pid = current_pid();
            state->send(msg);
            lock.lock();
        }
    });

    auto handle_incoming = [&](const std::string& line) -> bool {
        c2::IpcMessage msg;
        std::string error;
        if (!c2::decode_ipc(line, msg, error)) return false;
        std::lock_guard lock(state->mutex);
        const bool message_for_worker = msg.worker_token == state->token &&
            (msg.device_id.empty() || msg.device_id == state->device_id);
        if (msg.kind == c2::IpcKind::stop) {
            if (message_for_worker) state->request_stop();
            return true;
        } else if (msg.kind == c2::IpcKind::pause) {
            if (message_for_worker) {
                state->paused = true;
                state->changed.notify_all();
            }
        } else if (msg.kind == c2::IpcKind::resume) {
            if (message_for_worker) {
                state->paused = false;
                state->changed.notify_all();
            }
        } else if (msg.kind == c2::IpcKind::assign) {
            const bool stale_epoch = state->have_epoch &&
                (msg.epoch < state->epoch ||
                 (msg.epoch == state->epoch && msg.attempt != state->assigned_attempt));
            if (msg.worker_token != state->token ||
                msg.device_id != state->device_id || stale_epoch) {
                c2::IpcMessage fault;
                fault.kind = c2::IpcKind::fault;
                fault.device_id = state->device_id;
                fault.worker_token = state->token;
                fault.code = "assign_identity_mismatch";
                fault.message = "assignment identity, epoch or attempt does not match this worker";
                state->faulted.store(true);
                state->send(fault);
                state->request_stop();
                state->stop_source.request_stop();
                state->changed.notify_all();
                return true;
            }
            std::vector<std::uint8_t> pre_pow;
            try {
                pre_pow = tst::c29s::parse_hex(msg.pre_pow_hex);
            } catch (...) {
                state->request_stop();
                return true;
            }
            if (pre_pow.empty() || msg.first == 0 || msg.stride == 0 ||
                msg.limit <= msg.first || msg.next_nonce > msg.limit ||
                (msg.next_nonce != 0 && msg.next_nonce < msg.first)) {
                state->request_stop();
                return true;
            }
            state->active = true;
            state->header_hash = msg.header_hash;
            state->pre_pow = std::move(pre_pow);
            state->epoch = msg.epoch;
            state->job_generation = msg.job_generation;
            state->assigned_attempt = msg.attempt;
            state->have_epoch = true;
            state->first = msg.first;
            state->stride = msg.stride;
            state->limit = msg.limit;
            state->next = msg.next_nonce == 0 ? msg.first : msg.next_nonce;
            state->exhausted_notified = false;
            state->graphs_completed = 0;
            state->discarded_graphs = 0;
            ++state->sequence;
            state->changed.notify_all();
        }
        return false;
    };

    std::atomic<bool> reader_done{false};
#ifdef _WIN32
    std::thread reader([state, &reader_done, &handle_incoming] {
        std::vector<std::string> lines;
        while (!state->stop.load()) {
            lines.clear();
            const auto status = state->channel->read_lines(lines, 100,
                [&] { return state->stop.load(); });
            if (status == c2::WorkerIpcChannel::ReadStatus::cancelled ||
                status == c2::WorkerIpcChannel::ReadStatus::eof ||
                status == c2::WorkerIpcChannel::ReadStatus::error) {
                if (!state->stop.load()) state->request_stop();
                break;
            }
            if (status == c2::WorkerIpcChannel::ReadStatus::timeout) continue;
            bool stop_reader = false;
            for (const auto& line : lines) {
                if (handle_incoming(line)) {
                    stop_reader = true;
                    break;
                }
            }
            if (stop_reader) break;
        }
        reader_done.store(true);
    });
#else
    // Nonblocking bounded reader on the supervisor stdin pipe.
    const int in_flags = ::fcntl(STDIN_FILENO, F_GETFL, 0);
    if (in_flags >= 0) ::fcntl(STDIN_FILENO, F_SETFL, in_flags | O_NONBLOCK);
    std::thread reader([state, &reader_done, &handle_incoming] {
        std::string buffer;
        while (true) {
            if (state->stop.load()) break;
            pollfd pfd{STDIN_FILENO, POLLIN, 0};
            const int ready = ::poll(&pfd, 1, 100);
            if (ready > 0 && (pfd.revents & (POLLIN | POLLHUP))) {
                char chunk[4096];
                const ssize_t n = ::read(STDIN_FILENO, chunk, sizeof(chunk));
                if (n > 0) {
                    buffer.append(chunk, static_cast<std::size_t>(n));
                    if (buffer.size() > c2::kMaxIpcFrameBytes * 4) {
                        state->request_stop();
                        break;
                    }
                } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                    std::lock_guard lock(state->mutex);
                    state->request_stop();
                    break;
                }
            } else if (ready == 0) {
                continue;
            } else if (errno != EINTR) {
                std::lock_guard lock(state->mutex);
                state->request_stop();
                break;
            }
            std::size_t newline = 0;
            while ((newline = buffer.find('\n')) != std::string::npos) {
                auto line = buffer.substr(0, newline);
                buffer.erase(0, newline + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (handle_incoming(line)) {
                    reader_done.store(true);
                    return;
                }
            }
        }
        reader_done.store(true);
    });
#endif

    auto hooks = tst::stratum::PoolHooks{};
    hooks.next = [state]() -> tst::solver::Job {
        std::unique_lock lock(state->mutex);
        for (;;) {
            if (state->stop.load() || state->stop_source.get_token().stop_requested())
                throw std::runtime_error("X10 graph run cancelled");
            if (!state->active || state->paused) {
                state->changed.wait(lock, [&] {
                    return state->stop.load() || state->stop_source.get_token().stop_requested() ||
                        (state->active && !state->paused);
                });
                continue;
            }
            if (state->next >= state->limit) {
                if (!state->exhausted_notified) {
                    state->exhausted_notified = true;
                    c2::IpcMessage exhausted;
                    exhausted.kind = c2::IpcKind::exhausted;
                    exhausted.device_id = state->device_id;
                    exhausted.worker_token = state->token;
                    exhausted.header_hash = state->header_hash;
                    exhausted.epoch = state->epoch;
                    exhausted.job_generation = state->job_generation;
                    exhausted.attempt = state->assigned_attempt;
                    lock.unlock();
                    state->send(exhausted);
                    lock.lock();
                }
                state->changed.wait(lock, [&] {
                    return state->stop.load() || state->stop_source.get_token().stop_requested() ||
                        state->next < state->limit;
                });
                continue;
            }
            tst::solver::Job job;
            job.identity = {state->sequence, state->epoch};
            job.pre_pow = state->pre_pow;
            job.nonce = static_cast<std::uint32_t>(state->next);
            job.graph = {29};
            job.synthetic = false;
            if (state->stride > state->limit - state->next) state->next = state->limit;
            else state->next += state->stride;
            return job;
        }
    };
    hooks.is_current = [state](const tst::solver::Job& job) {
        std::lock_guard lock(state->mutex);
        return state->active && !state->paused && !state->stop.load() &&
            job.identity.job_id == state->sequence &&
            job.identity.generation == state->epoch &&
            job.nonce >= state->first && static_cast<std::uint64_t>(job.nonce) < state->limit &&
            (static_cast<std::uint64_t>(job.nonce) - state->first) % state->stride == 0;
    };
    hooks.publish = [state](const tst::solver::Job& job, const tst::solver::Result& result) {
        struct Snapshot {
            bool valid = false;
            std::string header_hash;
            std::uint64_t epoch = 0, job_generation = 0, next_nonce = 0, graphs = 0, discarded = 0;
            std::uint32_t attempt = 0;
        } snapshot;
        {
            std::lock_guard lock(state->mutex);
            if (!state->active || state->paused || state->stop.load() ||
                job.identity.job_id != state->sequence ||
                job.identity.generation != state->epoch)
                return;
            const auto completed = result.statistics.graphs_completed
                ? result.statistics.graphs_completed : std::uint64_t{1};
            state->graphs_completed += completed;
            snapshot.valid = true;
            snapshot.header_hash = state->header_hash;
            snapshot.epoch = state->epoch;
            snapshot.job_generation = state->job_generation;
            snapshot.attempt = state->assigned_attempt;
            snapshot.next_nonce = state->next;
            snapshot.graphs = state->graphs_completed;
            snapshot.discarded = state->discarded_graphs;
        }
        if (!snapshot.valid) return;
        for (const auto& candidate : result.candidates) {
            if (candidate.identity != job.identity || candidate.nonce != job.nonce ||
                candidate.edges.size() != 32)
                continue;
            c2::IpcMessage message;
            message.kind = c2::IpcKind::candidate;
            message.device_id = state->device_id;
            message.worker_token = state->token;
            message.header_hash = snapshot.header_hash;
            message.epoch = snapshot.epoch;
            message.job_generation = snapshot.job_generation;
            message.attempt = snapshot.attempt;
            message.nonce = candidate.nonce;
            message.edges.assign(candidate.edges.begin(), candidate.edges.end());
            state->send(message);
        }
        c2::IpcMessage heartbeat;
        heartbeat.kind = c2::IpcKind::heartbeat;
        heartbeat.device_id = state->device_id;
        heartbeat.worker_token = state->token;
        heartbeat.epoch = snapshot.epoch;
        heartbeat.attempt = snapshot.attempt;
        heartbeat.next_nonce = snapshot.next_nonce;
        heartbeat.graphs_completed = snapshot.graphs;
        heartbeat.discarded_graphs = snapshot.discarded;
        heartbeat.board_joules = 0;
        heartbeat.energy_valid = false;
        state->send(heartbeat);
    };
    hooks.drop = [state](const tst::solver::Job&, const tst::solver::Result&) {
        struct Snapshot {
            bool send = false;
            std::string header_hash;
            std::uint64_t epoch = 0, job_generation = 0, next_nonce = 0, graphs = 0, discarded = 0;
            std::uint32_t attempt = 0;
        } snapshot;
        {
            std::lock_guard lock(state->mutex);
            if (state->stop.load() || state->stop_source.get_token().stop_requested()) return;
            ++state->discarded_graphs;
            snapshot.discarded = state->discarded_graphs;
            if (!state->active || state->paused || state->epoch == 0) return;
            snapshot.send = true;
            snapshot.header_hash = state->header_hash;
            snapshot.epoch = state->epoch;
            snapshot.job_generation = state->job_generation;
            snapshot.attempt = state->assigned_attempt;
            snapshot.next_nonce = state->next;
            snapshot.graphs = state->graphs_completed;
        }
        if (!snapshot.send) return;
        c2::IpcMessage heartbeat;
        heartbeat.kind = c2::IpcKind::heartbeat;
        heartbeat.device_id = state->device_id;
        heartbeat.worker_token = state->token;
        heartbeat.epoch = snapshot.epoch;
        heartbeat.attempt = snapshot.attempt;
        heartbeat.next_nonce = snapshot.next_nonce;
        heartbeat.graphs_completed = snapshot.graphs;
        heartbeat.discarded_graphs = snapshot.discarded;
        heartbeat.board_joules = 0;
        heartbeat.energy_valid = false;
        state->send(heartbeat);
    };

    int exit_code = 0;
    try {
        const std::string mem_mode = layout_mem_mode(effective_argc, effective_argv);
        auto pipeline = factory(cpu_workers, mem_mode, true);
        if (!pipeline) throw std::runtime_error("solver pipeline factory returned an empty pipeline");
        pipeline(hooks, std::nullopt, state->stop_source.get_token());
    } catch (const std::exception& error) {
        {
            std::lock_guard lock(state->mutex);
            if (!state->stop.load()) {
                c2::IpcMessage fault;
                fault.kind = c2::IpcKind::fault;
                fault.device_id = state->device_id;
                fault.worker_token = state->token;
                fault.code = "solver_fault";
                fault.message = error.what();
                state->send(fault);
                exit_code = 1;
            }
        }
        std::lock_guard lock(state->mutex);
        state->request_stop();
    }
    {
        std::lock_guard lock(state->mutex);
        state->request_stop();
    }
    reader.join();
    liveness.join();
    close_channel();
    if (state->faulted.load() && exit_code == 0) exit_code = 1;
    return exit_code;
}

} // namespace tst::constellation
