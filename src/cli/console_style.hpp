// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <iomanip>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace tst::console::style {

using Wall = std::chrono::system_clock;

// Catppuccin Mocha palette.
inline constexpr std::string_view rosewater = "245;224;220";
inline constexpr std::string_view flamingo = "242;205;205";
inline constexpr std::string_view pink = "245;194;231";
inline constexpr std::string_view mauve = "203;166;247";
inline constexpr std::string_view red = "243;139;168";
inline constexpr std::string_view maroon = "235;160;172";
inline constexpr std::string_view peach = "250;179;135";
inline constexpr std::string_view yellow = "249;226;175";
inline constexpr std::string_view green = "166;227;161";
inline constexpr std::string_view teal = "148;226;213";
inline constexpr std::string_view sky = "137;220;235";
inline constexpr std::string_view sapphire = "116;199;236";
inline constexpr std::string_view blue = "137;180;250";
inline constexpr std::string_view lavender = "180;190;254";
inline constexpr std::string_view text = "205;214;244";
inline constexpr std::string_view subtext = "166;173;200";
inline constexpr std::string_view overlay = "147;153;178";
inline constexpr std::string_view surface = "69;71;90";

inline bool terminal(bool stderr_stream) {
#ifdef _WIN32
    DWORD mode = 0;
    return GetConsoleMode(GetStdHandle(stderr_stream ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE), &mode);
#else
    return isatty(stderr_stream ? STDERR_FILENO : STDOUT_FILENO);
#endif
}

inline bool use_color(std::string_view requested) {
    if (requested == "never") return false;
    const bool attached = terminal(true);
    if (requested == "auto") {
        if (!attached || std::getenv("NO_COLOR") ||
            (std::getenv("TERM") && std::string_view(std::getenv("TERM")) == "dumb"))
            return false;
    }
#ifdef _WIN32
    if (attached) {
        const auto handle = GetStdHandle(STD_ERROR_HANDLE);
        DWORD mode = 0;
        return GetConsoleMode(handle, &mode) &&
            SetConsoleMode(handle, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    }
#endif
    return true;
}

inline bool locale_utf8() {
    const auto has_utf8 = [](const char* value) {
        if (!value) return false;
        std::string lowered(value);
        for (auto& c : lowered)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
        return lowered.find("utf-8") != std::string::npos || lowered.find("utf8") != std::string::npos;
    };
    return has_utf8(std::getenv("LC_ALL")) || has_utf8(std::getenv("LC_CTYPE")) ||
        has_utf8(std::getenv("LANG"));
}

#ifdef _WIN32
inline void enable_console_utf8() {
    if (!terminal(true)) return;
    struct State {
        UINT previous = GetConsoleOutputCP();
        bool changed = false;
        State() {
            if (previous && previous != CP_UTF8 && SetConsoleOutputCP(CP_UTF8)) changed = true;
        }
        ~State() {
            if (changed) SetConsoleOutputCP(previous);
        }
    };
    static State state;
}
#else
inline void enable_console_utf8() {}
#endif

inline std::string terminal_title_sequence(std::string_view title) {
    std::string out = "\x1b]0;";
    for (const unsigned char c : title) {
        if (c < 32 || c == 127) continue;
        out.push_back(static_cast<char>(c));
    }
    out.push_back('\a');
    return out;
}

inline void set_terminal_title(std::string_view title) {
#ifdef _WIN32
    const int needed = MultiByteToWideChar(CP_UTF8, 0, title.data(),
                                           static_cast<int>(title.size()), nullptr, 0);
    if (needed <= 0) return;
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    if (MultiByteToWideChar(CP_UTF8, 0, title.data(), static_cast<int>(title.size()),
                            wide.data(), needed) > 0)
        SetConsoleTitleW(wide.c_str());
#else
    const int descriptor = isatty(STDERR_FILENO) ? STDERR_FILENO :
        (isatty(STDOUT_FILENO) ? STDOUT_FILENO : -1);
    if (descriptor < 0) return;
    const auto sequence = terminal_title_sequence(title);
    const auto written = ::write(descriptor, sequence.data(), sequence.size());
    (void)written;
#endif
}

inline bool use_unicode(std::string_view requested) {
    if (requested == "never") return false;
#ifdef _WIN32
    enable_console_utf8();
    if (requested == "always") return true;
    return terminal(true);
#else
    if (requested == "always") return true;
    return terminal(true) && locale_utf8();
#endif
}

inline unsigned terminal_width() {
    if (const auto* columns = std::getenv("COLUMNS")) {
        try {
            const long parsed = std::strtol(columns, nullptr, 10);
            if (parsed >= 20 && parsed <= 1000) return static_cast<unsigned>(parsed);
        } catch (...) {}
    }
#ifdef _WIN32
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (GetConsoleScreenBufferInfo(GetStdHandle(STD_ERROR_HANDLE), &info))
        if (info.srWindow.Right >= info.srWindow.Left)
            return static_cast<unsigned>(info.srWindow.Right - info.srWindow.Left + 1);
#else
    winsize window{};
    if (isatty(STDERR_FILENO) && ioctl(STDERR_FILENO, TIOCGWINSZ, &window) == 0 && window.ws_col)
        return std::max<unsigned>(20, window.ws_col);
#endif
    return 80;
}

inline std::string ascii_fallback(std::string text) {
    struct Replacement { const char* from; const char* to; };
    static constexpr Replacement replacements[] = {
        {"\u00b7", "-"}, {"\u203a", ">"}, {"\u2026", "..."}, {"\u2014", "-"},
        {"\u2013", "-"}, {"\u00b0", " deg"}, {"\u2022", "-"}, {"\u2500", "-"},
        {"\u2502", "|"}, {"\u258c", "_"},
    };
    for (const auto& replacement : replacements) {
        const std::string_view from(replacement.from);
        std::size_t position = 0;
        while ((position = text.find(from, position)) != std::string::npos) {
            text.replace(position, from.size(), replacement.to);
            position += std::char_traits<char>::length(replacement.to);
        }
    }
    return text;
}

inline std::string clean(std::string_view input, bool unicode = false, std::size_t maximum = 480) {
    std::string out;
    out.reserve(std::min(input.size(), maximum));
    for (const unsigned char c : input) {
        if (out.size() >= maximum) break;
        if (c == '\n' || c == '\t') {
            if (c == '\n') out += '\n';
            else out += ' ';
            continue;
        }
        if (c >= 32 && c < 127) {
            out += static_cast<char>(c);
        } else if (unicode && c >= 128) {
            out += static_cast<char>(c);
        } else {
            out += '?';
        }
    }
    return out.empty() ? "N/A" : out;
}

inline std::size_t ansi_sequence_length(std::string_view input, std::size_t position) {
    if (position + 1 >= input.size() || static_cast<unsigned char>(input[position]) != 0x1b)
        return 0;
    const char next = input[position + 1];
    if (next == '[') {
        std::size_t i = position + 2;
        while (i < input.size()) {
            const auto c = static_cast<unsigned char>(input[i++]);
            if (c >= 0x40 && c <= 0x7e) return i - position;
        }
        return input.size() - position;
    }
    if (next == ']' || next == 'P' || next == '^' || next == '_') {
        std::size_t i = position + 2;
        while (i < input.size()) {
            if (input[i] == '\a') return i + 1 - position;
            if (static_cast<unsigned char>(input[i]) == 0x1b && i + 1 < input.size() &&
                input[i + 1] == '\\') return i + 2 - position;
            ++i;
        }
        return input.size() - position;
    }
    return 0;
}

inline std::size_t visible_width(std::string_view input) {
    std::size_t width = 0;
    for (std::size_t i = 0; i < input.size();) {
        if (const auto escape = ansi_sequence_length(input, i)) {
            i += escape;
            continue;
        }
        const unsigned char c = static_cast<unsigned char>(input[i]);
        if ((c & 0xC0) != 0x80) ++width;
        const auto bytes = (c & 0xE0) == 0xC0 ? 2u :
            (c & 0xF0) == 0xE0 ? 3u : (c & 0xF8) == 0xF0 ? 4u : 1u;
        i += std::min<std::size_t>(bytes, input.size() - i);
    }
    return width;
}

inline std::string clip(std::string_view input, unsigned width, bool unicode) {
    if (!width) return {};
    if (visible_width(input) <= width) return std::string(input);
    const auto ellipsis_width = static_cast<unsigned>(unicode ? 1u : std::min<unsigned>(width, 3u));
    std::string ellipsis;
    if (unicode) {
        ellipsis = width >= 1 ? "\u2026" : ".";
    } else {
        ellipsis = std::string(std::min<unsigned>(width, 3u), '.');
    }
    const unsigned keep = width > ellipsis_width ? width - ellipsis_width : 0;
    std::string out;
    std::size_t used = 0;
    bool saw_escape = false;
    for (std::size_t i = 0; i < input.size();) {
        if (const auto escape = ansi_sequence_length(input, i)) {
            out.append(input.substr(i, escape));
            saw_escape = true;
            i += escape;
            continue;
        }
        if (used >= keep) break;
        const unsigned char c = static_cast<unsigned char>(input[i]);
        std::size_t bytes = 1;
        if ((c & 0xE0) == 0xC0) bytes = 2;
        else if ((c & 0xF0) == 0xE0) bytes = 3;
        else if ((c & 0xF8) == 0xF0) bytes = 4;
        if (i + bytes > input.size()) bytes = 1;
        out.append(input.substr(i, bytes));
        ++used;
        i += bytes;
    }
    out += ellipsis;
    if (saw_escape) out += "\033[0m";
    return out;
}

inline std::vector<std::string> wrap(std::string_view input, unsigned width, bool unicode) {
    std::vector<std::string> lines;
    if (!width) width = 20;
    std::size_t start = 0;
    while (start <= input.size()) {
        const auto newline = input.find('\n', start);
        const auto segment = input.substr(start, newline == std::string_view::npos ? std::string_view::npos : newline - start);
        if (segment.empty()) {
            lines.emplace_back();
        } else if (visible_width(segment) <= width) {
            lines.emplace_back(segment);
        } else {
            std::size_t position = 0;
            while (position < segment.size()) {
                const auto remaining = segment.substr(position);
                if (visible_width(remaining) <= width) {
                    lines.emplace_back(remaining);
                    break;
                }
                // Find the last whitespace within the byte budget approximating width columns.
                std::size_t consumed = 0, consumed_bytes = 0;
                std::size_t last_space = std::string_view::npos;
                for (std::size_t i = 0; i < remaining.size();) {
                    const unsigned char c = static_cast<unsigned char>(remaining[i]);
                    std::size_t bytes = 1;
                    if ((c & 0xE0) == 0xC0) bytes = 2;
                    else if ((c & 0xF0) == 0xE0) bytes = 3;
                    else if ((c & 0xF8) == 0xF0) bytes = 4;
                    if (i + bytes > remaining.size()) bytes = 1;
                    if (consumed == width) break;
                    if (remaining[i] == ' ') last_space = i;
                    ++consumed;
                    i += bytes;
                    consumed_bytes = i;
                }
                const std::size_t byte_end = last_space != std::string_view::npos && last_space > 0
                    ? last_space : std::max<std::size_t>(1, consumed_bytes);
                lines.emplace_back(clip(segment.substr(position, byte_end), width, unicode));
                position += byte_end;
                while (position < segment.size() && segment[position] == ' ') ++position;
            }
        }
        if (newline == std::string_view::npos) break;
        start = newline + 1;
    }
    return lines;
}

inline std::string paint(std::string_view content, std::string_view rgb, bool color) {
    if (!color) return std::string(content);
    return "\033[38;2;" + std::string(rgb) + "m" + std::string(content) + "\033[0m";
}

inline std::string timestamp(Wall::time_point time) {
    const auto seconds = Wall::to_time_t(time);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &seconds);
#else
    localtime_r(&seconds, &local);
#endif
    std::ostringstream out;
    out << std::put_time(&local, "%H:%M:%S");
    return out.str();
}

inline std::string value(std::optional<double> number, int precision, std::string_view unit) {
    if (!number || !std::isfinite(*number)) return "N/A";
    std::ostringstream out;
    out << std::fixed << std::setprecision(precision) << *number << unit;
    return out.str();
}

inline std::string_view temperature_color(std::optional<double> value,
                                          unsigned guardian_limit_c,
                                          unsigned margin_c = 5) {
    if (!value || !std::isfinite(*value)) return overlay;
    if (!guardian_limit_c) return text;
    const double limit = static_cast<double>(guardian_limit_c);
    const double margin = static_cast<double>(margin_c);
    const double warning = limit > margin ? limit - margin : limit;
    if (*value >= limit) return red;
    if (*value >= warning) return yellow;
    return green;
}

inline std::string format_count(std::uint64_t number) {
    const std::string digits = std::to_string(number);
    if (number < 10000) return digits;
    std::string out;
    out.reserve(digits.size() + digits.size() / 3);
    const auto first = digits.size() % 3;
    for (std::size_t i = 0; i < digits.size(); ++i) {
        if (i > 0 && i >= first && (i - first) % 3 == 0) out += ',';
        out += digits[i];
    }
    return out;
}

inline std::string uptime(double seconds) {
    if (!std::isfinite(seconds) || seconds < 0) return "N/A";
    const auto whole = static_cast<std::uint64_t>(seconds);
    std::ostringstream out;
    out << std::setfill('0') << std::setw(2) << whole / 3600 << ':'
        << std::setw(2) << whole / 60 % 60 << ':' << std::setw(2) << whole % 60;
    return out.str();
}

// Shared line/span primitives used by the scrolling console and panels.
struct Span {
    std::string text;
    std::string_view rgb;
};
using Line = std::vector<Span>;
using Block = std::vector<Line>;

inline std::string line_text(const Line& line) {
    std::string out;
    for (const auto& span : line) out += span.text;
    return out;
}

inline unsigned line_width(const Line& line) {
    return static_cast<unsigned>(visible_width(line_text(line)));
}

inline Line pad_line(Line line, unsigned width) {
    const auto used = line_width(line);
    if (used < width) line.push_back({std::string(width - used, ' '), text});
    return line;
}

inline Line join_lines(const Line& left, const Line& right, unsigned column) {
    auto out = pad_line(left, column);
    out.insert(out.end(), right.begin(), right.end());
    return out;
}

inline std::vector<Line> wrap_line(const Line& line, unsigned width, bool unicode = false) {
    (void)unicode;
    if (!width) width = 1;
    if (line_width(line) <= width) return {line};
    struct Word { Line spans; };
    std::vector<Word> words;
    Line current;
    const auto flush = [&] {
        if (!current.empty()) {
            words.push_back({std::move(current)});
            current.clear();
        }
    };
    const auto append = [&](std::string_view piece, std::string_view rgb) {
        if (!current.empty() && current.back().rgb == rgb) {
            current.back().text.append(piece);
        } else {
            current.push_back({std::string(piece), rgb});
        }
    };
    for (const auto& span : line) {
        for (std::size_t i = 0; i < span.text.size();) {
            if (span.text[i] == ' ') {
                flush();
                while (i < span.text.size() && span.text[i] == ' ') ++i;
                continue;
            }
            const auto byte = static_cast<unsigned char>(span.text[i]);
            std::size_t bytes = 1;
            if ((byte & 0xE0) == 0xC0) bytes = 2;
            else if ((byte & 0xF0) == 0xE0) bytes = 3;
            else if ((byte & 0xF8) == 0xF0) bytes = 4;
            if (i + bytes > span.text.size()) bytes = 1;
            append(span.text.substr(i, bytes), span.rgb);
            i += bytes;
        }
    }
    flush();
    if (words.empty()) return {{}};

    std::vector<Line> rows;
    Line row;
    unsigned row_width = 0;
    const auto emit_row = [&] {
        if (!row.empty()) {
            rows.push_back(std::move(row));
            row.clear();
            row_width = 0;
        }
    };
    const auto append_word = [&](const Line& word) {
        for (const auto& span : word) {
            for (std::size_t i = 0; i < span.text.size();) {
                const auto byte = static_cast<unsigned char>(span.text[i]);
                std::size_t bytes = 1;
                if ((byte & 0xE0) == 0xC0) bytes = 2;
                else if ((byte & 0xF0) == 0xE0) bytes = 3;
                else if ((byte & 0xF8) == 0xF0) bytes = 4;
                if (i + bytes > span.text.size()) bytes = 1;
                if (row_width == width) emit_row();
                const auto piece = span.text.substr(i, bytes);
                if (!row.empty() && row.back().rgb == span.rgb) row.back().text.append(piece);
                else row.push_back({std::string(piece), span.rgb});
                ++row_width;
                i += bytes;
            }
        }
    };
    for (auto& word : words) {
        const auto word_width = line_width(word.spans);
        if (!row.empty() && row_width + 1 + word_width > width) emit_row();
        if (row.empty()) {
            if (word_width <= width) {
                row = std::move(word.spans);
                row_width = word_width;
            } else {
                append_word(word.spans);
                if (row_width == width) emit_row();
            }
        } else {
            if (!row.empty() && row.back().rgb == text) row.back().text += ' ';
            else row.push_back({" ", text});
            ++row_width;
            if (word_width <= width - row_width) {
                row.insert(row.end(), word.spans.begin(), word.spans.end());
                row_width += word_width;
            } else {
                append_word(word.spans);
            }
        }
    }
    emit_row();
    return rows.empty() ? std::vector<Line>{{}} : rows;
}

inline unsigned column_left_width(unsigned width, unsigned gap = 2) {
    const auto available = width > gap ? width - gap : 1u;
    return available / 2;
}

inline unsigned column_right_width(unsigned width, unsigned gap = 2) {
    const auto available = width > gap ? width - gap : 1u;
    return available - available / 2;
}

inline Block join_columns(Block left, Block right, unsigned width, unsigned gap = 2) {
    if (left.empty()) return right;
    const auto left_width = column_left_width(width, gap);
    const auto right_start = left_width + gap;
    const auto rows = std::max(left.size(), right.size());
    Block out;
    out.reserve(rows);
    for (std::size_t i = 0; i < rows; ++i) {
        const Line empty;
        const auto& l = i < left.size() ? left[i] : empty;
        const auto& r = i < right.size() ? right[i] : empty;
        if (r.empty()) out.push_back(l);
        else out.push_back(join_lines(l, r, right_start));
    }
    return out;
}

inline Line rule_line(std::string_view label, std::string_view label_rgb,
                      unsigned width, bool unicode) {
    const std::string dash = unicode ? "─" : "-";
    const auto label_width = static_cast<unsigned>(visible_width(label));
    if (label.empty()) {
        std::string out;
        for (unsigned i = 0; i < width; ++i) out += dash;
        return {{out, surface}};
    }
    if (width <= label_width + 4) return {{std::string(label), label_rgb}};
    const unsigned left = 2;
    const unsigned right = width - left - label_width - 2;
    std::string left_text, right_text;
    for (unsigned i = 0; i < left; ++i) left_text += dash;
    for (unsigned i = 0; i < right; ++i) right_text += dash;
    return {{left_text, surface}, {" ", surface}, {std::string(label), label_rgb},
            {" ", surface}, {right_text, surface}};
}

inline Line field_line(std::string_view label, std::string_view value, std::string_view rgb) {
    return {{std::string(label), overlay}, {"  ", text}, {std::string(value), rgb}};
}

inline Line field_line(std::string_view label, const Line& value) {
    Line out{{std::string(label), overlay}, {"  ", text}};
    out.insert(out.end(), value.begin(), value.end());
    return out;
}

inline Line indented_line(const Line& value, unsigned indent = 2) {
    Line out{{std::string(indent, ' '), text}};
    out.insert(out.end(), value.begin(), value.end());
    return out;
}

inline std::string flatten(const Block& block) {
    std::string out;
    for (const auto& line : block) {
        out += line_text(line);
        out += '\n';
    }
    return out;
}

inline std::string redact_if_set(std::string_view value) {
    return value.empty() ? "<unset>" : "<redacted>";
}

} // namespace tst::console::style
