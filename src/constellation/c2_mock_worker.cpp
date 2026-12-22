// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/constellation_c2.hpp"
#include "tst/cuckaroo29s.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {

std::int64_t current_pid() {
#ifdef _WIN32
    return static_cast<std::int64_t>(_getpid());
#else
    return static_cast<std::int64_t>(::getpid());
#endif
}

void append_pid_file(const std::string& path) {
    if (path.empty()) return;
    std::ofstream file(tst::constellation::c2::path_from_utf8(path), std::ios::app);
    if (file) file << current_pid() << '\n';
}

#ifdef _WIN32
std::wstring mock_to_wide(std::string_view text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(),
        static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

std::wstring mock_quote_wide(std::wstring_view arg) {
    if (arg.empty()) return L"\"\"";
    if (arg.find_first_of(L" \t\"") == std::wstring_view::npos) return std::wstring(arg);
    std::wstring out = L"\"";
    for (std::size_t i = 0; i < arg.size();) {
        std::size_t slashes = 0;
        while (i < arg.size() && arg[i] == L'\\') { ++slashes; ++i; }
        if (i == arg.size()) {
            out.append(slashes * 2, L'\\');
            break;
        }
        if (arg[i] == L'"') {
            out.append(slashes * 2 + 1, L'\\');
            out.push_back(L'"');
        } else {
            out.append(slashes, L'\\');
            out.push_back(arg[i]);
        }
        ++i;
    }
    out.push_back(L'"');
    return out;
}

std::wstring self_module_path() {
    std::wstring buffer(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(),
        static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= buffer.size()) return {};
    buffer.resize(length);
    return buffer;
}

void spawn_child_mode(const std::string& mode, const std::string& child_pid_file,
                      DWORD extra_flags = 0) {
    const auto self = self_module_path();
    if (self.empty()) return;
    std::wstring command = mock_quote_wide(self);
    command += L" --mode ";
    command += mock_quote_wide(mock_to_wide(mode));
    if (!child_pid_file.empty()) {
        command += L" --child-pid-file ";
        command += mock_quote_wide(mock_to_wide(child_pid_file));
    }
    std::vector<wchar_t> mutable_command(command.begin(), command.end());
    mutable_command.push_back(L'\0');
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    if (CreateProcessW(self.c_str(), mutable_command.data(), nullptr, nullptr, FALSE,
                       CREATE_NO_WINDOW | extra_flags, nullptr, nullptr, &startup, &child)) {
        CloseHandle(child.hThread);
        CloseHandle(child.hProcess);
    }
}

bool try_breakaway(const std::string& child_pid_file) {
    const auto self = self_module_path();
    if (self.empty()) return false;
    std::wstring command = mock_quote_wide(self);
    command += L" --mode child-sleep";
    if (!child_pid_file.empty()) {
        command += L" --child-pid-file ";
        command += mock_quote_wide(mock_to_wide(child_pid_file));
    }
    std::vector<wchar_t> mutable_command(command.begin(), command.end());
    mutable_command.push_back(L'\0');
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    const bool created = CreateProcessW(self.c_str(), mutable_command.data(), nullptr, nullptr,
        FALSE, CREATE_NO_WINDOW | CREATE_BREAKAWAY_FROM_JOB, nullptr, nullptr,
        &startup, &child) != 0;
    if (created) {
        CloseHandle(child.hThread);
        CloseHandle(child.hProcess);
    }
    if (!child_pid_file.empty()) {
        std::ofstream file(tst::constellation::c2::path_from_utf8(child_pid_file),
                           std::ios::app);
        if (file) file << (created ? "breakaway=allowed\n" : "breakaway=denied\n");
    }
    return created;
}
#endif

bool load_proof_edges(const std::string& path, std::uint64_t& nonce_out, std::vector<std::uint32_t>& edges) {
    std::ifstream f(tst::constellation::c2::path_from_utf8(path));
    if (!f) return false;
    std::string l1, l2, l3;
    if (!std::getline(f, l1) || !std::getline(f, l2) || !std::getline(f, l3)) return false;
    nonce_out = std::stoull(l2);
    edges = tst::c29s::parse_proof(l3);
    return edges.size() == 32;
}

struct LivenessState {
    std::mutex mutex;
    std::condition_variable changed;
    std::atomic<bool> stop{false};
    bool have_assign = false;
    tst::constellation::c2::IpcMessage assign;
};

} // namespace

int main(int argc, char** argv) {
    using namespace tst::constellation::c2;

    std::vector<std::string> wide_args;
    std::vector<char*> wide_argv;
    int effective_argc = argc;
    char** effective_argv = argv;
#ifdef _WIN32
    wide_args = windows_command_line_utf8();
    if (!wide_args.empty()) {
        wide_argv.reserve(wide_args.size());
        for (auto& argument : wide_args) wide_argv.push_back(argument.data());
        effective_argc = static_cast<int>(wide_argv.size());
        effective_argv = wide_argv.data();
    }
#endif

    std::string device_id, uuid, token, mode = "normal", proof_file, proof_file_two;
    std::string child_pid_file;
    // queued-telemetry mode: after each assign's heartbeat is flushed to the
    // supervisor pipe, create "<path>.<epoch>" so a test can know the message
    // is queued without polling (and thereby consuming) the pipe.
    std::string sent_marker_file;
    std::uint32_t attempt = 0;
    unsigned liveness_interval_ms = 0;

    for (int i = 1; i + 1 < effective_argc; ++i) {
        const std::string_view key(effective_argv[i]);
        if (key == "--device-id") device_id = effective_argv[++i];
        else if (key == "--device-uuid") uuid = effective_argv[++i];
        else if (key == "--worker-token") token = effective_argv[++i];
        else if (key == "--attempt") attempt = static_cast<std::uint32_t>(std::stoul(effective_argv[++i]));
        else if (key == "--mode") mode = effective_argv[++i];
        else if (key == "--proof-file") proof_file = effective_argv[++i];
        else if (key == "--proof-file-two") proof_file_two = effective_argv[++i];
        else if (key == "--child-pid-file") child_pid_file = effective_argv[++i];
        else if (key == "--sent-marker-file") sent_marker_file = effective_argv[++i];
        else if (key == "--liveness-interval-ms") liveness_interval_ms = static_cast<unsigned>(std::stoul(effective_argv[++i]));
    }

    if (mode == "child-sleep") {
        append_pid_file(child_pid_file);
        std::this_thread::sleep_for(std::chrono::seconds(30));
        return 0;
    }
    if (mode == "child-spawn") {
        append_pid_file(child_pid_file);
#ifdef _WIN32
        spawn_child_mode("child-sleep", child_pid_file);
#endif
        std::this_thread::sleep_for(std::chrono::seconds(30));
        return 0;
    }
    if (mode == "breakaway") {
#ifdef _WIN32
        (void)try_breakaway(child_pid_file);
#endif
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        return 0;
    }

#ifdef _WIN32
    auto channel = std::make_shared<WorkerIpcChannel>();
    std::string channel_error;
    if (!WorkerIpcChannel::attach_inherited(*channel, channel_error)) return 4;
#endif

    std::mutex print_mutex;
    const auto send = [&](const IpcMessage& message) {
        const auto line = encode_ipc(message);
        if (line.empty()) return;
        std::lock_guard lock(print_mutex);
#ifdef _WIN32
        (void)channel->write_line(line, 500, [] { return false; });
#else
        std::cout << line << '\n' << std::flush;
#endif
    };

    if (mode == "crash-once-before-hello" && attempt == 1) return 77;
    if (mode == "pre-hello-heartbeat") {
        IpcMessage early;
        early.kind = IpcKind::heartbeat;
        early.device_id = device_id;
        early.worker_token = token;
        early.epoch = 1;
        early.attempt = attempt;
        early.next_nonce = 1;
        early.graphs_completed = 1;
        send(early);
    }

    IpcMessage hello;
    hello.kind = IpcKind::hello;
    hello.device_id = device_id;
    hello.uuid = uuid;
    hello.worker_token = token;
    hello.attempt = attempt;
    hello.pid = current_pid();
    send(hello);

    if (mode == "hang") {
        std::this_thread::sleep_for(std::chrono::seconds(10));
        return 0;
    }
    if (mode == "fragment-frames") {
#ifdef _WIN32
        IpcMessage first;
        first.kind = IpcKind::liveness;
        first.device_id = device_id;
        first.worker_token = token;
        first.pid = current_pid();
        first.message = "fragment-one";
        IpcMessage second = first;
        second.message = "fragment-two";
        const auto line1 = encode_ipc(first);
        const auto line2 = encode_ipc(second);
        const std::string combined = line1 + "\n" + line2 + "\n";
        const std::size_t split = line1.size() / 2;
        (void)channel->write_raw(combined.substr(0, split), 500, [] { return false; });
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        (void)channel->write_raw(combined.substr(split), 500, [] { return false; });
#endif
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        return 0;
    }
    if (mode == "oversized-frame") {
#ifdef _WIN32
        std::string huge(kMaxIpcFrameBytes + 100, 'x');
        huge.push_back('\n');
        (void)channel->write_raw(huge, 500, [] { return false; });
#endif
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        return 0;
    }
    if (mode == "malformed-frame") {
#ifdef _WIN32
        (void)channel->write_raw("{bad json\n", 500, [] { return false; });
        IpcMessage valid;
        valid.kind = IpcKind::liveness;
        valid.device_id = device_id;
        valid.worker_token = token;
        valid.pid = current_pid();
        valid.message = "after-malformed";
        send(valid);
#endif
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        return 0;
    }
    if (mode == "flood-output") {
#ifdef _WIN32
        for (int i = 0; i < 100; ++i) {
            IpcMessage message;
            message.kind = IpcKind::liveness;
            message.device_id = device_id;
            message.worker_token = token;
            message.pid = current_pid();
            message.message = std::string(8000, 'x');
            const auto line = encode_ipc(message);
            if (line.size() > kMaxIpcFrameBytes) break;
            if (!channel->write_line(line, 200, [] { return false; })) break;
        }
#endif
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        return 0;
    }
    if (mode == "hung-reader") {
#ifdef _WIN32
        channel->close_input();
#else
        ::close(STDIN_FILENO);
#endif
        std::this_thread::sleep_for(std::chrono::seconds(5));
        return 0;
    }
    if (mode == "stall-reader") {
        std::this_thread::sleep_for(std::chrono::seconds(10));
        return 0;
    }
    if (mode == "descendant") {
#ifdef _WIN32
        spawn_child_mode("child-spawn", child_pid_file);
#else
        if (::fork() == 0) {
            std::this_thread::sleep_for(std::chrono::seconds(30));
            return 0;
        }
#endif
    }

    auto liveness_state = std::make_shared<LivenessState>();
    std::thread liveness_thread;
    if (liveness_interval_ms > 0 && mode != "silent") {
        const auto interval = std::chrono::milliseconds(liveness_interval_ms);
        liveness_thread = std::thread([liveness_state, mode, device_id, token, interval, &send] {
            std::unique_lock lock(liveness_state->mutex);
            while (!liveness_state->stop.load()) {
                const auto deadline = std::chrono::steady_clock::now() + interval;
                liveness_state->changed.wait_until(lock, deadline, [&] {
                    return liveness_state->stop.load();
                });
                if (liveness_state->stop.load()) break;
                IpcMessage msg;
                msg.device_id = device_id;
                msg.worker_token = token;
                msg.pid = current_pid();
                if (mode == "repeat-progress") {
                    if (!liveness_state->have_assign) continue;
                    msg.kind = IpcKind::heartbeat;
                    msg.header_hash = liveness_state->assign.header_hash;
                    msg.epoch = liveness_state->assign.epoch;
                    msg.job_generation = liveness_state->assign.job_generation;
                    msg.attempt = liveness_state->assign.attempt;
                    msg.next_nonce = liveness_state->assign.next_nonce;
                    msg.graphs_completed = 1;
                } else {
                    msg.kind = IpcKind::liveness;
                }
                IpcMessage late;
                bool send_late = false;
                if (mode == "late-epoch-stall" && liveness_state->have_assign &&
                    liveness_state->assign.epoch > 1) {
                    late.kind = IpcKind::heartbeat;
                    late.device_id = device_id;
                    late.worker_token = token;
                    late.header_hash = liveness_state->assign.header_hash;
                    late.epoch = liveness_state->assign.epoch - 1;
                    late.job_generation = liveness_state->assign.job_generation > 1
                        ? liveness_state->assign.job_generation - 1
                        : liveness_state->assign.job_generation;
                    late.attempt = liveness_state->assign.attempt;
                    late.next_nonce = liveness_state->assign.next_nonce;
                    late.graphs_completed = 1;
                    send_late = true;
                }
                lock.unlock();
                send(msg);
                if (send_late) send(late);
                lock.lock();
            }
        });
    }
    const auto stop_liveness = [&] {
        {
            std::lock_guard lock(liveness_state->mutex);
            liveness_state->stop.store(true);
        }
        liveness_state->changed.notify_all();
        if (liveness_thread.joinable()) liveness_thread.join();
    };

#ifdef _WIN32
    std::vector<std::string> line_queue;
    std::size_t line_index = 0;
    const auto next_line = [&](std::string& line) -> int {
        if (line_index < line_queue.size()) {
            line = std::move(line_queue[line_index++]);
            return 1;
        }
        line_queue.clear();
        line_index = 0;
        const auto status = channel->read_lines(line_queue, 100, [] { return false; });
        if (status == WorkerIpcChannel::ReadStatus::eof ||
            status == WorkerIpcChannel::ReadStatus::error ||
            status == WorkerIpcChannel::ReadStatus::cancelled) return -1;
        if (status == WorkerIpcChannel::ReadStatus::timeout || line_queue.empty()) return 0;
        line = std::move(line_queue[line_index++]);
        return 1;
    };
#else
    const auto next_line = [&](std::string& line) -> int {
        if (std::getline(std::cin, line)) return 1;
        return -1;
    };
#endif

    bool paused = false;
    std::optional<IpcMessage> previous_progress;
    std::optional<IpcMessage> previous_assign;
    std::string line;
    while (true) {
        const int read_status = next_line(line);
        if (read_status < 0) break;
        if (read_status == 0) continue;
        IpcMessage msg;
        std::string err;
        if (!decode_ipc(line, msg, err)) continue;
        if (msg.kind == IpcKind::stop) {
            stop_liveness();
            return 0;
        }
        if (msg.kind == IpcKind::pause) {
            paused = true;
            continue;
        }
        if (msg.kind == IpcKind::resume) {
            paused = false;
            continue;
        }
        if (msg.kind == IpcKind::assign) {
            if (mode == "crash" && attempt == 0) {
                stop_liveness();
                return 42;
            }
            if (mode == "silent" || mode == "stalled") {
                continue;
            }
            if (mode == "repeat-progress" || mode == "late-epoch-stall") {
                {
                    std::lock_guard lock(liveness_state->mutex);
                    liveness_state->assign = msg;
                    liveness_state->assign.worker_token = token;
                    liveness_state->have_assign = true;
                }
                liveness_state->changed.notify_all();
                continue;
            }
            if (mode == "stale-progress") {
                IpcMessage stale_hb;
                stale_hb.kind = IpcKind::heartbeat;
                stale_hb.device_id = device_id;
                stale_hb.worker_token = "stale-" + token;
                stale_hb.epoch = msg.epoch;
                stale_hb.attempt = msg.attempt;
                stale_hb.next_nonce = msg.next_nonce;
                stale_hb.graphs_completed = 1;
                send(stale_hb);
                IpcMessage stale_cand;
                stale_cand.kind = IpcKind::candidate;
                stale_cand.device_id = device_id;
                stale_cand.worker_token = "stale-" + token;
                stale_cand.header_hash = msg.header_hash;
                stale_cand.epoch = msg.epoch;
                stale_cand.job_generation = msg.job_generation;
                stale_cand.attempt = msg.attempt;
                stale_cand.nonce = msg.first;
                send(stale_cand);
                continue;
            }
            if (mode == "mismatch-telemetry") {
                IpcMessage bad;
                bad.kind = IpcKind::heartbeat;
                bad.device_id = "spoofed-gpu";
                bad.worker_token = token;
                bad.epoch = msg.epoch;
                bad.attempt = msg.attempt;
                bad.next_nonce = msg.next_nonce;
                bad.graphs_completed = 1;
                send(bad);
                bad.device_id = device_id;
                bad.worker_token = "wrong-" + token;
                send(bad);
                bad.worker_token = token;
                bad.attempt = msg.attempt + 1;
                send(bad);
                bad.attempt = msg.attempt;
                bad.graphs_completed = 1;
                send(bad);
                continue;
            }
            if (mode == "stale-candidate-fields") {
                const auto send_candidate = [&](std::string header_hash, std::uint64_t epoch,
                                                std::uint64_t generation, std::uint32_t attempt_no) {
                    IpcMessage cand;
                    cand.kind = IpcKind::candidate;
                    cand.device_id = device_id;
                    cand.worker_token = token;
                    cand.header_hash = std::move(header_hash);
                    cand.epoch = epoch;
                    cand.job_generation = generation;
                    cand.attempt = attempt_no;
                    cand.nonce = msg.first;
                    send(cand);
                };
                send_candidate(msg.header_hash, msg.epoch + 1, msg.job_generation, msg.attempt);
                send_candidate(msg.header_hash + "x", msg.epoch, msg.job_generation, msg.attempt);
                send_candidate(msg.header_hash, msg.epoch, msg.job_generation + 1, msg.attempt);
                send_candidate(msg.header_hash, msg.epoch, msg.job_generation, msg.attempt + 1);
                IpcMessage hb;
                hb.kind = IpcKind::heartbeat;
                hb.device_id = device_id;
                hb.worker_token = token;
                hb.epoch = msg.epoch;
                hb.attempt = msg.attempt;
                hb.next_nonce = msg.next_nonce;
                hb.graphs_completed = 1;
                send(hb);
                continue;
            }
            if (mode == "queued-telemetry") {
                IpcMessage hb;
                hb.kind = IpcKind::heartbeat;
                hb.device_id = device_id;
                hb.worker_token = token;
                hb.header_hash = msg.header_hash;
                hb.epoch = msg.epoch;
                hb.job_generation = msg.job_generation;
                hb.attempt = msg.attempt;
                hb.next_nonce = msg.next_nonce;
                hb.graphs_completed = 1;
                send(hb);
                if (!sent_marker_file.empty()) {
                    std::ofstream marker(sent_marker_file + "." + std::to_string(msg.epoch));
                    marker << msg.epoch << '\n';
                }
                continue;
            }
            if (mode == "previous-epoch-candidate") {
                if (previous_assign) {
                    IpcMessage old_hb;
                    old_hb.kind = IpcKind::heartbeat;
                    old_hb.device_id = device_id;
                    old_hb.worker_token = token;
                    old_hb.header_hash = previous_assign->header_hash;
                    old_hb.epoch = previous_assign->epoch;
                    old_hb.job_generation = previous_assign->job_generation;
                    old_hb.attempt = previous_assign->attempt;
                    old_hb.next_nonce = previous_assign->next_nonce;
                    old_hb.graphs_completed = 1;
                    send(old_hb);
                    std::vector<std::uint32_t> edges;
                    std::uint64_t proof_nonce = previous_assign->first;
                    if (!proof_file.empty()) load_proof_edges(proof_file, proof_nonce, edges);
                    IpcMessage old_cand;
                    old_cand.kind = IpcKind::candidate;
                    old_cand.device_id = device_id;
                    old_cand.worker_token = token;
                    old_cand.header_hash = previous_assign->header_hash;
                    old_cand.epoch = previous_assign->epoch;
                    old_cand.job_generation = previous_assign->job_generation;
                    old_cand.attempt = previous_assign->attempt;
                    old_cand.nonce = proof_nonce;
                    old_cand.edges = edges;
                    old_cand.proof_hash = edges.empty() ? 0 : compute_proof_hash(edges);
                    send(old_cand);
                }
                previous_assign = msg;
                IpcMessage hb;
                hb.kind = IpcKind::heartbeat;
                hb.device_id = device_id;
                hb.worker_token = token;
                hb.epoch = msg.epoch;
                hb.attempt = msg.attempt;
                hb.next_nonce = msg.next_nonce;
                hb.graphs_completed = 1;
                send(hb);
                continue;
            }

            IpcMessage hb;
            hb.kind = IpcKind::heartbeat;
            hb.device_id = device_id;
            hb.worker_token = token;
            hb.epoch = msg.epoch;
            hb.attempt = msg.attempt;
            hb.next_nonce = (mode == "cursor-step") ? (msg.next_nonce + msg.stride) : msg.next_nonce;
            hb.graphs_completed = 1;
            hb.board_joules = 120;
            hb.energy_valid = true;
            if (mode == "accounting-churn") {
                if (previous_progress && previous_progress->epoch != hb.epoch) {
                    // Delayed old-epoch progress must be rejected. The worker's
                    // current-epoch discard counter reports the superseded work.
                    auto late = *previous_progress;
                    ++late.graphs_completed;
                    send(late);
                    hb.discarded_graphs = 1;
                }
                send(hb);
                send(hb); // Repeated assignment counters are idempotent.
                previous_progress = hb;
                continue;
            }
            send(hb);

            if (mode == "close-stdin-after-assign") {
                stop_liveness();
#ifdef _WIN32
                channel->close_input();
#else
                ::close(STDIN_FILENO);
#endif
                std::this_thread::sleep_for(std::chrono::seconds(5));
                return 0;
            }

            if (mode == "delay-candidate") {
                std::this_thread::sleep_for(std::chrono::milliseconds(400));
            }

            if (mode == "cursor-regress") {
                IpcMessage bad_hb = hb;
                bad_hb.next_nonce = msg.first;
                send(bad_hb);
                IpcMessage ooc_hb = hb;
                ooc_hb.next_nonce = msg.first + 1;
                send(ooc_hb);
            }

            if (paused) continue;

            std::vector<std::uint32_t> edges;
            std::uint64_t proof_nonce = msg.first;
            if (!proof_file.empty()) {
                load_proof_edges(proof_file, proof_nonce, edges);
            }
            const auto in_assign_class = [&](std::uint64_t nonce) {
                return nonce >= msg.first && nonce < msg.limit &&
                    (nonce - msg.first) % msg.stride == 0;
            };
            if (!proof_file_two.empty() && !in_assign_class(proof_nonce)) {
                std::uint64_t second_nonce = msg.first;
                std::vector<std::uint32_t> second_edges;
                if (load_proof_edges(proof_file_two, second_nonce, second_edges) &&
                    in_assign_class(second_nonce)) {
                    proof_nonce = second_nonce;
                    edges = std::move(second_edges);
                }
            }

            IpcMessage cand;
            cand.kind = IpcKind::candidate;
            cand.device_id = (mode == "spoof-device") ? "spoofed-gpu" : device_id;
            cand.worker_token = token;
            cand.header_hash = msg.header_hash;
            cand.epoch = msg.epoch;
            cand.job_generation = msg.job_generation;
            cand.attempt = msg.attempt;
            cand.nonce = (mode == "out-of-class") ? (msg.first + 1) : proof_nonce;
            cand.edges = edges;
            std::uint64_t mock_proof_id = 1000ULL + attempt;
            for (const char ch : device_id) {
                mock_proof_id = mock_proof_id * 131ULL + static_cast<unsigned char>(ch);
            }
            cand.proof_hash = edges.empty() ? mock_proof_id : compute_proof_hash(edges);
            send(cand);

            if (mode == "duplicate") {
                send(cand);
            }
        }
    }
    stop_liveness();
    return 0;
}
