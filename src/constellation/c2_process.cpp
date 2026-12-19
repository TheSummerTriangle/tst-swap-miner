// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/constellation_c2.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <fstream>
#include <mutex>
#include <sstream>
#include <system_error>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace tst::constellation::c2 {
namespace {

#ifdef _WIN32
std::wstring to_wide(std::string_view text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                         static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    if (MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                            out.data(), size) <= 0)
        return {};
    return out;
}

std::string to_utf8(std::wstring_view text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(),
                                         static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string out(static_cast<std::size_t>(size), '\0');
    if (WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                            out.data(), size, nullptr, nullptr) <= 0)
        return {};
    return out;
}
#endif

std::string upper_ascii(std::string_view text) {
    std::string out(text);
    for (auto& ch : out) {
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    }
    return out;
}

#ifndef _WIN32
std::once_flag g_sigpipe_once;
void ensure_sigpipe_ignored() {
    std::call_once(g_sigpipe_once, [] { std::signal(SIGPIPE, SIG_IGN); });
}

std::uint64_t read_proc_start_ticks(pid_t pid) {
    std::ifstream f("/proc/" + std::to_string(static_cast<long long>(pid)) + "/stat");
    if (!f) return 0;
    std::string line;
    if (!std::getline(f, line)) return 0;
    const auto rparen = line.rfind(')');
    if (rparen == std::string::npos || rparen + 2 >= line.size()) return 0;
    std::istringstream rest(line.substr(rparen + 2));
    std::string token;
    // Field 3 is state (index 0 after ") "), field 22 is starttime (index 19 after ") ").
    for (int i = 0; i < 20; ++i) {
        if (!(rest >> token)) return 0;
    }
    try {
        return std::stoull(token);
    } catch (...) {
        return 0;
    }
}
#endif

} // namespace

std::vector<std::pair<std::string, std::string>> WorkerProcess::merge_env(
    const std::vector<std::pair<std::string, std::string>>& base,
    const std::map<std::string, std::string>& overrides) {
    struct Entry {
        std::string key;
        std::string value;
    };
    std::map<std::string, Entry> merged;
    for (const auto& [k, v] : base) {
        merged[upper_ascii(k)] = Entry{k, v};
    }
    for (const auto& [k, v] : overrides) {
        merged[upper_ascii(k)] = Entry{k, v};
    }
    std::vector<std::pair<std::string, std::string>> out;
    out.reserve(merged.size());
    for (auto& [upper, entry] : merged) {
        (void)upper;
        out.emplace_back(std::move(entry.key), std::move(entry.value));
    }
    return out;
}

std::string WorkerProcess::quote_windows_arg(std::string_view arg) {
    if (arg.empty()) return "\"\"";
    if (arg.find_first_of(" \t\"") == std::string_view::npos) return std::string(arg);
    std::string out = "\"";
    for (std::size_t i = 0; i < arg.size();) {
        std::size_t slashes = 0;
        while (i < arg.size() && arg[i] == '\\') { ++slashes; ++i; }
        if (i == arg.size()) {
            out.append(slashes * 2, '\\');
            break;
        }
        if (arg[i] == '"') {
            out.append(slashes * 2 + 1, '\\');
            out.push_back('"');
        } else {
            out.append(slashes, '\\');
            out.push_back(arg[i]);
        }
        ++i;
    }
    out.push_back('"');
    return out;
}

struct WorkerProcess::Impl {
#ifdef _WIN32
    HANDLE process = nullptr;
    HANDLE job = nullptr;
    HANDLE stdin_write = nullptr;
    HANDLE stdout_read = nullptr;
    HANDLE cancel_event = nullptr;
    HANDLE write_event = nullptr;
    HANDLE read_event = nullptr;
    OVERLAPPED write_ov{};
    OVERLAPPED read_ov{};
    bool read_pending = false;
    std::array<char, 4096> read_chunk{};
    std::mutex write_mutex;
    DWORD pid_val = 0;
#else
    pid_t pid_val = -1;
    pid_t pgid_val = -1;
    int stdin_write = -1;
    int stdout_read = -1;
#endif
    std::string read_buffer;
    bool eof_reached = false;

    void close_pipes() noexcept {
#ifdef _WIN32
        if (stdin_write) {
            CancelIoEx(stdin_write, nullptr);
            CloseHandle(stdin_write);
            stdin_write = nullptr;
        }
        if (stdout_read) {
            CancelIoEx(stdout_read, nullptr);
            CloseHandle(stdout_read);
            stdout_read = nullptr;
        }
        read_pending = false;
#else
        if (stdin_write >= 0) { ::close(stdin_write); stdin_write = -1; }
        if (stdout_read >= 0) { ::close(stdout_read); stdout_read = -1; }
#endif
    }
#ifdef _WIN32
    void close_events() noexcept {
        if (cancel_event) { CloseHandle(cancel_event); cancel_event = nullptr; }
        if (write_event) { CloseHandle(write_event); write_event = nullptr; }
        if (read_event) { CloseHandle(read_event); read_event = nullptr; }
    }
    ~Impl() {
        if (process) {
            // Closing the Job Object with KILL_ON_JOB_CLOSE also removes any
            // descendants if the caller forgot to terminate.
            if (job) {
                TerminateJobObject(job, 1);
                WaitForSingleObject(process, 1000);
            } else {
                TerminateProcess(process, 1);
                WaitForSingleObject(process, 1000);
            }
            CloseHandle(process);
            process = nullptr;
        }
        if (job) { CloseHandle(job); job = nullptr; }
        close_pipes();
        close_events();
    }
#endif
};

WorkerProcess::WorkerProcess() = default;

WorkerProcess::~WorkerProcess() {
    if (impl_) terminate(500);
}

WorkerProcess::WorkerProcess(WorkerProcess&&) noexcept = default;
WorkerProcess& WorkerProcess::operator=(WorkerProcess&& other) noexcept {
    if (this != &other) {
        if (impl_) terminate(500);
        impl_ = std::move(other.impl_);
    }
    return *this;
}

bool WorkerProcess::running() const noexcept {
#ifdef _WIN32
    return impl_ && impl_->process != nullptr;
#else
    return impl_ && impl_->pid_val > 0;
#endif
}

std::int64_t WorkerProcess::pid() const noexcept {
    if (!impl_) return 0;
    return static_cast<std::int64_t>(impl_->pid_val);
}

#ifdef _WIN32
namespace {

constexpr DWORD kIpcPipeBufferBytes = 32 * 1024;
constexpr unsigned kIpcCancelReapMs = 1000;
#ifndef PIPE_REJECT_REMOTE_CLIENTS
#define PIPE_REJECT_REMOTE_CLIENTS 0x00000008
#endif

std::atomic<std::uint64_t> g_win_pipe_counter{1};

std::string win_error_text(DWORD code) {
    return std::system_category().message(static_cast<int>(code));
}

bool utf8_arg_to_wide(std::string_view text, std::wstring& out) {
    out.clear();
    if (text.empty()) return true;
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                         static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) return false;
    out.resize(static_cast<std::size_t>(size));
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                               static_cast<int>(text.size()), out.data(), size) > 0;
}

std::wstring quote_wide_arg(std::wstring_view arg) {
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

std::wstring build_unicode_env_block(const std::map<std::string, std::string>& overrides) {
    std::vector<std::pair<std::string, std::string>> base;
    if (LPWCH raw = GetEnvironmentStringsW()) {
        for (const wchar_t* cur = raw; *cur != L'\0';) {
            const std::wstring_view entry(cur);
            cur += entry.size() + 1;
            const auto eq = entry.find(L'=');
            if (eq == std::wstring_view::npos || eq == 0) continue;
            base.emplace_back(to_utf8(entry.substr(0, eq)), to_utf8(entry.substr(eq + 1)));
        }
        FreeEnvironmentStringsW(raw);
    }
    const auto merged = WorkerProcess::merge_env(base, overrides);
    std::wstring block;
    for (const auto& [k, v] : merged) {
        const auto key = to_wide(k);
        const auto value = to_wide(v);
        if (key.empty()) continue;
        block += key;
        block.push_back(L'=');
        block += value;
        block.push_back(L'\0');
    }
    block.push_back(L'\0');
    return block;
}

void cancel_and_reap(HANDLE handle, OVERLAPPED& ov, HANDLE event) noexcept {
    if (!handle || !event) return;
    CancelIoEx(handle, &ov);
    if (WaitForSingleObject(event, kIpcCancelReapMs) == WAIT_OBJECT_0) {
        DWORD ignored = 0;
        (void)GetOverlappedResult(handle, &ov, &ignored, FALSE);
    }
}


bool write_pipe_all(HANDLE pipe, std::string_view frame, OVERLAPPED& ov, HANDLE event,
                    HANDLE cancel_event, unsigned timeout_ms,
                    const std::function<bool()>& cancelled) {
    if (!pipe || !event) return false;
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    std::size_t offset = 0;
    while (offset < frame.size()) {
        if (cancelled && cancelled()) return false;
        if (cancel_event && WaitForSingleObject(cancel_event, 0) == WAIT_OBJECT_0) return false;
        ResetEvent(event);
        ZeroMemory(&ov, sizeof(ov));
        ov.hEvent = event;
        DWORD written = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(frame.size() - offset, 65536));
        BOOL ok = WriteFile(pipe, frame.data() + offset, chunk, &written, &ov);
        if (!ok) {
            const DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) return false;
            for (;;) {
                if (cancelled && cancelled()) {
                    cancel_and_reap(pipe, ov, event);
                    return false;
                }
                if (cancel_event && WaitForSingleObject(cancel_event, 0) == WAIT_OBJECT_0) {
                    cancel_and_reap(pipe, ov, event);
                    return false;
                }
                const ULONGLONG now = GetTickCount64();
                if (now >= deadline) {
                    cancel_and_reap(pipe, ov, event);
                    return false;
                }
                const DWORD slice = static_cast<DWORD>(std::min<ULONGLONG>(
                    deadline - now, cancelled ? 50ULL : 0x7fffffffULL));
                HANDLE handles[2] = {event, cancel_event};
                const DWORD count = cancel_event ? 2 : 1;
                const DWORD wait = WaitForMultipleObjects(count, handles, FALSE, slice);
                if (wait == WAIT_OBJECT_0) {
                    ok = GetOverlappedResult(pipe, &ov, &written, FALSE);
                    if (!ok) return false;
                    break;
                }
                if (cancel_event && wait == WAIT_OBJECT_0 + 1) {
                    cancel_and_reap(pipe, ov, event);
                    return false;
                }
                if (wait == WAIT_TIMEOUT) {
                    if (!cancelled) {
                        cancel_and_reap(pipe, ov, event);
                        return false;
                    }
                    continue;
                }
                cancel_and_reap(pipe, ov, event);
                return false;
            }
        }
        if (written == 0) return false;
        offset += written;
    }
    return true;
}


bool create_pipe_pair(const std::wstring& suffix, bool supervisor_writes,
                      HANDLE& server, HANDLE& client, std::string& error) {
    const std::wstring name = L"\\\\.\\pipe\\tst-c2-" +
        std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(GetTickCount64()) + L"-" +
        std::to_wstring(g_win_pipe_counter.fetch_add(1, std::memory_order_relaxed)) +
        suffix;
    const DWORD access = supervisor_writes ? PIPE_ACCESS_OUTBOUND : PIPE_ACCESS_INBOUND;
    server = CreateNamedPipeW(name.c_str(),
        access | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, kIpcPipeBufferBytes, kIpcPipeBufferBytes, 0, nullptr);
    if (server == INVALID_HANDLE_VALUE) {
        server = nullptr;
        error = "CreateNamedPipeW failed: " + win_error_text(GetLastError());
        return false;
    }
    HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!event) {
        error = "cannot create pipe connect event: " + win_error_text(GetLastError());
        CloseHandle(server);
        server = nullptr;
        return false;
    }
    OVERLAPPED ov{};
    ov.hEvent = event;
    BOOL connected = ConnectNamedPipe(server, &ov);
    DWORD connect_error = connected ? 0 : GetLastError();
    if (!connected && connect_error != ERROR_IO_PENDING &&
        connect_error != ERROR_PIPE_CONNECTED) {
        error = "ConnectNamedPipe failed: " + win_error_text(connect_error);
        CloseHandle(event);
        CloseHandle(server);
        server = nullptr;
        return false;
    }
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    client = CreateFileW(name.c_str(),
        supervisor_writes ? GENERIC_READ : GENERIC_WRITE,
        0, &sa, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (client == INVALID_HANDLE_VALUE) {
        client = nullptr;
        error = "CreateFileW for worker IPC pipe failed: " + win_error_text(GetLastError());
        if (connected == FALSE && connect_error == ERROR_IO_PENDING) {
            CancelIoEx(server, &ov);
        }
        CloseHandle(event);
        CloseHandle(server);
        server = nullptr;
        return false;
    }
    if (!connected && connect_error == ERROR_IO_PENDING) {
        if (WaitForSingleObject(event, 5000) != WAIT_OBJECT_0) {
            CancelIoEx(server, &ov);
            CloseHandle(event);
            CloseHandle(client);
            client = nullptr;
            CloseHandle(server);
            server = nullptr;
            error = "named pipe client connection timed out";
            return false;
        }
        DWORD ignored = 0;
        if (!GetOverlappedResult(server, &ov, &ignored, FALSE)) {
            error = "named pipe connection failed: " + win_error_text(GetLastError());
            CloseHandle(event);
            CloseHandle(client);
            client = nullptr;
            CloseHandle(server);
            server = nullptr;
            return false;
        }
    }
    CloseHandle(event);
    if (!SetHandleInformation(client, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)) {
        error = "cannot mark worker IPC handle inheritable: " + win_error_text(GetLastError());
        CloseHandle(client);
        client = nullptr;
        CloseHandle(server);
        server = nullptr;
        return false;
    }
    return true;
}

HANDLE open_nul_handle(bool input, std::string& error) {
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE h = CreateFileW(L"NUL",
        input ? GENERIC_READ : GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        error = "cannot open NUL handle for worker stdio: " + win_error_text(GetLastError());
        return nullptr;
    }
    if (!SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)) {
        error = "cannot mark NUL handle inheritable: " + win_error_text(GetLastError());
        CloseHandle(h);
        return nullptr;
    }
    return h;
}

struct AttributeListGuard {
    LPPROC_THREAD_ATTRIBUTE_LIST list = nullptr;
    ~AttributeListGuard() {
        if (list) DeleteProcThreadAttributeList(list);
    }
};

} // namespace

bool WorkerProcess::spawn(const ProcessLaunch& launch, WorkerProcess& out, std::string& error) {
    if constexpr (!kWindowsC2ExecutionEnabled) {
        error = "Windows C2 process runtime is disabled pending native Windows qualification";
        return false;
    }
    if (launch.executable.empty()) {
        error = "worker executable path is empty";
        return false;
    }
    std::wstring exe_input;
    if (!utf8_arg_to_wide(launch.executable, exe_input)) {
        error = "worker executable path is not valid UTF-8";
        return false;
    }
    std::wstring exe_wide(32768, L'\0');
    const DWORD exe_len = GetFullPathNameW(exe_input.c_str(),
        static_cast<DWORD>(exe_wide.size()), exe_wide.data(), nullptr);
    if (exe_len == 0 || exe_len >= exe_wide.size()) {
        error = "cannot resolve worker executable path: " + win_error_text(GetLastError());
        return false;
    }
    exe_wide.resize(exe_len);
    const DWORD attrs = GetFileAttributesW(exe_wide.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        error = "worker executable not found: " + launch.executable;
        return false;
    }

    std::vector<std::wstring> wide_args;
    wide_args.reserve(launch.args.size());
    for (const auto& arg : launch.args) {
        std::wstring wide;
        if (!utf8_arg_to_wide(arg, wide)) {
            error = "worker argument is not valid UTF-8";
            return false;
        }
        wide_args.push_back(std::move(wide));
    }
    std::wstring command_line = quote_wide_arg(exe_wide);
    for (const auto& arg : wide_args) {
        command_line.push_back(L' ');
        command_line += quote_wide_arg(arg);
    }

    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) {
        error = "CreateJobObjectW failed: " + win_error_text(GetLastError());
        return false;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
        JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
        error = "SetInformationJobObject failed: " + win_error_text(GetLastError());
        CloseHandle(job);
        return false;
    }

    HANDLE in_server = nullptr, in_client = nullptr;
    HANDLE out_server = nullptr, out_client = nullptr;
    HANDLE nul_in = nullptr, nul_out = nullptr, nul_err = nullptr;
    HANDLE process_handle = nullptr;
    bool process_created = false;
    bool job_assigned = false;
    auto cleanup = [&]() noexcept {
        if (in_client) { CloseHandle(in_client); in_client = nullptr; }
        if (out_client) { CloseHandle(out_client); out_client = nullptr; }
        if (nul_in) { CloseHandle(nul_in); nul_in = nullptr; }
        if (nul_out) { CloseHandle(nul_out); nul_out = nullptr; }
        if (nul_err) { CloseHandle(nul_err); nul_err = nullptr; }
        if (process_created && process_handle) {
            if (job_assigned) {
                TerminateJobObject(job, 1);
                WaitForSingleObject(process_handle, 1000);
            } else {
                TerminateProcess(process_handle, 1);
                WaitForSingleObject(process_handle, 1000);
            }
        }
        if (process_handle) { CloseHandle(process_handle); process_handle = nullptr; }
        if (in_server) { CloseHandle(in_server); in_server = nullptr; }
        if (out_server) { CloseHandle(out_server); out_server = nullptr; }
        if (job) { CloseHandle(job); job = nullptr; }
    };

    if (!create_pipe_pair(L"-in", true, in_server, in_client, error) ||
        !create_pipe_pair(L"-out", false, out_server, out_client, error)) {
        cleanup();
        return false;
    }
    nul_in = open_nul_handle(true, error);
    if (!nul_in) { cleanup(); return false; }
    nul_out = open_nul_handle(false, error);
    if (!nul_out) { cleanup(); return false; }
    nul_err = open_nul_handle(false, error);
    if (!nul_err) { cleanup(); return false; }

    std::map<std::string, std::string> overrides = launch.env;
    overrides["TST_CONSTELLATION_IPC_IN"] =
        std::to_string(reinterpret_cast<std::uintptr_t>(in_client));
    overrides["TST_CONSTELLATION_IPC_OUT"] =
        std::to_string(reinterpret_cast<std::uintptr_t>(out_client));
    auto environment = build_unicode_env_block(overrides);
    if (environment.empty()) {
        error = "cannot build worker environment block";
        cleanup();
        return false;
    }

    HANDLE inherit_list[] = {in_client, out_client, nul_in, nul_out, nul_err};
    SIZE_T attribute_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attribute_size);
    if (attribute_size == 0) {
        error = "InitializeProcThreadAttributeList sizing failed: " + win_error_text(GetLastError());
        cleanup();
        return false;
    }
    std::vector<std::uint8_t> attribute_storage(attribute_size);
    AttributeListGuard attributes;
    attributes.list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attribute_storage.data());
    if (!InitializeProcThreadAttributeList(attributes.list, 1, 0, &attribute_size)) {
        attributes.list = nullptr;
        error = "InitializeProcThreadAttributeList failed: " + win_error_text(GetLastError());
        cleanup();
        return false;
    }
    if (!UpdateProcThreadAttribute(attributes.list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                   inherit_list, sizeof(inherit_list), nullptr, nullptr)) {
        error = "UpdateProcThreadAttribute handle list failed: " + win_error_text(GetLastError());
        cleanup();
        return false;
    }

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = nul_in;
    startup.StartupInfo.hStdOutput = nul_out;
    startup.StartupInfo.hStdError = nul_err;
    startup.lpAttributeList = attributes.list;
    PROCESS_INFORMATION process_info{};
    std::vector<wchar_t> mutable_command(command_line.begin(), command_line.end());
    mutable_command.push_back(L'\0');
    DWORD previous_error_mode = 0;
    (void)SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX,
                             &previous_error_mode);
    const BOOL created = CreateProcessW(exe_wide.c_str(), mutable_command.data(), nullptr,
                                        nullptr, TRUE,
                                        CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT |
                                            CREATE_NO_WINDOW,
                                        environment.data(), nullptr, &startup.StartupInfo,
                                        &process_info);
    const DWORD create_error = created ? 0 : GetLastError();
    (void)SetThreadErrorMode(previous_error_mode, nullptr);
    if (!created) {
        error = "CreateProcessW failed: " + win_error_text(create_error);
        cleanup();
        return false;
    }
    process_handle = process_info.hProcess;
    process_created = true;

    if (!AssignProcessToJobObject(job, process_info.hProcess)) {
        error = "AssignProcessToJobObject failed (refusing to launch an uncontained worker): " +
            win_error_text(GetLastError());
        CloseHandle(process_info.hThread);
        cleanup();
        return false;
    }
    job_assigned = true;
    BOOL in_job = FALSE;
    if (!IsProcessInJob(process_info.hProcess, job, &in_job) || !in_job) {
        error = "worker process is not contained in the assigned Job Object";
        CloseHandle(process_info.hThread);
        cleanup();
        return false;
    }
    if (ResumeThread(process_info.hThread) == static_cast<DWORD>(-1)) {
        error = "ResumeThread failed: " + win_error_text(GetLastError());
        CloseHandle(process_info.hThread);
        cleanup();
        return false;
    }
    CloseHandle(process_info.hThread);
    process_info.hThread = nullptr;

    auto impl = std::make_unique<Impl>();
    impl->cancel_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    impl->write_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    impl->read_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!impl->cancel_event || !impl->write_event || !impl->read_event) {
        error = "cannot create worker IPC events: " + win_error_text(GetLastError());
        cleanup();
        return false;
    }
    impl->process = process_handle;
    impl->job = job;
    impl->stdin_write = in_server;
    impl->stdout_read = out_server;
    impl->pid_val = process_info.dwProcessId;
    // Ownership transferred to impl; detach local cleanup handles.
    process_created = false;
    process_handle = nullptr;
    job = nullptr;
    in_server = nullptr;
    out_server = nullptr;
    CloseHandle(in_client); in_client = nullptr;
    CloseHandle(out_client); out_client = nullptr;
    CloseHandle(nul_in); nul_in = nullptr;
    CloseHandle(nul_out); nul_out = nullptr;
    CloseHandle(nul_err); nul_err = nullptr;
    out = WorkerProcess{};
    out.impl_ = std::move(impl);
    return true;
}

ProcessIdentity WorkerProcess::process_identity(std::int64_t pid) {
    ProcessIdentity id;
    id.pid = pid;
    if (pid <= 0) return id;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!h) return id;
    DWORD code = 0;
    if (GetExitCodeProcess(h, &code) != 0 && code == STILL_ACTIVE) {
        FILETIME create{}, exit_t{}, kernel{}, user{};
        if (GetProcessTimes(h, &create, &exit_t, &kernel, &user)) {
            ULARGE_INTEGER uli{};
            uli.LowPart = create.dwLowDateTime;
            uli.HighPart = create.dwHighDateTime;
            id.start_time_ticks = uli.QuadPart;
            id.alive = true;
        }
    }
    CloseHandle(h);
    return id;
}

bool WorkerProcess::process_alive(std::int64_t pid) {
    return process_identity(pid).alive;
}

bool WorkerProcess::terminate_verified(std::int64_t pid, std::uint64_t expected_start_ticks,
                                       unsigned grace_ms) {
    if (pid <= 0) return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE,
                           FALSE, static_cast<DWORD>(pid));
    if (!h) return false;
    DWORD code = 0;
    if (!GetExitCodeProcess(h, &code) || code != STILL_ACTIVE) {
        CloseHandle(h);
        return false;
    }
    FILETIME create{}, exit_t{}, kernel{}, user{};
    if (!GetProcessTimes(h, &create, &exit_t, &kernel, &user)) {
        CloseHandle(h);
        return false;
    }
    ULARGE_INTEGER uli{};
    uli.LowPart = create.dwLowDateTime;
    uli.HighPart = create.dwHighDateTime;
    if (expected_start_ticks != 0 && uli.QuadPart != expected_start_ticks) {
        CloseHandle(h);
        return false;
    }
    const bool terminated = TerminateProcess(h, 1) != 0;
    if (!terminated) {
        CloseHandle(h);
        return false;
    }
    const DWORD wait_ms = std::max<unsigned>(grace_ms, 50);
    const bool dead = WaitForSingleObject(h, wait_ms) == WAIT_OBJECT_0;
    CloseHandle(h);
    return dead;
}

bool WorkerProcess::terminate_pid(std::int64_t pid, unsigned grace_ms) {
    if (pid <= 0) return false;
    HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
    if (!h) return false;
    const bool ok = TerminateProcess(h, 1) != 0;
    if (ok) (void)WaitForSingleObject(h, std::max<unsigned>(grace_ms, 50));
    CloseHandle(h);
    return ok;
}

bool WorkerProcess::write_line(std::string_view line, unsigned timeout_ms) {
    if (!impl_ || !impl_->stdin_write) return false;
    if (line.size() > kMaxIpcFrameBytes) return false;
    std::string framed(line);
    framed.push_back('\n');
    std::lock_guard lock(impl_->write_mutex);
    return write_pipe_all(impl_->stdin_write, framed, impl_->write_ov, impl_->write_event,
                          impl_->cancel_event, timeout_ms, {});
}

bool WorkerProcess::read_lines(std::vector<std::string>& out, bool& eof) {
    eof = false;
    if (!impl_ || !impl_->stdout_read) {
        eof = true;
        return true;
    }
    auto extract = [&]() -> bool {
        std::size_t pos = 0;
        while ((pos = impl_->read_buffer.find('\n')) != std::string::npos) {
            auto line = impl_->read_buffer.substr(0, pos);
            impl_->read_buffer.erase(0, pos + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.size() > kMaxIpcFrameBytes) return false;
            out.push_back(std::move(line));
        }
        return impl_->read_buffer.size() <= kMaxIpcFrameBytes;
    };
    if (!extract()) return false;
    if (impl_->eof_reached) {
        eof = true;
        return true;
    }
    for (;;) {
        if (!impl_->read_pending) {
            ResetEvent(impl_->read_event);
            ZeroMemory(&impl_->read_ov, sizeof(impl_->read_ov));
            impl_->read_ov.hEvent = impl_->read_event;
            DWORD got = 0;
            const BOOL ok = ReadFile(impl_->stdout_read, impl_->read_chunk.data(),
                                     static_cast<DWORD>(impl_->read_chunk.size()), &got,
                                     &impl_->read_ov);
            if (ok) {
                if (got == 0) {
                    impl_->eof_reached = true;
                    eof = true;
                    return true;
                }
                impl_->read_buffer.append(impl_->read_chunk.data(), got);
                if (!extract()) return false;
                if (!out.empty()) return true;
                continue;
            }
            const DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                impl_->read_pending = true;
            } else if (err == ERROR_BROKEN_PIPE || err == ERROR_PIPE_NOT_CONNECTED ||
                       err == ERROR_NO_DATA) {
                impl_->eof_reached = true;
                eof = true;
                return true;
            } else {
                return false;
            }
        }
        if (impl_->read_pending) {
            if (impl_->cancel_event &&
                WaitForSingleObject(impl_->cancel_event, 0) == WAIT_OBJECT_0) {
                cancel_and_reap(impl_->stdout_read, impl_->read_ov, impl_->read_event);
                impl_->read_pending = false;
                return false;
            }
            const DWORD wait = WaitForSingleObject(impl_->read_event, 0);
            if (wait == WAIT_TIMEOUT) break;
            DWORD got = 0;
            const BOOL ok = GetOverlappedResult(impl_->stdout_read, &impl_->read_ov, &got, FALSE);
            impl_->read_pending = false;
            if (!ok) {
                const DWORD err = GetLastError();
                if (err == ERROR_BROKEN_PIPE || err == ERROR_PIPE_NOT_CONNECTED ||
                    err == ERROR_NO_DATA || err == ERROR_OPERATION_ABORTED) {
                    impl_->eof_reached = true;
                    eof = true;
                    return true;
                }
                return false;
            }
            if (got == 0) {
                impl_->eof_reached = true;
                eof = true;
                return true;
            }
            impl_->read_buffer.append(impl_->read_chunk.data(), got);
            if (!extract()) return false;
            if (!out.empty()) return true;
        }
    }
    if (impl_->eof_reached) eof = true;
    return true;
}

std::optional<int> WorkerProcess::poll_exit() {
    if (!impl_ || !impl_->process) return std::nullopt;
    if (WaitForSingleObject(impl_->process, 0) != WAIT_OBJECT_0) return std::nullopt;
    DWORD code = 127;
    GetExitCodeProcess(impl_->process, &code);
    if (impl_->job) {
        TerminateJobObject(impl_->job, 1);
        CloseHandle(impl_->job);
        impl_->job = nullptr;
    }
    CloseHandle(impl_->process);
    impl_->process = nullptr;
    impl_->close_pipes();
    return static_cast<int>(code);
}

void WorkerProcess::close_stdin() {
    if (!impl_) return;
    std::lock_guard lock(impl_->write_mutex);
    if (impl_->stdin_write) {
        CancelIoEx(impl_->stdin_write, nullptr);
        CloseHandle(impl_->stdin_write);
        impl_->stdin_write = nullptr;
    }
}

void WorkerProcess::cancel_io() noexcept {
    if (!impl_) return;
    if (impl_->cancel_event) SetEvent(impl_->cancel_event);
    if (impl_->stdin_write) CancelIoEx(impl_->stdin_write, nullptr);
    if (impl_->stdout_read) CancelIoEx(impl_->stdout_read, nullptr);
}

void WorkerProcess::terminate(unsigned grace_ms) {
    if (!impl_) return;
    cancel_io();
    close_stdin();
    if (impl_->process) {
        const ULONGLONG deadline = GetTickCount64() + grace_ms;
        bool exited = false;
        while (GetTickCount64() < deadline) {
            const ULONGLONG now = GetTickCount64();
            const DWORD remaining = static_cast<DWORD>(
                std::min<ULONGLONG>(deadline - now, 50ULL));
            if (WaitForSingleObject(impl_->process, remaining) == WAIT_OBJECT_0) {
                exited = true;
                break;
            }
        }
        if (!exited) {
            if (impl_->job) {
                TerminateJobObject(impl_->job, 1);
            } else {
                TerminateProcess(impl_->process, 1);
            }
            (void)WaitForSingleObject(impl_->process, 1000);
        }
        CloseHandle(impl_->process);
        impl_->process = nullptr;
    }
    if (impl_->job) {
        TerminateJobObject(impl_->job, 1);
        CloseHandle(impl_->job);
        impl_->job = nullptr;
    }
    impl_->close_pipes();
}


#else

bool WorkerProcess::spawn(const ProcessLaunch& launch, WorkerProcess& out, std::string& error) {
    ensure_sigpipe_ignored();
    if (launch.executable.empty()) {
        error = "worker executable path is empty";
        return false;
    }
    int in_pipe[2]{-1, -1};
    int out_pipe[2]{-1, -1};
    if (::pipe(in_pipe) != 0 || ::pipe(out_pipe) != 0) {
        error = std::string("pipe failed: ") + std::strerror(errno);
        if (in_pipe[0] >= 0) { ::close(in_pipe[0]); ::close(in_pipe[1]); }
        if (out_pipe[0] >= 0) { ::close(out_pipe[0]); ::close(out_pipe[1]); }
        return false;
    }
    ::fcntl(in_pipe[1], F_SETFD, FD_CLOEXEC);
    ::fcntl(out_pipe[0], F_SETFD, FD_CLOEXEC);
    const int in_flags = ::fcntl(in_pipe[1], F_GETFL, 0);
    if (in_flags >= 0) ::fcntl(in_pipe[1], F_SETFL, in_flags | O_NONBLOCK);
    const int out_flags = ::fcntl(out_pipe[0], F_GETFL, 0);
    if (out_flags >= 0) ::fcntl(out_pipe[0], F_SETFL, out_flags | O_NONBLOCK);

    const pid_t child = ::fork();
    if (child < 0) {
        error = std::string("fork failed: ") + std::strerror(errno);
        ::close(in_pipe[0]); ::close(in_pipe[1]);
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        return false;
    }
    if (child == 0) {
        ::setpgid(0, 0);
        ::dup2(in_pipe[0], STDIN_FILENO);
        ::dup2(out_pipe[1], STDOUT_FILENO);
        ::close(in_pipe[0]); ::close(in_pipe[1]);
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        for (const auto& [k, v] : launch.env) {
            ::setenv(k.c_str(), v.c_str(), 1);
        }
        std::vector<char*> argv;
        std::string exe = launch.executable;
        argv.push_back(exe.data());
        std::vector<std::string> storage = launch.args;
        for (auto& a : storage) argv.push_back(a.data());
        argv.push_back(nullptr);
        ::execvp(exe.c_str(), argv.data());
        ::_exit(127);
    }

    ::setpgid(child, child);
    ::close(in_pipe[0]);
    ::close(out_pipe[1]);

    auto impl = std::make_unique<Impl>();
    impl->pid_val = child;
    impl->pgid_val = child;
    impl->stdin_write = in_pipe[1];
    impl->stdout_read = out_pipe[0];
    out = WorkerProcess{};
    out.impl_ = std::move(impl);
    return true;
}

ProcessIdentity WorkerProcess::process_identity(std::int64_t pid) {
    ProcessIdentity id;
    id.pid = pid;
    if (pid <= 0) return id;
    const pid_t p = static_cast<pid_t>(pid);
    int status = 0;
    const pid_t w = ::waitpid(p, &status, WNOHANG);
    if (w == p) return id;
    if (::kill(p, 0) != 0 && errno != EPERM) return id;
    id.start_time_ticks = read_proc_start_ticks(p);
    id.alive = true;
    return id;
}

bool WorkerProcess::process_alive(std::int64_t pid) {
    return process_identity(pid).alive;
}

bool WorkerProcess::terminate_verified(std::int64_t pid, std::uint64_t expected_start_ticks, unsigned grace_ms) {
    const auto id = process_identity(pid);
    if (!id.alive) return false;
    if (expected_start_ticks != 0 && id.start_time_ticks != expected_start_ticks) return false;
    return terminate_pid(pid, grace_ms);
}

bool WorkerProcess::terminate_pid(std::int64_t pid, unsigned grace_ms) {
    if (pid <= 0) return false;
    const pid_t target = static_cast<pid_t>(pid);
    if (::kill(-target, SIGTERM) != 0 && ::kill(target, SIGTERM) != 0) return false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(grace_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (!process_alive(pid)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ::kill(-target, SIGKILL);
    ::kill(target, SIGKILL);
    const auto kill_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (std::chrono::steady_clock::now() < kill_deadline) {
        if (!process_alive(pid)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return !process_alive(pid);
}

bool WorkerProcess::write_line(std::string_view line, unsigned timeout_ms) {
    if (!impl_ || impl_->stdin_write < 0 || line.size() > kMaxIpcFrameBytes) return false;
    std::string framed(line);
    framed.push_back('\n');
    std::size_t off = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (off < framed.size()) {
        struct pollfd pfd{};
        pfd.fd = impl_->stdin_write;
        pfd.events = POLLOUT;
        const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()).count();
        if (rem <= 0) return false;
        const int pr = ::poll(&pfd, 1, static_cast<int>(rem));
        if (pr <= 0) {
            if (pr < 0 && errno == EINTR) continue;
            return false;
        }
        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) return false;
        const ssize_t n = ::write(impl_->stdin_write, framed.data() + off, framed.size() - off);
        if (n > 0) {
            off += static_cast<std::size_t>(n);
        } else if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
            continue;
        } else {
            return false;
        }
    }
    return true;
}

bool WorkerProcess::read_lines(std::vector<std::string>& out, bool& eof) {
    eof = false;
    if (!impl_ || impl_->stdout_read < 0) {
        eof = true;
        return true;
    }
    std::array<char, 4096> buf{};
    for (;;) {
        const ssize_t n = ::read(impl_->stdout_read, buf.data(), buf.size());
        if (n > 0) {
            impl_->read_buffer.append(buf.data(), static_cast<std::size_t>(n));
            if (impl_->read_buffer.size() > kMaxIpcFrameBytes * 4) {
                return false;
            }
        } else if (n == 0) {
            eof = true;
            impl_->eof_reached = true;
            break;
        } else {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            eof = true;
            return false;
        }
    }
    std::size_t pos = 0;
    while ((pos = impl_->read_buffer.find('\n')) != std::string::npos) {
        auto line = impl_->read_buffer.substr(0, pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        impl_->read_buffer.erase(0, pos + 1);
        out.push_back(std::move(line));
    }
    return true;
}

std::optional<int> WorkerProcess::poll_exit() {
    if (!impl_ || impl_->pid_val <= 0) return std::nullopt;
    int status = 0;
    const pid_t r = ::waitpid(impl_->pid_val, &status, WNOHANG);
    if (r == 0) return std::nullopt;
    if (r < 0) {
        if (errno == EINTR) return std::nullopt;
        impl_->pid_val = -1;
        impl_->close_pipes();
        return 127;
    }
    impl_->pid_val = -1;
    impl_->close_pipes();
    if (impl_->pgid_val > 0) {
        ::kill(-impl_->pgid_val, SIGKILL);
        impl_->pgid_val = -1;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 127;
}

void WorkerProcess::close_stdin() {
    if (impl_ && impl_->stdin_write >= 0) {
        ::close(impl_->stdin_write);
        impl_->stdin_write = -1;
    }
}

void WorkerProcess::cancel_io() noexcept {}

void WorkerProcess::terminate(unsigned grace_ms) {
    if (!impl_) return;
    close_stdin();
    if (impl_->pid_val > 0) {
        const pid_t target = impl_->pid_val;
        const pid_t pgid = impl_->pgid_val > 0 ? impl_->pgid_val : target;
        ::kill(-pgid, SIGTERM);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(grace_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            if (poll_exit()) {
                impl_->close_pipes();
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        ::kill(-pgid, SIGKILL);
        int status = 0;
        while (::waitpid(target, &status, 0) < 0 && errno == EINTR) {}
        impl_->pid_val = -1;
        impl_->pgid_val = -1;
    } else if (impl_->pgid_val > 0) {
        ::kill(-impl_->pgid_val, SIGKILL);
        impl_->pgid_val = -1;
    }
    impl_->close_pipes();
}
#endif

std::filesystem::path path_from_utf8(std::string_view text) {
#ifdef _WIN32
    return std::filesystem::path(to_wide(text));
#else
    return std::filesystem::path(std::string(text));
#endif
}

std::string path_to_utf8(const std::filesystem::path& path) {
#ifdef _WIN32
    return to_utf8(path.wstring());
#else
    return path.string();
#endif
}

std::vector<std::string> windows_command_line_utf8() {
#ifdef _WIN32
    std::vector<std::string> result;
    const wchar_t* raw = GetCommandLineW();
    if (!raw) return result;
    const std::wstring_view text(raw);
    std::size_t i = 0;
    const auto is_space = [](wchar_t c) {
        return c == L' ' || c == L'\t' || c == L'\n' || c == L'\r';
    };
    while (i < text.size()) {
        while (i < text.size() && is_space(text[i])) ++i;
        if (i >= text.size()) break;
        std::wstring arg;
        bool quoted = false;
        while (i < text.size()) {
            if (!quoted && is_space(text[i])) break;
            if (text[i] == L'\\') {
                std::size_t slashes = 0;
                while (i < text.size() && text[i] == L'\\') { ++slashes; ++i; }
                if (i < text.size() && text[i] == L'"') {
                    arg.append(slashes / 2, L'\\');
                    if (slashes % 2 == 0) {
                        quoted = !quoted;
                        ++i;
                    } else {
                        arg.push_back(L'"');
                        ++i;
                    }
                } else {
                    arg.append(slashes, L'\\');
                }
                continue;
            }
            if (text[i] == L'"') {
                quoted = !quoted;
                ++i;
                continue;
            }
            arg.push_back(text[i++]);
        }
        result.push_back(to_utf8(arg));
    }
    return result;
#else
    return {};
#endif
}

#ifdef _WIN32
struct WorkerIpcChannel::Impl {
    HANDLE in_handle = nullptr;
    HANDLE out_handle = nullptr;
    HANDLE read_event = nullptr;
    HANDLE write_event = nullptr;
    HANDLE cancel_event = nullptr;
    OVERLAPPED read_ov{};
    OVERLAPPED write_ov{};
    bool read_pending = false;
    std::array<char, 4096> read_chunk{};
    std::string read_buffer;
    bool eof = false;
    std::mutex write_mutex;

    ~Impl() { close(); }

    void cancel_pending_read() noexcept {
        if (read_pending && in_handle) {
            cancel_and_reap(in_handle, read_ov, read_event);
            read_pending = false;
        }
    }

    void close() noexcept {
        cancel_pending_read();
        if (in_handle) {
            CancelIoEx(in_handle, nullptr);
            CloseHandle(in_handle);
            in_handle = nullptr;
        }
        if (out_handle) {
            CancelIoEx(out_handle, nullptr);
            CloseHandle(out_handle);
            out_handle = nullptr;
        }
        if (read_event) { CloseHandle(read_event); read_event = nullptr; }
        if (write_event) { CloseHandle(write_event); write_event = nullptr; }
        if (cancel_event) { CloseHandle(cancel_event); cancel_event = nullptr; }
    }
};

WorkerIpcChannel::WorkerIpcChannel() = default;
WorkerIpcChannel::~WorkerIpcChannel() = default;
WorkerIpcChannel::WorkerIpcChannel(WorkerIpcChannel&&) noexcept = default;
WorkerIpcChannel& WorkerIpcChannel::operator=(WorkerIpcChannel&&) noexcept = default;

bool WorkerIpcChannel::attach_inherited(WorkerIpcChannel& out, std::string& error) {
    auto impl = std::make_unique<Impl>();
    auto read_env = [&](const wchar_t* name, HANDLE& handle) -> bool {
        wchar_t buffer[128]{};
        SetLastError(0);
        const DWORD length = GetEnvironmentVariableW(name, buffer,
            static_cast<DWORD>(std::size(buffer)));
        if (length == 0 || length >= std::size(buffer)) {
            error = "missing or invalid inherited IPC handle environment variable";
            return false;
        }
        wchar_t* end = nullptr;
        const unsigned long long value = wcstoull(buffer, &end, 10);
        if (!end || *end != L'\0' || value == 0) {
            error = "inherited IPC handle value is not a valid handle";
            return false;
        }
        handle = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(value));
        DWORD flags = 0;
        if (!GetHandleInformation(handle, &flags)) {
            error = "inherited IPC handle is invalid: " + win_error_text(GetLastError());
            return false;
        }
        if (GetFileType(handle) != FILE_TYPE_PIPE) {
            error = "inherited IPC handle is not a named pipe";
            return false;
        }
        if (!SetHandleInformation(handle, HANDLE_FLAG_INHERIT, 0)) {
            error = "cannot clear inheritance on inherited IPC handle: " +
                win_error_text(GetLastError());
            return false;
        }
        return true;
    };
    if (!read_env(L"TST_CONSTELLATION_IPC_IN", impl->in_handle) ||
        !read_env(L"TST_CONSTELLATION_IPC_OUT", impl->out_handle)) {
        return false;
    }
    impl->read_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    impl->write_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    impl->cancel_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!impl->read_event || !impl->write_event || !impl->cancel_event) {
        error = "cannot create worker IPC events: " + win_error_text(GetLastError());
        return false;
    }
    SetEnvironmentVariableW(L"TST_CONSTELLATION_IPC_IN", nullptr);
    SetEnvironmentVariableW(L"TST_CONSTELLATION_IPC_OUT", nullptr);
    out.impl_ = std::move(impl);
    return true;
}

bool WorkerIpcChannel::write_raw(std::string_view bytes, unsigned timeout_ms,
                                 const std::function<bool()>& cancelled) {
    if (!impl_ || !impl_->out_handle) return false;
    std::lock_guard lock(impl_->write_mutex);
    return write_pipe_all(impl_->out_handle, bytes, impl_->write_ov, impl_->write_event,
                          impl_->cancel_event, timeout_ms, cancelled);
}

bool WorkerIpcChannel::write_line(std::string_view line, unsigned timeout_ms,
                                  const std::function<bool()>& cancelled) {
    if (!impl_ || !impl_->out_handle) return false;
    if (line.size() > kMaxIpcFrameBytes) return false;
    std::string framed(line);
    framed.push_back('\n');
    return write_raw(framed, timeout_ms, cancelled);
}

WorkerIpcChannel::ReadStatus WorkerIpcChannel::read_lines(
    std::vector<std::string>& out, unsigned timeout_ms,
    const std::function<bool()>& cancelled) {
    out.clear();
    if (!impl_) return ReadStatus::error;
    auto extract = [&]() -> bool {
        std::size_t pos = 0;
        while ((pos = impl_->read_buffer.find('\n')) != std::string::npos) {
            auto line = impl_->read_buffer.substr(0, pos);
            impl_->read_buffer.erase(0, pos + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.size() > kMaxIpcFrameBytes) return false;
            out.push_back(std::move(line));
        }
        return impl_->read_buffer.size() <= kMaxIpcFrameBytes;
    };
    if (!extract()) return ReadStatus::error;
    if (!out.empty()) return ReadStatus::lines;
    if (impl_->eof) return ReadStatus::eof;
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    for (;;) {
        if (cancelled && cancelled()) return ReadStatus::cancelled;
        if (impl_->cancel_event &&
            WaitForSingleObject(impl_->cancel_event, 0) == WAIT_OBJECT_0)
            return ReadStatus::cancelled;
        if (!impl_->in_handle) return ReadStatus::eof;
        if (!impl_->read_pending) {
            ResetEvent(impl_->read_event);
            ZeroMemory(&impl_->read_ov, sizeof(impl_->read_ov));
            impl_->read_ov.hEvent = impl_->read_event;
            DWORD got = 0;
            const BOOL ok = ReadFile(impl_->in_handle, impl_->read_chunk.data(),
                                     static_cast<DWORD>(impl_->read_chunk.size()), &got,
                                     &impl_->read_ov);
            if (ok) {
                if (got == 0) {
                    impl_->eof = true;
                    return ReadStatus::eof;
                }
                impl_->read_buffer.append(impl_->read_chunk.data(), got);
                if (!extract()) return ReadStatus::error;
                if (!out.empty()) return ReadStatus::lines;
                continue;
            }
            const DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                impl_->read_pending = true;
            } else if (err == ERROR_BROKEN_PIPE || err == ERROR_PIPE_NOT_CONNECTED ||
                       err == ERROR_NO_DATA) {
                impl_->eof = true;
                return ReadStatus::eof;
            } else {
                return ReadStatus::error;
            }
        }
        if (impl_->read_pending) {
            const ULONGLONG now = GetTickCount64();
            if (now >= deadline) return ReadStatus::timeout;
            DWORD slice = static_cast<DWORD>(std::min<ULONGLONG>(
                deadline - now, cancelled ? 50ULL : 0x7fffffffULL));
            HANDLE handles[2] = {impl_->read_event, impl_->cancel_event};
            const DWORD count = impl_->cancel_event ? 2 : 1;
            const DWORD wait = WaitForMultipleObjects(count, handles, FALSE, slice);
            if (wait == WAIT_OBJECT_0) {
                DWORD got = 0;
                const BOOL ok = GetOverlappedResult(impl_->in_handle, &impl_->read_ov, &got, FALSE);
                impl_->read_pending = false;
                if (!ok) {
                    const DWORD err = GetLastError();
                    if (err == ERROR_BROKEN_PIPE || err == ERROR_PIPE_NOT_CONNECTED ||
                        err == ERROR_NO_DATA) {
                        impl_->eof = true;
                        return ReadStatus::eof;
                    }
                    if (err == ERROR_OPERATION_ABORTED) return ReadStatus::cancelled;
                    return ReadStatus::error;
                }
                if (got == 0) {
                    impl_->eof = true;
                    return ReadStatus::eof;
                }
                impl_->read_buffer.append(impl_->read_chunk.data(), got);
                if (!extract()) return ReadStatus::error;
                if (!out.empty()) return ReadStatus::lines;
                if (impl_->eof) return ReadStatus::eof;
                continue;
            }
            if (impl_->cancel_event && wait == WAIT_OBJECT_0 + 1) {
                impl_->cancel_pending_read();
                return ReadStatus::cancelled;
            }
            if (wait == WAIT_TIMEOUT) {
                if (cancelled) continue;
                return ReadStatus::timeout;
            }
            impl_->cancel_pending_read();
            return ReadStatus::error;
        }
    }
}

void WorkerIpcChannel::cancel() noexcept {
    if (impl_ && impl_->cancel_event) SetEvent(impl_->cancel_event);
}

void WorkerIpcChannel::close_input() noexcept {
    if (!impl_) return;
    impl_->cancel_pending_read();
    if (impl_->in_handle) {
        CancelIoEx(impl_->in_handle, nullptr);
        CloseHandle(impl_->in_handle);
        impl_->in_handle = nullptr;
    }
}

void WorkerIpcChannel::close() noexcept {
    if (impl_) impl_->close();
}
#else
struct WorkerIpcChannel::Impl {};
WorkerIpcChannel::WorkerIpcChannel() = default;
WorkerIpcChannel::~WorkerIpcChannel() = default;
WorkerIpcChannel::WorkerIpcChannel(WorkerIpcChannel&&) noexcept = default;
WorkerIpcChannel& WorkerIpcChannel::operator=(WorkerIpcChannel&&) noexcept = default;
bool WorkerIpcChannel::attach_inherited(WorkerIpcChannel&, std::string& error) {
    error = "native worker IPC channel is only available on Windows";
    return false;
}
bool WorkerIpcChannel::write_line(std::string_view, unsigned, const std::function<bool()>&) {
    return false;
}
bool WorkerIpcChannel::write_raw(std::string_view, unsigned, const std::function<bool()>&) {
    return false;
}
WorkerIpcChannel::ReadStatus WorkerIpcChannel::read_lines(
    std::vector<std::string>&, unsigned, const std::function<bool()>&) {
    return ReadStatus::error;
}
void WorkerIpcChannel::cancel() noexcept {}
void WorkerIpcChannel::close_input() noexcept {}
void WorkerIpcChannel::close() noexcept {}
#endif

} // namespace tst::constellation::c2
