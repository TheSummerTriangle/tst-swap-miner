// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>

namespace tst::console {
enum class Key { graph, gpu, energy, shares, network, tuning, pause, resume, help, quit,
                 accepted_toggle, job_toggle, verbosity_cycle, compact_toggle, unknown };

std::optional<Key> key_for(char character);

// Incremental decoder that ignores ANSI/CSI escape sequences and handles
// uppercase/lowercase command keys. Unrecognized bytes return nullopt.
class KeyDecoder {
public:
    std::optional<Key> feed(char character);
    void reset();
private:
    enum class State { normal, escape, csi, ss3 };
    State state_ = State::normal;
};

class Keyboard {
public:
    using Callback = std::function<void(Key)>;
    Keyboard(Callback callback);
    ~Keyboard();
    Keyboard(const Keyboard&) = delete;
    Keyboard& operator=(const Keyboard&) = delete;

    // Enables raw/cbreak input and starts the nonblocking reader thread when
    // stdin is an interactive terminal. Returns false without changing state
    // for redirected, piped or noninteractive input.
    bool start();
    void stop();
    bool active() const;
    bool feed(char character); // Deterministic stand-in entry point.
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace tst::console
