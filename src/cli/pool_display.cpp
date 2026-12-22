// SPDX-License-Identifier: GPL-3.0-or-later
#include "pool_display.hpp"
#include "pool_telemetry.hpp"
#include "console_style.hpp"
#include "tst/version.hpp"
#include "yyjson.h"
#include <array>
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <syncstream>
#include <thread>
#include <variant>

namespace tst::console {
namespace {
using Wall = std::chrono::system_clock;
using namespace style;
using observatory::DeviceSample;
using observatory::Rates;
using observatory::Snapshot;
bool terminal_stream(bool stderr_stream) { return terminal(stderr_stream); }

std::string_view field(yyjson_val* root, const char* key) {
    if (auto* val = yyjson_obj_get(root, key); yyjson_is_str(val))
        return {yyjson_get_str(val), yyjson_get_len(val)};
    return {};
}
std::uint64_t count(yyjson_val* root, const char* key) {
    return yyjson_get_uint(yyjson_obj_get(root, key));
}
double number(yyjson_val* root, const char* key) {
    return yyjson_get_num(yyjson_obj_get(root, key));
}

std::optional<double> sum_optional(const std::vector<DeviceSample>& devices,
                                   std::optional<double> BoardSample::*member) {
    if (devices.empty()) return {};
    double sum = 0;
    for (const auto& device : devices) {
        const auto value = device.board.*member;
        if (!value || !std::isfinite(*value)) return {};
        sum += *value;
    }
    return sum;
}

std::optional<double> aggregate_efficiency(const Snapshot& snapshot) {
    if (snapshot.devices.empty()) return {};
    if (snapshot.devices.size() == 1) {
        const auto& device = snapshot.devices.front();
        if (device.useful_graphs_per_joule) return device.useful_graphs_per_joule;
        if (device.useful.rolling && device.board.watts && *device.board.watts > 0)
            return *device.useful.rolling / *device.board.watts;
        return {};
    }
    bool available = true;
    double rate = 0, watts = 0;
    for (const auto& device : snapshot.devices) {
        if (!device.useful.rolling || !device.board.watts || *device.board.watts <= 0) {
            available = false;
            break;
        }
        rate += *device.useful.rolling;
        watts += *device.board.watts;
    }
    if (available && watts > 0) return rate / watts;
    const auto total_watts = sum_optional(snapshot.devices, &BoardSample::watts);
    if (snapshot.useful.rolling && total_watts && *total_watts > 0)
        return *snapshot.useful.rolling / *total_watts;
    return {};
}

std::string device_key(const DeviceSample& sample) {
    const auto& id = sample.identity;
    if (!id.id.empty()) return id.id;
    if (!id.pci.empty()) return id.pci;
    return id.backend + ":" + id.name;
}

bool stale_device(const Snapshot& snapshot, const DeviceSample& sample) {
    const auto state = sample.state.empty() ? sample.identity.state : sample.state;
    if (state == "unavailable") return true;
    if (sample.sampled_unix_ms > 0 && snapshot.sampled_unix_ms > 0 &&
        snapshot.sampled_unix_ms > sample.sampled_unix_ms &&
        snapshot.sampled_unix_ms - sample.sampled_unix_ms > 3000) return true;
    return false;
}

std::string device_state(const Snapshot& snapshot, const DeviceSample& sample) {
    const auto state = sample.state.empty() ? sample.identity.state : sample.state;
    const auto base = state.empty() ? "unknown" : state;
    return stale_device(snapshot, sample) ? base + "(stale)" : base;
}

std::string guardian_text(const Snapshot& snapshot, const DeviceSample* device = nullptr) {
    if (device && !device->guardian_state.empty()) {
        auto text = device->guardian_state;
        if (!device->guardian_reason.empty()) text += ":" + device->guardian_reason;
        return text;
    }
    auto text = snapshot.guardian_state.empty() ? std::string("disabled") : snapshot.guardian_state;
    if (!snapshot.guardian_reason.empty()) text += ":" + snapshot.guardian_reason;
    return text;
}

std::string short_gpu_name(std::string_view name) {
    for (const std::string_view prefix : {"NVIDIA GeForce ", "NVIDIA ", "GeForce "})
        if (name.starts_with(prefix)) { name.remove_prefix(prefix.size()); break; }
    return std::string(name);
}

std::string_view temperature_color(std::optional<double> value) {
    if (!value || !std::isfinite(*value)) return overlay;
    if (*value >= 80.0) return red;
    if (*value >= 70.0) return yellow;
    return text;
}

std::string_view state_color(std::string_view state) {
    if (state.starts_with("active") || state.starts_with("armed")) return green;
    if (state.starts_with("paused") || state.starts_with("recovering")) return yellow;
    if (state.starts_with("quarantined") || state.starts_with("unavailable")) return red;
    return overlay;
}

std::string temperature_text(std::optional<double> temperature, bool unicode) {
    if (!temperature) return {};
    return value(temperature, 0, unicode ? "\u00b0C" : " C");
}

std::string watts_text(std::optional<double> watts) {
    if (!watts || !std::isfinite(*watts)) return {};
    if (*watts >= 1000.0) {
        std::ostringstream out;
        out << std::fixed << std::setprecision(2) << (*watts / 1000.0) << " kW";
        return out.str();
    }
    return value(watts, 0, " W");
}
std::optional<double> compact_fan_percent(const BoardSample& board) {
    if (board.fan_speed_percent) return board.fan_speed_percent;
    if (board.fans.size() == 1 && board.fans.front().speed_percent)
        return board.fans.front().speed_percent;
    return {};
}
std::string compact_fan_value(const BoardSample& board) {
    const auto percent = compact_fan_percent(board);
    if (!percent || !std::isfinite(*percent)) return {};
    return value(percent, 0, "%");
}
std::string compact_fan_text(const BoardSample& board) {
    const auto text = compact_fan_value(board);
    return text.empty() ? text : "Fan " + text;
}

using Line = style::Line;
struct PanelLine { std::string label; std::string_view rgb; Line body; bool continuation = false; };

Line pad(Line line, unsigned width) { return style::pad_line(std::move(line), width); }
Line join(const Line& left, const Line& right, unsigned column) {
    return style::join_lines(left, right, column);
}
} // namespace

bool human_output(const Options& options) {
    return options.output == "human" ||
        (options.output == "auto" && terminal_stream(false) && terminal_stream(true));
}

struct Display::Impl {
    struct Message { std::string label, text; };
    struct Panel { std::string title, body; };
    struct PanelBlock { std::string title; style::Block body; };
    struct Entry {
        Wall::time_point time;
        std::variant<std::string, Message, Panel, PanelBlock, observatory::Snapshot> content;
    };
    const Startup startup;
    const Options options;
    const bool supervisor_only, color, unicode;
    std::atomic<bool> compact;
    std::atomic<bool> ready{false};
    bool device_announced = false;
    // First VRAM status seen per device (empty key = single-GPU Guardian).
    std::set<std::string> vram_status_seen;
    std::atomic<bool> accepted_notifications;
    std::atomic<bool> job_notifications;
    std::atomic<Verbosity> verbosity;
    std::atomic<Verbosity> event_verbosity;
    const unsigned width;
    const unsigned summary_interval_ms;
    mutable std::mutex state_mutex;
    std::filesystem::path state_path;
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Entry> queue;
    std::optional<Device> device;
    std::uint64_t dropped = 0;
    bool closing = false;
    double next_summary = 0;
    std::thread renderer;

    Impl(const Options& opt, Startup data, bool parent)
        : startup(std::move(data)), options(opt), supervisor_only(parent),
          color(use_color(opt.color)), unicode(use_unicode(opt.unicode)), compact(opt.compact),
          accepted_notifications(opt.accepted_notifications), job_notifications(opt.job_notifications),
          verbosity(opt.verbosity), event_verbosity(opt.event_verbosity),
          width(terminal_width()), summary_interval_ms(opt.summary_interval_ms),
          next_summary(static_cast<double>(opt.summary_interval_ms) / 1000.0),
          renderer([this] { run(); }) {}
    ~Impl() {
        {
            std::lock_guard lock(mutex);
            closing = true;
        }
        changed.notify_one();
        renderer.join();
    }

    void refresh_state() {
        std::filesystem::path path;
        {
            std::lock_guard lock(state_mutex);
            path = state_path;
        }
        if (path.empty()) return;
        std::ifstream file(path, std::ios::binary);
        if (!file) return;
        char buffer[1025]{};
        file.read(buffer, sizeof(buffer) - 1);
        if (file.bad() || !file.eof()) return;
        const auto size = static_cast<std::size_t>(file.gcount());
        const std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> doc(
            yyjson_read(buffer, size, 0), yyjson_doc_free);
        if (!doc || !yyjson_is_obj(yyjson_doc_get_root(doc.get()))) return;
        auto* root = yyjson_doc_get_root(doc.get());
        if (auto* value = yyjson_obj_get(root, "accepted_notifications"); yyjson_is_bool(value))
            accepted_notifications.store(yyjson_get_bool(value));
        if (auto* value = yyjson_obj_get(root, "job_notifications"); yyjson_is_bool(value))
            job_notifications.store(yyjson_get_bool(value));
        if (auto* value = yyjson_obj_get(root, "compact"); yyjson_is_bool(value))
            compact.store(yyjson_get_bool(value));
        if (auto* value = yyjson_obj_get(root, "verbosity"); yyjson_is_str(value)) {
            const std::string_view text(yyjson_get_str(value), yyjson_get_len(value));
            if (text == "quiet") verbosity.store(Verbosity::quiet);
            else if (text == "normal") verbosity.store(Verbosity::normal);
            else if (text == "verbose") verbosity.store(Verbosity::verbose);
        }
        if (auto* value = yyjson_obj_get(root, "event_verbosity"); yyjson_is_str(value)) {
            const std::string_view text(yyjson_get_str(value), yyjson_get_len(value));
            if (text == "quiet") event_verbosity.store(Verbosity::quiet);
            else if (text == "normal") event_verbosity.store(Verbosity::normal);
            else if (text == "verbose") event_verbosity.store(Verbosity::verbose);
        }
    }

    void post(Entry entry) {
        {
            std::lock_guard lock(mutex);
            constexpr std::size_t capacity = 256;
            if (queue.size() == capacity) {
                queue.pop_front();
                ++dropped;
            }
            queue.push_back(std::move(entry));
        }
        changed.notify_one();
    }

    std::string paint(std::string_view content, std::string_view rgb) const {
        return style::paint(content, rgb, color);
    }

    void write_spans(const Line& spans) const {
        std::osyncstream out(std::cerr);
        for (const auto& span : spans) out << paint(span.text, span.rgb);
    }

    void rich_line(Wall::time_point time, std::string_view label, std::string_view label_rgb,
                   const Line& body) const {
        const auto text_body = line_text(body);
        const bool narrow = width < 48;
        const auto prefix = narrow ? (label.empty() ? std::string("  ") : std::string(label.substr(0, 6)) + ": ")
                                   : timestamp(time) + "  " + std::string(8 - std::min<std::size_t>(8, label.size()), ' ');
        const auto prefix_width = narrow ? visible_width(prefix)
                                         : 8u + 2u + 8u + 2u;
        if (visible_width(text_body) + prefix_width <= width) {
            std::osyncstream out(std::cerr);
            if (narrow) {
                out << paint(prefix, label_rgb);
            } else {
                out << paint(timestamp(time), overlay) << "  "
                    << paint(label, label_rgb)
                    << std::string(8 - std::min<std::size_t>(8, label.size()), ' ') << "  ";
            }
            for (const auto& span : body) out << paint(span.text, span.rgb);
            out << '\n';
            return;
        }
        // Narrow terminals keep the same content but use the wrapping path.
        line(time, label, text_body, label_rgb);
    }

    void block(const std::vector<Line>& lines) const {
        for (const auto& spans : lines) {
            const auto text = line_text(spans);
            if (visible_width(text) <= width) {
                write_spans(spans);
                std::cerr << '\n';
            } else {
                for (const auto& row : wrap(text, width, unicode)) std::cerr << row << '\n';
            }
        }
    }

    std::vector<Line> rule(std::string_view label, std::string_view label_rgb) const {
        return {style::rule_line(label, label_rgb, width, unicode)};
    }

    Line labelled(std::string_view label, const Line& value) const {
        Line out{{"  ", text}, {std::string(label), overlay}, {"  ", text}};
        out.insert(out.end(), value.begin(), value.end());
        return out;
    }

    void write_wrapped(std::string_view text, std::string_view prefix, std::string_view continuation,
                       std::string_view rgb, bool paint_prefix) const {
        const auto limit = width > visible_width(prefix) + 4 ? width - static_cast<unsigned>(visible_width(prefix)) : 4u;
        const auto lines = wrap(clean(text, unicode), limit, unicode);
        bool first = true;
        for (const auto& line : lines) {
            std::osyncstream out(std::cerr);
            if (first) {
                if (paint_prefix) out << paint(prefix, rgb);
                else out << prefix;
            } else {
                out << continuation;
            }
            out << line << '\n';
            first = false;
        }
    }

    void line(Wall::time_point time, std::string_view label, std::string_view text, std::string_view rgb) const {
        const bool narrow = width < 48;
        std::string badge_label(label.substr(0, 8));
        std::string prefix;
        if (narrow) {
            prefix = badge_label + ": ";
            if (visible_width(prefix) >= width)
                prefix = clip(prefix, width > 1 ? width - 1 : 1, unicode) + " ";
            std::osyncstream out(std::cerr);
            const auto limit = width > visible_width(prefix) ? width - static_cast<unsigned>(visible_width(prefix)) : 1u;
            const auto lines = wrap(clean(text, unicode), limit, unicode);
            bool first = true;
            for (const auto& row : lines) {
                if (first) out << paint(prefix, rgb) << row << '\n';
                else out << std::string(visible_width(prefix), ' ') << row << '\n';
                first = false;
            }
            return;
        }
        std::ostringstream prefix_stream;
        prefix_stream << timestamp(time) << "  " << std::left << std::setw(8) << badge_label << "  ";
        prefix = prefix_stream.str();
        const std::string continuation(visible_width(prefix), ' ');
        const auto limit = width > visible_width(prefix) + 4 ? width - static_cast<unsigned>(visible_width(prefix)) : 4u;
        std::vector<std::string> segments;
        std::size_t start = 0;
        while (start <= text.size()) {
            const auto newline = text.find('\n', start);
            segments.emplace_back(text.substr(start, newline == std::string_view::npos ?
                std::string_view::npos : newline - start));
            if (newline == std::string_view::npos) break;
            start = newline + 1;
        }
        bool first_line = true;
        for (const auto& segment : segments) {
            const auto lines = wrap(clean(segment, unicode), limit, unicode);
            for (const auto& row : lines) {
                std::osyncstream out(std::cerr);
                if (first_line) {
                    out << paint(prefix.substr(0, 8), overlay) << paint(prefix.substr(8, prefix.size() - 8), rgb);
                } else {
                    out << continuation;
                }
                out << row << '\n';
                first_line = false;
            }
        }
    }

    enum class Check { done, pending, failed, warn, off };

    // Compact one-phrase form of the long compatibility strings. The full text stays in
    // --diagnostics; the startup screen only needs the verdict and the key number.
    static std::string brief_driver(const std::string& text) {
        const auto open = text.find(" (");
        if (open == std::string::npos) return text;
        const auto status = text.substr(0, open);
        auto inner = text.substr(open + 2);
        if (const auto cut = inner.find(';'); cut != std::string::npos) inner.resize(cut);
        else if (!inner.empty() && inner.back() == ')') inner.pop_back();
        return status + " (" + inner + ")";
    }
    static std::string brief_physical(const std::string& text, bool& healthy) {
        healthy = false;
        // Expected shape: "<kernel>; <qualification>[; action]".
        const auto split = text.find("; ");
        const auto kernel = split == std::string::npos ? std::string() : text.substr(0, split);
        const auto rest = split == std::string::npos ? text : text.substr(split + 2);
        std::string verdict;
        if (rest.rfind("qualified", 0) == 0 || rest.rfind("physically qualified", 0) == 0) {
            verdict = "physically qualified"; healthy = true;
        } else if (rest.rfind("pending", 0) == 0) verdict = "not yet physically qualified";
        else if (rest.rfind("unqualified", 0) == 0) verdict = "unqualified";
        else if (rest.rfind("unknown", 0) == 0 || rest.rfind("physical qualification not established", 0) == 0)
            verdict = "not established";
        else if (rest.rfind("not applicable", 0) == 0) verdict = rest.substr(0, rest.find(';'));
        else verdict = "not established";   // free-text probe detail; full text is in --diagnostics
        std::string out = kernel.empty() ? verdict : kernel + "  -  " + verdict;
        return out;
    }

    void banner() const {
        const std::string dot = unicode ? " · " : " | ";
        std::vector<Line> lines;
        // Identity block, shown once. Geometric TST mark (BRAND-001) beside the product name and
        // version when the terminal is wide enough; the mark alone above a one-line summary on
        // narrow terminals; one plain line when Unicode is off or the terminal is tiny.
        const std::string version(tst::version);
        Line summary{{" " + std::string(tst::product), blue}, {dot, surface}, {version, overlay}};
        if (width >= 52) {   // the full line only when it fits without wrapping
            summary.push_back({dot, surface});
            summary.push_back({std::string(tst::mocha), overlay});
            summary.push_back({dot, surface});
            summary.push_back({"starting", subtext});
        }
        const auto add_summary = [&] {
            if (width >= 30) { lines.push_back(summary); return; }
            // very small: name and version on their own lines, with no separator to wrap
            lines.push_back({{" " + std::string(tst::product), blue}});
            lines.push_back({{" " + version, overlay}});
        };
        constexpr std::array<std::string_view, 3> mark{"▀▀█▀▀ █▀▀▀  ▀▀█▀▀", "  █   ▀▀▀▀█   █  ",
                                                        "  ▀    ▀▀▀▀   ▀  "};
        if (unicode && width >= 44) {
            lines.push_back({{" ", text}, {std::string(mark[0]), blue}, {"   ", text},
                             {std::string(tst::product), blue}});
            lines.push_back({{" ", text}, {std::string(mark[1]), blue}, {"   ", text},
                             {"version " + version, overlay}});
            lines.push_back({{" ", text}, {std::string(mark[2]), blue}, {"   ", text},
                             {std::string(tst::mocha), overlay}, {dot, surface}, {"starting", subtext}});
        } else if (unicode && width >= 24) {
            for (const auto row : mark) lines.push_back({{" ", text}, {std::string(row), blue}});
            add_summary();
        } else {
            add_summary();
        }
        lines.push_back({});
        const auto glyph = [&](Check check) -> Span {
            switch (check) {
            case Check::done: return {unicode ? "✓" : "[ok]", green};
            case Check::pending: return {unicode ? "…" : "[..]", sapphire};
            case Check::failed: return {unicode ? "✗" : "[!!]", red};
            case Check::warn: return {"!", yellow};
            case Check::off: return {unicode ? "–" : "[--]", overlay};
            }
            return {" ", text};
        };
        auto add_field = [&](Check check, std::string_view label, const Line& value,
                             std::string_view fallback_rgb = text) {
            constexpr unsigned label_width = 12;
            const auto mark = glyph(check);
            const std::string padded = std::string(" ") + std::string(label) +
                std::string(label.size() < label_width ? label_width - label.size() : 0, ' ');
            Line head{{" ", text}, mark, {padded.substr(0, 0), text}, {" ", text}};
            Line line = head;
            line.push_back({padded.substr(1), overlay});
            line.push_back({" ", text});
            if (line_width(line) + line_width(value) <= width) {
                line.insert(line.end(), value.begin(), value.end());
                lines.push_back(std::move(line));
                return;
            }
            lines.push_back({{" ", text}, mark, {" ", text}, {std::string(label), overlay}});
            const auto limit = width > 6 ? width - 4 : 4u;
            for (const auto& row : wrap(clean(line_text(value), unicode), limit, unicode))
                lines.push_back({{"   ", text}, {row, fallback_rgb}});
        };
        auto text_line = [](std::string_view text, std::string_view rgb) {
            return Line{{std::string(text), rgb}};
        };

        // Keep the established "profile: NAME (...)" token while splitting the
        // long historical one-line summary into readable startup fields.
        std::vector<std::string> summary_parts;
        std::size_t start = 0;
        while (start <= startup.config_summary.size()) {
            const auto separator = startup.config_summary.find(" | ", start);
            const auto part = startup.config_summary.substr(start,
                separator == std::string::npos ? std::string::npos : separator - start);
            if (!part.empty()) summary_parts.push_back(part);
            if (separator == std::string::npos) break;
            start = separator + 3;
        }
        std::string profile_text;
        std::vector<std::string> setting_parts;
        std::string guardian_from_summary;
        for (const auto& part : summary_parts) {
            if (part.rfind("profile: ", 0) == 0) profile_text = part;
            else if (part.rfind("guardian ", 0) == 0) guardian_from_summary = part.substr(9);
            else setting_parts.push_back(part);
        }
        if (profile_text.empty() && !startup.profile.empty())
            profile_text = "profile: " + startup.profile;
        if (!profile_text.empty())
            add_field(Check::done, "Profile", text_line(clean(profile_text, unicode), text));
        if (!startup.engine.empty())
            add_field(Check::done, "Engine", text_line(clean(startup.engine, unicode), text));

        if (!startup.gpu.empty() || !startup.memory_layout.empty() || !startup.architecture.empty() ||
            startup.cpu_workers) {
            Line gpu;
            auto append = [&](std::string_view value, std::string_view rgb) {
                if (value.empty()) return;
                if (!gpu.empty()) gpu.push_back({dot, surface});
                gpu.push_back({clean(value, unicode), rgb});
            };
            if (!startup.gpu.empty()) append(short_gpu_name(startup.gpu), text);
            if (!startup.memory_layout.empty()) append(startup.memory_layout + " layout", overlay);
            if (!startup.architecture.empty()) append(startup.architecture, overlay);
            if (startup.cpu_workers) append(std::to_string(startup.cpu_workers) + " CPU workers", overlay);
            if (!gpu.empty()) add_field(Check::done, "GPU", gpu);
        }
        if (!startup.driver_compatibility.empty()) {
            const bool supported = startup.driver_compatibility.rfind("supported", 0) == 0 ||
                startup.driver_compatibility.rfind("compatible", 0) == 0;
            add_field(supported ? Check::done : Check::warn, "Driver",
                text_line(clean(brief_driver(startup.driver_compatibility), unicode), supported ? green : yellow),
                supported ? green : yellow);
        }
        if (!startup.qualification.empty()) {
            bool healthy = false;
            const auto q = clean(brief_physical(startup.qualification, healthy), unicode);
            add_field(healthy ? Check::done : Check::warn, "Physical",
                text_line(q + "  (see --diagnostics)", healthy ? green : yellow), healthy ? green : yellow);
        }
        {
            const auto guardian = !startup.guardian_state.empty() ? startup.guardian_state
                : (!guardian_from_summary.empty() ? guardian_from_summary : std::string{});
            if (!guardian.empty()) {
                const bool off = guardian == "Off" || guardian == "off";
                std::string detail = off ? std::string("disabled") : guardian;
                if (!off && !startup.guardian_detail.empty()) detail += "  -  " + startup.guardian_detail;
                add_field(off ? Check::off : (startup.guardian_degraded ? Check::warn : Check::done),
                    "Guardian", text_line(clean(detail, unicode),
                        off ? overlay : (startup.guardian_degraded ? yellow : green)),
                    off ? overlay : green);
            }
        }
        if (!startup.observatory_state.empty()) {
            const bool off = startup.observatory_state == "Off";
            add_field(off ? Check::off : Check::done, "Observatory",
                text_line(off ? std::string("disabled") : "listening on " + startup.observatory_state,
                          off ? overlay : sapphire));
        }
        if (!startup.advanced_thermal_state.empty()) {
            const bool on = startup.advanced_thermal_state.rfind("Enabled", 0) == 0;
            add_field(on ? Check::pending : Check::off, "Aurel",
                text_line(on ? std::string("enabled (display-only); availability is reported with telemetry")
                             : std::string("disabled"), on ? sapphire : overlay));
        }
        if (!startup.pool.empty()) {
            Line pool{{"connecting to ", overlay}, {clean(startup.pool, unicode), text}, {dot, surface},
                      {"worker ", overlay}, {clean(startup.worker, unicode), text},
                      {dot, surface}, {"dev fee 0%", green}};
            add_field(Check::pending, "Pool", pool);
            add_field(Check::pending, "Mining", text_line("waiting for the first pool job", overlay));
        }
        if (!setting_parts.empty()) {
            std::string joined;
            for (const auto& part : setting_parts) {
                if (!joined.empty()) joined += " | ";
                joined += part;
            }
            const std::string text_value = clean(joined, unicode);
            if (width >= 32) {
                const auto limit = width > 11 ? width - 11 : 4u;
                bool first = true;
                for (const auto& row : wrap(text_value, limit, unicode)) {
                    lines.push_back(first
                        ? Line{{" Settings  ", overlay}, {row, overlay}}
                        : Line{{"           ", overlay}, {row, overlay}});
                    first = false;
                }
            } else {
                lines.push_back({{" Settings", overlay}});
                for (const auto& row : wrap(text_value, width > 2 ? width - 2 : 4u, unicode))
                    lines.push_back({{"  ", text}, {row, overlay}});
            }
        }
        for (const auto& warning : startup.warnings) {
            const auto limit = width > 10 ? width - 10 : 4u;
            const auto rows = wrap(clean(warning, unicode), limit, unicode);
            bool first = true;
            for (const auto& row : rows) {
                lines.push_back(first
                    ? Line{{" Warning ", yellow}, {row, yellow}}
                    : Line{{"         ", text}, {row, yellow}});
                first = false;
            }
        }
        std::cerr << '\n';
        block(lines);
        std::cerr << '\n';
    }

    // Printed when the first pool job arrives: only then are the pool connection and
    // mining readiness actually verified.
    void mark_ready(Wall::time_point time, std::uint64_t height) {
        if (ready.exchange(true)) return;
        const std::string dot = unicode ? " · " : " | ";
        const std::string ok = unicode ? "✓ " : "[ok] ";
        rich_line(time, "READY", green, Line{{ok, green}, {"Pool connected", text}, {dot, surface},
            {clean(startup.pool, unicode), overlay}});
        rich_line(time, "READY", green, Line{{ok, green}, {"Mining started", text}, {dot, surface},
            {"first job received" + (height ? " (height " + std::to_string(height) + ")" : std::string()), overlay}});
    }

    // The solver reported its device: only now is GPU initialization actually complete.
    void announce_device(const Device& info) {
        const std::string dot = unicode ? " \u00b7 " : " | ";
        const std::string ok = unicode ? "\u2713 " : "[ok] ";
        Line body{{ok, green}, {"GPU initialized", text}};
        auto append = [&](std::string_view value, std::string_view rgb) {
            if (value.empty()) return;
            body.push_back({dot, surface});
            body.push_back({clean(value, unicode), rgb});
        };
        append(short_gpu_name(info.name), text);
        append(info.layout.empty() ? std::string() : info.layout + " layout", overlay);
        append(info.architecture, overlay);
        rich_line(Wall::now(), "READY", green, body);
    }

    void failure(std::string_view cause, std::string_view recommendation) const {
        const bool started = ready.load();
        auto lines = rule(started ? "SESSION STOPPED" : "STARTUP FAILED", red);
        const std::string mark = unicode ? "✗" : "[!!]";
        const auto append = [&](Line prefix, std::string_view value, std::string_view rgb) {
            const auto prefix_width = line_width(prefix);
            const auto limit = width > prefix_width + 4 ? width - static_cast<unsigned>(prefix_width) : 4u;
            bool first = true;
            for (const auto& row : wrap(clean(value, unicode), limit, unicode)) {
                if (first) {
                    prefix.push_back({row, rgb});
                    lines.push_back(std::move(prefix));
                } else {
                    lines.push_back({{std::string(prefix_width, ' '), text}, {row, rgb}});
                }
                first = false;
            }
        };
        append(Line{{" ", text}, {mark, red}, {" Cause     ", overlay}}, cause, red);
        append(Line{{"   Mining    ", overlay}},
               started ? "had started; it has now stopped" : "not started - no pool job was received",
               started ? yellow : text);
        append(Line{{"   Next step ", overlay}}, recommendation, green);
        auto footer = rule("", surface);
        lines.insert(lines.end(), footer.begin(), footer.end());
        block(lines);
    }

    void routine_line(Wall::time_point time, const PanelLine& row) const {
        if (width >= 48) {
            if (row.continuation) {
                constexpr unsigned indent = 20;
                const auto limit = width > indent ? width - indent : 1u;
                const auto text_body = line_text(row.body);
                std::osyncstream out(std::cerr);
                if (visible_width(text_body) <= limit) {
                    out << std::string(indent, ' ');
                    for (const auto& span : row.body) out << paint(span.text, span.rgb);
                    out << '\n';
                } else {
                    const auto fallback_rgb = row.body.empty() ? text : row.body.front().rgb;
                    for (const auto& text_row : wrap(clean(text_body, unicode), limit, unicode))
                        out << std::string(indent, ' ') << paint(text_row, fallback_rgb) << '\n';
                }
                return;
            }
            rich_line(time, row.label, row.rgb, row.body);
            return;
        }
        const auto ts = timestamp(time);
        const bool continuation = row.continuation || row.label.empty();
        const std::string prefix = continuation ? std::string("  ")
            : ts + " " + row.label + " ";
        const auto prefix_width = static_cast<unsigned>(visible_width(prefix));
        const auto text_body = line_text(row.body);
        if (prefix_width + visible_width(text_body) <= width) {
            std::osyncstream out(std::cerr);
            if (continuation) {
                out << prefix;
            } else {
                out << paint(ts, overlay) << " " << paint(row.label, row.rgb) << " ";
            }
            for (const auto& span : row.body) out << paint(span.text, span.rgb);
            out << '\n';
            return;
        }
        // Narrow fallback: preserve the timestamp/label prefix and wrap content
        // with a continuation indent instead of dropping the timestamp.
        const auto limit = width > prefix_width + 1 ? width - prefix_width : 1u;
        const auto rows = wrap(clean(text_body, unicode), limit, unicode);
        const auto fallback_rgb = row.body.empty() ? text : row.body.front().rgb;
        bool first = true;
        for (const auto& text_row : rows) {
            std::osyncstream out(std::cerr);
            if (first && !continuation) {
                out << paint(ts, overlay) << " " << paint(row.label, row.rgb) << " ";
            } else {
                out << std::string(prefix_width, ' ');
            }
            out << paint(text_row, fallback_rgb) << '\n';
            first = false;
        }
    }

    std::vector<PanelLine> routine_lines(const observatory::Snapshot& snapshot,
                                         const std::vector<DeviceSample>& sorted) const {
        const std::string dot = unicode ? " \u00b7 " : " | ";
        std::vector<PanelLine> lines;
        const bool multi = sorted.size() > 1;
        const auto join = [&](std::initializer_list<Line> parts) {
            Line out;
            for (const auto& part : parts) {
                if (part.empty() || (part.size() == 1 && part.front().text.empty())) continue;
                if (!out.empty()) out.push_back({dot, surface});
                out.insert(out.end(), part.begin(), part.end());
            }
            return out;
        };
        const auto add = [&](std::string label, std::string_view rgb, Line body,
                             bool continuation = false) {
            if (body.empty()) return;
            lines.push_back({std::move(label), rgb, std::move(body), continuation});
        };
        const auto add_device_rows = [&](const std::string& label, const Line& head,
                                         const Line& power, const Line& temp, const Line& fan,
                                         const Line& efficiency, const Line& average,
                                         const Line& state) {
            if (width >= 48) {
                if (compact) {
                    const Line body = width >= 72 ? join({head, temp, fan, state})
                                                   : join({head});
                    add(label, mauve, body);
                    if (width < 72) {
                        const Line metrics = join({temp, fan, state});
                        if (!metrics.empty()) add({}, overlay, metrics, true);
                    }
                    return;
                }
                if (width >= 104) {
                    add(label, mauve, join({head, power, temp, fan, efficiency, average, state}));
                    return;
                }
                add(label, mauve, join({head}));
                if (width >= 100) {
                    add({}, overlay, join({power, temp, fan, efficiency, average, state}), true);
                } else if (width >= 72) {
                    add({}, overlay, join({power, temp, fan, efficiency, state}), true);
                } else if (width >= 52) {
                    add({}, overlay, join({power, temp}), true);
                    add({}, overlay, join({fan, efficiency, state}), true);
                } else {
                    add({}, overlay, join({power}), true);
                    add({}, overlay, join({temp}), true);
                    add({}, overlay, join({fan, efficiency, state}), true);
                }
                return;
            }
            if (width >= 36) {
                add(label, mauve, join({head}));
                if (compact) {
                    add({}, overlay, join({temp, fan, state}), true);
                } else {
                    add({}, overlay, join({power, temp}), true);
                    add({}, overlay, join({fan, efficiency, state}), true);
                }
                return;
            }
            add(label, mauve, join({head}));
            if (compact) {
                add({}, overlay, join({temp}), true);
                add({}, overlay, join({fan, state}), true);
            } else {
                add({}, overlay, join({power}), true);
                add({}, overlay, join({temp}), true);
                add({}, overlay, join({fan, efficiency, state}), true);
            }
        };
        for (std::size_t index = 0; index < sorted.size(); ++index) {
            const auto& sample = sorted[index];
            const auto label = "GPU " + std::to_string(index);
            if (sample.identity.name.empty() && !sample.state.empty() && sample.state == "unavailable") {
                add(label, mauve, Line{{"telemetry waiting", overlay}});
                continue;
            }
            const auto name = clean(short_gpu_name(sample.identity.name), unicode);
            Line rate_part;
            if (const auto rate = value(sample.useful.rolling, 2, " g/s"); rate != "N/A")
                rate_part.push_back({rate, blue});
            else
                rate_part.push_back({"Rate N/A", overlay});
            Line power_part;
            if (const auto power = watts_text(sample.board.watts); !power.empty())
                power_part.push_back({power, peach});
            else
                power_part.push_back({"Power N/A", overlay});
            Line temp_part;
            if (const auto temperature = temperature_text(sample.board.temperature, unicode);
                !temperature.empty()) {
                temp_part.push_back({"Core ", overlay});
                temp_part.push_back({temperature, temperature_color(sample.board.temperature)});
            } else {
                temp_part.push_back({"Core N/A", overlay});
            }
            temp_part.push_back({"  ", text});
            if (const auto junction = sample.board.memory_junction_c;
                junction && std::isfinite(*junction)) {
                temp_part.push_back({"VRAM ", overlay});
                temp_part.push_back({temperature_text(junction, unicode), temperature_color(junction)});
            } else {
                temp_part.push_back({"VRAM N/A", overlay});
            }
            Line fan_part;
            if (const auto fan = compact_fan_value(sample.board); !fan.empty())
                fan_part.push_back({"Fan " + fan, sapphire});
            else
                fan_part.push_back({"Fan N/A", overlay});
            Line eff_part;
            if (const auto efficiency = value(sample.useful_graphs_per_joule, 3, " g/J");
                efficiency != "N/A") {
                eff_part.push_back({efficiency, teal});
                if (sample.board.estimated_energy) eff_part.push_back({" est", overlay});
            } else {
                eff_part.push_back({"Eff N/A", overlay});
            }
            Line average_part;
            if (const auto average = value(sample.useful.cumulative, 2, " g/s"); average != "N/A")
                average_part.push_back({"avg " + average, blue});
            else
                average_part.push_back({"avg N/A", overlay});
            Line state_part;
            const auto state = device_state(snapshot, sample);
            if (state != "active") state_part.push_back({state, state_color(state)});

            Line head;
            if (name != "N/A") head.push_back({name, text});
            else head.push_back({"N/A", overlay});
            head.push_back({"  ", text});
            head.insert(head.end(), rate_part.begin(), rate_part.end());
            add_device_rows(label, head, power_part, temp_part, fan_part,
                            eff_part, average_part, state_part);
        }
        if (multi) {
            Line rate_line;
            if (const auto rate = value(snapshot.useful.rolling, 2, " g/s"); rate != "N/A")
                rate_line.push_back({rate, blue});
            else
                rate_line.push_back({"Rate N/A", overlay});
            if (compact) {
                add("ALL", lavender, join({rate_line}));
            } else {
                Line power_line;
                if (const auto watts = watts_text(sum_optional(sorted, &BoardSample::watts));
                    !watts.empty())
                    power_line.push_back({watts, peach});
                else
                    power_line.push_back({"Power N/A", overlay});
                Line eff_line;
                if (const auto efficiency = value(aggregate_efficiency(snapshot), 3, " g/J");
                    efficiency != "N/A")
                    eff_line.push_back({efficiency, teal});
                else
                    eff_line.push_back({"Eff N/A", overlay});
                if (width >= 60) {
                    add("ALL", lavender, join({rate_line, power_line, eff_line}));
                } else if (width >= 48) {
                    add("ALL", lavender, join({rate_line, power_line}));
                    add({}, overlay, join({eff_line}), true);
                } else {
                    add("ALL", lavender, join({rate_line}));
                    add({}, overlay, join({power_line}), true);
                    add({}, overlay, join({eff_line}), true);
                }
            }
        }
        return lines;
    }

    Line share_spans(const DeviceSample& sample, const stratum::Statistics& counters) const {
        std::uint64_t accepted = counters.accepted;
        std::uint64_t rejected = counters.rejected;
        std::uint64_t stale = counters.remote_stale;
        if (sample.accepted || sample.rejected || sample.stale) {
            accepted = sample.accepted.value_or(0);
            rejected = sample.rejected.value_or(0);
            stale = sample.stale.value_or(0);
        }
        return {{std::to_string(accepted), green}, {" / ", overlay},
                {std::to_string(rejected), red}, {" / ", overlay},
                {std::to_string(stale), yellow}};
    }

    std::vector<Line> summary_lines(const observatory::Snapshot& snapshot,
                                    const std::vector<DeviceSample>& sorted,
                                    bool exit) const {
        const std::string dot = unicode ? " \u00b7 " : " | ";
        std::vector<Line> lines;
        const auto accepted = snapshot.mining.statistics.accepted;
        const auto rejected = snapshot.mining.statistics.rejected;
        const auto stale = snapshot.mining.statistics.remote_stale;
        const auto graphs = snapshot.mining.statistics.useful_graphs_completed;
        const auto uptime_text = uptime(static_cast<double>(snapshot.mining.elapsed_ms) / 1000.0);
        const auto average = value(snapshot.useful.cumulative, 2, " g/s");
        Line meta{{" ", text}, {uptime_text, overlay}, {" uptime", overlay}, {dot, surface},
                  {std::to_string(graphs) + " graphs", text}};
        if (width >= 48 && average != "N/A") {
            meta.push_back({dot, surface});
            meta.push_back({average, blue});
            meta.push_back({" avg", overlay});
        }
        lines.push_back(std::move(meta));
        if (width < 48 && average != "N/A")
            lines.push_back({{" ", text}, {average, blue}, {" avg", overlay}});
        if (exit && !snapshot.exit_reason.empty()) {
            Line reason{{" ", text}, {"Reason", overlay}, {"  ", text}, {clean(snapshot.exit_reason, unicode), red}};
            lines.push_back(std::move(reason));
        }
        lines.push_back({});

        double total_joules = 0.0;
        bool any_energy = false, complete_energy = true, any_estimated = false, any_measured = false;
        std::size_t covered_devices = 0;
        for (const auto& device : sorted) {
            if (!device.board.joules) { complete_energy = false; continue; }
            any_energy = true;
            ++covered_devices;
            total_joules += *device.board.joules;
            const auto source = device.board.energy_source;
            const bool measured = source == "measured" || source == "hardware_counter" ||
                (source.empty() && !device.board.estimated_energy);
            const bool estimated = device.board.estimated_energy || source == "estimated" ||
                source == "integrated_power";
            if (source == "mixed") { any_measured = true; any_estimated = true; }
            if (measured) any_measured = true;
            if (estimated) any_estimated = true;
        }
        const auto total_watts = sum_optional(sorted, &BoardSample::watts);
        const auto efficiency = aggregate_efficiency(snapshot);
        const auto latency = snapshot.mining.statistics.share_latency_ms
            ? std::optional(static_cast<double>(*snapshot.mining.statistics.share_latency_ms)) : std::nullopt;

        for (std::size_t index = 0; index < sorted.size(); ++index) {
            const auto& sample = sorted[index];
            const auto name = clean(short_gpu_name(sample.identity.name), unicode);
            Line head{{" ", text}};
            if (sorted.size() > 1) head.push_back({"GPU " + std::to_string(index) + "  ", mauve});
            head.push_back({name, text});
            if (width >= 54) {
                head.push_back({dot, surface});
                head.push_back({sample.identity.engine.empty() ? "N/A" : clean(sample.identity.engine, unicode), overlay});
            }
            if (width >= 64 && !sample.identity.layout.empty()) {
                head.push_back({dot, surface});
                head.push_back({clean(sample.identity.layout, unicode), overlay});
            }
            const auto state = device_state(snapshot, sample);
            if (width >= 76 && state != "active") {
                head.push_back({dot, surface});
                head.push_back({state, state_color(state)});
            }
            lines.push_back(std::move(head));

            if (compact) {
                const auto watts = watts_text(sample.board.watts);
                const auto temperature = temperature_text(sample.board.temperature, unicode);
                const auto eff = value(sample.useful_graphs_per_joule, 3, " g/J");
                Line rates{{"  Rate ", overlay}, {value(sample.useful.rolling, 2, " g/s"), blue}};
                if (!watts.empty()) rates.push_back({dot, surface}), rates.push_back({watts, peach});
                if (const auto fan = compact_fan_text(sample.board); !fan.empty())
                    rates.push_back({dot, surface}), rates.push_back({fan, sapphire});
                lines.push_back(std::move(rates));
                Line second{{"  ", text}};
                if (!temperature.empty())
                    second.push_back({"Temp ", overlay}), second.push_back({temperature, temperature_color(sample.board.temperature)});
                if (eff != "N/A") {
                    if (temperature.empty()) second = Line{{"  ", text}};
                    else second.push_back({dot, surface});
                    second.push_back({width >= 48 ? "Efficiency " : "Eff ", overlay}), second.push_back({eff, teal});
                    if (sample.board.estimated_energy) second.push_back({" est", overlay});
                }
                if (second.size() > 1) lines.push_back(std::move(second));
                lines.push_back(labelled("Shares", share_spans(sample,
                    sorted.size() == 1 ? snapshot.mining.statistics : stratum::Statistics{})));
                continue;
            }
            const auto column = width >= 56 ? (width - 2) / 2 : 0u;
            std::vector<Line> rows;
            auto add_row = [&](const Line& left, const Line& right = {}) {
                if (column && !right.empty()) {
                    const auto combined = join(left, right, column);
                    if (line_width(combined) <= width) { rows.push_back(combined); return; }
                }
                rows.push_back(left);
                if (!right.empty()) rows.push_back(right);
            };
            Line rate = labelled("Rate", {{value(sample.useful.rolling, 2, " g/s"), blue}});
            Line average_value = labelled("Average", {{value(sample.useful.cumulative, 2, " g/s"), blue}});
            if (column) add_row(rate, average_value);
            else { add_row(rate); add_row(average_value); }

            Line shares = labelled("Shares", share_spans(sample,
                sorted.size() == 1 ? snapshot.mining.statistics : stratum::Statistics{}));
            Line power = labelled("Power", {{watts_text(sample.board.watts), peach}});
            if (!watts_text(sample.board.watts).empty()) add_row(shares, power);
            else add_row(shares);

            const auto guardian = guardian_text(snapshot, &sample);
            if (guardian != "disabled")
                add_row(labelled("Guardian", {{guardian, state_color(guardian)}}));

            if (const auto efficiency_value = value(sample.useful_graphs_per_joule, 3, " g/J");
                efficiency_value != "N/A") {
                Line efficiency_row = labelled("Efficiency", {{efficiency_value, teal}});
                if (sample.board.estimated_energy) efficiency_row.push_back({" est", overlay});
                Line temperature = labelled("Temp", {{temperature_text(sample.board.temperature, unicode),
                    temperature_color(sample.board.temperature)}});
                if (!temperature_text(sample.board.temperature, unicode).empty()) add_row(efficiency_row, temperature);
                else add_row(efficiency_row);
            } else if (!temperature_text(sample.board.temperature, unicode).empty()) {
                add_row(labelled("Temp", {{temperature_text(sample.board.temperature, unicode),
                    temperature_color(sample.board.temperature)}}));
            }
            if (const auto fan = compact_fan_value(sample.board); !fan.empty())
                add_row(labelled("Fan", {{fan, sapphire}}));

            if (sample.board.hotspot_c || sample.board.memory_c) {
                Line temperatures;
                if (sample.board.hotspot_c)
                    temperatures.push_back({"hot ", overlay}), temperatures.push_back({temperature_text(sample.board.hotspot_c, unicode), temperature_color(sample.board.hotspot_c)});
                if (sample.board.memory_c) {
                    if (!temperatures.empty()) temperatures.push_back({"  ", text});
                    temperatures.push_back({"mem ", overlay}), temperatures.push_back({temperature_text(sample.board.memory_c, unicode), temperature_color(sample.board.memory_c)});
                }
                add_row(labelled("Sensors", temperatures));
            }

            if (sample.board.core_mhz || sample.board.memory_mhz) {
                if (width < 44) {
                    if (sample.board.core_mhz)
                        add_row(labelled("Core", {{value(sample.board.core_mhz, 0, ""), text}, {" MHz", overlay}}));
                    if (sample.board.memory_mhz)
                        add_row(labelled("Memory", {{value(sample.board.memory_mhz, 0, ""), text}, {" MHz", overlay}}));
                } else {
                    Line clocks;
                    if (sample.board.core_mhz) clocks.push_back({value(sample.board.core_mhz, 0, ""), text}),
                        clocks.push_back({" MHz core", overlay});
                    if (sample.board.memory_mhz) {
                        if (!clocks.empty()) clocks.push_back({"  ", text});
                        clocks.push_back({value(sample.board.memory_mhz, 0, ""), text}),
                        clocks.push_back({" MHz mem", overlay});
                    }
                    add_row(labelled("Clocks", clocks));
                }
            }
            if (sample.board.used_gib && sample.board.total_gib) {
                Line vram = labelled("VRAM", {{value(sample.board.used_gib, 1, ""), text}, {" / ", overlay},
                                              {value(sample.board.total_gib, 1, " GiB"), text}});
                if (latency) add_row(vram, labelled("Latency", {{value(latency, 0, " ms"), overlay}}));
                else add_row(vram);
            } else if (latency) {
                add_row(labelled("Latency", {{value(latency, 0, " ms"), overlay}}));
            }
            for (auto& row : rows) lines.push_back(std::move(row));
        }

        if (sorted.size() > 1) {
            lines.push_back({});
            const auto rate_text = value(snapshot.useful.rolling, 2, " g/s");
            const auto watts_text_value = watts_text(total_watts);
            const auto efficiency_text = value(efficiency, 3, " g/J");
            const auto shares_text = std::to_string(accepted) + " / " + std::to_string(rejected) + " / " + std::to_string(stale);
            if (width < 48) {
                Line all{{" All GPUs", lavender}, {"  ", text}, {rate_text, blue}};
                if (!watts_text_value.empty()) all.push_back({dot, surface}), all.push_back({watts_text_value, peach});
                lines.push_back(std::move(all));
                Line continuation{{" ", text}};
                if (efficiency_text != "N/A") {
                    continuation.push_back({efficiency_text, teal});
                    continuation.push_back({dot, surface});
                }
                continuation.push_back({shares_text, text});
                lines.push_back(std::move(continuation));
            } else {
                Line all{{" All GPUs", lavender}, {"  ", text}, {rate_text, blue}};
                if (!watts_text_value.empty()) all.push_back({dot, surface}), all.push_back({watts_text_value, peach});
                Line shares_line;
                if (efficiency_text != "N/A")
                    shares_line.push_back({efficiency_text, teal}), shares_line.push_back({dot, surface});
                shares_line.push_back({shares_text, text});
                const auto combined = [&] {
                    Line copy = all;
                    if (!shares_line.empty()) {
                        copy.push_back({dot, surface});
                        copy.insert(copy.end(), shares_line.begin(), shares_line.end());
                    }
                    return copy;
                }();
                if (line_width(combined) <= width) {
                    lines.push_back(std::move(combined));
                } else {
                    lines.push_back(std::move(all));
                    Line continuation{{" ", text}};
                    continuation.insert(continuation.end(), shares_line.begin(), shares_line.end());
                    lines.push_back(std::move(continuation));
                }
            }
        }
        {
            Line energy{{" GPU Board Energy", overlay}, {"  ", text}};
            if (!any_energy) {
                energy.push_back({"unavailable", overlay});
                lines.push_back(std::move(energy));
            } else {
                energy.push_back({value(std::optional(total_joules / 3600.0), 2, " Wh"), peach});
                // Fully measured coverage needs no qualifier; anything else is stated.
                const auto provenance = !complete_energy ? std::string("partial") :
                    (any_measured && any_estimated) ? std::string("mixed") :
                    any_estimated ? std::string("estimated") : std::string();
                if (!provenance.empty())
                    energy.push_back({" " + provenance, yellow});
                lines.push_back(std::move(energy));
                if (!complete_energy)
                    lines.push_back({{"  Coverage  ", overlay},
                                     {std::to_string(covered_devices) + "/" +
                                      std::to_string(sorted.size()) + " GPUs", yellow}});
            }
        }
        return lines;
    }

    void stats(Wall::time_point time, const observatory::Snapshot& snapshot) {
        const bool exit = !snapshot.exit_reason.empty();
        const auto verbosity = this->verbosity.load();
        if (!exit && verbosity == Verbosity::quiet) return;
        auto sorted = snapshot.devices;
        std::stable_sort(sorted.begin(), sorted.end(), [](const DeviceSample& a, const DeviceSample& b) {
            return device_key(a) < device_key(b);
        });
        const double elapsed = static_cast<double>(snapshot.mining.elapsed_ms) / 1000.0;
        if (!exit && elapsed < next_summary) {
            for (const auto& row : routine_lines(snapshot, sorted))
                routine_line(time, row);
            return;
        }
        if (elapsed >= next_summary) {
            next_summary = elapsed + static_cast<double>(summary_interval_ms) / 1000.0;
        }
        const auto title = exit ? std::string("EXIT") : std::string("SESSION");
        auto lines = rule(title, exit ? red : mauve);
        const auto body = summary_lines(snapshot, sorted, exit);
        lines.insert(lines.end(), body.begin(), body.end());
        auto footer = rule("", surface);
        lines.insert(lines.end(), footer.begin(), footer.end());
        block(lines);
    }

    void render(Wall::time_point time, const std::string& json) {
        const std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> document(
            yyjson_read(json.data(), json.size(), 0), yyjson_doc_free);
        if (!document) return;
        auto* root = yyjson_doc_get_root(document.get());
        const auto event = field(root, "event");
        if (event == "stats") return;
        const std::string dot = unicode ? " \u00b7 " : " | ";
        const auto event_verbosity = this->event_verbosity.load();
        const bool accepted_notifications = this->accepted_notifications.load();
        const bool job_notifications = this->job_notifications.load();
        if (event == "job" && !supervisor_only) mark_ready(time, count(root, "height"));
        if (event == "job" && job_notifications) {
            auto difficulty = field(root, "difficulty");
            std::string difficulty_text;
            if (!difficulty.empty()) difficulty_text = clean(difficulty, unicode);
            else if (yyjson_obj_get(root, "difficulty"))
                difficulty_text = value(number(root, "difficulty"), 0, "");
            else difficulty_text = "N/A";
            Line body{{"Height ", overlay}, {std::to_string(count(root, "height")), text}, {dot, surface},
                      {"Diff ", overlay}, {difficulty_text, sapphire}};
            if (event_verbosity == Verbosity::verbose) {
                body.push_back({dot, surface});
                body.push_back({"job ", overlay});
                body.push_back({clean(field(root, "job_id").empty() ? std::to_string(count(root, "job_id")) :
                    field(root, "job_id"), unicode), overlay});
            }
            rich_line(time, "JOB", sapphire, body);
        } else if (event == "share_result") {
            const auto outcome = field(root, "outcome");
            if (outcome == "accepted" && !accepted_notifications) return;
            const auto label = outcome == "accepted" ? "ACCEPT" : outcome == "stale" ? "STALE" : "REJECT";
            const auto tone = outcome == "accepted" ? green : outcome == "stale" ? yellow : red;
            Line body{{"#", overlay}, {clean(field(root, "id"), unicode), overlay}};
            const auto latency = yyjson_obj_get(root, "submit_ms") ? value(number(root, "submit_ms"), 0, " ms") : "N/A";
            body.push_back({dot, surface});
            body.push_back({latency, tone});
            if (!field(root, "message").empty()) {
                body.push_back({dot, surface});
                body.push_back({clean(field(root, "message"), unicode), tone});
            }
            rich_line(time, label, tone, body);
        } else if (event == "reconnect" || event == "pool_switch") {
            Line body;
            if (event == "pool_switch") {
                body.push_back({"Pool #", overlay});
                body.push_back({std::to_string(count(root, "to") + 1), yellow});
            } else {
                body.push_back({"Retry ", overlay});
                body.push_back({std::to_string(count(root, "attempt")), yellow});
                body.push_back({" in ", overlay});
                body.push_back({std::to_string(count(root, "backoff_ms")), yellow});
                body.push_back({" ms", overlay});
            }
            if (!field(root, "cause").empty()) {
                body.push_back({dot, surface});
                body.push_back({clean(field(root, "cause"), unicode), overlay});
            }
            rich_line(time, "NET", yellow, body);
        } else if (event == "guardian") {
            const auto action = field(root, "action");
            const auto reason = field(root, "reason");
            const auto vram_device = field(root, "device_id");
            if (action == "vram_protection" &&
                vram_status_seen.insert(std::string(vram_device)).second) {
                if (field(root, "state") == "armed" && field(root, "mode") == "auto" &&
                    reason == "auto_armed")
                    return;
            }
            const auto tone = action == "stop" || action == "worker_exit" ? red : green;
            Line body{{clean(action, unicode), tone}};
            if (!reason.empty()) {
                body.push_back({dot, surface});
                body.push_back({clean(reason, unicode), overlay});
            }
            if (action == "performance_degraded") {
                body.push_back({dot, surface});
                body.push_back({value(number(root, "gps"), 2, " g/s"), yellow});
                body.push_back({" below ", overlay});
                body.push_back({value(number(root, "minimum_gps"), 0, " g/s"), overlay});
            }
            if (action == "vram_protection") {
                const auto state = field(root, "state");
                const auto mode = field(root, "mode");
                const auto reason = field(root, "reason");
                if (state == "armed") {
                    body = Line{{"VRAM protection", green}, {dot, surface},
                                {mode.empty() ? std::string("armed") : std::string(mode) + " armed", green}, {dot, surface},
                                {std::to_string(count(root, "limit_c")) + " C", text}};
                } else {
                    body = Line{{"VRAM protection", yellow}, {dot, surface},
                                {clean(state.empty() ? std::string("unavailable") : state, unicode), yellow}};
                    if (!reason.empty()) body.push_back({dot, surface}), body.push_back({clean(reason, unicode), overlay});
                }
                if (!vram_device.empty()) {
                    body.push_back({dot, surface});
                    body.push_back({clean(vram_device, unicode), overlay});
                }
            }
            if (action == "exit") {
                body.push_back({dot, surface});
                body.push_back({std::to_string(count(root, "accepted")) + " accepted", green});
                body.push_back({dot, surface});
                body.push_back({std::to_string(count(root, "rejected")) + " rejected", red});
                body.push_back({dot, surface});
                body.push_back({std::to_string(count(root, "restarts")) + " restarts", overlay});
            }
            rich_line(time, "GUARD", action == "stop" || action == "worker_exit" ? red : yellow, body);
        } else if (event == "solver_health") {
            const auto action = field(root, "action");
            const auto tone = action == "recovery_required" ? red : action == "mining" ? green : yellow;
            const auto label = action == "recovery_required" ? "Recovery required" : action == "degraded" ? "Degraded" :
                action == "recovering" ? "Recovering" : action == "mining" ? "Mining" : "Starting";
            Line body{{label, tone}, {dot, surface}, {clean(field(root, "reason"), unicode), overlay},
                {dot, surface}, {std::to_string(count(root, "solver_retries")) + " retries", yellow},
                {dot, surface}, {std::to_string(count(root, "solver_fallbacks")) + " fallbacks", overlay}};
            if (const auto mask = count(root, "fault_mask"); mask) {
                body.push_back({dot, surface});
                body.push_back({mask == 2 ? "SeedA bucket capacity" : "Fault mask " + std::to_string(mask), yellow});
            }
            rich_line(time, "SOLVER", tone, body);
        } else if (event == "watchdog") {
            const auto action = field(root, "action");
            Line body;
            if (action == "hang") {
                body.push_back({"stalled ", overlay});
                body.push_back({std::to_string(count(root, "stall_ms")), yellow});
                body.push_back({" ms", overlay});
            } else if (action == "solver_recovery") {
                body.push_back({"Solver recovery ", overlay});
                body.push_back({std::to_string(count(root, "attempt")), yellow});
                body.push_back({"/", overlay});
                body.push_back({std::to_string(count(root, "max_attempts")), yellow});
                body.push_back({" in ", overlay});
                body.push_back({std::to_string(count(root, "cooldown_ms")), yellow});
                body.push_back({" ms", overlay});
            } else if (action == "recovery_failed") {
                body.push_back({"Recovery failed; worker stopped", red});
            } else {
                body.push_back({"Restart ", overlay});
                body.push_back({std::to_string(count(root, "restart")), yellow});
                body.push_back({" in ", overlay});
                body.push_back({std::to_string(count(root, "backoff_ms")), yellow});
                body.push_back({" ms", overlay});
            }
            rich_line(time, "WATCH", action == "recovery_failed" ? red : yellow, body);
        } else if (event == "block" || event == "block_candidate" || event == "block_found") {
            Line body{{"Candidate", overlay}};
            if (const auto height = count(root, "height"); height)
                body.push_back({dot, surface}), body.push_back({std::to_string(height), text});
            if (!field(root, "hash").empty()) {
                body.push_back({dot, surface});
                body.push_back({clean(field(root, "hash"), unicode), overlay});
            }
            body.push_back({dot, surface});
            body.push_back({"unconfirmed candidate", yellow});
            rich_line(time, "BLOCK", mauve, body);
        } else if (event == "constellation") {
            const auto action = field(root, "action");
            const auto detail = field(root, "detail");
            const auto device = field(root, "device_id");
            const auto append_detail = [&](Line& body, std::string_view tone) {
                if (!detail.empty()) {
                    body.push_back({dot, surface});
                    body.push_back({clean(detail, unicode), tone});
                }
                if (!device.empty()) {
                    body.push_back({dot, surface});
                    body.push_back({clean(device, unicode), overlay});
                }
            };
            if (action == "guardian_pause" || action == "guardian_resume" ||
                action == "guardian_stop" || action == "guardian_run") {
                const std::string_view label = action == "guardian_pause" ? "pause" :
                    action == "guardian_resume" ? "resume" :
                    action == "guardian_stop" ? "stop" : "run";
                const std::string_view tone = label == "pause" || label == "stop" ? red : green;
                Line body{{std::string(label), tone}};
                append_detail(body, tone);
                rich_line(time, "GUARD", tone, body);
            } else if (action == "pool_switch") {
                Line body{{"Pool ", overlay}, {clean(detail, unicode), yellow}};
                if (!device.empty()) {
                    body.push_back({dot, surface});
                    body.push_back({clean(device, unicode), overlay});
                }
                rich_line(time, "NET", yellow, body);
            } else if (action == "candidate_rejected" && detail == "late_epoch") {
                // Expected at every job transition: work for a superseded job
                // finished after the switch and was discarded before proof
                // verification. Informational, not an error.
                Line body{{"Late candidate discarded", overlay}};
                append_detail(body, overlay);
                rich_line(time, "STALE", overlay, body);
            } else if (action == "candidate_rejected") {
                Line body{{"Candidate rejected", red}};
                append_detail(body, red);
                rich_line(time, "REJECT", red, body);
            } else if (action == "worker" &&
                       // Candidate rejections are reported once, by the paired
                       // candidate_rejected event above.
                       !(detail.starts_with("candidate_") &&
                         detail.find("_rejected:") != std::string_view::npos) &&
                       (detail.find("fault") != std::string_view::npos ||
                        detail.find("fail") != std::string_view::npos ||
                        detail.find("reject") != std::string_view::npos ||
                        detail.find("timeout") != std::string_view::npos ||
                        detail.find("quarantin") != std::string_view::npos ||
                        detail.find("orphan") != std::string_view::npos ||
                        detail.find("exited") != std::string_view::npos ||
                        detail.find("eof") != std::string_view::npos ||
                        detail.find("spawn_blocked") != std::string_view::npos)) {
                Line body{{clean(detail, unicode), yellow}};
                if (!device.empty()) {
                    body.push_back({dot, surface});
                    body.push_back({clean(device, unicode), overlay});
                }
                rich_line(time, "WATCH", yellow, body);
            } else if (event_verbosity == Verbosity::verbose && !action.empty()) {
                line(time, "DETAIL", clean(action) + " | " + clean(detail), overlay);
            }
        } else if (event_verbosity == Verbosity::verbose && !event.empty()) {
            line(time, "DETAIL", clean(event) + " | " + clean(json), overlay);
        }
    }

    void run() {
        // Show the structured startup screen immediately, before solver initialization or
        // Guardian waiting can delay anything else.
        if (!supervisor_only) banner();
        for (;;) {
            std::deque<Entry> batch;
            std::uint64_t skipped;
            std::optional<Device> announce;
            {
                std::unique_lock lock(mutex);
                changed.wait_for(lock, std::chrono::milliseconds(250),
                    [&] { return closing || !queue.empty() || (device && !device_announced); });
                if (!supervisor_only && device && !device_announced) {
                    announce = *device;
                    device_announced = true;
                }
                if (queue.empty()) {
                    if (closing && !announce) return;
                    lock.unlock();
                    if (announce) announce_device(*announce);
                    refresh_state();
                    continue;
                }
                batch.swap(queue);
                skipped = dropped;
                dropped = 0;
            }
            if (announce) announce_device(*announce);
            if (skipped) line(Wall::now(), "WARNING", "Skipped " + std::to_string(skipped) + " display events", yellow);
            for (const auto& entry : batch) {
                if (const auto* message = std::get_if<Message>(&entry.content)) {
                    const auto tone = message->label == "ERROR" ? red :
                        message->label == "CONSOLE" ? teal :
                        message->label == "INFO" ? overlay : yellow;
                    line(entry.time, message->label, message->text, tone);
                } else if (const auto* panel = std::get_if<Panel>(&entry.content))
                    line(entry.time, panel->title, panel->body, sky);
                else if (const auto* panel = std::get_if<PanelBlock>(&entry.content)) {
                    {
                        std::osyncstream out(std::cerr);
                        out << paint(timestamp(entry.time), overlay) << "  "
                            << paint(panel->title, mauve) << '\n';
                    }
                    block(panel->body);
                }
                else if (const auto* snapshot = std::get_if<observatory::Snapshot>(&entry.content))
                    stats(entry.time, *snapshot);
                else
                    render(entry.time, std::get<std::string>(entry.content));
            }
        }
    }
};

Display::Display(const Options& options, Startup startup, bool supervisor_only)
    : impl_(std::make_unique<Impl>(options, std::move(startup), supervisor_only)) {}
Display::~Display() = default;
void Display::device(Device device) {
    {
        std::lock_guard lock(impl_->mutex);
        impl_->device = std::move(device);
    }
    impl_->changed.notify_one();
}
void Display::event(std::string_view json) {
    if (json.size() <= 4096) impl_->post({Wall::now(), std::string(json)});
}
void Display::startup_failure(std::string_view cause, std::string_view recommendation) {
    impl_->failure(cause, recommendation);
}
void Display::stats(const observatory::Snapshot& snapshot) { impl_->post({Wall::now(), snapshot}); }
void Display::message(std::string_view label, std::string_view text) {
    impl_->post({Wall::now(), Impl::Message{std::string(label), std::string(text)}});
}
void Display::panel(std::string_view title, std::string_view body) {
    if (title.size() <= 64 && body.size() <= 32768)
        impl_->post({Wall::now(), Impl::Panel{std::string(title), std::string(body)}});
}
void Display::panel(std::string_view title, const style::Block& body) {
    if (title.size() <= 64 && body.size() <= 256)
        impl_->post({Wall::now(), Impl::PanelBlock{std::string(title), body}});
}
void Display::set_event_verbosity(Verbosity value) { impl_->event_verbosity.store(value); }
void Display::set_compact(bool value) { impl_->compact.store(value); }
void Display::set_accepted_notifications(bool value) { impl_->accepted_notifications.store(value); }
void Display::set_job_notifications(bool value) { impl_->job_notifications.store(value); }
void Display::set_state_path(std::filesystem::path path) {
    {
        std::lock_guard lock(impl_->state_mutex);
        impl_->state_path = std::move(path);
    }
    impl_->refresh_state();
}
} // namespace tst::console
