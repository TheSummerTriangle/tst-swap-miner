// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tst::supervisor {

// Bounded process supervisor for the GPU solver. A wedged or faulted CUDA
// context is not reliably recoverable in-process, so the release client runs
// the solver in a child process and restarts that child with exponential
// backoff. The child refreshes a heartbeat file after every completed graph;
// a stale heartbeat is treated as a hang.

// A worker exits with this code once every configured pool has used up a finite
// reconnect budget; the supervisor ends the session instead of restarting it.
inline constexpr int pools_exhausted_exit = 8;

enum class Action { run, pause, stop };
struct Gate {
    Action action = Action::run;
    std::string_view reason; // Stable, machine-readable identifier.
    int exit_code = 5;
};

struct Policy {
    unsigned timeout_ms = 30000;      // 0 disables the stall check
    unsigned max_restarts = 5;        // hard cap, never an unbounded loop
    unsigned backoff_initial_ms = 1000;
    unsigned backoff_max_ms = 60000;
    // Sustained solver degradation requests a fresh child/CUDA context. Recovery
    // is bounded separately and always waits for the cooldown and Guardian gate.
    unsigned max_solver_recoveries = 2;
    unsigned solver_recovery_cooldown_initial_ms = 5000;
    unsigned solver_recovery_cooldown_max_ms = 60000;
    std::function<void(std::string_view)> log;
    std::function<Gate(bool running)> gate;
    std::function<void(std::vector<std::string>&, unsigned attempt)> prepare;
    std::function<void(int exit_code)> worker_stopped;
};

struct Outcome {
    int exit_code = 3;
    unsigned restarts = 0;
    unsigned hangs = 0;
    unsigned recoveries = 0;
    bool cancelled = false;
    std::string reason;
};

// Absolute path of the running executable, so the supervisor does not depend
// on argv[0] or the caller's working directory.
std::string self_executable();

// Run `command`, rewriting the value after `duration_flag` to the remaining
// budget for every attempt with an explicit duration. `heartbeat_path` is owned by the caller.
Outcome run(const std::vector<std::string>& command, std::string_view heartbeat_path,
            std::optional<std::uint64_t> duration_ms, std::string_view duration_flag,
            const Policy& policy, const std::function<bool()>& cancelled = {});

// Child-side heartbeat. Best-effort and never throws.
void heartbeat(std::string_view path) noexcept;

// Child-side cancellation marker used by the supervisor on both platforms.
bool stop_requested(std::string_view heartbeat_path) noexcept;

} // namespace tst::supervisor
