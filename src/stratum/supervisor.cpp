// SPDX-License-Identifier: GPL-3.0-or-later
#include "tst/supervisor.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <thread>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace tst::supervisor {
namespace {
using Clock = std::chrono::steady_clock;
std::atomic<std::uint64_t> heartbeat_sequence{0};

#if defined(_WIN32)
std::string to_utf8(const std::wstring& text) {
    if (text.empty()) return {};
    const auto size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                          nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(),
                        static_cast<int>(out.size()), nullptr, nullptr);
    return out;
}

std::wstring to_wide(const std::string& text) {
    if (text.empty()) return {};
    const auto size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                          nullptr, 0);
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(),
                        static_cast<int>(out.size()));
    return out;
}

std::wstring quote_argument(const std::wstring& argument) {
    if (argument.empty()) return L"\"\"";
    if (argument.find_first_of(L" \t\"") == std::wstring::npos) return argument;
    std::wstring out = L"\"";
    for (std::size_t i = 0; i < argument.size();) {
        std::size_t slashes = 0;
        while (i < argument.size() && argument[i] == L'\\') { ++slashes; ++i; }
        if (i == argument.size()) {
            out.append(slashes * 2, L'\\');
            break;
        }
        if (argument[i] == L'"') {
            out.append(slashes * 2 + 1, L'\\');
            out.push_back(L'"');
        } else {
            out.append(slashes, L'\\');
            out.push_back(argument[i]);
        }
        ++i;
    }
    out.push_back(L'"');
    return out;
}
#endif

struct Child {
#if defined(_WIN32)
    HANDLE process = nullptr;
#else
    pid_t pid = -1;
#endif
    Child() = default;
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;
    Child(Child&& other) noexcept {
#if defined(_WIN32)
        process = other.process;
        other.process = nullptr;
#else
        pid = other.pid;
        other.pid = -1;
#endif
    }
    ~Child() { terminate(); }

    bool running() const {
#if defined(_WIN32)
        return process != nullptr;
#else
        return pid > 0;
#endif
    }
    // -1 while running, otherwise the process exit code.
    int poll() {
#if defined(_WIN32)
        if (!process) return 127;
        if (WaitForSingleObject(process, 0) != WAIT_OBJECT_0) return -1;
        DWORD code = 127;
        GetExitCodeProcess(process, &code);
        CloseHandle(process);
        process = nullptr;
        return static_cast<int>(code);
#else
        if (pid <= 0) return 127;
        int status = 0;
        const auto result = waitpid(pid, &status, WNOHANG);
        if (result == 0) return -1;
        if (result < 0) {
            if (errno == EINTR) return -1;
            pid = -1;
            return 127;
        }
        pid = -1;
        if (WIFEXITED(status)) return WEXITSTATUS(status);
        if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
        return 127;
#endif
    }
    void terminate() {
#if defined(_WIN32)
        if (!process) return;
        TerminateProcess(process, 4);
        WaitForSingleObject(process, INFINITE);
        CloseHandle(process);
        process = nullptr;
#else
        if (pid <= 0) return;
        kill(pid, SIGKILL);
        int status = 0;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        pid = -1;
#endif
    }
};

Child spawn(const std::vector<std::string>& command) {
    Child child;
#if defined(_WIN32)
    std::wstring line;
    for (std::size_t i = 0; i < command.size(); ++i) {
        if (i) line.push_back(L' ');
        line += quote_argument(to_wide(command[i]));
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION info{};
    const auto executable = to_wide(command.front());
    if (!CreateProcessW(executable.c_str(), line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr,
                        &startup, &info)) {
        return child;
    }
    CloseHandle(info.hThread);
    child.process = info.hProcess;
#else
    std::vector<char*> argv;
    argv.reserve(command.size() + 1);
    for (const auto& argument : command)
        argv.push_back(const_cast<char*>(argument.c_str()));
    argv.push_back(nullptr);
    const auto pid = fork();
    if (pid == 0) {
        execv(argv[0], argv.data());
        _exit(127);
    }
    if (pid > 0) child.pid = pid;
#endif
    return child;
}

std::filesystem::file_time_type heartbeat_time(const std::string& path,
                                               std::filesystem::file_time_type fallback) {
    try { return std::filesystem::last_write_time(path); }
    catch (...) { return fallback; }
}

unsigned next_backoff(unsigned initial, unsigned maximum, unsigned restarts) {
    unsigned value = initial;
    while (restarts-- && value < maximum) value = value > maximum / 2 ? maximum : value * 2;
    return value;
}

void sleep_bounded(std::chrono::milliseconds duration, const std::function<bool()>& cancelled) {
    const auto until = Clock::now() + duration;
    while (Clock::now() < until) {
        if (cancelled && cancelled()) return;
        std::this_thread::sleep_for(std::min<std::chrono::milliseconds>(
            std::chrono::milliseconds(50), std::chrono::duration_cast<std::chrono::milliseconds>(until - Clock::now())));
    }
}
} // namespace

void heartbeat(std::string_view path) noexcept {
    try {
        std::ofstream file(std::string(path), std::ios::binary | std::ios::trunc);
        file << ++heartbeat_sequence << '\n';
    } catch (...) {
    }
}

bool stop_requested(std::string_view heartbeat_path) noexcept {
    try {
        std::error_code ignored;
        return std::filesystem::exists(std::string(heartbeat_path) + ".stop", ignored);
    } catch (...) {
        return false;
    }
}

std::string self_executable() {
#if defined(_WIN32)
    std::wstring buffer(32768, L'\0');
    const auto size = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (!size) return {};
    buffer.resize(size);
    return to_utf8(buffer);
#else
    try { return std::filesystem::read_symlink("/proc/self/exe").string(); }
    catch (...) { return {}; }
#endif
}

Outcome run(const std::vector<std::string>& command, std::string_view heartbeat_path,
            std::optional<std::uint64_t> duration_ms, std::string_view duration_flag,
            const Policy& policy, const std::function<bool()>& cancelled) {
    Outcome outcome;
    if (command.empty() || command.front().empty()) {
        outcome.reason = "empty command";
        return outcome;
    }
    const auto log = policy.log ? policy.log : [](std::string_view) {};
    const auto total_start = Clock::now();
    const auto elapsed_ms = [&] {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            Clock::now() - total_start).count());
    };
    const auto path = std::string(heartbeat_path);
    const auto stop_path = path + ".stop";
    const auto cancel = [&] {
        outcome.cancelled = true;
        outcome.exit_code = 130;
        outcome.reason = "cancelled";
        return outcome;
    };
    const auto gate = [&](bool running) { return policy.gate ? policy.gate(running) : Gate{}; };
    const auto stop_worker = [&](Child& child) {
        int code = -1;
        if (!path.empty()) {
            std::ofstream(stop_path).close();
            const auto until = Clock::now() + std::chrono::seconds(5);
            while (Clock::now() < until && (code = child.poll()) < 0)
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        child.terminate();
        std::error_code ignored;
        std::filesystem::remove(stop_path, ignored);
        return code < 0 ? 4 : code;
    };
    const auto report_worker = [&](int code) {
        if (policy.worker_stopped) policy.worker_stopped(code);
    };
    bool needs_restart = false;
    for (;;) {
        if (cancelled && cancelled()) return cancel();
        const auto elapsed = elapsed_ms();
        if (duration_ms && elapsed >= *duration_ms) {
            outcome.reason = "duration";
            return outcome;
        }
        const auto before = gate(false);
        if (before.action == Action::stop) {
            outcome.reason = before.reason;
            outcome.exit_code = before.exit_code;
            return outcome;
        }
        if (before.action == Action::pause) {
            if (needs_restart && outcome.restarts >= policy.max_restarts) {
                outcome.reason = "guardian_restart_limit";
                outcome.exit_code = 5;
                return outcome;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }
        if (needs_restart) {
            if (outcome.restarts >= policy.max_restarts) {
                outcome.reason = "guardian_restart_limit";
                outcome.exit_code = 5;
                return outcome;
            }
            ++outcome.restarts;
            needs_restart = false;
        }
        auto attempt = command;
        if (duration_ms) {
            const auto remaining = std::to_string(*duration_ms - elapsed);
            bool replaced = false;
            for (std::size_t i = 1; i + 1 < attempt.size(); ++i) {
                if (attempt[i] == duration_flag) {
                    attempt[i + 1] = remaining;
                    replaced = true;
                }
            }
            if (!replaced) {
                attempt.emplace_back(duration_flag);
                attempt.emplace_back(remaining);
            }
        }
        if (policy.prepare) policy.prepare(attempt, outcome.restarts);
        if (!path.empty()) heartbeat(path);
        auto last_heartbeat = heartbeat_time(path, std::filesystem::file_time_type::min());
        auto last_progress = Clock::now();
        auto child = spawn(attempt);
        if (!child.running()) {
            outcome.reason = "spawn_failed";
            outcome.exit_code = 3;
            return outcome;
        }
        int code = -1;
        bool hung = false;
        bool paused = false;
        for (;;) {
            if (cancelled && cancelled()) {
                report_worker(stop_worker(child));
                return cancel();
            }
            code = child.poll();
            if (code >= 0) break;
            const auto during = gate(true);
            if (during.action != Action::run) {
                code = stop_worker(child);
                if (during.action == Action::stop) {
                    report_worker(code);
                    outcome.reason = during.reason;
                    outcome.exit_code = during.exit_code;
                    return outcome;
                }
                // A clean pause does not look like user cancellation to the
                // supervisor. A timed-out stop falls through to fault recovery.
                paused = code == 130 || code == 0;
                break;
            }
            // Leave the child time to report and release resources after its deadline.
            const auto elapsed = elapsed_ms();
            if (duration_ms && elapsed >= *duration_ms && elapsed - *duration_ms >= 5000) {
                report_worker(stop_worker(child));
                outcome.reason = "duration";
                outcome.exit_code = 4;
                return outcome;
            }
            if (policy.timeout_ms) {
                const auto stamp = heartbeat_time(path, last_heartbeat);
                const auto now = Clock::now();
                if (stamp != last_heartbeat) {
                    last_heartbeat = stamp;
                    last_progress = now;
                }
                const auto stale = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_progress).count();
                if (stale > policy.timeout_ms) {
                    hung = true;
                    ++outcome.hangs;
                    log("{\"event\":\"watchdog\",\"action\":\"hang\",\"stall_ms\":" + std::to_string(stale) +
                        ",\"restart\":" + std::to_string(outcome.restarts) + "}");
                    child.terminate();
                    code = 4;
                    break;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        report_worker(code);
        if (paused) {
            needs_restart = true;
            outcome.exit_code = 0;
            continue;
        }
        outcome.exit_code = code;
        if ((code == 5 || code == 6) && policy.gate) {
            outcome.reason = code == 5 ? "guardian_device_fault" : "guardian_memory_fault";
            return outcome;
        }
        if (code == 7) {
            if (policy.max_solver_recoveries == 0 ||
                outcome.recoveries >= policy.max_solver_recoveries ||
                outcome.restarts >= policy.max_restarts) {
                outcome.reason = "solver_recovery_failed";
                outcome.exit_code = 7;
                log("{\"event\":\"watchdog\",\"action\":\"recovery_failed\",\"reason\":\"solver_recovery_failed\",\"attempts\":" +
                    std::to_string(outcome.recoveries) + "}");
                return outcome;
            }
            const auto attempt = ++outcome.recoveries;
            const auto cooldown = next_backoff(policy.solver_recovery_cooldown_initial_ms,
                policy.solver_recovery_cooldown_max_ms, attempt - 1);
            log("{\"event\":\"watchdog\",\"action\":\"solver_recovery\",\"attempt\":" +
                std::to_string(attempt) + ",\"max_attempts\":" +
                std::to_string(policy.max_solver_recoveries) + ",\"cooldown_ms\":" +
                std::to_string(cooldown) + ",\"reason\":\"productive_health_failed\"}");
            sleep_bounded(std::chrono::milliseconds(cooldown), cancelled);
            if (cancelled && cancelled()) return cancel();
            needs_restart = true;
            continue;
        }
        if (code == 0) { outcome.reason = "worker_exited"; return outcome; }
        if (code == 2) { outcome.reason = "configuration"; return outcome; }
        if (code == pools_exhausted_exit) {
            // A restart would hand every pool a fresh reconnect budget.
            outcome.reason = "pools_exhausted";
            outcome.exit_code = 3;
            return outcome;
        }
        if (code == 130) {
            outcome.cancelled = true;
            outcome.reason = "cancelled";
            return outcome;
        }
        const auto now = elapsed_ms();
        if ((duration_ms && now >= *duration_ms) || outcome.restarts >= policy.max_restarts) {
            outcome.reason = hung ? "hang_restart_limit" : "restart_limit";
            return outcome;
        }
        ++outcome.restarts;
        const auto backoff = next_backoff(policy.backoff_initial_ms, policy.backoff_max_ms, outcome.restarts - 1);
        log("{\"event\":\"watchdog\",\"action\":\"restart\",\"chip_exit\":" + std::to_string(code) +
            ",\"hang\":" + (hung ? "true" : "false") + ",\"restart\":" + std::to_string(outcome.restarts) +
            ",\"backoff_ms\":" + std::to_string(backoff) + ",\"remaining_ms\":" +
            (duration_ms ? std::to_string(*duration_ms - now) : "null") + "}");
        const auto delay = duration_ms ? std::min<std::uint64_t>(backoff, *duration_ms - now) : backoff;
        sleep_bounded(std::chrono::milliseconds(delay), cancelled);
    }
}
} // namespace tst::supervisor
