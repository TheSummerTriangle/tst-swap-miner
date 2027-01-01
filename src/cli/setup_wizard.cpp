// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "setup_wizard.hpp"
#include "console_style.hpp"
#include "hardware.hpp"
#include "pool_telemetry.hpp"
#include "aurel_installer.hpp"
#include "aurel_installer_context.hpp"
#include "tst/stratum.hpp"
#include "tst/device_selection.hpp"
#include "tst/supervisor.hpp"
#include "tst/version.hpp"
#include "tst/naming.hpp"
#include <algorithm>
#include <charconv>
#include <cerrno>
#include <cstring>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <map>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <functional>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <conio.h>
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace tst::wizard {
namespace {
using namespace tst::console;
using namespace tst::console::style;

constexpr std::size_t max_text = 256;

std::string cursor(bool unicode) { return unicode ? "▌" : "_"; }

std::string format_bytes(std::uint64_t bytes) {
    if (bytes == 0) return "unknown";
    if (bytes >= 1024ULL * 1024ULL)
        return std::to_string(bytes) + " bytes (" +
            std::to_string((bytes + 1024ULL * 1024ULL / 2ULL) / (1024ULL * 1024ULL)) + " MiB)";
    return std::to_string(bytes) + " bytes (" +
        std::to_string((bytes + 512ULL) / 1024ULL) + " KB)";
}

std::string paint_line(const Line& line, bool color, bool unicode, bool focused_action) {
    std::string out;
    for (const auto& span : line) {
        const auto label = unicode ? span.text : ascii_fallback(span.text);
        if (color && focused_action && span.rgb == mauve)
            out += "\033[1;38;2;30;30;46;48;2;203;166;247m" + label + "\033[0m";
        else
            out += paint(label, span.rgb, color);
    }
    return out;
}

std::vector<std::string> wrap_block(std::string_view text, unsigned width, bool unicode) {
    return wrap(text, width ? width : 20, unicode);
}

bool port_excluded(unsigned port) { return port >= 19949 && port <= 19951; }

std::optional<unsigned> parse_port(std::string_view text) {
    if (text.empty() || text.size() > 5) return {};
    unsigned value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) return {};
    return value;
}
} // namespace

std::string render_screen(const Screen& screen, unsigned width, bool color, bool unicode, unsigned height) {
    if (width < 24) width = 24;
    Block block;
    std::size_t form_begin = 0, form_end = 0, focus_begin = 0, focus_end = 0;
    std::vector<std::size_t> row_starts;
    const auto rule_width = width > 1 ? width - 1 : width;
    Line top;
    top.push_back({" TST Swap Miner", mauve});
    if (screen.step != "1 OF 2" && screen.step != "2 OF 2" && screen.step != "CUSTOMIZE") {
        top.push_back({"  ·  ", surface});
        top.push_back({std::string(tst::mocha) + " setup", subtext});
    }
    if (!screen.step.empty()) {
        top.push_back({"  ", text});
        top.push_back({screen.step, overlay});
    }
    if (!screen.badge.empty()) {
        top.push_back({"  ·  ", surface});
        top.push_back({screen.badge, screen.badge.find("Enabled") != std::string::npos ? sapphire : overlay});
    }
    if (line_width(top) > width) {
        block.push_back({{" TST Swap Miner", mauve}, {"  ·  ", surface}, {std::string(tst::mocha), subtext}});
        if (!screen.step.empty()) {
            Line step{{" " + screen.step, overlay}};
            const auto badge_rgb = screen.badge.find("Enabled") != std::string::npos ? sapphire : overlay;
            if (!screen.badge.empty()) {
                Line combined = step;
                combined.push_back({"  ·  ", surface});
                combined.push_back({screen.badge, badge_rgb});
                if (line_width(combined) + 2 <= width) step = combined;
                else block.push_back(step), step = Line{{" " + screen.badge, badge_rgb}};
            }
            block.push_back(step);
        }
    } else {
        block.push_back(top);
    }
    block.push_back(rule_line("", surface, rule_width, unicode));
    block.push_back({});

    if (!screen.title.empty()) {
        const auto lines = wrap_block(screen.title, width - 2, unicode);
        for (const auto& line : lines)
            block.push_back({{" ", text}, {line, screen.success ? green : screen.cancelled ? red : lavender}});
        block.push_back({});
    }
    if (!screen.banner.empty()) {
        const auto bar = screen.banner_ok ? green : red;
        const std::string glyph = unicode ? (screen.banner_ok ? "\u2713 " : "\u2717 ")
                                          : (screen.banner_ok ? "[OK] " : "[FAIL] ");
        bool first = true;
        for (const auto& line : wrap_block(screen.banner, width > 8 ? width - 7 : width, unicode)) {
            block.push_back(Line{{unicode ? " \u258c" : " |", bar},
                                 {first ? " " + glyph : std::string(glyph.size() + 1, ' '), bar},
                                 {line, bar}});
            first = false;
        }
        block.push_back({});
    }
    for (const auto& body : screen.body) {
        if (body.empty()) {
            block.push_back({});
            continue;
        }
        for (const auto& line : wrap_block(body, width - 2, unicode))
            block.push_back({{" ", text}, {line, text}});
    }
    if (!screen.body.empty()) block.push_back({});

    unsigned field_label_width = 0;
    for (const auto& field : screen.fields)
        field_label_width = std::max(field_label_width,
            static_cast<unsigned>(visible_width(field.first)));
    if (width < 40 || field_label_width + 12 > width) {
        for (const auto& [label, value] : screen.fields) {
            block.push_back(Line{{" ", text}, {label, overlay}});
            for (const auto& row : wrap_block(value, width > 5 ? width - 5 : width, unicode))
                block.push_back(Line{{"   ", text}, {row, text}});
        }
    } else {
        for (const auto& [label, value] : screen.fields) {
            const auto label_width = static_cast<unsigned>(visible_width(label));
            const auto available = width > field_label_width + 4 ? width - field_label_width - 4 : 8;
            const auto lines = wrap_block(value, available, unicode);
            const auto padded = " " + label + std::string(field_label_width - label_width, ' ');
            if (lines.empty()) {
                block.push_back(field_line(padded, "", text));
                continue;
            }
            block.push_back(field_line(padded, lines.front(), text));
            for (std::size_t i = 1; i < lines.size(); ++i)
                block.push_back(Line{{std::string(field_label_width + 3, ' '), text}, {lines[i], text}});
        }
    }
    if (!screen.fields.empty()) block.push_back({});

    if (!screen.form.empty()) {
        form_begin = block.size();
        using Kind = FormRow::Kind;
        unsigned label_w = 0;
        for (const auto& row : screen.form)
            if (row.kind == Kind::text || row.kind == Kind::choice)
                label_w = std::max(label_w, static_cast<unsigned>(visible_width(row.label)));
        label_w = std::min<unsigned>(label_w, 22);
        unsigned info_w = 0;
        for (const auto& row : screen.form)
            if (row.kind == Kind::info && !row.label.empty())
                info_w = std::max(info_w, static_cast<unsigned>(visible_width(row.label)));
        info_w = std::min<unsigned>(std::max(info_w, label_w), 22);
        const bool wide = width >= 60;
        const std::string on = unicode ? "\u25c9 " : "(*) ", off = unicode ? "\u25cb " : "( ) ";
        for (std::size_t index = 0; index < screen.form.size(); ++index) {
            row_starts.push_back(block.size());
            const auto& row = screen.form[index];
            const bool focused = static_cast<int>(index) == screen.focus;
            if (focused) focus_begin = block.size();
            const std::string marker = focused ? (unicode ? " \u203a " : " > ") : "   ";
            const auto marker_rgb = focused ? mauve : surface;
            switch (row.kind) {
            case Kind::heading:
                if (!block.empty() && !block.back().empty()) block.push_back({});
                if (!row.label.empty())
                    for (const auto& line : wrap_block(row.label, width > 3 ? width - 3 : width, unicode))
                        block.push_back(Line{{" " + line, lavender}});
                break;
            case Kind::info: {
                const auto rgb = row.good ? green : row.warn ? yellow : subtext;
                if (!row.label.empty() && wide) {
                    const auto lw = static_cast<unsigned>(visible_width(row.label));
                    const auto pad = std::max(lw, info_w);
                    const auto avail = width > pad + 4 ? width - pad - 4 : 12u;
                    const auto lines = wrap_block(row.value, avail, unicode);
                    block.push_back(Line{{" " + row.label + std::string(pad - lw, ' ') + "  ", overlay},
                                         {lines.empty() ? std::string() : lines.front(), rgb}});
                    for (std::size_t i = 1; i < lines.size(); ++i)
                        block.push_back(Line{{std::string(pad + 3, ' '), text}, {lines[i], rgb}});
                } else {
                    const auto value = row.label.empty() ? row.value : row.label + ": " + row.value;
                    for (const auto& line : wrap_block(value, width > 3 ? width - 3 : width, unicode))
                        block.push_back(Line{{"  ", text}, {line, rgb}});
                }
                break;
            }
            case Kind::text: {
                const std::string shown = row.masked ? std::string(row.value.size(), '*') : row.value;
                const auto box_cap = wide ? width - label_w - 8 : width - 6;
                const unsigned inner = std::max<unsigned>(8, std::min<unsigned>(box_cap > 4 ? box_cap - 4 : 8, 52));
                std::vector<Span> body;
                const auto cursor_glyph = cursor(unicode);
                if (shown.empty()) {
                    const auto room = inner > 2 ? inner - 1 : inner;
                    auto ph = clip(row.placeholder, room, unicode);
                    if (focused) body.push_back({cursor_glyph, mauve});
                    body.push_back({ph, overlay});
                    const auto used = static_cast<unsigned>(visible_width(ph)) + (focused ? 1 : 0);
                    if (used < inner) body.push_back({std::string(inner - used, ' '), text});
                } else {
                    std::string tail = shown;
                    const unsigned keep = inner > 2 ? inner - 1 : inner;
                    if (visible_width(tail) > keep) {
                        const std::string prefix = unicode ? "…" : "...";
                        const auto room = keep - visible_width(prefix);
                        std::size_t start = tail.size();
                        for (std::size_t count = 0; count < room && start > 0; ++count) {
                            --start;
                            while (start > 0 && (static_cast<unsigned char>(tail[start]) & 0xC0) == 0x80) --start;
                        }
                        tail = prefix + tail.substr(start);
                    }
                    body.push_back({tail, text});
                    unsigned used = static_cast<unsigned>(visible_width(tail));
                    if (focused) { body.push_back({cursor_glyph, mauve}); ++used; }
                    if (used < inner) body.push_back({std::string(inner - used, ' '), text});
                }
                const auto edge = focused ? mauve : overlay;
                Line box{{unicode ? "\u2595 " : "[ ", edge}};
                box.insert(box.end(), body.begin(), body.end());
                box.push_back({unicode ? " \u258f" : " ]", edge});
                if (wide) {
                    Line line{{marker, marker_rgb},
                              {row.label + std::string(label_w > visible_width(row.label) ? label_w - visible_width(row.label) : 0, ' ') + "  ",
                               focused ? text : subtext}};
                    line.insert(line.end(), box.begin(), box.end());
                    block.push_back(line);
                } else {
                    block.push_back(Line{{marker, marker_rgb}, {row.label, focused ? text : subtext}});
                    Line line{{"   ", text}};
                    line.insert(line.end(), box.begin(), box.end());
                    block.push_back(line);
                }
                break;
            }
            case Kind::choice: {
                Line options;
                std::size_t total = 0;
                for (std::size_t i = 0; i < row.choices.size(); ++i) {
                    const bool available = row.choice_enabled.empty() || row.choice_enabled[i];
                    const bool chosen = i == row.selected && available;
                    const bool good = row.choices[i].rfind("Enabled", 0) == 0;
                    const auto rgb = chosen ? (good ? green : text) : overlay;
                    if (i) options.push_back({"   ", text});
                    options.push_back({chosen ? on : off, chosen ? (good ? green : mauve) : surface});
                    const auto label = row.choices[i] + (available ? "" : " (unavailable)");
                    options.push_back({label, rgb});
                    total += visible_width(label) + 5;
                }
                const auto prefix = wide ? label_w + 5 : 3;
                if (wide && total + prefix < width) {
                    Line line{{marker, marker_rgb},
                              {row.label + std::string(label_w > visible_width(row.label) ? label_w - visible_width(row.label) : 0, ' ') + "  ",
                               focused ? text : subtext}};
                    line.insert(line.end(), options.begin(), options.end());
                    block.push_back(line);
                } else {
                    block.push_back(Line{{marker, marker_rgb}, {row.label, focused ? text : subtext}});
                    for (std::size_t i = 0; i < row.choices.size(); ++i) {
                        const bool available = row.choice_enabled.empty() || row.choice_enabled[i];
                        const bool chosen = i == row.selected && available;
                        const bool good = row.choices[i].rfind("Enabled", 0) == 0;
                        const auto label = row.choices[i] + (available ? "" : " (unavailable)");
                        const auto lines = wrap_block(label, width > 8 ? width - 8 : width, unicode);
                        for (std::size_t j = 0; j < lines.size(); ++j)
                            block.push_back(Line{{j ? "     " : std::string("   ") + (chosen ? on : off),
                                                  chosen ? (good ? green : mauve) : surface},
                                                 {lines[j], chosen ? text : overlay}});
                    }
                }
                break;
            }
            case Kind::action: {
                const auto label = !row.enabled ? row.label + " (unavailable)" :
                    focused ? "[ " + row.label + " ]" : row.label;
                const auto rows = wrap_block(label, width > 6 ? width - 6 : width, unicode);
                for (std::size_t i = 0; i < rows.size(); ++i)
                    block.push_back(Line{{i ? std::string("   ") : marker, marker_rgb},
                                         {rows[i], !row.enabled ? overlay : focused ? mauve : subtext}});
                break;
            }
            }
            if (!row.error.empty())
                for (const auto& line : wrap_block(row.error, width > 8 ? width - 8 : width, unicode))
                    block.push_back(Line{{unicode ? "   \u2717 " : "   ! ", red}, {line, red}});
            if (focused) focus_end = block.size();
        }
        form_end = block.size();
        row_starts.push_back(form_end);
        block.push_back({});
    }

    for (std::size_t i = 0; i < screen.options.size(); ++i) {
        const bool selected = i == screen.selected;
        const std::string prefix = selected ? (unicode ? " › " : " > ") : "   ";
        const auto lines = wrap_block(screen.options[i], width > 4 ? width - 4 : width, unicode);
        if (lines.empty()) continue;
        block.push_back(Line{{prefix, selected ? mauve : surface},
                             {lines.front(), selected ? text : subtext}});
        for (std::size_t j = 1; j < lines.size(); ++j)
            block.push_back(Line{{"     ", text}, {lines[j], selected ? text : subtext}});
    }
    if (!screen.options.empty()) block.push_back({});

    if (!screen.input.empty() || screen.masked) {
        const std::string shown = screen.masked ? std::string(screen.input.size(), '*') : screen.input;
        Line line{{"   ", text}, {clip(shown, width > 6 ? width - 4 : width, unicode), text},
                  {cursor(unicode), mauve}};
        block.push_back(line);
        block.push_back({});
    }
    if (!screen.error.empty()) {
        for (const auto& line : wrap_block(screen.error, width > 4 ? width - 4 : width, unicode))
            block.push_back(Line{{" ! ", red}, {line, red}});
        block.push_back({});
    }
    if (!screen.note.empty()) {
        for (const auto& line : wrap_block(screen.note, width > 3 ? width - 3 : width, unicode))
            block.push_back(Line{{"  ", text}, {line, overlay}});
        block.push_back({});
    }
    if (!screen.hint.empty()) {
        for (const auto& line : wrap_block(screen.hint, width > 3 ? width - 3 : width, unicode))
            block.push_back(Line{{"  ", text}, {line, yellow}});
        block.push_back({});
    }
    block.push_back(rule_line("", surface, rule_width, unicode));
    for (const auto& line : wrap_block(screen.footer, width - 2, unicode))
        block.push_back(Line{{" " + line, overlay}});

    // Keep the focused control on screen on small terminals. Crop only form rows;
    // headings and navigation instructions stay visible. The last terminal row
    // is reserved for the newline to avoid scrolling the header away.
    if (height > 1 && block.size() >= height && form_end > form_begin && focus_end > focus_begin) {
        const auto fixed = block.size() - (form_end - form_begin);
        if (height > fixed + 3) {
            const auto capacity = height - fixed - 3;
            if (form_end - form_begin > capacity) {
                auto start = std::min({focus_begin, form_end - capacity,
                    std::max(form_begin, focus_end > capacity ? focus_end - capacity : form_begin)});
                // Keep a choice label with its options when possible.
                const auto first_row = std::lower_bound(row_starts.begin(), row_starts.end(), start);
                if (first_row != row_starts.end() && *first_row <= focus_begin) start = *first_row;
                auto end = std::min(start + capacity, form_end);
                const auto last_row = std::upper_bound(row_starts.begin(), row_starts.end(), end);
                if (last_row != row_starts.begin() && *std::prev(last_row) >= focus_end) end = *std::prev(last_row);
                Block visible(block.begin(), block.begin() + form_begin);
                if (start > form_begin) visible.push_back({{"  ... more above", overlay}});
                const auto focus_offset = visible.size() + focus_begin - start;
                const auto focus_length = std::min(focus_end, end) - focus_begin;
                visible.insert(visible.end(), block.begin() + start, block.begin() + end);
                focus_begin = focus_offset;
                focus_end = focus_offset + focus_length;
                if (end < form_end) visible.push_back({{"  ... more below", overlay}});
                visible.insert(visible.end(), block.begin() + form_end, block.end());
                block = std::move(visible);
            }
        }
    }
    std::string out;
    const bool action_focused = screen.focus >= 0 && static_cast<std::size_t>(screen.focus) < screen.form.size() &&
        screen.form[screen.focus].kind == FormRow::Kind::action;
    for (std::size_t i = 0; i < block.size(); ++i) {
        out += " ";
        out += paint_line(pad_line(block[i], width > 1 ? width - 1 : width), color, unicode,
                          action_focused && i >= focus_begin && i < focus_end);
        out += '\n';
    }
    return out;
}

bool validate_pool(std::string_view endpoint, std::string& error) {
    if (endpoint.empty()) {
        error = "A pool endpoint is required, for example pool.example:3333.";
        return false;
    }
    try {
        (void)tst::stratum::parse_pool_endpoint(endpoint);
        return true;
    } catch (const std::invalid_argument& exception) {
        error = exception.what();
        if (endpoint.find("://") != std::string_view::npos)
            error = "Use HOST:PORT without a scheme or path.";
        return false;
    }
}

bool validate_login(std::string_view login, std::string& error) {
    if (login.empty()) {
        error = "A public wallet address or pool login is required. Never enter a private key.";
        return false;
    }
    if (login.size() > 128) {
        error = "Wallet/login must be at most 128 characters.";
        return false;
    }
    for (const unsigned char c : login) {
        if (c <= 32 || c == 127) {
            error = "Wallet/login must not contain spaces or control characters.";
            return false;
        }
    }
    return true;
}

bool validate_worker(std::string_view worker, std::string& error) {
    if (worker.size() > 128) {
        error = "Worker credential must be at most 128 characters.";
        return false;
    }
    for (const unsigned char c : worker) {
        if (c < 32 || c == 127) {
            error = "Worker credential must not contain control characters.";
            return false;
        }
    }
    return true;
}

bool validate_profile_name(std::string_view name, std::string& error) {
    if (name.empty() || name.size() > 64 || name == "." || name == "..") {
        error = "Profile name must be 1-64 letters, digits, '.', '_' or '-'.";
        return false;
    }
    if (name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") !=
        std::string_view::npos) {
        error = "Profile name must use 1-64 letters, digits, '.', '_' or '-'.";
        return false;
    }
    return true;
}

bool validate_observatory_port(std::string_view text, std::string& error) {
    const auto port = parse_port(text);
    if (!port || *port < 1024 || *port > 65535) {
        error = "Port must be a number from 1024 to 65535.";
        return false;
    }
    return true;
}

bool validate_electricity_rate(std::string_view text, std::string& error) {
    if (text.empty()) return true;
    try {
        const auto value = std::stod(std::string(text));
        if (!std::isfinite(value) || value < 0 || value > 1000000) {
            error = "Rate must be a number between 0 and 1000000.";
            return false;
        }
        return true;
    } catch (...) {
        error = "Rate must be a number, for example 0.18.";
        return false;
    }
}

std::string startup_command(const std::filesystem::path& config, const std::string& profile) {
#ifdef _WIN32
    const std::string launcher = "tst-swap-miner.exe";
#else
    const std::string launcher = "./tst-swap-miner";
#endif
    return launcher + " --run --config \"" + config.string() + "\" --profile \"" + profile + "\"";
}

namespace {
// ---------------------------------------------------------------------------
// Minimal interactive terminal. Raw single-key input on POSIX and Windows.
// ---------------------------------------------------------------------------
enum class Key { up, down, left, right, enter, backspace, escape, tab, character,
                 ctrl_c, none };

class Terminal {
public:
    Terminal() {
#ifdef _WIN32
        input_ = GetStdHandle(STD_INPUT_HANDLE);
        interactive_ = input_ != INVALID_HANDLE_VALUE && GetConsoleMode(input_, &original_) &&
            GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &original_output_);
#else
        interactive_ = isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
#endif
        color_ = use_color("auto");
        unicode_ = use_unicode("auto");
    }
    ~Terminal() { restore(); }
    bool interactive() const { return interactive_; }
    bool color() const { return color_; }
    bool unicode() const { return unicode_; }
    unsigned width() const { return terminal_width(); }
    unsigned height() const {
#ifdef _WIN32
        CONSOLE_SCREEN_BUFFER_INFO info{};
        if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info))
            return static_cast<unsigned>(info.srWindow.Bottom - info.srWindow.Top + 1);
#else
        winsize window{};
        if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &window) == 0) return window.ws_row;
#endif
        return 0;
    }

    bool enable() {
        if (!interactive_) return false;
#ifdef _WIN32
        DWORD mode = original_;
        mode &= ~(ENABLE_ECHO_INPUT | ENABLE_LINE_INPUT | ENABLE_PROCESSED_INPUT);
        if (!SetConsoleMode(input_, mode)) return false;
        enabled_ = true;
        DWORD output = original_output_ | ENABLE_VIRTUAL_TERMINAL_PROCESSING;
        SetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), output);
        set_terminal_title(tst::product);
        std::cout << "\033[?25l";
        return true;
#else
        if (tcgetattr(STDIN_FILENO, &original_) != 0) return false;
        auto raw = original_;
        raw.c_lflag &= ~(ICANON | ECHO | ISIG);
        raw.c_iflag &= ~(IXON | ICRNL);
        raw.c_cc[VMIN] = 1;
        raw.c_cc[VTIME] = 0;
        if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) != 0) return false;
        enabled_ = true;
        set_terminal_title(tst::product);
        std::cout << "\033[?25l" << std::flush;
        return true;
#endif
    }
    void restore() {
        if (!enabled_) return;
#ifdef _WIN32
        SetConsoleMode(input_, original_);
        SetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), original_output_);
        std::cout << "\033[?25h" << std::flush;
#else
        tcsetattr(STDIN_FILENO, TCSANOW, &original_);
        std::cout << "\033[?25h" << std::flush;
#endif
        enabled_ = false;
    }
    void clear() const {
        std::cout << "\033[2J\033[H" << std::flush;
    }
    void draw(const Screen& screen) const {
        clear();
        std::cout << render_screen(screen, width(), color_, unicode_, height()) << std::flush;
    }
    Key read(char& character) {
        character = 0;
#ifdef _WIN32
        const auto first = _getch();
        if (first == 0 || first == 224) {
            const auto second = _getch();
            switch (second) {
            case 15: // Shift-Tab
            case 72: return Key::up;
            case 80: return Key::down;
            case 75: return Key::left;
            case 77: return Key::right;
            default: return Key::none;
            }
        }
        return decode(first, character);
#else
        unsigned char first = 0;
        if (::read(STDIN_FILENO, &first, 1) != 1) return Key::none;
        if (first == 27) {
            pollfd descriptor{STDIN_FILENO, POLLIN, 0};
            if (poll(&descriptor, 1, 25) <= 0) return Key::escape;
            unsigned char next = 0;
            if (::read(STDIN_FILENO, &next, 1) != 1) return Key::escape;
            if (next != '[' && next != 'O') return Key::escape;
            unsigned char third = 0;
            if (::read(STDIN_FILENO, &third, 1) != 1) return Key::escape;
            switch (third) {
            case 'A': return Key::up;
            case 'B': return Key::down;
            case 'C': return Key::right;
            case 'D': return Key::left;
            case 'Z': return Key::up;   // Shift-Tab
            default: return Key::none;
            }
        }
        return decode(first, character);
#endif
    }

private:
    static Key decode(int value, char& character) {
        const auto ch = static_cast<unsigned char>(value);
        if (ch == 3) return Key::ctrl_c;
        if (ch == '\r' || ch == '\n') return Key::enter;
        if (ch == 127 || ch == 8) return Key::backspace;
        if (ch == '\t') return Key::tab;
        if (ch == 27) return Key::escape;
        if (ch >= 32 && ch < 127) {
            character = static_cast<char>(ch);
            return Key::character;
        }
        return Key::none;
    }
#ifdef _WIN32
    HANDLE input_ = INVALID_HANDLE_VALUE;
    DWORD original_ = 0, original_output_ = 0;
#else
    termios original_{};
#endif
    bool interactive_ = false, enabled_ = false, color_ = false, unicode_ = false;
};

// ---------------------------------------------------------------------------
// Wizard state
// ---------------------------------------------------------------------------
struct State {
    hardware::Probe hardware;
    tst::config::Settings settings;
    std::filesystem::path config_path;
    bool config_exists = false;
    bool config_valid = true;
    std::string profile = "default";
    bool set_default = true;
    bool guardian = false;
    bool keep_unavailable_guardian = false; // explicit save-only decision for existing protection
    bool advanced_thermal = false;
    tst::aurel::installer::Context aurel_context;
    tst::aurel::installer::Status advanced_thermal_status;
    std::string advanced_thermal_result;
    bool observatory = false;
    bool persist = true;
    bool history = true;
    bool accepted = false;
    bool jobs = false;
    bool compact = true;
    std::string primary, backup, login, worker;
    tst::config::GuardianSettings guardian_limits;
    GuardianThermalCoverage guardian_coverage;
    GuardianThermalCoverage recommended_coverage;
    std::string recommended_pci;
    bool guardian_device_matches = true;
    std::string connect_banner;
    bool connect_ok = false;
    // Form-bound presentation state.
    unsigned layout_index = 0;      // 0 auto, 1 12g, 2 8g
    unsigned aurel_choice = 0;      // 0 disabled, 1 use available library, 2 install isolated library
    unsigned console_index = 0;     // 0 compact, 1 detailed
    unsigned notify_index = 0;      // 0 off, 1 accepted shares, 2 shares and new jobs, 3 new jobs only
    std::string port_text = "9410", rate_text, path_text;
    bool start_requested = false;
};

void add_offline_thermal_guidance(Screen& screen) {
    screen.body.push_back("Offline option: obtain the official package for this exact driver version and architecture on a connected machine.");
    screen.body.push_back("Obtain its SHA-256 from NVIDIA's authenticated signed repository metadata (.deb) or official published checksum (.run).");
    screen.body.push_back("Transfer the package and authenticated digest securely. Use a regular file owned by you or root; remove group/world write permission on your private copy (chmod go-w PATH).");
    screen.body.push_back("Run ./tst-swap-miner --install-advanced-thermal --advanced-thermal-package PATH --advanced-thermal-sha256 HEX");
}

// Bounded, explicitly authorized TCP reachability check. No protocol bytes are
// sent or received; no login, job request or share submission occurs.
std::string tcp_reachability_raw(std::string host, unsigned port) {
#ifdef _WIN32
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return "Winsock startup failed";
#endif
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* addresses = nullptr;
    const auto service = std::to_string(port);
    if (getaddrinfo(std::string(host).c_str(), service.c_str(), &hints, &addresses) != 0) {
#ifdef _WIN32
        WSACleanup();
#endif
        return "DNS resolution failed";
    }
    std::string result = "connection failed";
    for (auto* address = addresses; address; address = address->ai_next) {
#ifdef _WIN32
        SOCKET socket = ::socket(address->ai_family, address->ai_socktype, address->ai_protocol);
        if (socket == INVALID_SOCKET) continue;
        u_long mode = 1;
        ioctlsocket(socket, FIONBIO, &mode);
        const auto connected = ::connect(socket, address->ai_addr, static_cast<int>(address->ai_addrlen));
        if (connected == 0) {
            result = "TCP connection succeeded";
            closesocket(socket);
            break;
        }
        fd_set writable;
        FD_ZERO(&writable);
        FD_SET(socket, &writable);
        timeval timeout{3, 0};
        const auto ready = select(0, nullptr, &writable, nullptr, &timeout);
        if (ready > 0) result = "TCP connection succeeded";
        closesocket(socket);
        if (ready > 0) break;
#else
        const int socket = ::socket(address->ai_family, address->ai_socktype | SOCK_CLOEXEC, address->ai_protocol);
        if (socket < 0) continue;
        const auto flags = fcntl(socket, F_GETFL, 0);
        fcntl(socket, F_SETFL, flags | O_NONBLOCK);
        const auto connected = ::connect(socket, address->ai_addr, address->ai_addrlen);
        if (connected == 0) {
            result = "TCP connection succeeded";
            ::close(socket);
            break;
        }
        pollfd descriptor{socket, POLLOUT, 0};
        const auto ready = poll(&descriptor, 1, 3000);
        int error = 0;
        socklen_t length = sizeof(error);
        const bool ok = ready > 0 && getsockopt(socket, SOL_SOCKET, SO_ERROR, &error, &length) == 0 && error == 0;
        if (ok) result = "TCP connection succeeded";
        ::close(socket);
        if (ok) break;
#endif
    }
    freeaddrinfo(addresses);
#ifdef _WIN32
    WSACleanup();
#endif
    return result;
}

std::optional<std::string> tcp_reachability(std::string_view host, unsigned port) {
    struct Shared {
        std::mutex mutex;
        std::condition_variable condition;
        bool done = false;
        std::string result;
    };
    auto shared = std::make_shared<Shared>();
    std::thread([shared, host = std::string(host), port] {
        auto result = tcp_reachability_raw(host, port);
        {
            std::lock_guard lock(shared->mutex);
            shared->result = std::move(result);
            shared->done = true;
        }
        shared->condition.notify_all();
    }).detach();
    std::unique_lock lock(shared->mutex);
    if (!shared->condition.wait_for(lock, std::chrono::milliseconds(3500),
            [&] { return shared->done; }))
        return "timed out after 3.5 seconds";
    return shared->result;
}

std::string profile_from_config(const std::filesystem::path& path, const std::string& requested) {
    if (!requested.empty()) return requested;
    try {
        if (!path.empty() && std::filesystem::exists(path)) {
            const auto settings = tst::config::load_file(path);
            return settings.profile;
        }
    } catch (...) {}
    return "default";
}

tst::config::Settings assemble(State& state) {
    auto settings = state.settings;
    settings.pool.endpoints.clear();
    if (!state.primary.empty()) settings.pool.endpoints.push_back(state.primary);
    if (!state.backup.empty()) settings.pool.endpoints.push_back(state.backup);
    // The wizard edits the first two endpoints; preserve any additional failovers.
    const auto& original = state.settings.pool.endpoints;
    if (original.size() > 2)
        settings.pool.endpoints.insert(settings.pool.endpoints.end(), original.begin() + 2, original.end());
    settings.pool.login = state.login;
    settings.pool.password = state.worker;
    if (state.guardian) {
        settings.guardian = state.guardian_limits;
        if (settings.guardian.directory.empty()) {
            const auto base = tst::config::state_directory();
            settings.guardian.directory = (base.empty() ? std::filesystem::path("guardian") :
                base / "guardian").string();
        }
        settings.watchdog.enabled = true;
    } else {
        settings.guardian = {};
    }
    if (state.observatory) settings.observatory.monitor_port = state.settings.observatory.monitor_port.value_or(9410);
    else settings.observatory.monitor_port.reset();
    settings.statistics.persist = state.persist;
    settings.statistics.history_enabled = state.persist && state.history;
    settings.console.compact = state.compact;
    settings.console.accepted_notifications = state.accepted;
    settings.console.job_notifications = state.jobs;
    settings.observatory.advanced_thermal = state.advanced_thermal;
    settings.profile = state.profile;
    return settings;
}

const hardware::Gpu* selected_gpu(const State& state) {
    if (state.settings.multi_gpu.enabled) return hardware::primary_gpu(state.hardware);
    for (const auto& gpu : state.hardware.gpus) {
        if (state.settings.device.uuid && !state.settings.device.uuid->empty() ? gpu.uuid == *state.settings.device.uuid :
            gpu.index == static_cast<int>(state.settings.device.index)) return &gpu;
    }
    return nullptr;
}

std::string normalize_pci(std::string pci) {
    if (pci.size() == 16 && pci.starts_with("0000")) pci.erase(0, 4);
    for (auto& ch : pci) if (ch >= 'A' && ch <= 'F') ch += 'a' - 'A';
    return pci;
}

bool plan_devices(const State& state, const std::string& layout, tst::deviceselect::Plan& plan) {
    std::string error;
    return tst::deviceselect::plan_selection(state.hardware, state.settings, layout, plan, error);
}

void detect_guardian_coverage(State& state) {
    const auto& limits = state.guardian_limits;
    if (state.settings.multi_gpu.enabled) {
        tst::deviceselect::Plan plan;
        if (!plan_devices(state, "auto", plan) || plan.devices.empty()) {
            state.guardian_device_matches = limits.pci.empty();
            return;
        }
        // The existing multi-GPU Guardian applies the same thermal limits to
        // every selected device, so recommend only their shared readable sensors.
        state.recommended_pci = plan.devices.front().gpu->pci;
        state.recommended_coverage = {true, true, true, true};
        state.guardian_device_matches = limits.pci.empty();
        for (const auto& device : plan.devices) {
            const auto& pci = device.gpu->pci;
            if (normalize_pci(pci) == normalize_pci(limits.pci)) {
                state.guardian_device_matches = true;
                state.recommended_pci = pci;
            }
            const auto coverage = probe_guardian_thermal(pci);
            state.recommended_coverage.core &= coverage.core;
            state.recommended_coverage.hotspot &= coverage.hotspot;
            state.recommended_coverage.memory &= coverage.memory;
            state.recommended_coverage.memory_junction &= coverage.memory_junction;
        }
        state.guardian_coverage = state.guardian_device_matches ? state.recommended_coverage : GuardianThermalCoverage{};
    } else {
        if (const auto* gpu = selected_gpu(state)) state.recommended_pci = gpu->pci;
        state.recommended_coverage = probe_guardian_thermal(state.recommended_pci);
        state.guardian_device_matches = limits.pci.empty() || (!state.recommended_pci.empty() &&
            normalize_pci(limits.pci) == normalize_pci(state.recommended_pci));
        state.guardian_coverage = state.guardian_device_matches ? state.recommended_coverage : GuardianThermalCoverage{};
    }
}

bool aurel_available(const State& state) {
    return state.aurel_context.driver_available && state.aurel_context.gpu_available &&
        state.advanced_thermal_status.capability_available;
}

void prefill(State& state, const std::filesystem::path& explicit_config, const std::string& cli_profile) {
    state.hardware = hardware::probe();
    state.config_path = explicit_config;
    if (state.config_path.empty()) state.config_path = tst::config::discovery_config_path();
    if (state.config_path.empty()) state.config_path = "tst-swap-miner-config.json";
    std::error_code ec;
    state.config_exists = std::filesystem::is_regular_file(state.config_path, ec) && !ec;
    state.settings = tst::config::builtin_defaults();
    std::string loaded_profile;
    if (state.config_exists) {
        try {
            const auto loaded = tst::config::load_file(state.config_path, cli_profile);
            state.settings = loaded;
            loaded_profile = loaded.profile;
        } catch (const std::exception&) {
            // A requested new profile is not a corrupt configuration file.
            // Load the existing default as its starting point and preserve the other profiles.
            try {
                state.settings = tst::config::load_file(state.config_path);
            } catch (...) {
                state.config_valid = false;
            }
        }
    }
    state.profile = profile_from_config(state.config_path, cli_profile);
    if (!loaded_profile.empty()) state.profile = loaded_profile;
    if (!state.settings.pool.endpoints.empty()) state.primary = state.settings.pool.endpoints[0];
    if (state.settings.pool.endpoints.size() > 1) state.backup = state.settings.pool.endpoints[1];
    state.login = state.settings.pool.login;
    state.worker = state.settings.pool.password;
    state.guardian = state.settings.guardian_requested();
    state.guardian_limits = state.settings.guardian;
    detect_guardian_coverage(state);
    if (!state.guardian) {
        state.guardian_limits.pci = state.recommended_pci;
        state.guardian_coverage = state.recommended_coverage;
        state.guardian_limits.core_c = state.guardian_coverage.core ? 80 : 0;
        state.guardian_limits.hotspot_c = state.guardian_coverage.hotspot ? 95 : 0;
        state.guardian_limits.memory_c = state.guardian_coverage.memory ? 95 : 0;
    }
    state.observatory = state.settings.observatory.monitor_port.has_value();
    state.advanced_thermal = state.settings.observatory.advanced_thermal;
    state.aurel_context = tst::aurel::installer::detect_system_context();
    // Local detection only. Do not contact repositories until installation is requested.
    state.advanced_thermal_status = tst::aurel::installer::check_status(
        state.aurel_context, {}, true, false);
    state.persist = state.settings.statistics.persist;
    state.history = state.settings.statistics.history_enabled;
    state.compact = state.settings.console.compact;
    state.accepted = state.settings.console.accepted_notifications;
    state.jobs = state.settings.console.job_notifications;
    if (!state.config_exists) {
        // Guided first-run defaults: compact console and useful local
        // statistics, with notifications still off and no listener enabled.
        state.compact = true;
        state.persist = true;
        state.history = true;
        state.accepted = false;
        state.jobs = false;
        state.observatory = false;
        // The local-only probe already applies the provider's trust and capability checks.
        state.advanced_thermal = aurel_available(state);
        state.settings.device.memory_layout = "auto";
    }
    if (!state.config_exists) state.guardian = state.guardian_coverage.any();   // recommended when sensors exist
    state.layout_index = state.settings.device.memory_layout == "12g" ? 1u :
                         state.settings.device.memory_layout == "8g" ? 2u : 0u;
    state.aurel_choice = state.advanced_thermal ? 1u : 0u;
    state.console_index = state.compact ? 0u : 1u;
    state.notify_index = state.jobs ? (state.accepted ? 2u : 3u) : state.accepted ? 1u : 0u;
    state.port_text = std::to_string(state.settings.observatory.monitor_port.value_or(9410));
    if (state.settings.statistics.electricity_rate_per_kwh) {
        std::ostringstream rate;
        rate.precision(17);
        rate << *state.settings.statistics.electricity_rate_per_kwh;
        state.rate_text = rate.str();
    }
    state.path_text = state.config_path.string();
}

// ---------------------------------------------------------------------------
// Two normal screens and explicitly requested customization pages.
// ---------------------------------------------------------------------------
enum class Page { connection, finish, customize, pools, hardware, monitoring, preferences, profile };
enum RowId : int {
    r_pool = 1, r_login, r_worker, r_backup, r_layout, r_guardian, r_repair_guardian, r_keep_guardian,
    r_aurel, r_observatory, r_port, r_stats, r_history, r_rate, r_console, r_notify,
    r_profile, r_path, r_check, r_save, r_start, r_continue, r_back, r_customize,
    r_pools, r_hardware, r_monitoring, r_preferences, r_file,
    r_static = 1000
};

struct Item {
    int id = r_static;
    FormRow row;
    std::string* text = nullptr;
    unsigned* index = nullptr;
    bool* flag = nullptr;
    bool focusable() const {
        if (row.kind == FormRow::Kind::choice) {
            // A configured unavailable value may be changed to an available one.
            const auto selected = index ? *index : *flag ? 1u : 0u;
            for (unsigned i = 0; i < row.choices.size(); ++i)
                if (i != selected && (row.choice_enabled.empty() || row.choice_enabled[i])) return true;
            return false;
        }
        return row.kind == FormRow::Kind::text ||
            (row.kind == FormRow::Kind::action && row.enabled);
    }
};

Item heading(std::string label) {
    Item item; item.row.kind = FormRow::Kind::heading; item.row.label = std::move(label); return item;
}
Item info(std::string label, std::string value, bool good = false, bool warn = false) {
    Item item; item.row.kind = FormRow::Kind::info; item.row.label = std::move(label);
    item.row.value = std::move(value); item.row.good = good; item.row.warn = warn; return item;
}
Item text_item(int id, std::string label, std::string& value, std::string placeholder,
               bool masked = false) {
    Item item; item.id = id; item.text = &value; item.row.kind = FormRow::Kind::text;
    item.row.label = std::move(label); item.row.placeholder = std::move(placeholder);
    item.row.masked = masked; return item;
}
Item toggle_item(int id, std::string label, bool& value) {
    Item item; item.id = id; item.flag = &value; item.row.kind = FormRow::Kind::choice;
    item.row.label = std::move(label); item.row.choices = {"Disabled", "Enabled"};
    return item;
}
Item choice_item(int id, std::string label, unsigned& value, std::vector<std::string> choices) {
    Item item; item.id = id; item.index = &value; item.row.kind = FormRow::Kind::choice;
    item.row.label = std::move(label); item.row.choices = std::move(choices);
    return item;
}
Item action_item(int id, std::string label, bool enabled = true) {
    Item item; item.id = id; item.row.kind = FormRow::Kind::action;
    item.row.label = std::move(label); item.row.enabled = enabled; return item;
}

std::string layout_name(unsigned index) { return index == 0 ? "auto" : index == 1 ? "12g" : "8g"; }

bool guardian_conflict(const State& state) {
    if (!state.guardian) return false;
    const auto& limits = state.guardian_limits;
    const auto& coverage = state.guardian_coverage;
    return !state.guardian_device_matches || (limits.core_c && !coverage.core) ||
           (limits.hotspot_c && !coverage.hotspot) || (limits.memory_c && !coverage.memory) ||
           (limits.memory_junction_c && !coverage.memory_junction);
}

bool layout_available(const State& state, unsigned index) {
    if (tst::deviceselect::constellation_requested(state.settings)) {
        tst::deviceselect::Plan plan;
        return plan_devices(state, layout_name(index), plan);
    }
    const auto* gpu = selected_gpu(state);
    if (!gpu || !hardware::evaluate_launch_compatibility(state.hardware, *gpu).compatible) return false;
    const auto& plan = tst::default_coin.algo.memory;
    const auto budget = hardware::admission_budget(*gpu, plan);
    return memory::admit(plan, memory::parse_layout(layout_name(index)), budget).admitted;
}

bool hardware_ready(const State& state) {
    return layout_available(state, state.layout_index);
}

std::string guardian_summary(const State& state) {
    if (guardian_conflict(state)) return state.keep_unavailable_guardian ?
        "Existing protection kept - mining unavailable" : "Needs attention - configured sensors unavailable";
    if (!state.guardian) return state.recommended_coverage.any() ? "Off" : "Unavailable - no temperature sensors";
    std::string limits;
    const auto add = [&](const char* name, unsigned value) {
        if (!value) return;
        if (!limits.empty()) limits += ", ";
        limits += std::string(name) + " " + std::to_string(value) + " C";
    };
    add("GPU", state.guardian_limits.core_c);
    add("hotspot", state.guardian_limits.hotspot_c);
    add("memory", state.guardian_limits.memory_c);
    add("VRAM junction", state.guardian_limits.memory_junction_c);
    if (limits.empty() && state.guardian_limits.memory_junction_c == 0 &&
        state.guardian_coverage.memory_junction)
        limits = "VRAM junction auto 95 C";
    return limits.empty() ? "On (no temperature limits)" : "On - " + limits;
}

std::vector<Item> items_for(State& state, Page page) {
    std::vector<Item> items;
    switch (page) {
    case Page::connection:
        items.push_back(text_item(r_pool, "Pool address", state.primary, "pool.example:3333"));
        items.push_back(text_item(r_login, "Wallet / login", state.login, "Public wallet address or pool login"));
        items.push_back(heading(""));
        items.push_back(action_item(r_continue, "Continue"));
        break;
    case Page::finish: {
        const auto* gpu = selected_gpu(state);
        if (hardware_ready(state))
            items.push_back(info("Hardware", state.settings.multi_gpu.enabled ? "Existing multi-GPU settings" :
                gpu ? hardware::short_gpu_name(gpu->name) + " - " +
                (state.layout_index == 0 ? "automatic settings" : layout_name(state.layout_index)) : "Existing device selection"));
        else
            items.push_back(info("Hardware", "Mining unavailable - check GPU or settings", false, true));
        items.push_back(info("Guardian", guardian_summary(state), state.guardian && !guardian_conflict(state),
            !state.guardian || guardian_conflict(state)));
        if (state.advanced_thermal && !aurel_available(state))
            items.push_back(info("Aurel", "Unavailable - optional monitoring", false, true));
        items.push_back(heading(""));
        items.push_back(action_item(r_start, "Save and start mining", hardware_ready(state) && !guardian_conflict(state)));
        items.push_back(action_item(r_save, "Save and exit", !guardian_conflict(state) || state.keep_unavailable_guardian));
        items.push_back(action_item(r_customize, "Customize settings"));
        items.push_back(action_item(r_back, "Back"));
        break;
    }
    case Page::customize:
        items.push_back(action_item(r_pools, "Pool and worker"));
        items.push_back(action_item(r_hardware, "Hardware and Guardian"));
        items.push_back(action_item(r_monitoring, "Additional monitoring"));
        items.push_back(action_item(r_preferences, "Display and statistics"));
        items.push_back(action_item(r_file, "Profile and file"));
        items.push_back(heading(""));
        items.push_back(action_item(r_continue, "Done"));
        break;
    case Page::pools:
        items.push_back(text_item(r_backup, "Backup pool", state.backup, "Optional HOST:PORT"));
        items.push_back(text_item(r_worker, "Worker credential", state.worker, "Optional - blank uses x", true));
        items.push_back(action_item(r_check, "Check pool connectivity"));
        items.push_back(action_item(r_continue, "Done"));
        break;
    case Page::hardware: {
        auto layout = choice_item(r_layout, "Memory layout", state.layout_index, {"Automatic (recommended)", "12G", "8G"});
        layout.row.choice_enabled = {true, layout_available(state, 1), layout_available(state, 2)};
        items.push_back(std::move(layout));
        auto guardian = toggle_item(r_guardian, "Guardian", state.guardian);
        guardian.row.choice_enabled = {true, state.recommended_coverage.any() && !guardian_conflict(state)};
        items.push_back(std::move(guardian));
        items.push_back(info("Protection", guardian_summary(state), state.guardian && !guardian_conflict(state), guardian_conflict(state)));
        if (guardian_conflict(state)) {
            const auto& limits = state.guardian_limits;
            const auto& coverage = state.guardian_coverage;
            if (!state.guardian_device_matches) items.push_back(info("GPU", "Configured device is unavailable", false, true));
            if (limits.core_c && !coverage.core) items.push_back(info("GPU limit", guardian_limit_text(limits.core_c, false), false, true));
            if (limits.hotspot_c && !coverage.hotspot) items.push_back(info("Hotspot limit", guardian_limit_text(limits.hotspot_c, false), false, true));
            if (limits.memory_c && !coverage.memory) items.push_back(info("Memory limit", guardian_limit_text(limits.memory_c, false), false, true));
            if (limits.memory_junction_c && !coverage.memory_junction)
                items.push_back(info("VRAM junction limit", guardian_limit_text(limits.memory_junction_c, false), false, true));
            items.push_back(action_item(r_repair_guardian, "Use supported temperature limits", state.recommended_coverage.any()));
            items.push_back(action_item(r_keep_guardian, "Keep protection and save only"));
        }
        items.push_back(action_item(r_continue, "Done"));
        break;
    }
    case Page::monitoring: {
        items.push_back(info("", "Aurel adds optional temperatures; reliable VRAM junction arms Guardian."));
        auto aurel = choice_item(r_aurel, "Aurel", state.aurel_choice, {"Disabled", "Enabled", "Install library"});
        aurel.row.choice_enabled = {true, aurel_available(state), thermal_install_available(state.aurel_context, state.advanced_thermal_status)};
        items.push_back(std::move(aurel));
        if (state.advanced_thermal && !aurel_available(state))
            items.push_back(info("", "Existing Aurel setting retained until you change it.", false, true));
        if (!state.advanced_thermal_result.empty()) items.push_back(info("", state.advanced_thermal_result));
        items.push_back(toggle_item(r_observatory, "Local dashboard", state.observatory));
        if (state.observatory) items.push_back(text_item(r_port, "Dashboard port", state.port_text, "9410"));
        items.push_back(action_item(r_continue, "Done"));
        break;
    }
    case Page::preferences:
        items.push_back(toggle_item(r_stats, "Local statistics", state.persist));
        if (state.persist) items.push_back(toggle_item(r_history, "Keep history", state.history));
        items.push_back(text_item(r_rate, "Electricity rate", state.rate_text, "Optional cost per kWh"));
        items.push_back(choice_item(r_console, "Console", state.console_index, {"Compact", "Detailed"}));
        items.push_back(choice_item(r_notify, "Notifications", state.notify_index, {"Off", "Accepted shares", "Shares and new jobs", "New jobs"}));
        items.push_back(action_item(r_continue, "Done"));
        break;
    case Page::profile:
        items.push_back(text_item(r_profile, "Profile name", state.profile, "default"));
        items.push_back(text_item(r_path, "Configuration file", state.path_text, "Path to configuration"));
        items.push_back(action_item(r_continue, "Done"));
        break;
    }
    return items;
}

enum class AurelFlow { proceed, stay, cancel };
// Applies Aurel only from the optional monitoring page.
// Installation and any large fallback download still require their own explicit consent.
AurelFlow apply_aurel_choice(Terminal& terminal, State& state) {
    if (state.aurel_choice == 1) {
        state.aurel_context = tst::aurel::installer::detect_system_context();
        state.advanced_thermal_status = tst::aurel::installer::check_status(state.aurel_context, {}, true);
        if (aurel_available(state)) {
            state.advanced_thermal = true;
            state.advanced_thermal_result = "Enabled: genuine thermal capabilities probed; display-only.";
        } else {
            state.advanced_thermal_result = "Aurel unavailable. Select Disabled or restore the library.";
            return AurelFlow::stay;
        }
        return AurelFlow::proceed;
    }
    if (state.aurel_choice == 2) {
        const auto context = tst::aurel::installer::detect_system_context();
        if (!thermal_install_available(context, state.advanced_thermal_status)) {
            state.aurel_context = context;
            state.advanced_thermal_result = "Library installation is unavailable on this device.";
            state.aurel_choice = state.advanced_thermal ? 1u : 0u;
            return AurelFlow::stay;
        }
        terminal.draw(thermal_lookup_consent_screen());
        char lookup_answer = 0;
        const auto lookup_choice = terminal.read(lookup_answer);
        if (lookup_choice == Key::ctrl_c) return AurelFlow::cancel;
        if (lookup_choice != Key::character || (lookup_answer != 'y' && lookup_answer != 'Y')) {
            state.aurel_choice = state.advanced_thermal ? 1u : 0u;
            return AurelFlow::proceed;
        }
        tst::aurel::installer::NetworkAccounting prior_network;
        if (state.advanced_thermal_status.network_accounting_present)
            prior_network = state.advanced_thermal_status.network;
        auto status = tst::aurel::installer::check_status(context, {}, true, true);
        if (status.network_accounting_present)
            tst::aurel::installer::merge_network_accounting(prior_network, status.network);
        state.advanced_thermal_status = status;
        const auto consent = thermal_install_consent_screen(context, status);
        terminal.draw(consent);
        char answer = 0;
        const auto choice = terminal.read(answer);
        if (choice == Key::ctrl_c) return AurelFlow::cancel;
        if (choice == Key::character && (answer == 'y' || answer == 'Y')) {
            Screen working;
            working.step = "ADVANCED THERMAL";
            working.title = "Installing isolated NVIDIA thermal library";
            working.body = {"Resolving official package.", "No driver, kernel module or system library is changed."};
            working.footer = "Please wait; download and extraction are bounded";
            terminal.draw(working);
            Screen fallback_working;
            fallback_working.step = "ADVANCED THERMAL";
            fallback_working.title = "Installing from explicit .run fallback";
            fallback_working.body = {"Large .run fallback explicitly authorized."};
            fallback_working.footer = "Please wait; download and extraction are bounded";
            bool fallback_active = false;
            tst::aurel::installer::InstallOptions install_options;
            install_options.allow_run_fallback = false;
            install_options.prior_network = prior_network;
            install_options.fallback_consent =
                [&](std::uint64_t expected_size, std::string_view probe_error,
                    std::string_view fallback_reason) {
                    Screen fallback;
                    fallback.step = "LARGE DOWNLOAD FALLBACK";
                    fallback.title = "Use larger official NVIDIA .run archive?";
                    fallback.body = {
                        "The lightweight standalone package is unavailable: " +
                            std::string(fallback_reason) + ".",
                        "Expected .run archive size: " +
                            (expected_size > 0 ? format_bytes(expected_size) :
                             (probe_error.empty() ?
                                 std::string("unknown (not reported by server)") :
                                 std::string("unknown (") + std::string(probe_error) + ")")) + ".",
                        "This is a much larger download than the lightweight package and requires separate explicit consent.",
                        "No sudo/root, no driver replacement, no kernel module and no system library changes.",
                        "",
                        "y: download .run and install    n: skip"};
                    fallback.footer = "n / Esc: skip  ·  y: authorize large fallback";
                    terminal.draw(fallback);
                    char fallback_answer = 0;
                    const auto fallback_choice = terminal.read(fallback_answer);
                    if (fallback_choice == Key::character &&
                        (fallback_answer == 'y' || fallback_answer == 'Y')) {
                        fallback_active = true;
                        terminal.draw(fallback_working);
                        return true;
                    }
                    return false;
                };
            auto result = tst::aurel::installer::install_online(context, {},
                [&](std::string_view progress_step) {
                    if (fallback_active) {
                        fallback_working.body = {std::string(progress_step) + ".",
                                                 "Large .run fallback explicitly authorized."};
                        terminal.draw(fallback_working);
                    } else {
                        working.body = {std::string(progress_step) + ".",
                                        "No driver, kernel module or system library is changed."};
                        terminal.draw(working);
                    }
                }, install_options);
            if (!result.ok && result.reason == "large_run_fallback_declined") {
                state.advanced_thermal_result = "Private library installation skipped: large .run fallback declined.";
                state.aurel_choice = state.advanced_thermal ? 1u : 0u;
                return AurelFlow::proceed;
            }
            state.advanced_thermal_status = tst::aurel::installer::check_status(
                tst::aurel::installer::detect_system_context(), {}, true, false);
            if (result.ok && result.probe.state == "available") state.advanced_thermal = true;
            Screen outcome;
            outcome.step = "ADVANCED THERMAL";
            outcome.title = result.ok ? "Advanced thermal installation complete" :
                "Advanced thermal installation not completed";
            outcome.body = {
                "State: " + result.state + (result.reason.empty() ? "" : " (" + result.reason + ")"),
                "Detail: " + (result.detail.empty() ? std::string("see status") : result.detail)};
            if (result.ok) {
                outcome.fields = {
                    {"Acquisition", result.acquisition_method},
                    {"Package size", format_bytes(result.package_bytes)},
                    {"Repository", result.repository_identity},
                    {"Version", result.version_key},
                    {"Probe", result.probe.state + (result.probe.reason.empty() ? "" : " (" + result.probe.reason + ")")},
                    {"Hotspot", result.probe.hotspot.valid ? "supported" : "unsupported"},
                    {"Memory junction", result.probe.memory_junction.valid ? "supported" : "unsupported"},
                    {"Configuration", state.advanced_thermal ? "enabled (display-only)" : "disabled"}};
            }
            if (!result.ok && context.linux_supported)
                add_offline_thermal_guidance(outcome);
            outcome.note = "Setup continues normally whether installation succeeds, fails or is skipped; NVML/Guardian/mining are unaffected.";
            outcome.footer = "Press Enter to continue  ·  Esc cancel";
            terminal.draw(outcome);
            char ignored = 0;
            const auto ack = terminal.read(ignored);
            if (ack == Key::ctrl_c || ack == Key::escape) return AurelFlow::cancel;
            state.advanced_thermal_result = result.ok ?
                (result.skipped ? "Private installation skipped: " + result.detail :
                 "Private installation verified for " + result.version_key + "; probe " + result.probe.state) :
                "Installation failed: " + result.detail;
        } else {
            state.advanced_thermal_result = "Private library installation skipped.";
        }
        state.aurel_choice = state.advanced_thermal ? 1 : 0;
        return AurelFlow::proceed;
    }
    state.advanced_thermal = false;
    state.advanced_thermal_result.clear();
    return AurelFlow::proceed;

}

// ---------------------------------------------------------------------------
// Validation and commit
// ---------------------------------------------------------------------------
struct Problem { int id = 0; std::string message; };

std::optional<Problem> validate_page(State& state, Page page) {
    std::string error;
    switch (page) {
    case Page::connection:
        if (!validate_pool(state.primary, error)) return Problem{r_pool, error};
        if (!validate_login(state.login, error)) return Problem{r_login, error};
        break;
    case Page::pools:
        if (!state.backup.empty()) {
            if (!validate_pool(state.backup, error)) return Problem{r_backup, error};
            if (state.backup == state.primary) return Problem{r_backup, "Backup must differ from the primary pool."};
        }
        if (!validate_worker(state.worker, error)) return Problem{r_worker, error};
        break;
    case Page::monitoring:
        if (state.observatory && !validate_observatory_port(state.port_text, error)) return Problem{r_port, error};
        break;
    case Page::preferences:
        if (!validate_electricity_rate(state.rate_text, error)) return Problem{r_rate, error};
        break;
    case Page::profile:
        if (!validate_profile_name(state.profile, error)) return Problem{r_profile, error};
        if (state.path_text.empty()) return Problem{r_path, "A configuration path is required."};
        break;
    default: break;
    }
    return std::nullopt;
}

void commit_page(State& state, Page page) {
    switch (page) {
    case Page::hardware:
        state.settings.device.memory_layout = layout_name(state.layout_index);
        break;
    case Page::monitoring:
        if (state.observatory) state.settings.observatory.monitor_port = static_cast<unsigned>(std::stoul(state.port_text));
        break;
    case Page::preferences:
        state.compact = state.console_index == 0;
        state.accepted = state.notify_index == 1 || state.notify_index == 2;
        state.jobs = state.notify_index == 2 || state.notify_index == 3;
        if (state.rate_text.empty()) state.settings.statistics.electricity_rate_per_kwh.reset();
        else state.settings.statistics.electricity_rate_per_kwh = std::stod(state.rate_text);
        break;
    default: break;
    }
}

void apply_path_text(State& state) {
    if (state.path_text.empty() || state.path_text == state.config_path.string()) return;
    state.config_path = state.path_text;
    std::error_code ec;
    state.config_exists = std::filesystem::is_regular_file(state.config_path, ec) && !ec;
    state.config_valid = true;
    if (state.config_exists) {
        try { (void)tst::config::load_file(state.config_path); }
        catch (...) { state.config_valid = false; }
    }
}

// ---------------------------------------------------------------------------
// Modal prompts
// ---------------------------------------------------------------------------
std::optional<std::string> prompt_text(Terminal& terminal, Screen screen, const std::string& label,
                                       std::string value, const std::string& placeholder,
                                       const std::function<std::string(const std::string&)>& validate) {
    std::string error;
    for (;;) {
        screen.form.clear();
        FormRow row;
        row.kind = FormRow::Kind::text;
        row.label = label;
        row.value = value;
        row.placeholder = placeholder;
        row.error = error;
        screen.form.push_back(row);
        screen.focus = 0;
        screen.footer = "Enter accept  ·  Esc / Left: back";
        terminal.draw(screen);
        char ch = 0;
        switch (terminal.read(ch)) {
        case Key::enter: {
            if (const auto message = validate ? validate(value) : std::string{}; !message.empty()) { error = message; break; }
            return value;
        }
        case Key::backspace: if (!value.empty()) value.pop_back(); error.clear(); break;
        case Key::escape: case Key::left: case Key::ctrl_c: return std::nullopt;
        case Key::character:
            if (value.size() < max_text) { value += ch; error.clear(); }
            break;
        default: break;
        }
    }
}

bool confirm_yes(Terminal& terminal, Screen screen) {
    terminal.draw(screen);
    char answer = 0;
    const auto choice = terminal.read(answer);
    return choice == Key::character && (answer == 'y' || answer == 'Y');
}

void show_failure(Terminal& terminal, Screen screen, const std::string& message) {
    screen.banner = message;
    screen.banner_ok = false;
    screen.footer = "Press any key to continue";
    terminal.draw(screen);
    char ignored = 0;
    (void)terminal.read(ignored);
}

// ---------------------------------------------------------------------------
// Connectivity check (explicit action; bounded; no login or shares)
// ---------------------------------------------------------------------------
void run_connectivity(Terminal& terminal, State& state) {
    Screen working;
    working.step = "CONNECTIVITY CHECK";
    working.title = "Checking " + state.primary;
    working.body = {"One TCP connection, up to 3 seconds. No login, job request or share is sent."};
    working.footer = "Please wait";
    terminal.draw(working);
    std::string host;
    unsigned port = 0;
    try {
        const auto endpoint = tst::stratum::parse_pool_endpoint(state.primary);
        host = endpoint.host;
        port = endpoint.port;
    } catch (...) {}
    if (host.empty()) {
        state.connect_ok = false;
        state.connect_banner = "Cannot check: the primary pool address is invalid. Go back and correct it.";
        return;
    }
    const auto start = std::chrono::steady_clock::now();
    const auto outcome = tcp_reachability(host, port).value_or("unknown");
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
    state.connect_ok = outcome == "TCP connection succeeded";
    state.connect_banner = state.connect_ok
        ? "Pool reachable: " + state.primary + " accepted a TCP connection in " + std::to_string(elapsed) +
          " ms. No login or shares were sent."
        : "Pool NOT reachable: " + state.primary + " - " + outcome +
          ". Check the address, your network and firewall. You can still save.";
}

// ---------------------------------------------------------------------------
// Save flow (collision and invalid-file gates preserved)
// ---------------------------------------------------------------------------
enum class SaveResult { saved, back, cancelled };

Screen gate_screen(const State& state) {
    Screen gate;
    gate.step = "SAVE CONFIGURATION";
    gate.title = "Profile already exists";
    gate.body = {"Profile '" + state.profile + "' is already defined in this file. Other profiles are preserved."};
    gate.options = {"Replace this profile", "Choose a new profile name", "Change configuration path", "Cancel"};
    gate.fields = {{"Profile", state.profile}, {"File", state.config_path.string()}};
    gate.hint = "r replace  ·  n new name  ·  p path  ·  c cancel";
    if (!state.config_valid) {
        gate.title = "Replace invalid configuration?";
        gate.body = {"The existing file is invalid. Replacing it cannot preserve its named profiles.",
                     "Other choices keep the file untouched."};
        gate.options = {"Replace the invalid file", "Choose a new profile name",
                        "Change configuration path", "Cancel"};
    }
    return gate;
}

bool write_and_verify(Terminal& terminal, State& state, bool replace_existing) {
    std::string error;
    if (!tst::config::write_profile(state.config_path, state.profile, assemble(state),
            replace_existing, state.set_default, error)) {
        Screen failure;
        failure.step = "SAVE CONFIGURATION";
        failure.title = "Configuration was not saved";
        show_failure(terminal, failure, "Save failed: " + error);
        return false;
    }
    try {
        (void)tst::config::load_file(state.config_path, state.profile);
    } catch (const std::exception& exception) {
        Screen failure;
        failure.step = "SAVE CONFIGURATION";
        failure.title = "Saved file did not validate";
        show_failure(terminal, failure, std::string("Saved file did not validate: ") + exception.what());
        return false;
    }
    state.config_valid = true;
    state.config_exists = true;
    return true;
}

SaveResult save_flow(Terminal& terminal, State& state) {
    apply_path_text(state);
    std::vector<std::string> profiles;
    if (state.config_exists) {
        try { profiles = tst::config::profile_names(state.config_path); }
        catch (...) { state.config_valid = false; }
    }
    const bool collision = std::find(profiles.begin(), profiles.end(), state.profile) != profiles.end();
    if (!(state.config_exists && (!state.config_valid || collision)))
        return write_and_verify(terminal, state, state.config_exists) ? SaveResult::saved : SaveResult::back;

    unsigned selected = 0;
    for (;;) {
        auto gate = gate_screen(state);
        gate.selected = selected;
        terminal.draw(gate);
        char answer = 0;
        const auto choice = terminal.read(answer);
        if (choice == Key::ctrl_c) return SaveResult::cancelled;
        if (choice == Key::escape) {
            Screen confirm;
            confirm.step = "CANCEL";
            confirm.title = "Cancel setup?";
            confirm.body = {"No configuration will be written. Existing files are left untouched.",
                            "", "y: cancel and exit    n: return to setup"};
            confirm.footer = "n / Esc: continue  -  y: cancel";
            if (confirm_yes(terminal, confirm)) return SaveResult::cancelled;
            continue;
        }
        if (choice == Key::left) return SaveResult::back;
        bool activate = choice == Key::enter;
        if (choice == Key::up || (choice == Key::character && (answer == 'k' || answer == 'K')))
            selected = (selected + 3) % 4;
        else if (choice == Key::down || choice == Key::tab || (choice == Key::character && (answer == 'j' || answer == 'J')))
            selected = (selected + 1) % 4;
        else if (choice == Key::character && answer >= '1' && answer <= '4')
            selected = static_cast<unsigned>(answer - '1');
        else if (choice == Key::character && (answer == 'r' || answer == 'R')) { selected = 0; activate = true; }
        else if (choice == Key::character && (answer == 'n' || answer == 'N')) { selected = 1; activate = true; }
        else if (choice == Key::character && (answer == 'p' || answer == 'P')) { selected = 2; activate = true; }
        else if (choice == Key::character && (answer == 'c' || answer == 'C' || answer == 'q' || answer == 'Q'))
            return SaveResult::cancelled;
        if (!activate) continue;
        if (selected == 0) {
            if (write_and_verify(terminal, state, state.config_valid)) return SaveResult::saved;
            continue;
        }
        if (selected == 1) {
            Screen name_screen;
            name_screen.step = "SAVE CONFIGURATION";
            name_screen.title = "New profile name";
            name_screen.body = {"The existing profile is kept. Choose a distinct name."};
            const auto name = prompt_text(terminal, name_screen, "Profile name", state.profile + "-2", "profile name",
                [&](const std::string& value) {
                    std::string error;
                    if (!validate_profile_name(value, error)) return error;
                    if (std::find(profiles.begin(), profiles.end(), value) != profiles.end())
                        return std::string("That profile name already exists.");
                    return std::string{};
                });
            if (name) { state.profile = *name; return SaveResult::back; }
            continue;
        }
        if (selected == 2) {
            Screen path_screen;
            path_screen.step = "SAVE CONFIGURATION";
            path_screen.title = "Configuration path";
            path_screen.body = {"Enter the file to create or update. Existing profiles are preserved."};
            const auto path = prompt_text(terminal, path_screen, "Configuration file", state.config_path.string(),
                "path to tst-swap-miner configuration", [](const std::string& value) {
                    return value.empty() ? std::string("A configuration path is required.") : std::string{};
                });
            if (path) {
                state.config_path = *path;
                state.path_text = *path;
                std::error_code ec;
                state.config_exists = std::filesystem::is_regular_file(state.config_path, ec) && !ec;
                state.config_valid = true;
                if (state.config_exists) {
                    try { (void)tst::config::load_file(state.config_path); }
                    catch (...) { state.config_valid = false; }
                }
                return SaveResult::back;
            }
            continue;
        }
        return SaveResult::cancelled;
    }
}

// ---------------------------------------------------------------------------
// Form engine
// ---------------------------------------------------------------------------
std::string page_title(Page page) {
    switch (page) {
    case Page::connection: return "Connect to your pool";
    case Page::finish: return "Ready to save";
    case Page::customize: return "Customize settings";
    case Page::pools: return "Pool and worker";
    case Page::hardware: return "Hardware and Guardian";
    case Page::monitoring: return "Additional monitoring";
    case Page::preferences: return "Display and statistics";
    case Page::profile: return "Profile and file";
    }
    return {};
}

bool confirm_cancel(Terminal& terminal) {
    Screen confirm;
    confirm.title = "Cancel setup?";
    confirm.body = {"No configuration will be written.", "y: cancel setup    n: return"};
    confirm.footer = "n / Esc return  ·  y cancel";
    return confirm_yes(terminal, confirm);
}

bool confirm_guardian_change(Terminal& terminal, bool repair) {
    Screen confirm;
    confirm.title = repair ? "Change Guardian temperature protection?" : "Disable Guardian protection?";
    confirm.body = {repair ? "Use detected hardware and available sensors. Missing sensor limits will be removed; existing readable limits will be kept."
                           : "Mining will have no Guardian protection. Your current limits will be removed.",
                    "y: apply change    n: keep protection"};
    confirm.footer = "n / Esc keep  ·  y apply";
    return confirm_yes(terminal, confirm);
}

void use_supported_guardian(State& state) {
    auto& limits = state.guardian_limits;
    const auto& coverage = state.recommended_coverage;
    limits.pci = state.recommended_pci;
    limits.core_c = coverage.core ? (limits.core_c ? limits.core_c : 80) : 0;
    limits.hotspot_c = coverage.hotspot ? (limits.hotspot_c ? limits.hotspot_c : 95) : 0;
    limits.memory_c = coverage.memory ? (limits.memory_c ? limits.memory_c : 95) : 0;
    limits.memory_junction_c = coverage.memory_junction ? limits.memory_junction_c : 0;
    state.guardian_coverage = coverage;
    state.guardian_device_matches = true;
    state.keep_unavailable_guardian = false;
    state.guardian = true;
}

int finish_focus(const State& state) {
    if (guardian_conflict(state)) return state.keep_unavailable_guardian ? r_save : r_customize;
    return hardware_ready(state) ? r_start : r_save;
}

// Return false on cancellation, true when the page completes normally.
// The finish page is the only ordinary route to saving or authorizing mining.
bool run_form(Terminal& terminal, State& state, Page page) {
    int focus_id = -1;
    if (page == Page::connection) {
        std::string error;
        focus_id = !validate_pool(state.primary, error) ? r_pool :
            !validate_login(state.login, error) ? r_login : r_continue;
    } else if (page == Page::finish) {
        focus_id = finish_focus(state);
    } else if (page == Page::customize && guardian_conflict(state)) {
        focus_id = r_hardware;
    } else if (page == Page::hardware && guardian_conflict(state)) {
        focus_id = state.recommended_coverage.any() ? r_repair_guardian : r_keep_guardian;
    }
    std::map<int, std::string> errors;
    for (;;) {
        auto items = items_for(state, page);
        std::vector<int> focusable;
        for (std::size_t i = 0; i < items.size(); ++i)
            if (items[i].focusable()) focusable.push_back(static_cast<int>(i));
        auto position = [&]() -> int {
            for (std::size_t n = 0; n < focusable.size(); ++n)
                if (items[focusable[n]].id == focus_id) return static_cast<int>(n);
            return -1;
        };
        if (position() < 0 && !focusable.empty()) focus_id = items[focusable.front()].id;
        const int pos = position();
        const int focus_index = pos >= 0 ? focusable[pos] : -1;
        Screen screen;
        screen.step = page == Page::connection ? "1 OF 2" : page == Page::finish ? "2 OF 2" : "CUSTOMIZE";
        screen.title = page_title(page);
        if (page == Page::connection) {
            screen.body = {"Use a public wallet address or pool login."};
            if (!state.config_valid) screen.body.push_back("Existing configuration could not be loaded. Replacement requires approval.");
        }
        if (page == Page::finish) {
            screen.body = {guardian_conflict(state) ? (state.keep_unavailable_guardian ? "Restore temperature sensors before mining." :
                "Resolve protection settings before saving.") : hardware_ready(state) ?
                "Mining runs in this terminal. Ctrl-C stops it." : "Save your settings for later."};
        }
        for (auto& item : items) {
            if (item.text) item.row.value = *item.text;
            if (item.index) item.row.selected = *item.index;
            if (item.flag) item.row.selected = *item.flag ? 1u : 0u;
            if (const auto found = errors.find(item.id); found != errors.end()) item.row.error = found->second;
            screen.form.push_back(item.row);
        }
        screen.focus = focus_index;
        if (page == Page::pools && !state.connect_banner.empty()) {
            screen.banner = state.connect_banner;
            screen.banner_ok = state.connect_ok;
        }
        const bool normal = page == Page::connection || page == Page::finish;
        screen.footer = normal ? "Tab / arrows move  ·  Enter select  ·  Esc cancel" :
            "Tab / arrows move  ·  Space change  ·  Enter select  ·  Esc cancel";
        terminal.draw(screen);

        char ch = 0;
        const auto key = terminal.read(ch);
        if (key == Key::ctrl_c) return false;
        if (key == Key::escape) {
            if (confirm_cancel(terminal)) return false;
            continue;
        }
        auto move = [&](int delta) {
            if (focusable.empty()) return;
            const int count = static_cast<int>(focusable.size());
            focus_id = items[focusable[(pos + delta + count) % count]].id;
        };
        if (key == Key::tab || key == Key::down) { move(1); continue; }
        if (key == Key::up) { move(-1); continue; }
        if (focus_index < 0) continue;
        auto& current = items[focus_index];
        if (current.text) {
            if (key == Key::enter) {
                if (page == Page::connection) {
                    std::string error;
                    const bool valid = current.id == r_pool ? validate_pool(*current.text, error) : validate_login(*current.text, error);
                    if (!valid) { errors[current.id] = error; continue; }
                }
                move(1);
            } else if (key == Key::backspace) {
                if (!current.text->empty()) current.text->pop_back();
                errors.erase(current.id);
                state.connect_banner.clear();
            } else if (key == Key::character && current.text->size() < max_text) {
                *current.text += ch;
                errors.erase(current.id);
                state.connect_banner.clear();
            }
            continue;
        }
        if (current.row.kind == FormRow::Kind::choice) {
            if (key == Key::enter) { move(1); continue; }
            if (key != Key::left && key != Key::right && !(key == Key::character && ch == ' ')) continue;
            const auto count = static_cast<int>(current.row.choices.size());
            int next = static_cast<int>(current.row.selected);
            do {
                next = (next + (key == Key::left ? -1 : 1) + count) % count;
            } while (!current.row.choice_enabled.empty() && !current.row.choice_enabled[next]);
            if (current.id == r_guardian) {
                if (next == 0 && state.guardian) {
                    if (!confirm_guardian_change(terminal, false)) continue;
                    state.keep_unavailable_guardian = false;
                }
                if (next == 1 && !state.guardian) use_supported_guardian(state);
            }
            if (current.index) *current.index = static_cast<unsigned>(next);
            if (current.flag) *current.flag = next == 1;
            if (current.id == r_stats && !state.persist) state.history = false;
            errors.erase(current.id);
            continue;
        }
        if (key == Key::left && page == Page::finish) {
            if (!run_form(terminal, state, Page::connection)) return false;
            focus_id = finish_focus(state);
            continue;
        }
        if (key != Key::enter && !(key == Key::character && ch == ' ')) continue;
        switch (current.id) {
        case r_back:
            if (!run_form(terminal, state, Page::connection)) return false;
            focus_id = finish_focus(state);
            break;
        case r_customize:
            if (!run_form(terminal, state, Page::customize)) return false;
            focus_id = finish_focus(state);
            break;
        case r_pools: case r_hardware: case r_monitoring: case r_preferences: case r_file: {
            const auto category = current.id == r_pools ? Page::pools : current.id == r_hardware ? Page::hardware :
                current.id == r_monitoring ? Page::monitoring : current.id == r_preferences ? Page::preferences : Page::profile;
            if (!run_form(terminal, state, category)) return false;
            focus_id = r_continue;
            break;
        }
        case r_repair_guardian:
            if (confirm_guardian_change(terminal, true)) use_supported_guardian(state);
            break;
        case r_keep_guardian: {
            Screen confirm;
            confirm.title = "Keep existing protection?";
            confirm.body = {"Your current limits will be saved unchanged. Restore the missing sensors before mining.",
                            "y: keep and allow saving only    n: return"};
            confirm.footer = "n / Esc return  ·  y keep";
            if (confirm_yes(terminal, confirm)) {
                state.keep_unavailable_guardian = true;
                focus_id = r_continue;
            }
            break;
        }
        case r_check:
            run_connectivity(terminal, state);
            break;
        case r_continue:
            errors.clear();
            if (const auto problem = validate_page(state, page)) {
                errors[problem->id] = problem->message;
                focus_id = problem->id;
                continue;
            }
            commit_page(state, page);
            if (page == Page::monitoring && !(state.aurel_choice == 1 && state.advanced_thermal && !aurel_available(state))) {
                const auto flow = apply_aurel_choice(terminal, state);
                if (flow == AurelFlow::cancel) return false;
                if (flow == AurelFlow::stay) continue;
            }
            return true;
        case r_save: case r_start: {
            if (guardian_conflict(state) && (current.id == r_start || !state.keep_unavailable_guardian)) break;
            if (const auto problem = validate_page(state, Page::pools)) {
                show_failure(terminal, screen, problem->message + " See Customize settings > Pool and worker.");
                focus_id = r_customize;
                break;
            }
            if (const auto problem = validate_page(state, Page::profile)) {
                show_failure(terminal, screen, problem->message + " See Customize settings > Profile and file.");
                focus_id = r_customize;
                break;
            }
            const auto saved = save_flow(terminal, state);
            if (saved == SaveResult::cancelled) return false;
            if (saved == SaveResult::back) continue;
            state.start_requested = current.id == r_start;
            return true;
        }
        default: break;
        }
    }
}

} // namespace

bool thermal_install_available(const tst::aurel::installer::Context& context,
                               const tst::aurel::installer::Status& status) {
    return context.linux_supported && context.driver_available && context.gpu_available &&
        !context.driver_version.empty() && context.driver_stack == "conventional_nvidia" &&
        (context.architecture == "x86_64" || context.architecture == "aarch64") &&
        !status.system_library_available && !status.private_verified;
}

Screen thermal_lookup_consent_screen() {
    Screen lookup;
    lookup.title = "Check for the official Aurel library?";
    lookup.body = {"This downloads package information. Installing the library requires separate consent.",
                   "y: check for library    n: skip"};
    lookup.footer = "y authorize  ·  n / Esc skip";
    return lookup;
}

Screen thermal_install_consent_screen(const tst::aurel::installer::Context& context,
                                      const tst::aurel::installer::Status& status) {
    Screen consent;
    consent.step = "THERMAL LIBRARY CONSENT";
    consent.title = "Install isolated NVIDIA thermal library?";
    if (status.package_status == "available") {
        consent.body = {
            "Driver: " + (context.driver_version.empty() ? std::string("unknown") : context.driver_version) +
                "  ·  architecture: " + (context.architecture.empty() ? std::string("unknown") : context.architecture),
            "Source: official NVIDIA lightweight package " + status.package_filename +
                " from " + status.repository_identity + ".",
            "Package size: " + format_bytes(status.package_bytes) +
                "  ·  repository metadata: " + format_bytes(status.repository_metadata_bytes) + ".",
            "Authentication: signed InRelease metadata verified with a pinned NVIDIA signing key (" +
                status.signing_key_fingerprint + ").",
            "No sudo/root, no driver replacement, no kernel module, no system library changes and no reboot.",
            "The unmodified libnvidia-api.so.1 and NVIDIA copyright notice are stored in a private per-user directory.",
            "A loaded library is not proof of genuine hotspot or memory-junction support; capabilities are probed after detection.",
            "",
            "y: download and install    n: skip"};
    } else {
        consent.body = {
            "Driver: " + (context.driver_version.empty() ? std::string("unknown") : context.driver_version) +
                "  ·  architecture: " + (context.architecture.empty() ? std::string("unknown") : context.architecture),
            "Lightweight package unavailable: " + status.package_status_reason +
                (status.package_status_detail.empty() ? "" : " (" + status.package_status_detail + ")")};
        const bool network_failure =
            tst::aurel::installer::network_configuration_failure(status.package_status_reason);
        if (network_failure) {
            consent.body.push_back("Resolve connectivity or use the authenticated offline option.");
        } else {
            consent.body.push_back("No large .run archive will be downloaded without a separate explicit consent.");
        }
        if (context.linux_supported) add_offline_thermal_guidance(consent);
        consent.body.push_back("No sudo/root, no driver replacement, no kernel module, no system library changes and no reboot.");
        consent.body.push_back(network_failure ? "y: retry online    n: skip" : "y: continue    n: skip");
    }
    consent.footer = "n / Esc: skip  ·  y: authorize";
    return consent;
}

SetupResult run_setup_wizard(const std::filesystem::path& explicit_config, const std::string& cli_profile) {
    SetupResult result;
    Terminal terminal;
    if (!terminal.interactive()) {
        std::cerr << "tst-swap-miner: --setup is an interactive first-time wizard and requires a terminal.\n"
                     "Non-interactive installs can use --generate-config PATH, then --validate-config PATH.\n";
        result.exit_code = 2;
        return result;
    }
    if (!terminal.enable()) {
        std::cerr << "tst-swap-miner: cannot enable interactive terminal input for --setup.\n";
        result.exit_code = 2;
        return result;
    }
    State state;
    prefill(state, explicit_config, cli_profile);

    const bool cancelled = !run_form(terminal, state, Page::connection) ||
        !run_form(terminal, state, Page::finish);

    terminal.restore();
    if (cancelled) {
        Screen done;
        done.cancelled = true;
        done.step = "CANCELLED";
        done.title = "Setup cancelled";
        done.body = {"No configuration was written.", "", "Existing files were left untouched."};
        done.footer = "Exited without changes.";
        terminal.draw(done);
        return result;
    }
    result.saved = true;
    result.config = state.config_path;
    result.profile = state.profile;
    result.start_requested = state.start_requested;
    result.compact = state.compact;
    if (state.start_requested) {
        std::cout << "\nConfiguration saved. Starting mining in this terminal. Ctrl-C stops it.\n" << std::flush;
    } else {
        std::cout << "\nSetup complete. Configuration saved. Mining was not started.\n"
                  << "Start later with: " << startup_command(state.config_path, state.profile)
                  << " --console " << (state.compact ? "compact" : "detailed") << "\n" << std::flush;
    }
    return result;
}

std::vector<std::string> start_arguments(const std::filesystem::path& config, const std::string& profile,
                                         bool compact) {
    return {"--run", "--config", config.string(), "--profile", profile,
            "--console", compact ? "compact" : "detailed"};
}

namespace {
#ifdef _WIN32
// CreateProcessW accepts a command line, so encode each argument using the
// Windows CRT quoting rules (including backslashes before quotes).
void append_start_argument(std::wstring& command, std::wstring_view argument) {
    if (!command.empty()) command += L' ';
    command += L'"';
    std::size_t slashes = 0;
    for (const auto ch : argument) {
        if (ch == L'\\') {
            ++slashes;
            continue;
        }
        command.append(ch == L'"' ? 2 * slashes + 1 : slashes, L'\\');
        command += ch;
        slashes = 0;
    }
    command.append(2 * slashes, L'\\');
    command += L'"';
}

BOOL WINAPI handle_start_console_event(DWORD event) {
    return event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT;
}
#endif

int launch_mining(const SetupResult& setup) {
    const auto self = tst::supervisor::self_executable();
    if (self.empty()) {
        std::cerr << "tst-swap-miner: configuration saved, but cannot locate the executable directory.\n";
        return 1;
    }
    const auto directory = std::filesystem::u8path(self).parent_path();
#ifdef _WIN32
    const char* suffix = ".exe";
#else
    const char* suffix = "";
#endif
    // Prefer the new launcher name when a package ships it; otherwise the established one.
    std::error_code error;
    auto launcher = directory / (std::string(tst::naming::new_name) + suffix);
    if (!std::filesystem::is_regular_file(launcher, error))
        launcher = directory / (std::string(tst::naming::legacy_name) + suffix);
    if (!std::filesystem::is_regular_file(launcher, error)) {
        std::cerr << "tst-swap-miner: configuration saved, but the packaged miner launcher is missing or inaccessible: "
                  << launcher << "\n";
        return 1;
    }
    std::cout << std::flush;
#ifdef _WIN32
    std::wstring command;
    append_start_argument(command, launcher.native());
    append_start_argument(command, L"--run");
    append_start_argument(command, L"--config");
    append_start_argument(command, setup.config.native());
    append_start_argument(command, L"--profile");
    append_start_argument(command, std::filesystem::u8path(setup.profile).native());
    append_start_argument(command, L"--console");
    append_start_argument(command, setup.compact ? L"compact" : L"detailed");
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    // Keep this process waiting while the foreground launcher handles Ctrl-C.
    SetConsoleCtrlHandler(handle_start_console_event, TRUE);
    if (!CreateProcessW(launcher.c_str(), command.data(), nullptr, nullptr, TRUE, 0,
                        nullptr, nullptr, &startup, &child)) {
        const auto code = GetLastError();
        SetConsoleCtrlHandler(handle_start_console_event, FALSE);
        std::cerr << "tst-swap-miner: could not start mining (Windows error " << code << ")\n";
        return 1;
    }
    CloseHandle(child.hThread);
    DWORD code = 1;
    if (WaitForSingleObject(child.hProcess, INFINITE) == WAIT_OBJECT_0)
        GetExitCodeProcess(child.hProcess, &code);
    CloseHandle(child.hProcess);
    SetConsoleCtrlHandler(handle_start_console_event, FALSE);
    return static_cast<int>(code);
#else
    auto arguments = start_arguments(setup.config, setup.profile, setup.compact);
    arguments.insert(arguments.begin(), launcher.string());
    std::vector<char*> argv;
    for (auto& argument : arguments) argv.push_back(argument.data());
    argv.push_back(nullptr);
    execv(launcher.c_str(), argv.data());   // replaces this process; no shell is involved
    std::cerr << "tst-swap-miner: could not start mining: " << std::strerror(errno) << "\n";
    return 1;
#endif
}
} // namespace

int run_setup(const std::filesystem::path& explicit_config, const std::string& cli_profile) {
    const auto result = run_setup_wizard(explicit_config, cli_profile);
    if (result.saved && result.start_requested) return launch_mining(result);
    return result.exit_code;
}
} // namespace tst::wizard
