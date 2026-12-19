// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "keyboard.hpp"
#include <chrono>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <poll.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace tst::console {

std::optional<Key> key_for(char character) {
    switch (character) {
    case 'H': case 'h': return Key::graph;
    case 'G': case 'g': return Key::gpu;
    case 'E': case 'e': return Key::energy;
    case 'S': case 's': return Key::shares;
    case 'N': case 'n': return Key::network;
    case 'T': case 't': return Key::tuning;
    case 'P': case 'p': return Key::pause;
    case 'R': case 'r': return Key::resume;
    case 'A': case 'a': return Key::accepted_toggle;
    case 'J': case 'j': return Key::job_toggle;
    case 'V': case 'v': return Key::verbosity_cycle;
    case 'C': case 'c': return Key::compact_toggle;
    case '?': return Key::help;
    case 'Q': case 'q': return Key::quit;
    default: return std::nullopt;
    }
}

void KeyDecoder::reset() { state_ = State::normal; }

std::optional<Key> KeyDecoder::feed(char character) {
    if (state_ == State::escape) {
        if (character == '[') { state_ = State::csi; return std::nullopt; }
        if (character == 'O') { state_ = State::ss3; return std::nullopt; }
        state_ = State::normal;
        // A lone escape followed by a command key is treated as that key.
        return key_for(character);
    }
    if (state_ == State::csi) {
        if (character >= 0x40 && character <= 0x7e) state_ = State::normal;
        else if (character == 0x1b) state_ = State::escape;
        return std::nullopt;
    }
    if (state_ == State::ss3) {
        state_ = State::normal;
        return std::nullopt;
    }
    if (character == 0x1b) {
        state_ = State::escape;
        return std::nullopt;
    }
    if (character == '\r' || character == '\n' || character == '\0') return std::nullopt;
    if (const auto key = key_for(character)) return key;
    return std::nullopt;
}

struct Keyboard::Impl {
    Callback callback;
    std::atomic<bool> running{false};
    std::atomic<bool> quit{false};
    KeyDecoder decoder;
    std::thread reader;
#ifdef _WIN32
    HANDLE input = INVALID_HANDLE_VALUE;
    DWORD original_mode = 0;
    bool mode_saved = false;
    bool enabled = false;
#else
    termios original{};
    bool mode_saved = false;
    bool enabled = false;
#endif

    explicit Impl(Callback callback_) : callback(std::move(callback_)) {}
    ~Impl() { stop(); }

    bool enable_terminal() {
#ifdef _WIN32
        input = GetStdHandle(STD_INPUT_HANDLE);
        if (input == INVALID_HANDLE_VALUE || !GetConsoleMode(input, &original_mode)) return false;
        const auto mode = (original_mode & ~(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT)) | ENABLE_PROCESSED_INPUT;
        if (!SetConsoleMode(input, mode)) return false;
        mode_saved = true;
        enabled = true;
        return true;
#else
        if (!isatty(STDIN_FILENO)) return false;
        if (tcgetattr(STDIN_FILENO, &original) != 0) return false;
        auto raw = original;
        raw.c_lflag &= ~(ICANON | ECHO);
        raw.c_cc[VMIN] = 0;
        raw.c_cc[VTIME] = 0;
        if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) != 0) return false;
        mode_saved = true;
        enabled = true;
        return true;
#endif
    }

    void restore_terminal() {
        if (!mode_saved) return;
#ifdef _WIN32
        if (input != INVALID_HANDLE_VALUE) SetConsoleMode(input, original_mode);
#else
        tcsetattr(STDIN_FILENO, TCSANOW, &original);
#endif
        mode_saved = false;
        enabled = false;
    }

    std::optional<char> read_char() {
#ifdef _WIN32
        if (!enabled) return std::nullopt;
        DWORD events = 0;
        if (!GetNumberOfConsoleInputEvents(input, &events) || events == 0) return std::nullopt;
        INPUT_RECORD record{};
        DWORD read = 0;
        if (!ReadConsoleInputW(input, &record, 1, &read) || read != 1) return std::nullopt;
        if (record.EventType != KEY_EVENT || !record.Event.KeyEvent.bKeyDown) return std::nullopt;
        const auto wide = record.Event.KeyEvent.uChar.UnicodeChar;
        if (!wide || wide > 127) return std::nullopt;
        return static_cast<char>(wide);
#else
        if (!enabled) return std::nullopt;
        pollfd descriptor{STDIN_FILENO, POLLIN, 0};
        const auto ready = poll(&descriptor, 1, 50);
        if (ready <= 0) return std::nullopt;
        char value = 0;
        const auto count = ::read(STDIN_FILENO, &value, 1);
        if (count == 1) return value;
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
            return std::nullopt;
        return std::nullopt;
#endif
    }

    void stop() {
        running.store(false);
        if (reader.joinable()) reader.join();
        restore_terminal();
    }

    void dispatch(const std::optional<Key>& key) {
        if (key && callback) callback(*key);
    }
};

Keyboard::Keyboard(Callback callback) : impl_(std::make_unique<Impl>(std::move(callback))) {}
Keyboard::~Keyboard() = default;

bool Keyboard::start() {
    if (impl_->running.load()) return true;
    if (!impl_->enable_terminal()) return false;
    impl_->running.store(true);
    impl_->reader = std::thread([this] {
        while (impl_->running.load()) {
            const auto character = impl_->read_char();
            if (!character) {
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
                continue;
            }
            impl_->dispatch(impl_->decoder.feed(*character));
        }
    });
    return true;
}

void Keyboard::stop() { impl_->stop(); }
bool Keyboard::active() const { return impl_->running.load() && impl_->enabled; }
bool Keyboard::feed(char character) {
    if (character == '\r' || character == '\n' || character == '\0') return false;
    const auto key = impl_->decoder.feed(character);
    if (!key) return false;
    impl_->dispatch(key);
    return true;
}
} // namespace tst::console
