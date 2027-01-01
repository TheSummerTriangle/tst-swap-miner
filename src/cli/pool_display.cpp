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
#include <cctype>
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

std::string summary_engine(std::string_view engine) {
    if (engine.empty()) return "N/A";
    if (engine == "sch1" || engine == "sch1-64k") return "SCH1-64K";
    return std::string(engine);
}

std::string summary_guardian_state(std::string_view state) {
    if (state.empty() || state == "disabled" || state == "off") return "Off";
    if (state == "armed" || state == "active") return "Armed";
    if (state == "paused") return "Paused";
    if (state == "recovering") return "Recovering";
    if (state == "stopped") return "Stopped";
    if (state == "quarantined") return "Quarantined";
    if (state == "unavailable") return "Unavailable";
    if (state == "checking") return "Checking";
    return std::string(state);
}

bool summary_guardian_shows_reason(std::string_view state) {
    return !state.empty() && state != "armed" && state != "active" &&
           state != "disabled" && state != "off";
}

std::string summary_guardian_text(std::string_view state, std::string_view reason,
                                  bool unicode) {
    std::string label = summary_guardian_state(state);
    if (summary_guardian_shows_reason(state) && !reason.empty())
        label += " (" + clean(reason, unicode) + ")";
    return label;
}

std::string_view summary_guardian_color(std::string_view state) {
    if (state.empty() || state == "disabled" || state == "off") return overlay;
    if (state == "armed" || state == "active" || state == "mining") return green;
    if (state == "paused" || state == "recovering" || state == "checking") return yellow;
    if (state == "stopped" || state == "quarantined" || state == "unavailable" ||
        state == "fault" || state == "error") return red;
    return overlay;
}

std::string summary_device_state(std::string_view state) {
    const bool stale = state.ends_with("(stale)");
    if (stale) state.remove_suffix(7);
    const std::string suffix = stale ? " (stale)" : "";
    if (state.empty() || state == "active" || state == "mining") return "Mining" + suffix;
    if (state == "paused") return "Paused" + suffix;
    if (state == "recovering") return "Recovering" + suffix;
    if (state == "unavailable") return "Unavailable" + suffix;
    if (state == "runtime_unavailable" || state == "runtime_unsupported" ||
        state == "unsupported_device" || state == "temporarily_unavailable" ||
        state == "device_lost")
        return "Telemetry unavailable" + suffix;
    if (state == "quarantined") return "Quarantined" + suffix;
    if (state == "stopped") return "Stopped" + suffix;
    return std::string(state) + suffix;
}

std::string_view summary_device_color(std::string_view state) {
    if (state.empty() || state == "active" || state == "mining") return green;
    if (state.starts_with("paused") || state.starts_with("recovering")) return yellow;
    if (state.starts_with("runtime_") || state.starts_with("unsupported") ||
        state.starts_with("temporarily_") || state.starts_with("device_lost"))
        return yellow;
    if (state.starts_with("quarantined") || state.starts_with("unavailable") ||
        state.starts_with("stopped") || state.starts_with("error")) return red;
    return overlay;
}

struct SummaryValue {
    std::string text;
    std::string_view rgb;
};

SummaryValue summary_pool_state(stratum::PoolState state) {
    using enum stratum::PoolState;
    switch (state) {
    case active: return {"Connected", green};
    case connecting: return {"Connecting", yellow};
    case authenticating: return {"Authenticating", yellow};
    case waiting_for_job: return {"Waiting for job", yellow};
    case reconnecting: return {"Reconnecting", yellow};
    case offline: return {"Offline", red};
    case stopped: return {"Stopped", overlay};
    }
    return {"Unknown", overlay};
}

bool failure_exit_reason(std::string_view reason) {
    std::string lowered(reason);
    for (auto& c : lowered)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (const std::string_view needle : {"fail", "error", "fault", "exhaust", "abort",
                                          "corrupt", "denied", "crash", "lost", "reconnect",
                                          "timeout"})
        if (lowered.find(needle) != std::string::npos) return true;
    return false;
}

Line summary_header_line(unsigned width, bool unicode, std::string_view state,
                         std::string_view state_rgb, std::string_view reason = {}) {
    const std::string dot = unicode ? " \u00b7 " : " | ";
    const std::string product = std::string(tst::product);
    const std::string state_text = clean(state, unicode);
    const std::string reason_text = reason.empty() ? std::string{} : clean(reason, unicode);
    const unsigned label_width = static_cast<unsigned>(
        visible_width(product) + visible_width(dot) + visible_width(state_text) +
        (reason_text.empty() ? 0u : visible_width(dot) + visible_width(reason_text)));
    if (width <= label_width + 4)
        return {{clip(clean(product + dot + state_text +
                            (reason_text.empty() ? std::string{} : dot + reason_text), unicode),
                      width, unicode), state_rgb}};
    const std::string dash = unicode ? "\u2500" : "-";
    const unsigned left = 2;
    const unsigned right = width - left - label_width - 2;
    std::string left_text, right_text;
    for (unsigned i = 0; i < left; ++i) left_text += dash;
    for (unsigned i = 0; i < right; ++i) right_text += dash;
    Line line{{left_text, surface}, {" ", surface}, {product, mauve},
              {dot, surface}, {state_text, state_rgb}};
    if (!reason_text.empty()) {
        line.push_back({dot, surface});
        line.push_back({reason_text, failure_exit_reason(reason_text) ? red : overlay});
    }
    line.push_back({" ", surface});
    line.push_back({right_text, surface});
    return line;
}

class SummaryPanel {
public:
    SummaryPanel(unsigned width, bool unicode, unsigned label_width = 13)
        : width_(std::clamp(width, 20u, 200u)), unicode_(unicode),
          label_width_(label_width) {}

    void header(std::string_view title, std::string_view rgb = overlay) {
        flush_pending();
        block_.push_back(rule_line(clean(title, unicode_), rgb, width_, unicode_));
    }

    void subheader(std::string_view title) {
        flush_pending();
        block_.push_back(Line{});
        block_.push_back(rule_line(clean(title, unicode_), overlay, width_, unicode_));
    }

    void field(std::string_view label, std::string_view value,
               std::string_view rgb = text) {
        queue_field(label, Line{{clean(value, unicode_), rgb}});
    }

    void field_line(std::string_view label, Line value) {
        for (auto& span : value) span.text = clean(span.text, unicode_);
        queue_field(label, std::move(value));
    }

    void blank() {
        flush_pending();
        block_.push_back(Line{});
    }

    std::size_t height() {
        flush_pending();
        return block_.size();
    }

    void pad_to(std::size_t height) {
        flush_pending();
        while (block_.size() < height) block_.push_back(Line{});
    }

    Block take() {
        flush_pending();
        return std::move(block_);
    }

private:
    struct PendingField { std::string label; Line value; };

    void queue_field(std::string_view raw_label, Line value) {
        pending_.push_back({clean(raw_label, unicode_, 80), std::move(value)});
    }

    void flush_pending() {
        if (pending_.empty()) return;
        unsigned label_column = label_width_;
        for (const auto& item : pending_) {
            const auto used = static_cast<unsigned>(visible_width(item.label));
            if (used > label_column) label_column = used;
        }
        const unsigned prefix = label_column + 4;
        const unsigned available = width_ > prefix + 4 ? width_ - prefix : 4;
        for (const auto& item : pending_) {
            std::string label = item.label;
            const auto used = static_cast<unsigned>(visible_width(label));
            if (used < label_column) label.append(label_column - used, ' ');
            const auto rows = wrap_line(item.value, available, unicode_);
            for (std::size_t i = 0; i < rows.size(); ++i) {
                Line row = i == 0
                    ? Line{{"  ", text}, {label, overlay}, {"  ", text}}
                    : Line{{"  ", text}, {std::string(label_column, ' '), text},
                           {"  ", text}};
                row.insert(row.end(), rows[i].begin(), rows[i].end());
                block_.push_back(std::move(row));
            }
        }
        pending_.clear();
    }

    unsigned width_;
    bool unicode_;
    unsigned label_width_;
    Block block_;
    std::vector<PendingField> pending_;
};

using Line = style::Line;
struct PanelLine { std::string label; std::string_view rgb; Line body; bool continuation = false; };

Line pad(Line line, unsigned width) { return style::pad_line(std::move(line), width); }
Line join(const Line& left, const Line& right, unsigned column) {
    return style::join_lines(left, right, column);
}
Block render_dashboard_block(const observatory::Snapshot& snapshot,
                             const std::vector<DeviceSample>& sorted,
                             const Startup& startup, bool exit,
                             unsigned width, bool unicode, bool compact_mode) {
        const bool uni = unicode;
        const bool detailed = !compact_mode;
        const std::string dot = uni ? " \u00b7 " : " | ";
        const std::string range_sep = uni ? "\u2013" : "-";
        const auto& stats = snapshot.mining.statistics;
        const bool multi = sorted.size() > 1;
        const DeviceSample* primary = sorted.empty() ? nullptr : &sorted.front();
        const auto elapsed_text = snapshot.uptime_known
            ? uptime(static_cast<double>(snapshot.mining.elapsed_ms) / 1000.0)
            : std::string("N/A");

        struct GuardianInfo { std::string state, reason; };
        const auto guardian_for = [&](const DeviceSample* sample) -> GuardianInfo {
            GuardianInfo out;
            if (sample && !sample->guardian_state.empty()) {
                out.state = sample->guardian_state;
                out.reason = sample->guardian_reason;
            } else {
                out.state = snapshot.guardian_state;
                out.reason = snapshot.guardian_reason;
            }
            return out;
        };
        const auto device_state_of = [&](const DeviceSample* sample) -> std::string {
            return sample ? device_state(snapshot, *sample) : std::string("unavailable");
        };
        const auto device_name_of = [&](const DeviceSample* sample) -> std::string {
            if (!sample) return "N/A";
            const auto name = clean(short_gpu_name(sample->identity.name), uni);
            return name == "N/A" ? std::string("N/A") : name;
        };

        struct EnergyStats {
            std::optional<double> joules;
            bool any = false, complete = true, measured = false, estimated = false, mixed = false;
            std::size_t covered = 0;
        };
        EnergyStats energy;
        double joule_sum = 0.0;
        for (const auto& sample : sorted) {
            if (!sample.board.joules) {
                energy.complete = false;
                continue;
            }
            energy.any = true;
            ++energy.covered;
            joule_sum += *sample.board.joules;
            const auto source = sample.board.energy_source;
            const bool measured = source == "measured" || source == "hardware_counter" ||
                (source.empty() && !sample.board.estimated_energy);
            const bool estimated = sample.board.estimated_energy || source == "estimated" ||
                source == "integrated_power";
            if (source == "mixed") { energy.measured = true; energy.estimated = true; energy.mixed = true; }
            if (measured) energy.measured = true;
            if (estimated) energy.estimated = true;
        }
        if (energy.any) energy.joules = joule_sum;

        const auto energy_line = [&]() -> Line {
            if (!energy.joules) return Line{{"N/A", overlay}};
            Line line{{value(std::optional<double>(*energy.joules / 3600.0), 2, " Wh"), peach}};
            if (!energy.complete) {
                line.push_back({" partial (" + std::to_string(energy.covered) + "/" +
                    std::to_string(sorted.size()) + " GPUs)", yellow});
            } else if (energy.mixed) {
                line.push_back({" mixed", yellow});
            } else if (energy.estimated) {
                line.push_back({" estimated", yellow});
            }
            return line;
        };
        const auto device_energy_line = [&](const DeviceSample& sample) -> Line {
            if (!sample.board.joules) return Line{{"N/A", overlay}};
            Line line{{value(std::optional<double>(*sample.board.joules / 3600.0), 2, " Wh"), peach}};
            const auto source = sample.board.energy_source;
            if (source == "mixed") line.push_back({" mixed", yellow});
            else if (sample.board.estimated_energy || source == "estimated" ||
                     source == "integrated_power") line.push_back({" estimated", yellow});
            return line;
        };

        const auto color_rank = [](std::string_view rgb) {
            if (rgb == red) return 4;
            if (rgb == yellow) return 3;
            if (rgb == green) return 2;
            if (rgb == text) return 1;
            return 0;
        };
        const auto worse = [&](std::string_view a, std::string_view b) {
            return color_rank(b) > color_rank(a) ? b : a;
        };

        auto engine_text = std::string("N/A");
        std::string_view engine_rgb = overlay;
        auto layout_text = std::string("N/A");
        std::string_view layout_rgb = overlay;
        if (!sorted.empty()) {
            bool same_engine = true, same_layout = true;
            for (std::size_t i = 1; i < sorted.size(); ++i) {
                same_engine = same_engine && sorted[i].identity.engine == sorted[0].identity.engine;
                same_layout = same_layout && sorted[i].identity.layout == sorted[0].identity.layout;
            }
            if (multi && !same_engine) {
                engine_text = "Mixed";
                engine_rgb = yellow;
            } else {
                engine_text = summary_engine(sorted.front().identity.engine);
                engine_rgb = engine_text == "N/A" ? overlay : text;
            }
            const auto layout = sorted.front().identity.layout.empty()
                ? startup.memory_layout : sorted.front().identity.layout;
            if (multi && !same_layout) {
                layout_text = "Mixed";
                layout_rgb = yellow;
            } else {
                layout_text = layout.empty() ? "N/A" : clean(layout, uni);
                layout_rgb = layout.empty() ? overlay : text;
            }
        }

        auto guardian_text_value = std::string("Off");
        std::string_view guardian_rgb = overlay;
        if (multi) {
            std::vector<GuardianInfo> infos;
            infos.reserve(sorted.size());
            bool all_same = true;
            for (const auto& sample : sorted) infos.push_back(guardian_for(&sample));
            for (std::size_t i = 1; i < infos.size(); ++i)
                all_same = all_same && infos[i].state == infos[0].state &&
                           infos[i].reason == infos[0].reason;
            if (all_same && !infos.empty()) {
                guardian_text_value = summary_guardian_text(infos[0].state, infos[0].reason, uni);
                guardian_rgb = summary_guardian_color(infos[0].state);
            } else if (!infos.empty()) {
                std::size_t worst_index = 0;
                int worst_rank = -1;
                const auto rank = [](std::string_view state) {
                    if (state == "stopped" || state == "quarantined" ||
                        state == "unavailable" || state == "fault" || state == "error") return 3;
                    if (state == "paused" || state == "recovering" || state == "checking") return 2;
                    if (state == "armed" || state == "active" || state == "mining") return 1;
                    if (state.empty() || state == "disabled" || state == "off") return 0;
                    return 1;
                };
                for (std::size_t i = 0; i < infos.size(); ++i) {
                    const int r = rank(infos[i].state);
                    if (r > worst_rank) { worst_rank = r; worst_index = i; }
                }
                if (worst_rank >= 2) {
                    std::size_t count = 0;
                    for (const auto& info : infos)
                        if (rank(info.state) == worst_rank) ++count;
                    guardian_text_value = summary_guardian_text(
                        infos[worst_index].state, infos[worst_index].reason, uni) +
                        dot + std::to_string(count) + "/" + std::to_string(infos.size());
                    guardian_rgb = summary_guardian_color(infos[worst_index].state);
                } else {
                    std::size_t armed = 0;
                    for (const auto& info : infos)
                        if (info.state == "armed" || info.state == "active" || info.state == "mining")
                            ++armed;
                    guardian_text_value = "Mixed" + dot + std::to_string(armed) + "/" +
                        std::to_string(infos.size()) + " armed";
                    guardian_rgb = yellow;
                }
            }
        } else {
            const auto info = guardian_for(primary);
            guardian_text_value = summary_guardian_text(info.state, info.reason, uni);
            guardian_rgb = summary_guardian_color(info.state);
        }

        const auto core_rgb_for = [&](std::optional<double> reading) {
            return style::temperature_color(reading, startup.guardian_limits[0],
                                            startup.guardian_hysteresis_c);
        };
        const auto vram_reading_for = [&](const DeviceSample* sample) -> std::optional<double> {
            if (!sample) return {};
            if (sample->board.memory_junction_c) return sample->board.memory_junction_c;
            return sample->board.memory_c;
        };
        const auto vram_limit_for = [&](const DeviceSample* sample) -> unsigned {
            if (sample && sample->board.memory_junction_c)
                return startup.guardian_memory_junction_limit_c;
            return startup.guardian_limits[2];
        };
        const auto range_temperature = [&](const std::vector<std::optional<double>>& readings,
                                           const std::vector<unsigned>& limits) {
            struct Out { std::string text; std::string_view rgb; };
            std::vector<double> values;
            std::string_view worst_rgb = text;
            for (std::size_t i = 0; i < readings.size(); ++i) {
                if (!readings[i]) continue;
                values.push_back(*readings[i]);
                const unsigned limit = i < limits.size() ? limits[i] : 0u;
                worst_rgb = worse(worst_rgb,
                    style::temperature_color(readings[i], limit, startup.guardian_hysteresis_c));
            }
            if (values.empty()) return Out{"N/A", yellow};
            const auto [min_it, max_it] = std::minmax_element(values.begin(), values.end());
            if (*min_it == *max_it) return Out{temperature_text(*min_it, uni), worst_rgb};
            return Out{value(*min_it, 0, "") +
                       range_sep + temperature_text(*max_it, uni), worst_rgb};
        };
        const auto add_temperature = [&](SummaryPanel& panel, std::string_view label,
                                         std::optional<double> reading, unsigned limit) {
            if (!reading) {
                panel.field(label, "N/A", yellow);
            } else {
                panel.field_line(label, Line{{temperature_text(reading, uni),
                    style::temperature_color(reading, limit, startup.guardian_hysteresis_c)}});
            }
        };

        const auto fan_values = [&]() {
            std::vector<double> values;
            for (const auto& sample : sorted)
                if (const auto fan = compact_fan_percent(sample.board)) values.push_back(*fan);
            return values;
        }();
        const auto fan_range = [&]() -> SummaryValue {
            if (fan_values.empty()) return {"N/A", yellow};
            const auto [min_it, max_it] = std::minmax_element(fan_values.begin(), fan_values.end());
            if (*min_it == *max_it) return {value(*min_it, 0, "%"), teal};
            return {value(*min_it, 0, "") + range_sep + value(*max_it, 0, "%"), teal};
        }();

        std::optional<double> current_rate = snapshot.useful.rolling;
        std::optional<double> average_rate = snapshot.useful.cumulative;
        if (!multi && primary) {
            if (primary->useful.rolling) current_rate = primary->useful.rolling;
            if (primary->useful.cumulative) average_rate = primary->useful.cumulative;
        }
        const auto rate_text = [](std::optional<double> rate) {
            return style::value(rate, 2, " g/s");
        };
        std::optional<double> power = multi
            ? sum_optional(sorted, &BoardSample::watts)
            : (primary ? primary->board.watts : std::nullopt);
        const auto efficiency = aggregate_efficiency(snapshot);
        const auto graphs_text = format_count(stats.useful_graphs_completed);

        const auto append_session = [&](SummaryPanel& panel) {
            panel.header("Session", overlay);
            panel.field("Uptime", elapsed_text, overlay);
            if (multi) {
                panel.field("Devices", std::to_string(sorted.size()) +
                    (sorted.size() == 1 ? " GPU" : " GPUs"), text);
            } else if (primary) {
                Line device{{device_name_of(primary), text}};
                const auto state = device_state_of(primary);
                if (state != "active" && !state.empty()) {
                    device.push_back({dot, surface});
                    device.push_back({summary_device_state(state), summary_device_color(state)});
                }
                panel.field_line("Device", device);
            } else {
                panel.field("Device", "N/A", overlay);
            }
            panel.field("Engine", engine_text, engine_rgb);
            panel.field("Layout", layout_text, layout_rgb);
            panel.field("Guardian", guardian_text_value, guardian_rgb);
            if (multi) {
                std::vector<std::optional<double>> cores, vrams;
                std::vector<unsigned> vram_limits;
                for (const auto& sample : sorted) {
                    cores.push_back(sample.board.temperature);
                    vrams.push_back(vram_reading_for(&sample));
                    vram_limits.push_back(vram_limit_for(&sample));
                }
                const auto core = range_temperature(
                    cores, std::vector<unsigned>(cores.size(), startup.guardian_limits[0]));
                panel.field("Core", core.text, core.rgb);
                const auto vram = range_temperature(vrams, vram_limits);
                panel.field("VRAM", vram.text, vram.rgb);
            } else if (primary) {
                add_temperature(panel, "Core", primary->board.temperature,
                                startup.guardian_limits[0]);
                add_temperature(panel, "VRAM", vram_reading_for(primary),
                                vram_limit_for(primary));
            } else {
                panel.field("Core", "N/A", yellow);
                panel.field("VRAM", "N/A", yellow);
            }
        };

        const auto append_performance = [&](SummaryPanel& panel) {
            panel.header("Performance", overlay);
            panel.field("Current rate", rate_text(current_rate),
                        current_rate ? blue : overlay);
            panel.field("Average rate", rate_text(average_rate),
                        average_rate ? blue : overlay);
            panel.field("Graphs", graphs_text, text);
            panel.field("Efficiency",
                        efficiency ? style::value(efficiency, 3, " g/J") : "N/A",
                        efficiency ? teal : overlay);
            const auto power_text = watts_text(power);
            panel.field("Power", power_text.empty() ? "N/A" : power_text,
                        power_text.empty() ? overlay : peach);
            panel.field_line("Energy", energy_line());
            const auto fan = multi ? fan_range : SummaryValue{
                (primary && compact_fan_percent(primary->board))
                    ? value(compact_fan_percent(primary->board), 0, "%") : std::string("N/A"),
                (primary && compact_fan_percent(primary->board)) ? teal : yellow};
            panel.field("Fan", fan.text, fan.rgb);
        };

        const auto append_shares = [&](SummaryPanel& panel) {
            panel.subheader("Shares");
            panel.field("Accepted", format_count(stats.accepted),
                        stats.accepted ? green : overlay);
            panel.field("Rejected", format_count(stats.rejected),
                        stats.rejected ? red : overlay);
            panel.field("Stale", format_count(stats.remote_stale),
                        stats.remote_stale ? yellow : overlay);
        };

        const auto append_connection = [&](SummaryPanel& panel) {
            panel.subheader("Connection");
            const auto pool = summary_pool_state(snapshot.mining.pool_state);
            panel.field("Pool", pool.text, pool.rgb);
            panel.field("Endpoint", startup.pool.empty() ? "N/A" : startup.pool,
                        startup.pool.empty() ? overlay : text);
            panel.field("Worker", startup.worker.empty() ? "N/A" : startup.worker,
                        startup.worker.empty() ? overlay : text);
        };

        Block out;
        const std::string state = exit ? "EXIT" : "Mining";
        const std::string reason = exit ? snapshot.exit_reason : std::string{};
        const std::string_view state_rgb = exit
            ? (failure_exit_reason(reason) ? red : overlay) : green;
        out.push_back(summary_header_line(width, uni, state, state_rgb, reason));

        constexpr unsigned gap = 2;
        if (width >= 80) {
            SummaryPanel left(style::column_left_width(width, gap), uni);
            SummaryPanel right(style::column_right_width(width, gap), uni);
            append_session(left);
            append_performance(right);
            const auto upper_height = std::max(left.height(), right.height());
            left.pad_to(upper_height);
            right.pad_to(upper_height);
            append_shares(left);
            append_connection(right);
            auto joined = style::join_columns(left.take(), right.take(), width, gap);
            out.insert(out.end(), joined.begin(), joined.end());
        } else {
            SummaryPanel single(width, uni);
            append_session(single);
            append_performance(single);
            append_shares(single);
            append_connection(single);
            auto body = single.take();
            out.insert(out.end(), body.begin(), body.end());
        }

        for (std::size_t index = 0; index < sorted.size() && multi; ++index) {
            const auto& sample = sorted[index];
            out.push_back(Line{});
            out.push_back(rule_line("GPU " + std::to_string(index) + dot +
                device_name_of(&sample), mauve, width, uni));
            const auto guardian = guardian_for(&sample);
            const auto device_state_value = device_state_of(&sample);
            const auto device_fan = compact_fan_percent(sample.board);
            const auto append_device_session = [&](SummaryPanel& panel) {
                panel.header("Session", overlay);
                panel.field("State", summary_device_state(device_state_value),
                            summary_device_color(device_state_value));
                panel.field("Guardian",
                    summary_guardian_text(guardian.state, guardian.reason, uni),
                    summary_guardian_color(guardian.state));
                add_temperature(panel, "Core", sample.board.temperature,
                                startup.guardian_limits[0]);
                add_temperature(panel, "VRAM", vram_reading_for(&sample),
                                vram_limit_for(&sample));
                panel.field("Fan",
                    device_fan ? value(device_fan, 0, "%") : std::string("N/A"),
                    device_fan ? teal : yellow);
                panel.field("Accepted",
                    sample.accepted ? format_count(*sample.accepted) : std::string("N/A"),
                    sample.accepted ? ( *sample.accepted ? green : overlay) : overlay);
                panel.field("Rejected",
                    sample.rejected ? format_count(*sample.rejected) : std::string("N/A"),
                    sample.rejected && *sample.rejected ? red : overlay);
                panel.field("Stale",
                    sample.stale ? format_count(*sample.stale) : std::string("N/A"),
                    sample.stale && *sample.stale ? yellow : overlay);
            };
            const auto append_device_performance = [&](SummaryPanel& panel) {
                panel.header("Performance", overlay);
                const auto rate = sample.useful.rolling;
                const auto average = sample.useful.cumulative;
                panel.field("Current rate", rate_text(rate), rate ? blue : overlay);
                panel.field("Average rate", rate_text(average), average ? blue : overlay);
                panel.field("Graphs",
                    sample.useful_completed ? format_count(*sample.useful_completed)
                                            : std::string("N/A"),
                    sample.useful_completed ? text : overlay);
                panel.field("Efficiency",
                    sample.useful_graphs_per_joule
                        ? style::value(sample.useful_graphs_per_joule, 3, " g/J") : "N/A",
                    sample.useful_graphs_per_joule ? teal : overlay);
                const auto watts = watts_text(sample.board.watts);
                panel.field("Power", watts.empty() ? "N/A" : watts,
                            watts.empty() ? overlay : peach);
                panel.field_line("Energy", device_energy_line(sample));
                if (detailed && sample.board.utilization) {
                    panel.field("Utilization",
                                style::value(sample.board.utilization, 0, "%"), text);
                }
            };
            if (width >= 80) {
                SummaryPanel left(style::column_left_width(width, gap), uni);
                SummaryPanel right(style::column_right_width(width, gap), uni);
                append_device_session(left);
                append_device_performance(right);
                auto joined = style::join_columns(left.take(), right.take(), width, gap);
                out.insert(out.end(), joined.begin(), joined.end());
            } else {
                SummaryPanel single(width, uni);
                append_device_session(single);
                append_device_performance(single);
                auto body = single.take();
                out.insert(out.end(), body.begin(), body.end());
            }
        }

        if (detailed) {
            const auto append_throughput = [&](SummaryPanel& panel) {
                panel.subheader("Throughput diagnostics");
                const auto solver_rate = snapshot.solver.rolling;
                panel.field("Solver rate", rate_text(solver_rate),
                            solver_rate ? blue : overlay);
                panel.field("Solver graphs", format_count(stats.solver_graphs_completed), text);
                panel.field("Window",
                            snapshot.rolling_seconds
                                ? style::value(snapshot.rolling_seconds, 1, " s") : "N/A",
                            overlay);
                panel.field("Started", format_count(stats.graphs_started), text);
                panel.field("Completed", format_count(stats.graphs_completed), text);
            };
            const auto append_job_diagnostics = [&](SummaryPanel& panel) {
                panel.subheader("Job diagnostics");
                panel.field("Stale done", format_count(stats.switched_graphs_completed),
                            stats.switched_graphs_completed ? yellow : overlay);
                panel.field("Discarded", format_count(stats.switched_graphs_dropped),
                            stats.switched_graphs_dropped ? red : overlay);
                panel.field("Job switches", format_count(stats.replacements),
                            stats.replacements ? yellow : overlay);
                const bool timings = snapshot.mining.job_switch_timings;
                panel.field("Trim time",
                            timings ? style::value(stats.superseded_trim_seconds, 2, " s") : "N/A",
                            overlay);
                panel.field("Search time",
                            timings ? style::value(stats.superseded_search_seconds, 2, " s") : "N/A",
                            overlay);
                panel.field("Recovery",
                            timings ? style::value(stats.superseded_recovery_seconds, 2, " s") : "N/A",
                            overlay);
            };
            constexpr unsigned dgap = 2;
            if (width >= 80) {
                SummaryPanel left(style::column_left_width(width, dgap), uni);
                SummaryPanel right(style::column_right_width(width, dgap), uni);
                append_throughput(left);
                append_job_diagnostics(right);
                auto joined = style::join_columns(left.take(), right.take(), width, dgap);
                out.insert(out.end(), joined.begin(), joined.end());
            } else {
                SummaryPanel single(width, uni);
                append_throughput(single);
                append_job_diagnostics(single);
                auto body = single.take();
                out.insert(out.end(), body.begin(), body.end());
            }
        }

        out.push_back(rule_line("", surface, width, uni));
        return out;
    }




Block render_dashboard_block_sorted(const observatory::Snapshot& snapshot,
                                    const Startup& startup, bool exit,
                                    unsigned width, bool unicode, bool compact_mode) {
    auto sorted = snapshot.devices;
    std::stable_sort(sorted.begin(), sorted.end(), [](const DeviceSample& a, const DeviceSample& b) {
        return device_key(a) < device_key(b);
    });
    return render_dashboard_block(snapshot, sorted, startup, exit, width, unicode, compact_mode);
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
    struct Dashboard { style::Block body; };
    struct Entry {
        Wall::time_point time;
        std::variant<std::string, Message, Panel, PanelBlock, Dashboard, observatory::Snapshot> content;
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
    std::optional<observatory::Snapshot> latest_snapshot;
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
          renderer([this] { run(); }) {
        if (human_output(opt)) set_terminal_title(tst::product);
    }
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
                temp_part.push_back({temperature,
                    style::temperature_color(sample.board.temperature,
                        startup.guardian_limits[0], startup.guardian_hysteresis_c)});
            } else {
                temp_part.push_back({"Core N/A", overlay});
            }
            temp_part.push_back({"  ", text});
            if (const auto junction = sample.board.memory_junction_c;
                junction && std::isfinite(*junction)) {
                temp_part.push_back({"VRAM ", overlay});
                temp_part.push_back({temperature_text(junction, unicode),
                    style::temperature_color(junction,
                        startup.guardian_memory_junction_limit_c,
                        startup.guardian_hysteresis_c)});
            } else {
                temp_part.push_back({"VRAM N/A", overlay});
            }
            Line fan_part;
            if (const auto fan = compact_fan_value(sample.board); !fan.empty())
                fan_part.push_back({"Fan " + fan, teal});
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
        return render_dashboard_block(snapshot, sorted, startup, exit, width, unicode,
                                      compact.load());
    }

    void dashboard() {
        std::optional<observatory::Snapshot> snapshot;
        {
            std::lock_guard lock(mutex);
            snapshot = latest_snapshot;
        }
        if (snapshot) {
            dashboard_snapshot(*snapshot);
            return;
        }
        line(Wall::now(), "INFO", "Waiting for telemetry.", overlay);
    }

    void dashboard(std::string_view telemetry_json) {
        if (auto snapshot = snapshot_from_telemetry_json(telemetry_json)) {
            dashboard_snapshot(*snapshot);
            return;
        }
        dashboard();
    }

    void dashboard_snapshot(const observatory::Snapshot& snapshot) {
        auto sorted = snapshot.devices;
        std::stable_sort(sorted.begin(), sorted.end(), [](const DeviceSample& a, const DeviceSample& b) {
            return device_key(a) < device_key(b);
        });
        post({Wall::now(), Dashboard{render_dashboard_block(snapshot, sorted, startup, false,
                                                            width, unicode, compact.load())}});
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
        const auto lines = summary_lines(snapshot, sorted, exit);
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
                else if (const auto* dashboard = std::get_if<Dashboard>(&entry.content))
                    block(dashboard->body);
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
void Display::stats(const observatory::Snapshot& snapshot) {
    {
        std::lock_guard lock(impl_->mutex);
        impl_->latest_snapshot = snapshot;
    }
    impl_->post({Wall::now(), snapshot});
}
void Display::dashboard() { impl_->dashboard(); }
void Display::dashboard(std::string_view telemetry_json) { impl_->dashboard(telemetry_json); }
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
style::Block render_dashboard(const observatory::Snapshot& snapshot,
                              const Startup& startup, bool exit,
                              unsigned width, bool unicode, bool compact) {
    return render_dashboard_block_sorted(snapshot, startup, exit, width, unicode, compact);
}

std::optional<observatory::Snapshot> snapshot_from_telemetry_json(std::string_view json) {
    const std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> document(
        yyjson_read(json.data(), json.size(), 0), yyjson_doc_free);
    if (!document) return std::nullopt;
    auto* root = yyjson_doc_get_root(document.get());
    if (!yyjson_is_obj(root)) return std::nullopt;
    auto object = [](yyjson_val* parent, const char* key) -> yyjson_val* {
        if (!yyjson_is_obj(parent)) return nullptr;
        auto* value = yyjson_obj_get(parent, key);
        return yyjson_is_obj(value) ? value : nullptr;
    };
    auto array = [](yyjson_val* parent, const char* key) -> yyjson_val* {
        if (!yyjson_is_obj(parent)) return nullptr;
        auto* value = yyjson_obj_get(parent, key);
        return yyjson_is_arr(value) ? value : nullptr;
    };
    auto text = [](yyjson_val* parent, const char* key) -> std::string {
        if (!yyjson_is_obj(parent)) return {};
        auto* value = yyjson_obj_get(parent, key);
        if (!yyjson_is_str(value)) return {};
        return {yyjson_get_str(value), yyjson_get_len(value)};
    };
    auto number = [](yyjson_val* parent, const char* key) -> std::optional<double> {
        if (!yyjson_is_obj(parent)) return std::nullopt;
        auto* value = yyjson_obj_get(parent, key);
        if (!yyjson_is_num(value)) return std::nullopt;
        const double result = yyjson_get_num(value);
        return std::isfinite(result) ? std::optional<double>(result) : std::nullopt;
    };
    auto integer = [](yyjson_val* parent, const char* key) -> std::optional<std::uint64_t> {
        if (!yyjson_is_obj(parent)) return std::nullopt;
        auto* value = yyjson_obj_get(parent, key);
        if (yyjson_is_uint(value)) return yyjson_get_uint(value);
        if (yyjson_is_sint(value) && yyjson_get_sint(value) >= 0)
            return static_cast<std::uint64_t>(yyjson_get_sint(value));
        return std::nullopt;
    };
    auto parse_pool_state = [](std::string_view value) -> stratum::PoolState {
        if (value == "active") return stratum::PoolState::active;
        if (value == "connecting") return stratum::PoolState::connecting;
        if (value == "authenticating") return stratum::PoolState::authenticating;
        if (value == "waiting_for_job") return stratum::PoolState::waiting_for_job;
        if (value == "reconnecting") return stratum::PoolState::reconnecting;
        if (value == "stopped") return stratum::PoolState::stopped;
        return stratum::PoolState::offline;
    };

    auto* worker = object(root, "worker");
    auto* session = object(root, "session");
    if (!worker) worker = root;

    observatory::Snapshot snapshot;
    snapshot.sequence = integer(root, "sequence").value_or(0);
    snapshot.sampled_unix_ms = static_cast<std::int64_t>(integer(root, "sampled_unix_ms").value_or(0));
    const auto uptime_seconds = session ? number(session, "uptime_seconds") : number(worker, "uptime_seconds");
    snapshot.mining.elapsed_ms = uptime_seconds
        ? static_cast<std::uint64_t>(std::llround(std::max(0.0, *uptime_seconds) * 1000.0)) : 0u;
    snapshot.uptime_known = uptime_seconds.has_value();
    snapshot.exit_reason = session ? text(session, "exit_reason") : text(worker, "exit_reason");
    if (auto* pool = object(worker, "pool"))
        snapshot.mining.pool_state = parse_pool_state(text(pool, "state"));
    if (auto* guardian = object(root, "guardian")) {
        snapshot.guardian_state = text(guardian, "state");
        snapshot.guardian_reason = text(guardian, "reason");
    }
    if (snapshot.guardian_state.empty()) snapshot.guardian_state = "disabled";

    auto* throughput = object(worker, "throughput");
    if (throughput) {
        snapshot.rolling_seconds = number(throughput, "rolling_seconds");
        if (auto* useful = object(throughput, "useful")) {
            snapshot.useful.rolling = number(useful, "rolling_graphs_per_second");
            snapshot.useful.cumulative = number(useful, "cumulative_graphs_per_second");
        }
        if (auto* solver = object(throughput, "solver")) {
            snapshot.solver.rolling = number(solver, "rolling_graphs_per_second");
            snapshot.solver.cumulative = number(solver, "cumulative_graphs_per_second");
        }
    }
    auto* aggregate = object(session, "aggregate");
    auto* shares = object(worker, "shares");
    auto& stats = snapshot.mining.statistics;
    stats.accepted = integer(aggregate, "accepted").value_or(integer(shares, "accepted").value_or(0));
    stats.rejected = integer(aggregate, "rejected").value_or(integer(shares, "rejected").value_or(0));
    stats.remote_stale = integer(aggregate, "stale").value_or(integer(shares, "stale").value_or(0));
    if (auto* useful = object(throughput, "useful")) {
        stats.useful_graphs_completed = integer(aggregate, "useful_completed_graphs")
            .value_or(integer(useful, "completed").value_or(0));
    } else {
        stats.useful_graphs_completed = integer(aggregate, "useful_completed_graphs").value_or(0);
    }
    if (auto* solver = object(throughput, "solver")) {
        stats.solver_graphs_completed = integer(aggregate, "solver_completed_graphs")
            .value_or(integer(solver, "completed").value_or(0));
    } else {
        stats.solver_graphs_completed = integer(aggregate, "solver_completed_graphs").value_or(0);
    }
    if (!snapshot.useful.rolling && aggregate) {
        // The aggregate carries only a session average: never present it as the
        // current (rolling) rate.
        const auto average = number(aggregate, "useful_graphs_per_second");
        if (!snapshot.useful.cumulative) snapshot.useful.cumulative = average;
    }
    if (auto* graph_counts = object(worker, "graph_counts")) {
        stats.graphs_started = integer(graph_counts, "started").value_or(0);
        stats.graphs_completed = integer(graph_counts, "completed").value_or(0);
        stats.switched_graphs_completed = integer(graph_counts, "stale_completed").value_or(0);
        stats.switched_graphs_dropped = integer(graph_counts, "discarded").value_or(0);
    } else if (throughput) {
        stats.graphs_started = integer(throughput, "graphs_started").value_or(0);
    }
    if (auto* job_switch = object(worker, "job_switch")) {
        stats.replacements = integer(job_switch, "replacements").value_or(0);
        if (!stats.switched_graphs_completed)
            stats.switched_graphs_completed = integer(job_switch, "superseded_completed_graphs").value_or(0);
        if (!stats.switched_graphs_dropped)
            stats.switched_graphs_dropped = integer(job_switch, "dropped_graphs").value_or(0);
        const auto trim = number(job_switch, "trim_seconds");
        const auto search = number(job_switch, "search_seconds");
        const auto recovery = number(job_switch, "recovery_seconds");
        if (trim) stats.superseded_trim_seconds = *trim;
        if (search) stats.superseded_search_seconds = *search;
        if (recovery) stats.superseded_recovery_seconds = *recovery;
        snapshot.mining.job_switch_timings = trim || search || recovery;
    }
    if (auto* devices = array(worker, "devices")) {
        std::size_t index = 0, maximum = 0;
        yyjson_val* item = nullptr;
        yyjson_arr_foreach(devices, index, maximum, item) {
            if (!yyjson_is_obj(item)) continue;
            observatory::DeviceSample sample;
            sample.identity.id = text(item, "id");
            sample.identity.pci = text(item, "pci");
            sample.identity.uuid = text(item, "uuid");
            sample.identity.backend = text(item, "backend");
            sample.identity.name = text(item, "name");
            sample.identity.architecture = text(item, "architecture");
            sample.identity.layout = text(item, "layout");
            sample.identity.engine = text(item, "engine");
            sample.identity.state = text(item, "state");
            sample.identity.guardian_state = text(item, "guardian_state");
            sample.identity.guardian_reason = text(item, "guardian_reason");
            sample.state = text(item, "state");
            sample.guardian_state = sample.identity.guardian_state;
            sample.guardian_reason = sample.identity.guardian_reason;
            sample.sampled_unix_ms = static_cast<std::int64_t>(integer(item, "sampled_unix_ms").value_or(0));
            sample.board.temperature = number(item, "core_temperature_c");
            sample.board.memory_junction_c = number(item, "memory_junction_temperature_c");
            sample.board.memory_c = number(item, "memory_temperature_c");
            sample.board.watts = number(item, "power_watts");
            sample.board.utilization = number(item, "utilization_percent");
            sample.board.fan_speed_percent = number(item, "fan_speed_percent");
            sample.board.fan_count = integer(item, "fan_count");
            sample.board.joules = number(item, "board_energy_joules");
            sample.board.energy_source = text(item, "energy_source");
            sample.board.estimated_energy = sample.board.energy_source == "estimated" ||
                sample.board.energy_source == "integrated_power";
            sample.board.availability = text(item, "availability");
            sample.board.core_mhz = number(item, "core_clock_mhz");
            sample.board.memory_mhz = number(item, "memory_clock_mhz");
            sample.board.used_gib = number(item, "memory_used_gib");
            sample.board.total_gib = number(item, "memory_total_gib");
            if (auto* fans = array(item, "fans")) {
                std::size_t fan_index = 0, fan_max = 0;
                yyjson_val* fan = nullptr;
                yyjson_arr_foreach(fans, fan_index, fan_max, fan) {
                    if (!yyjson_is_obj(fan)) continue;
                    FanSample entry;
                    entry.index = static_cast<unsigned>(integer(fan, "fan_index").value_or(fan_index));
                    entry.speed_percent = number(fan, "speed_percent");
                    entry.speed_rpm = number(fan, "speed_rpm");
                    entry.target_percent = number(fan, "target_percent");
                    sample.board.fans.push_back(std::move(entry));
                }
            }
            sample.useful_graphs_per_joule = number(item, "rolling_useful_graphs_per_joule");
            if (auto* device_throughput = object(item, "throughput")) {
                if (auto* device_useful = object(device_throughput, "useful")) {
                    sample.useful.rolling = number(device_useful, "rolling_graphs_per_second");
                    sample.useful.cumulative = number(device_useful, "cumulative_graphs_per_second");
                    sample.useful_completed = integer(device_useful, "completed");
                }
                if (auto* device_solver = object(device_throughput, "solver")) {
                    sample.solver.rolling = number(device_solver, "rolling_graphs_per_second");
                    sample.solver.cumulative = number(device_solver, "cumulative_graphs_per_second");
                    sample.solver_completed = integer(device_solver, "completed");
                }
            }
            if (!sample.useful_completed)
                sample.useful_completed = integer(item, "useful_completed");
            if (auto* device_shares = object(item, "shares")) {
                sample.accepted = integer(device_shares, "accepted");
                sample.rejected = integer(device_shares, "rejected");
                sample.stale = integer(device_shares, "stale");
                sample.shares_known = true;
            }
            snapshot.devices.push_back(std::move(sample));
        }
    }
    return snapshot;
}

} // namespace tst::console
