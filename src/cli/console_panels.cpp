// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "console_panels.hpp"
#include "console_style.hpp"
#include "yyjson.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <sstream>
#include <utility>

namespace tst::console {
namespace {
using style::Block;
using style::Line;
using namespace style;

std::optional<double> number_field(yyjson_val* object, const char* key) {
    if (!yyjson_is_obj(object)) return {};
    auto* value = yyjson_obj_get(object, key);
    if (!yyjson_is_num(value)) return {};
    const auto number = yyjson_get_num(value);
    if (!std::isfinite(number)) return {};
    return number;
}
std::optional<std::uint64_t> count_field(yyjson_val* object, const char* key) {
    if (!yyjson_is_obj(object)) return {};
    auto* value = yyjson_obj_get(object, key);
    if (!yyjson_is_uint(value)) return {};
    return yyjson_get_uint(value);
}
std::string text_field(yyjson_val* object, const char* key) {
    if (!yyjson_is_obj(object)) return {};
    auto* value = yyjson_obj_get(object, key);
    if (!yyjson_is_str(value)) return {};
    return {yyjson_get_str(value), yyjson_get_len(value)};
}
bool bool_field(yyjson_val* object, const char* key) {
    return yyjson_is_obj(object) && yyjson_is_true(yyjson_obj_get(object, key));
}
bool has_bool_field(yyjson_val* object, const char* key) {
    return yyjson_is_obj(object) && yyjson_is_bool(yyjson_obj_get(object, key));
}
yyjson_val* object_field(yyjson_val* object, const char* key) {
    auto* value = yyjson_is_obj(object) ? yyjson_obj_get(object, key) : nullptr;
    return yyjson_is_obj(value) ? value : nullptr;
}

std::string sensor_validity(yyjson_val* device, const char* key) {
    auto* status = object_field(device, "sensor_status");
    auto* sensor = object_field(status, key);
    return text_field(sensor, "validity");
}

std::string unavailable_sensor_text(std::string_view validity) {
    if (validity.empty() || validity == "valid") return "N/A";
    if (validity == "unsupported") return "N/A (unsupported)";
    if (validity == "missing_symbol") return "N/A (missing symbol)";
    if (validity == "permission_denied") return "N/A (permission denied)";
    if (validity == "temporarily_unavailable") return "N/A (temporarily unavailable)";
    if (validity == "stale") return "N/A (stale)";
    if (validity == "cached") return "N/A (cached)";
    if (validity == "invalid") return "N/A (invalid)";
    if (validity == "version_mismatch") return "N/A (version mismatch)";
    if (validity == "device_lost") return "N/A (device lost)";
    if (validity == "disabled") return "N/A (disabled)";
    if (validity == "driver_error") return "N/A (driver error)";
    if (validity == "unavailable") return "N/A (unavailable)";
    return "N/A (" + std::string(validity) + ")";
}

std::string clean_value(std::string_view value, bool unicode) {
    return value.empty() ? std::string{} : clean(value, unicode);
}

std::string short_gpu_name(std::string_view name) {
    for (const std::string_view prefix : {"NVIDIA GeForce ", "NVIDIA ", "GeForce "})
        if (name.starts_with(prefix)) { name.remove_prefix(prefix.size()); break; }
    return std::string(name);
}

std::string friendly_engine(std::string_view engine) {
    if (engine.empty()) return "N/A";
    if (engine == "sch1" || engine == "sch1-64k") return "SCH1-64K";
    return std::string(engine);
}

std::string friendly_arch(std::string_view architecture) {
    if (architecture == "sm_80" || architecture == "sm_86" || architecture == "sm_87")
        return "Ampere";
    if (architecture == "sm_89") return "Ada";
    if (architecture == "sm_90") return "Hopper";
    if (architecture == "sm_100" || architecture == "sm_120") return "Blackwell";
    return architecture.empty() ? "N/A" : std::string(architecture);
}

std::string friendly_state(std::string_view state) {
    if (state.empty() || state == "active") return "Mining";
    if (state == "paused") return "Paused";
    if (state == "recovering") return "Recovering";
    if (state == "quarantined") return "Quarantined";
    if (state == "unavailable") return "Unavailable";
    if (state == "stopped") return "Stopped";
    if (state == "running") return "Running";
    if (state == "synced") return "Synced";
    if (state == "syncing") return "Syncing";
    if (state == "offline") return "Offline";
    if (state == "connecting") return "Connecting";
    if (state == "authenticating") return "Authenticating";
    if (state == "waiting_for_job") return "Waiting for job";
    if (state == "reconnecting") return "Reconnecting";
    if (state == "between_workers") return "Between workers";
    if (state == "backoff") return "Backoff";
    return std::string(state);
}

std::string friendly_guardian(std::string_view state, std::string_view reason) {
    std::string out = state.empty() ? "Disabled" :
        state == "armed" ? "Armed" :
        state == "paused" ? "Paused" :
        state == "stopped" ? "Stopped" : std::string(state);
    if (!reason.empty()) out += " (" + std::string(reason) + ")";
    return out;
}

std::string_view friendly_state_color(std::string_view state) {
    if (state.empty() || state == "active" || state == "armed" || state == "synced" ||
        state == "running" || state == "complete" || state == "measured") return green;
    if (state == "paused" || state == "recovering" || state == "partial" ||
        state == "estimated" || state == "connecting" || state == "waiting_for_job" ||
        state == "backoff" || state == "reconnecting") return yellow;
    if (state == "quarantined" || state == "unavailable" || state == "stopped" ||
        state == "offline" || state == "error") return red;
    return overlay;
}

std::string fmt_number(std::optional<double> value, int precision, std::string_view unit = {}) {
    return style::value(value, precision, unit);
}
std::string fmt_count(std::optional<std::uint64_t> value) {
    return value ? std::to_string(*value) : "N/A";
}
std::string_view semantic_count_color(std::optional<std::uint64_t> value,
                                      std::string_view active,
                                      std::string_view zero = overlay) {
    if (!value) return overlay;
    return *value ? active : zero;
}
struct AcceptanceMetric {
    std::string text;
    std::string_view color;
};
AcceptanceMetric acceptance_metric(yyjson_val* source) {
    const auto accepted = count_field(source, "accepted");
    const auto rejected = count_field(source, "rejected");
    const auto stale = count_field(source, "stale");
    if (!accepted && !rejected && !stale) return {"Unavailable", overlay};
    const auto a = accepted.value_or(0);
    const auto r = rejected.value_or(0);
    const auto s = stale.value_or(0);
    const auto eligible = a + r + s;
    if (!eligible) return {"Unavailable", overlay};
    std::ostringstream out;
    out << std::fixed << std::setprecision(1)
        << (100.0 * static_cast<double>(a) / static_cast<double>(eligible)) << "% ("
        << a << '/' << eligible << ')';
    return {out.str(), r ? red : s ? yellow : green};
}
std::string candidate_text(yyjson_val* candidates, bool& available) {
    available = false;
    if (!yyjson_is_obj(candidates)) return "Unavailable";
    const auto status = text_field(candidates, "status");
    const auto count = count_field(candidates, "count");
    if (status.empty() || status == "unavailable") return count ? "Unavailable (" + fmt_count(count) + ')' : "Unavailable";
    if (status == "error") return count ? "Error (" + fmt_count(count) + ')' : "Error";
    available = true;
    if (status == "available" || status == "ok" || status == "ready" || status == "fresh") {
        if (count) return fmt_count(count) + (*count == 1 ? " candidate" : " candidates");
        return "Available";
    }
    if (count) return std::string(status) + " (" + fmt_count(count) + ')';
    return status;
}
std::string_view candidate_color(yyjson_val* candidates, bool available) {
    if (!yyjson_is_obj(candidates)) return overlay;
    const auto status = text_field(candidates, "status");
    if (!available || status == "unavailable") return overlay;
    if (status == "error") return red;
    if (status == "available" || status == "ok" || status == "ready" || status == "fresh") return green;
    return yellow;
}
std::string fmt_wh(std::optional<double> joules) {
    if (!joules || !std::isfinite(*joules)) return "N/A";
    const auto wh = *joules / 3600.0;
    std::ostringstream out;
    if (wh >= 1000.0) out << std::fixed << std::setprecision(2) << (wh / 1000.0) << " kWh";
    else out << std::fixed << std::setprecision(1) << wh << " Wh";
    return out.str();
}
std::string fmt_money(std::optional<double> value, std::string_view currency) {
    if (!value || !std::isfinite(*value)) return "N/A";
    const std::string_view code = currency.empty() ? "USD" : currency;
    std::ostringstream out;
    if (code == "USD") out << '$';
    else out << code << ' ';
    out << std::fixed << std::setprecision(2) << *value;
    return out.str();
}
std::string fmt_watts(std::optional<double> watts) {
    if (!watts || !std::isfinite(*watts)) return "N/A";
    if (*watts >= 1000.0) {
        std::ostringstream out;
        out << std::fixed << std::setprecision(2) << (*watts / 1000.0) << " kW";
        return out.str();
    }
    return style::value(watts, 0, " W");
}
std::string fmt_power_pair(std::optional<double> power, std::optional<double> limit) {
    if (!power || !std::isfinite(*power)) return "N/A";
    if (!limit || !std::isfinite(*limit)) return fmt_watts(power);
    return fmt_number(power, 0, "") + " / " + fmt_watts(limit);
}
std::string fmt_temperature(std::optional<double> value, bool unicode) {
    if (!value) return "N/A";
    return style::value(value, 0, unicode ? "\u00b0C" : " C");
}
std::string fan_percent_text(std::optional<double> value) {
    if (!value || !std::isfinite(*value)) return "N/A";
    return style::value(value, 0, "%");
}
std::string fan_rpm_text(std::optional<double> value) {
    if (!value || !std::isfinite(*value)) return "N/A";
    return style::value(value, 0, " RPM");
}
std::string fan_policy_text(std::string_view policy) {
    if (policy == "automatic") return "Automatic";
    if (policy == "manual") return "Manual";
    return std::string(policy);
}
std::string energy_source_text(std::string_view source, bool aggregate = false) {
    if (source == "hardware_counter" || source == "measured")
        return "Driver counter";
    if (source == "integrated_power") return "Integrated/est.";
    if (source == "estimated") return aggregate ? "Estimated power" : "Estimated";
    if (source == "mixed") return "Mixed";
    if (source == "unknown") return "Unknown";
    return source.empty() ? "N/A" : std::string(source);
}
std::string on_off(bool value) { return value ? "On" : "Off"; }
std::string dot(bool unicode) { return unicode ? " \u00b7 " : " / "; }
std::string clip_value(std::string_view value, unsigned width, bool unicode) {
    return style::clip(clean(value, unicode), width, unicode);
}

struct Builder {
    unsigned width;
    bool unicode;
    unsigned label_width;
    Block lines;

    Builder(unsigned requested, bool use_unicode)
        : width(std::clamp(requested, 24u, 100u)), unicode(use_unicode), label_width(13u) {}

    void blank() {
        if (!lines.empty() && !lines.back().empty()) lines.push_back({});
    }
    void add(Line line) {
        if (line_width(line) > width) {
            const auto plain = clip(line_text(line), width, unicode);
            lines.push_back({{plain, overlay}});
        } else {
            lines.push_back(std::move(line));
        }
    }
    void header(std::string_view title, std::string_view subtitle = {}) {
        std::string label(title);
        if (!subtitle.empty()) label += dot(unicode) + std::string(subtitle);
        lines.push_back(rule_line(label, mauve, width, unicode));
    }
    void section(std::string_view title) {
        blank();
        lines.push_back(rule_line(title, overlay, width, unicode));
    }
    void field(std::string_view label, std::string_view value, std::string_view rgb) {
        Line line{{"  ", text}, {pad_label(label), overlay}, {"  ", text}};
        line.push_back({clip_value(value, width > line_width(line) ? width - line_width(line) : 1, unicode), rgb});
        add(std::move(line));
    }
    void field(std::string_view label, const Line& value) {
        Line line{{"  ", text}, {pad_label(label), overlay}, {"  ", text}};
        line.insert(line.end(), value.begin(), value.end());
        add(std::move(line));
    }
    void field_parts(std::string_view label, const std::vector<Line>& parts,
                     std::string_view separator = " / ", std::string_view separator_rgb = overlay) {
        const Line prefix{{"  ", text}, {pad_label(label), overlay}, {"  ", text}};
        const auto indent = static_cast<unsigned>(line_width(prefix));
        const unsigned available = width > indent ? width - indent : 1;
        Line current;
        unsigned used = 0;
        bool first = true;
        const auto emit = [&](Line content, bool with_prefix) {
            Line line;
            if (with_prefix) line = prefix;
            else line.push_back({std::string(indent, ' '), text});
            line.insert(line.end(), content.begin(), content.end());
            first = false;
            lines.push_back(std::move(line));
        };
        const auto flush = [&] {
            if (current.empty()) return;
            emit(std::move(current), first);
            current.clear();
            used = 0;
        };
        for (const auto& part : parts) {
            if (part.empty()) continue;
            const auto part_width = line_width(part);
            const auto separator_width = current.empty() ? 0u
                : static_cast<unsigned>(visible_width(separator));
            if (!current.empty() && used + separator_width + part_width > available) flush();
            if (part_width > available) {
                flush();
                const auto rows = wrap_line(part, available, unicode);
                for (std::size_t i = 0; i < rows.size(); ++i) {
                    if (i + 1 == rows.size()) {
                        current = rows[i];
                        used = line_width(current);
                    } else {
                        emit(rows[i], first);
                    }
                }
                continue;
            }
            if (!current.empty()) {
                current.push_back({std::string(separator), separator_rgb});
                used += separator_width;
            }
            current.insert(current.end(), part.begin(), part.end());
            used += part_width;
        }
        flush();
    }
    void field_wrapped(std::string_view label, const Line& value) {
        field_parts(label, {value}, "");
    }
    void field_wrapped(std::string_view label, std::string_view value, std::string_view rgb) {
        field_wrapped(label, Line{{std::string(value), rgb}});
    }
    void note(std::string_view content, std::string_view rgb = overlay) {
        const auto limit = width > 2 ? width - 2 : width;
        for (const auto& row : wrap(clean(content, unicode), limit, unicode))
            lines.push_back({{"  ", text}, {row, rgb}});
    }
    std::string pad_label(std::string_view label) const {
        std::string out = clean(label, unicode);
        const auto used = static_cast<unsigned>(visible_width(out));
        if (used < label_width) out.append(label_width - used, ' ');
        return out;
    }
    Block finish() {
        lines.push_back({});
        lines.push_back(rule_line("", surface, width, unicode));
        return std::move(lines);
    }
};

void add_telemetry_missing(Builder& b, std::string_view what) {
    b.note(std::string("Waiting for ") + std::string(what) + " telemetry.", overlay);
}

std::string device_name(yyjson_val* device, bool unicode) {
    return clean(short_gpu_name(text_field(device, "name")), unicode);
}
std::string device_state(yyjson_val* device) {
    auto state = text_field(device, "state");
    return state.empty() ? std::string("active") : state;
}

Block performance_panel(yyjson_val* worker, yyjson_val* session, bool envelope,
                        const PanelContext& context) {
    Builder b(context.width, context.unicode);
    yyjson_val* aggregate = object_field(session, "aggregate");
    yyjson_val* throughput = object_field(worker, "throughput");
    yyjson_val* useful = object_field(throughput, "useful");
    yyjson_val* solver = object_field(throughput, "solver");
    yyjson_val* graph_counts = object_field(worker, "graph_counts");
    yyjson_val* job_switch = object_field(worker, "job_switch");
    yyjson_val* boards = object_field(worker, "boards");
    const bool have_session = envelope && aggregate;
    const bool have_window = graph_counts || job_switch || useful;

    const auto append_session = [&](Builder& out) {
        out.section(have_session ? "Session" : "Worker");
        if (have_session || useful)
            out.field("Useful rate", fmt_number(number_field(useful, "rolling_graphs_per_second"), 2, " g/s"), blue);
        if (!context.compact && (have_session || solver))
            out.field("Solver rate", fmt_number(number_field(solver, "rolling_graphs_per_second"), 2, " g/s"), blue);
        if (have_session) {
            out.field("Session avg", fmt_number(number_field(aggregate, "useful_graphs_per_second"), 2, " g/s"), blue);
            auto useful_graphs = count_field(aggregate, "useful_completed_graphs");
            if (!useful_graphs) useful_graphs = count_field(useful, "completed");
            out.field("Useful graphs", fmt_count(useful_graphs), text);
            if (!context.compact) {
                auto solver_graphs = count_field(aggregate, "solver_completed_graphs");
                if (!solver_graphs) solver_graphs = count_field(solver, "completed");
                out.field("Solver graphs", fmt_count(solver_graphs), text);
            }
            out.field("Uptime", uptime(number_field(session, "uptime_seconds").value_or(0)), overlay);
            if (const auto rolling = number_field(useful, "rolling_seconds"))
                out.field("Window", fmt_number(rolling, 1, " s"), overlay);
        } else if (const auto rolling = number_field(useful, "rolling_seconds")) {
            out.field("Window", fmt_number(rolling, 1, " s"), overlay);
        }
        if (const auto board_power = number_field(boards, "power_watts"))
            out.field("Board power", fmt_watts(board_power), peach);
        if (have_session)
            if (const auto graphs_kj = number_field(aggregate, "session_graphs_per_kj"))
                out.field("Graphs/kJ", fmt_number(graphs_kj, 2, ""), teal);
    };

    const auto append_window = [&](Builder& out) {
        if (!have_window) return;
        out.section("Current window");
        if (graph_counts) {
            if (const auto current = count_field(graph_counts, "useful_current_job"))
                out.field("Current job", fmt_count(current), green);
            if (!context.compact) {
                if (const auto started = count_field(graph_counts, "started"))
                    out.field("Started", fmt_count(started), text);
                if (const auto completed = count_field(graph_counts, "completed"))
                    out.field("Completed", fmt_count(completed), text);
            }
            if (const auto stale = count_field(graph_counts, "stale_completed"))
                out.field("Stale done", fmt_count(stale), semantic_count_color(stale, yellow));
            if (const auto discarded = count_field(graph_counts, "discarded"))
                out.field("Discarded", fmt_count(discarded), semantic_count_color(discarded, red));
        } else if (const auto current = count_field(useful, "completed")) {
            out.field("Current job", fmt_count(current), green);
        }
        if (job_switch) {
            if (const auto replacements = count_field(job_switch, "replacements");
                replacements && (!context.compact || *replacements))
                out.field("Job switches", fmt_count(replacements), semantic_count_color(replacements, yellow));
            if (!context.compact && !graph_counts) {
                if (const auto stale = count_field(job_switch, "superseded_completed_graphs"))
                    out.field("Superseded", fmt_count(stale), semantic_count_color(stale, yellow));
                if (const auto dropped = count_field(job_switch, "dropped_graphs"))
                    out.field("Dropped", fmt_count(dropped), semantic_count_color(dropped, red));
            }
            if (!context.compact) {
                if (const auto trim = number_field(job_switch, "trim_seconds"))
                    out.field("Trim time", fmt_number(trim, 2, " s"), overlay);
                if (const auto search = number_field(job_switch, "search_seconds"))
                    out.field("Search time", fmt_number(search, 2, " s"), overlay);
                if (const auto recovery = number_field(job_switch, "recovery_seconds"))
                    out.field("Recovery", fmt_number(recovery, 2, " s"), overlay);
            }
        }
    };

    const auto append_shares = [&](Builder& out) {
        out.section("Shares");
        const auto accepted = count_field(aggregate, "accepted");
        const auto rejected = count_field(aggregate, "rejected");
        const auto stale = count_field(aggregate, "stale");
        out.field("Accepted", fmt_count(accepted), semantic_count_color(accepted, green));
        out.field("Rejected", fmt_count(rejected), semantic_count_color(rejected, red));
        out.field("Stale", fmt_count(stale), semantic_count_color(stale, yellow));
    };

    if (b.width >= 84 && worker && have_window) {
        Builder left(style::column_left_width(b.width), context.unicode);
        Builder right(style::column_right_width(b.width), context.unicode);
        append_session(left);
        append_window(right);
        if (have_session) {
            right.blank();
            append_shares(right);
        }
        if (left.lines.empty()) b.lines = std::move(right.lines);
        else if (right.lines.empty()) b.lines = std::move(left.lines);
        else b.lines = join_columns(std::move(left.lines), std::move(right.lines), b.width);
    } else {
        if (have_session || worker) append_session(b);
        append_window(b);
        if (have_session) append_shares(b);
    }
    if (!worker) {
        add_telemetry_missing(b, "worker");
        return b.finish();
    }
    auto* devices = yyjson_obj_get(worker, "devices");
    if (yyjson_is_arr(devices) && yyjson_arr_size(devices) > 1) {
        std::size_t index, max;
        yyjson_val* device;
        yyjson_arr_foreach(devices, index, max, device) {
            const auto device_throughput = object_field(device, "throughput");
            const auto device_useful = object_field(device_throughput, "useful");
            const auto device_counts = object_field(device, "graph_counts");
            b.section("GPU " + std::to_string(index) + dot(context.unicode) +
                      device_name(device, context.unicode));
            b.field("Rolling", fmt_number(number_field(device_useful, "rolling_graphs_per_second"), 2, " g/s"), blue);
            b.field("Average", fmt_number(number_field(device_useful, "cumulative_graphs_per_second"), 2, " g/s"), blue);
            if (const auto current = count_field(device_counts, "useful_current_job"))
                b.field("Current job", fmt_count(current), green);
            if (const auto util = number_field(device, "utilization_percent"))
                b.field("Utilization", fmt_number(util, 0, "%"), text);
        }
    }
    return b.finish();
}

Block gpu_panel(yyjson_val* worker, yyjson_val* guardian, const PanelContext& context) {
    Builder b(context.width, context.unicode);
    if (!worker) {
        add_telemetry_missing(b, "GPU");
        return b.finish();
    }
    auto* devices = yyjson_obj_get(worker, "devices");
    if (!yyjson_is_arr(devices) || !yyjson_arr_size(devices)) {
        b.note("No device telemetry available.", overlay);
        return b.finish();
    }
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const auto fallback_guardian = text_field(guardian, "state");
    const auto fallback_reason = text_field(guardian, "reason");
    std::size_t index, max;
    yyjson_val* device;
    yyjson_arr_foreach(devices, index, max, device) {
        if (index) b.blank();
        const auto name = device_name(device, context.unicode);
        b.header("GPU " + std::to_string(index), name.empty() ? "GPU" : name);

        const unsigned panel_width = std::clamp(context.width, 24u, 100u);
        const bool two_column = panel_width >= 84;
        const unsigned column = two_column ? (panel_width - 2) / 2 : panel_width;
        Builder bt(column, context.unicode), bg(column, context.unicode),
                bp(column, context.unicode), bh(column, context.unicode);
        auto layout = text_field(device, "layout");
        if (layout.empty()) layout = context.memory_layout;
        b.note(friendly_arch(text_field(device, "architecture")) + dot(context.unicode) +
               friendly_engine(text_field(device, "engine")) + dot(context.unicode) +
               (layout.empty() ? "N/A" : layout));
        const auto state = device_state(device);
        const auto guardian_state = text_field(device, "guardian_state").empty()
            ? fallback_guardian : text_field(device, "guardian_state");
        const auto guardian_reason = text_field(device, "guardian_reason").empty()
            ? fallback_reason : text_field(device, "guardian_reason");
        const auto status = friendly_state(state);
        const auto protection = "Guardian " + friendly_guardian(guardian_state, guardian_reason);
        Line status_line{{"  ", text}, {status, friendly_state_color(state)}};
        if (!guardian_state.empty()) {
            status_line.push_back({dot(context.unicode), overlay});
            status_line.push_back({protection, friendly_state_color(guardian_state)});
        }
        if (line_width(status_line) <= panel_width) {
            b.add(std::move(status_line));
        } else {
            b.note(status, friendly_state_color(state));
            if (!guardian_state.empty())
                b.note(protection, friendly_state_color(guardian_state));
        }

        yyjson_val* vram_status = object_field(device, "vram_protection");
        if (!vram_status && yyjson_is_obj(guardian))
            vram_status = object_field(guardian, "vram_protection");
        const auto guardian_limit = [&](std::size_t index) -> unsigned {
            return context.guardian_enabled ? context.guardian_limits[index] : 0u;
        };
        unsigned junction_limit = context.guardian_enabled
            ? context.guardian_memory_junction_limit_c : 0u;
        if (vram_status) {
            const auto state = text_field(vram_status, "state");
            const auto limit = count_field(vram_status, "limit_c");
            if ((state == "armed" || state == "cooling") && limit && *limit)
                junction_limit = static_cast<unsigned>(*limit);
        }
        const unsigned margin = context.guardian_hysteresis_c;
        bt.section("Thermals and cooling");
        const auto core = number_field(device, "core_temperature_c");
        const auto junction = number_field(device, "memory_junction_temperature_c");
        const auto hotspot = number_field(device, "hotspot_temperature_c");
        const auto memory = number_field(device, "memory_temperature_c");
        const auto thermal_field = [&](const char* label, std::optional<double> reading,
                                       const char* sensor, unsigned limit) {
            if (reading) {
                bt.field(label, fmt_temperature(reading, context.unicode),
                         temperature_color(reading, limit, margin));
            } else {
                bt.field(label, unavailable_sensor_text(sensor_validity(device, sensor)), yellow);
            }
        };
        thermal_field("Core", core, "core_temperature", guardian_limit(0));
        thermal_field("VRAM junction", junction, "memory_junction_temperature", junction_limit);
        thermal_field("Hotspot", hotspot, "hotspot_temperature", guardian_limit(1));
        const auto memory_validity = sensor_validity(device, "memory_temperature");
        // A directly measured memory temperature is distinct from junction telemetry.
        // Unsupported optional sensors need a row only when no junction reading exists
        // or when Guardian actually relies on the direct memory sensor.
        const bool memory_guarded = context.guardian_enabled && context.guardian_limits[2];
        if (memory || memory_guarded || !junction ||
            (!memory_validity.empty() && memory_validity != "valid" &&
             memory_validity != "unsupported" && memory_validity != "missing_symbol"))
            thermal_field("Memory temp", memory, "memory_temperature", guardian_limit(2));

        bg.section("Protection");
        const auto slowdown = number_field(device, "slowdown_temperature_c")
            ? number_field(device, "slowdown_temperature_c") : number_field(device, "gpu_max_temperature_c");
        if (context.guardian_enabled) {
            const char* names[3] = {"Guard core", "Guard hotspot", "Guard memory"};
            for (int limit = 0; limit < 3; ++limit)
                if (context.guardian_limits[limit])
                    bg.field(names[limit], fmt_temperature(std::optional<double>(context.guardian_limits[limit]),
                                                          context.unicode), green);
            if (auto* vram = vram_status; vram) {
                const auto state = text_field(vram, "state");
                const auto mode = text_field(vram, "mode");
                const auto reason = text_field(vram, "reason");
                const auto limit = count_field(vram, "limit_c");
                if (state == "armed" && limit && *limit) {
                    std::string value = fmt_temperature(std::optional<double>(*limit), context.unicode);
                    if (mode == "auto") value += " (auto)";
                    bg.field("Guard VRAM", value, green);
                } else if (state != "checking" && !state.empty()) {
                    std::string value = state == "unsupported" ? "Unsupported" :
                        state == "stale" ? "Stale" :
                        state == "unavailable" ? "Unavailable" :
                        state == "cooling" ? "Cooling" :
                        state == "fault" ? "Fault" :
                        state == "disabled" ? "Disabled" : state;
                    if (!reason.empty()) value += " (" + reason + ")";
                    bg.field("Guard VRAM", value,
                             state == "fault" ? red : state == "disabled" ? overlay : yellow);
                }
            }
        }
        if (slowdown) bg.field("Driver limit", fmt_temperature(slowdown, context.unicode), overlay);
        if (const auto mem_limit = number_field(device, "memory_max_temperature_c"))
            bg.field("Driver VRAM", fmt_temperature(mem_limit, context.unicode), overlay);
        if (const auto margin = number_field(device, "thermal_margin_c"))
            bg.field("Thermal margin", fmt_number(margin, 0, context.unicode ? "\u0394\u00b0C" : " dC"), overlay);
        if (has_bool_field(device, "thermal_throttle") || has_bool_field(device, "power_throttle")) {
            const bool thermal = bool_field(device, "thermal_throttle");
            const bool power_throttle = bool_field(device, "power_throttle");
            const auto text = thermal && power_throttle ? std::string("Thermal + power") :
                thermal ? std::string("Thermal") : power_throttle ? std::string("Power") : std::string("None");
            bg.field("Throttling", text, (thermal || power_throttle) ? yellow : green);
        }

        auto* fans = yyjson_obj_get(device, "fans");
        if (yyjson_is_arr(fans) && yyjson_arr_size(fans) > 0) {
            const auto fan_total = yyjson_arr_size(fans);
            std::vector<std::pair<unsigned, std::string>> policy_entries;
            std::string uniform_policy;
            bool policy_mixed = false;
            std::size_t fan_pos = 0, fan_max = 0;
            yyjson_val* fan_val = nullptr;
            yyjson_arr_foreach(fans, fan_pos, fan_max, fan_val) {
                const auto raw_index = count_field(fan_val, "fan_index").value_or(fan_pos);
                const auto fan_number = static_cast<unsigned>(raw_index + 1);
                const auto percent = number_field(fan_val, "speed_percent");
                const auto rpm = number_field(fan_val, "speed_rpm");
                const auto target = number_field(fan_val, "target_percent");
                const auto policy = text_field(fan_val, "control_policy");
                const auto validity = text_field(fan_val, "validity");
                Line reading;
                if (percent) reading.push_back({fan_percent_text(percent), teal});
                else if (rpm || target) reading.push_back({"N/A", overlay});
                if (percent || rpm) {
                    if (!reading.empty()) reading.push_back({"  ", text});
                    reading.push_back({rpm ? fan_rpm_text(rpm) : std::string("N/A RPM"),
                                       rpm ? text : overlay});
                }
                if (reading.empty()) {
                    const auto unavailable = !validity.empty() && validity != "valid"
                        ? unavailable_sensor_text(validity) : std::string("N/A");
                    reading.push_back({unavailable, yellow});
                }
                bt.field("Fan " + std::to_string(fan_number), reading);
                if (target && (!percent || std::abs(*target - *percent) > 1e-9)) {
                    const auto label = std::string("Fan ") +
                        (fan_total > 1 ? std::to_string(fan_number) + " " : "") + "target";
                    bt.field(label, fan_percent_text(target), overlay);
                }
                if (!policy.empty()) {
                    if (uniform_policy.empty()) uniform_policy = policy;
                    else if (uniform_policy != policy) policy_mixed = true;
                    policy_entries.emplace_back(fan_number, policy);
                }
            }
            if (!policy_entries.empty()) {
                if (!policy_mixed && policy_entries.size() == fan_total) {
                    const auto& policy = policy_entries.front().second;
                    bt.field("Fan policy", fan_policy_text(policy),
                            policy == "manual" ? yellow : green);
                } else if (!policy_mixed) {
                    const auto& policy = policy_entries.front().second;
                    bt.field("Fan policy", fan_policy_text(policy) + " (partial)",
                            policy == "manual" ? yellow : green);
                } else {
                    for (const auto& [number, policy] : policy_entries)
                        bt.field("Fan " + std::to_string(number) + " policy",
                                fan_policy_text(policy), policy == "manual" ? yellow : green);
                }
            }
        } else {
            const auto board_fan = number_field(device, "fan_speed_percent");
            if (board_fan) {
                bt.field("Fan", fan_percent_text(board_fan), teal);
            } else if (const auto count = count_field(device, "fan_count"); count && *count == 0) {
                bt.field("Fan", "None reported", overlay);
            } else if (const auto validity = sensor_validity(device, "fan_speed");
                       !validity.empty() && validity != "valid" &&
                       validity != "unsupported" && validity != "missing_symbol") {
                bt.field("Fan", unavailable_sensor_text(validity), yellow);
            }
        }
        bp.section("Performance");
        const auto useful = object_field(object_field(device, "throughput"), "useful");
        bp.field("Graph rate", fmt_number(number_field(useful, "rolling_graphs_per_second"), 2, " g/s"), blue);
        if (const auto util = number_field(device, "utilization_percent"))
            bp.field("Utilization", fmt_number(util, 0, "%"), text);
        const auto power = number_field(device, "power_watts");
        const auto power_limit = number_field(device, "enforced_power_limit_w");
        Line power_reading{{power ? fmt_watts(power) : unavailable_sensor_text(sensor_validity(device, "power_usage")),
                            power ? peach : yellow}};
        if (power_limit) power_reading.push_back({" / " + fmt_watts(power_limit) + " limit", overlay});
        bp.field("Board power", power_reading);
        bp.field("Efficiency", fmt_number(number_field(device, "rolling_useful_graphs_per_joule"), 3, " g/J"), teal);

        bh.section("Hardware");
        if (const auto used = number_field(device, "memory_used_gib"),
            total = number_field(device, "memory_total_gib"); used && total)
            bh.field("VRAM used", fmt_number(used, 1, "") + " / " + fmt_number(total, 1, " GiB"), text);
        if (const auto core_clock = number_field(device, "core_clock_mhz"))
            bh.field("Core clock", fmt_number(core_clock, 0, " MHz"), text);
        if (const auto memory_clock = number_field(device, "memory_clock_mhz"))
            bh.field("Memory clock", fmt_number(memory_clock, 0, " MHz"), text);

        const auto append = [](Block& into, const Block& from) {
            into.insert(into.end(), from.begin(), from.end());
        };
        b.blank();
        if (two_column) {
            Block left = bt.lines, right = bp.lines;
            const bool protection_rows = bg.lines.size() > 1;
            const bool hardware_rows = bh.lines.size() > 1;
            if (protection_rows && hardware_rows) {
                const auto second_section = std::max(left.size(), right.size()) + 1;
                left.resize(second_section);
                right.resize(second_section);
            }
            if (protection_rows) {
                if (!left.empty() && !left.back().empty()) left.push_back({});
                append(left, bg.lines);
            }
            if (hardware_rows) {
                if (!right.empty() && !right.back().empty()) right.push_back({});
                append(right, bh.lines);
            }
            const auto rows = std::max(left.size(), right.size());
            for (std::size_t row = 0; row < rows; ++row) {
                const Line empty;
                const auto& l = row < left.size() ? left[row] : empty;
                const auto& r = row < right.size() ? right[row] : empty;
                b.lines.push_back(r.empty() ? l : join_lines(l, r, column + 2));
            }
        } else {
            b.blank();
            append(b.lines, bt.lines);
            b.blank();
            append(b.lines, bp.lines);
            if (bg.lines.size() > 1) {
                b.blank();
                append(b.lines, bg.lines);
            }
            if (bh.lines.size() > 1) {
                b.blank();
                append(b.lines, bh.lines);
            }
        }
        auto* sampled = yyjson_obj_get(device, "sampled_unix_ms");
        const auto sampled_ms = yyjson_is_sint(sampled) ? yyjson_get_sint(sampled) :
            (yyjson_is_uint(sampled) ? static_cast<std::int64_t>(yyjson_get_uint(sampled)) : 0);
        if (sampled_ms > 0 && now_ms - sampled_ms > 3000)
            b.note("Telemetry is stale.", yellow);
        auto* advanced = object_field(device, "advanced_thermal");
        std::string advanced_text = "Aurel disabled";
        std::string_view advanced_color = overlay;
        if (advanced) {
            const auto adv_state = text_field(advanced, "state");
            if (adv_state == "available") {
                advanced_text = "Aurel active";
                advanced_color = green;
            } else if (!adv_state.empty() && adv_state != "disabled") {
                if (adv_state == "library_missing") advanced_text = "Aurel unavailable (library missing)";
                else if (adv_state == "library_load_failed") advanced_text = "Aurel unavailable (library load failed)";
                else if (adv_state == "query_interface_missing") advanced_text = "Aurel unavailable (incompatible library)";
                else if (adv_state == "initialization_failed") advanced_text = "Aurel unavailable (initialization failed)";
                else if (adv_state == "device_unmatched") advanced_text = "Aurel unavailable (device unmatched)";
                else if (adv_state == "unsupported") advanced_text = "Aurel unavailable (unsupported)";
                else if (adv_state == "driver_error") advanced_text = "Aurel unavailable (driver error)";
                else advanced_text = "Aurel " + adv_state;
                advanced_color = yellow;
            }
        }
        b.blank();
        const auto availability = text_field(device, "availability");
        const auto nvml = availability == "available" ? "NVML active" :
            availability.empty() ? "NVML status unavailable" : "NVML unavailable";
        b.note(std::string(nvml) + dot(context.unicode) + advanced_text,
               availability == "available" ? advanced_color : yellow);
    }
    b.note("E  Energy and power details", overlay);
    return b.finish();
}

Block compact_energy_panel(yyjson_val* worker, yyjson_val* session, bool envelope,
                           const PanelContext& context) {
    Builder b(context.width, context.unicode);
    yyjson_val* aggregate = envelope ? object_field(session, "aggregate") : nullptr;
    yyjson_val* worker_boards = object_field(worker, "boards");
    auto* devices = yyjson_obj_get(worker, "devices");
    const auto device_count = yyjson_is_arr(devices) ? yyjson_arr_size(devices) : 0u;
    const bool have_devices = device_count > 0;
    const bool single_device = device_count == 1;
    const auto source_color = [](std::string_view source) -> std::string_view {
        if (source == "hardware_counter" || source == "measured") return green;
        if (source == "integrated_power" || source == "estimated" || source == "mixed") return yellow;
        return overlay;
    };
    std::optional<double> session_joules;
    const auto append_session = [&](Builder& out) {
        out.section("Session Energy");
        bool complete = false;
        std::string coverage_label = "Unavailable";
        std::string_view coverage_rgb = overlay;
        if (aggregate) {
            complete = bool_field(aggregate, "energy_complete");
            const auto coverage = text_field(aggregate, "energy_coverage");
            const auto covered = number_field(aggregate, "board_energy_joules");
            session_joules = covered ? covered : (complete ? number_field(aggregate, "energy_joules") : std::nullopt);
            if (coverage.empty()) coverage_label = complete ? "Complete" : "Unknown";
            else if (coverage == "complete") coverage_label = "Complete";
            else if (coverage == "partial") coverage_label = "Partial";
            else if (coverage == "unavailable") coverage_label = "Unavailable";
            else coverage_label = coverage;
            if (coverage_label == "Complete") coverage_rgb = green;
            else if (coverage_label == "Partial") coverage_rgb = yellow;
            else coverage_rgb = overlay;
        }
        out.field("Consumed", fmt_wh(session_joules),
                  session_joules ? peach : yellow);
        const auto daily = aggregate ? number_field(aggregate, "energy_daily_projection_kwh") : std::nullopt;
        out.field("Daily est.", daily ? fmt_number(daily, 2, " kWh") : "N/A",
                  daily ? blue : overlay);
        if (context.electricity_rate_per_kwh) {
            if (session_joules) {
                const auto cost = (*session_joules / 3600000.0) * *context.electricity_rate_per_kwh;
                out.field("Energy cost", fmt_money(std::optional<double>(cost), context.currency),
                          complete ? green : yellow);
            } else {
                out.field("Energy cost", "N/A", yellow);
            }
            out.field("Electricity",
                      fmt_money(context.electricity_rate_per_kwh, context.currency) + "/kWh",
                      overlay);
        } else {
            out.field("Energy cost", "N/A", overlay);
            out.field("Electricity", "Not configured", overlay);
        }
        out.field("Coverage", coverage_label, coverage_rgb);
    };
    const auto append_device = [&](Builder& out, yyjson_val* device, std::size_t index) {
        const auto name = device_name(device, context.unicode);
        out.section("GPU " + std::to_string(index) +
                    (name.empty() || name == "N/A" ? std::string{} : dot(context.unicode) + name));
        const auto power = number_field(device, "power_watts");
        auto limit = number_field(device, "enforced_power_limit_w");
        if (!limit) limit = number_field(device, "power_limit_w");
        out.field("Power", power ? fmt_power_pair(power, limit) : "N/A",
                  power ? peach : yellow);
        auto average = number_field(device, "power_session_average_w");
        if (!average) average = number_field(device, "power_average_w");
        out.field("Average", average ? fmt_watts(average) : "N/A",
                  average ? peach : yellow);
        const auto efficiency = number_field(device, "rolling_useful_graphs_per_joule");
        out.field("Efficiency", efficiency ? fmt_number(efficiency, 3, " g/J") : "N/A",
                  efficiency ? teal : overlay);
        const auto source = text_field(device, "energy_source");
        out.field("Source", source.empty() ? "N/A" : energy_source_text(source),
                  source.empty() ? overlay : source_color(source));
        const auto device_energy = number_field(device, "board_energy_joules");
        const bool duplicate_session = single_device && session_joules && device_energy &&
            std::abs(*session_joules - *device_energy) <= 1.0;
        if (!duplicate_session)
            out.field("Device energy", device_energy ? fmt_wh(device_energy) : "N/A",
                      device_energy ? peach : yellow);
    };
    if (b.width >= 80 && aggregate && worker && have_devices) {
        Builder left(style::column_left_width(b.width), context.unicode);
        Builder right(style::column_right_width(b.width), context.unicode);
        append_session(left);
        std::size_t index, max;
        yyjson_val* device;
        yyjson_arr_foreach(devices, index, max, device)
            append_device(right, device, index);
        b.lines = style::join_columns(std::move(left.lines), std::move(right.lines), b.width);
    } else {
        append_session(b);
        if (have_devices) {
            std::size_t index, max;
            yyjson_val* device;
            yyjson_arr_foreach(devices, index, max, device)
                append_device(b, device, index);
        }
    }
    if (!worker) add_telemetry_missing(b, "energy");
    else if (!have_devices) b.note("No device telemetry available.", overlay);
    b.blank();
    b.note("GPU board energy only; total system electricity is not measured.", overlay);
    return b.finish();
}

Block energy_panel(yyjson_val* worker, yyjson_val* session, bool envelope,
                   const PanelContext& context) {
    if (context.compact) return compact_energy_panel(worker, session, envelope, context);
    Builder b(context.width, context.unicode);
    yyjson_val* aggregate = envelope ? object_field(session, "aggregate") : nullptr;
    yyjson_val* worker_boards = object_field(worker, "boards");
    auto* devices = yyjson_obj_get(worker, "devices");
    const bool have_devices = yyjson_is_arr(devices) && yyjson_arr_size(devices) > 0;
    const auto source_color = [](std::string_view source) -> std::string_view {
        if (source == "hardware_counter" || source == "measured") return green;
        if (source == "integrated_power" || source == "estimated" || source == "mixed") return yellow;
        return overlay;
    };
    const auto append_session = [&](Builder& out) {
        if (!aggregate) return;
        out.section("Session");
        const bool complete = bool_field(aggregate, "energy_complete");
        const auto coverage = text_field(aggregate, "energy_coverage");
        const auto source = text_field(aggregate, "energy_source");
        std::optional<double> covered = number_field(aggregate, "board_energy_joules");
        if (!covered && complete) covered = number_field(aggregate, "energy_joules");
        out.field("Board energy", fmt_wh(covered), covered ? peach : yellow);
        const auto coverage_key = coverage.empty() ? (complete ? "complete" : "") : coverage;
        out.field("Coverage",
            coverage.empty() ? (complete ? "Complete" : "Unknown") :
            coverage == "complete" ? "Complete" : coverage == "partial" ? "Partial" :
            coverage == "unavailable" ? "Unavailable" : coverage,
            coverage.empty() ? (complete ? green : overlay) : friendly_state_color(coverage_key));
        if (!source.empty())
            out.field("Energy source", energy_source_text(source, true), source_color(source));
        if (const auto measured = number_field(aggregate, "energy_measured_joules"))
            out.field("Measured", fmt_wh(measured), peach);
        if (const auto estimated = number_field(aggregate, "energy_estimated_joules"))
            out.field("Estimated", fmt_wh(estimated), yellow);
        if (const auto average_power = number_field(aggregate, "energy_average_power_w")) {
            std::string text = fmt_watts(average_power);
            const auto average_source = text_field(aggregate, "energy_average_power_source");
            if (average_source == "sampled_power_partial_coverage") {
                text += " (partial coverage)";
            } else if (!average_source.empty() && average_source != "complete_session_energy" &&
                       average_source != "session_energy_counter") {
                std::string label = average_source;
                std::replace(label.begin(), label.end(), '_', ' ');
                text += " (" + label + ")";
            }
            out.field("Avg GPU power", text,
                      average_source.find("partial") != std::string::npos ? yellow : peach);
        }
        if (const auto watts = number_field(worker_boards, "power_watts"))
            out.field("Board power", fmt_watts(watts), peach);
        if (const auto rolling = number_field(worker_boards, "power_rolling_average_w"))
            out.field("Rolling avg", fmt_watts(rolling), peach);
        if (const auto p95 = number_field(worker_boards, "power_p95_w"))
            out.field("P95", fmt_watts(p95), peach);
        if (const auto active_energy = number_field(aggregate, "energy_active_joules"))
            out.field("Active energy", fmt_wh(active_energy), peach);
        if (const auto inactive_energy = number_field(aggregate, "energy_inactive_joules"))
            out.field("Inactive GPU", fmt_wh(inactive_energy), overlay);
        if (const auto graphs_kj = number_field(aggregate, "session_graphs_per_kj"))
            out.field("Graphs/kJ", fmt_number(graphs_kj, 2, ""), teal);
        if (const auto joule_graph = number_field(aggregate, "session_joules_per_graph"))
            out.field("J/Graph", fmt_number(joule_graph, 3, " J"), teal);
        if (have_devices && yyjson_arr_size(devices) > 1) {
            std::vector<Line> parts;
            if (const auto efficiency = number_field(aggregate, "session_graphs_per_joule"))
                parts.push_back(Line{{fmt_number(efficiency, 3, " g/J"), teal}});
            if (const auto efficiency = number_field(aggregate, "session_graphs_per_kwh"))
                parts.push_back(Line{{fmt_number(efficiency, 0, " g/kWh"), teal}});
            if (!parts.empty()) out.field_parts("Efficiency", parts, " / ");
        }
        if (const auto daily = number_field(aggregate, "energy_daily_projection_kwh"))
            out.field("Daily GPU est", fmt_number(daily, 2, " kWh"), overlay);
        if (context.electricity_rate_per_kwh) {
            out.field("Rate",
                      fmt_money(context.electricity_rate_per_kwh, context.currency) + "/kWh",
                      overlay);
            if (covered)
                out.field("Energy cost",
                    fmt_money(std::optional((*covered / 3600000.0) * *context.electricity_rate_per_kwh),
                              context.currency),
                    complete ? green : yellow);
            else
                out.field("Energy cost", "N/A (energy unavailable)", yellow);
        } else {
            out.field("Rate", "Not configured", overlay);
        }
    };
    const auto append_devices = [&](Builder& out) {
        if (!have_devices) return;
        std::size_t index, max;
        yyjson_val* device;
        yyjson_arr_foreach(devices, index, max, device) {
            out.section("GPU " + std::to_string(index) + dot(context.unicode) +
                        device_name(device, context.unicode));
            const auto power_field = [&](const char* label, const char* reading, const char* sensor) {
                if (const auto power = number_field(device, reading)) {
                    out.field(label, fmt_watts(power), peach);
                } else if (const auto validity = sensor_validity(device, sensor);
                           !validity.empty() && validity != "valid") {
                    out.field(label, unavailable_sensor_text(validity), yellow);
                }
            };
            power_field("Board power", "power_watts", "power_usage");
            power_field("Instantaneous", "power_instantaneous_w", "power_instantaneous");
            power_field("Driver avg", "power_driver_average_w", "power_driver_average");
            if (const auto session_avg = number_field(device, "power_session_average_w"))
                out.field("Session avg", fmt_watts(session_avg), peach);
            else if (const auto average = number_field(device, "power_average_w"))
                out.field("Avg power", fmt_watts(average), peach);
            if (const auto peak = number_field(device, "power_peak_w"))
                out.field("Observed peak", fmt_watts(peak), peach);
            if (const auto p95 = number_field(device, "power_p95_w"))
                out.field("P95", fmt_watts(p95), peach);
            if (const auto limit = number_field(device, "enforced_power_limit_w"))
                out.field("Power limit", fmt_watts(limit), overlay);
            out.field("Board energy", fmt_wh(number_field(device, "board_energy_joules")), peach);
            const auto source = text_field(device, "energy_source");
            if (!source.empty())
                out.field("Energy source", energy_source_text(source), source_color(source));
            if (const auto coverage = text_field(device, "energy_coverage_label"); !coverage.empty()) {
                std::string label = coverage == "complete" ? "Complete" :
                    coverage == "partial" ? "Partial" :
                    coverage == "unavailable" ? "Unavailable" : coverage;
                if (const auto pct = number_field(device, "energy_coverage_pct"); coverage == "partial" && pct)
                    label += " (" + fmt_number(pct, 0, "%") + ")";
                out.field("Coverage", label, friendly_state_color(coverage));
            }
            std::vector<Line> parts;
            if (const auto efficiency = number_field(device, "rolling_useful_graphs_per_joule"))
                parts.push_back(Line{{fmt_number(efficiency, 3, " g/J"), teal}});
            if (const auto efficiency = number_field(device, "rolling_useful_graphs_per_kwh"))
                parts.push_back(Line{{fmt_number(efficiency, 0, " g/kWh"), teal}});
            if (!parts.empty()) out.field_parts("Efficiency", parts, " / ");
        }
    };

    if (b.width >= 84 && aggregate && worker && have_devices) {
        Builder left(style::column_left_width(b.width), context.unicode);
        Builder right(style::column_right_width(b.width), context.unicode);
        append_session(left);
        append_devices(right);
        b.lines = join_columns(std::move(left.lines), std::move(right.lines), b.width);
    } else {
        append_session(b);
        append_devices(b);
    }
    if (!worker) add_telemetry_missing(b, "energy");
    else if (!have_devices) b.note("No device telemetry available.", overlay);

    if (aggregate && have_devices) {
        std::optional<double> average = number_field(aggregate, "energy_average_power_w");
        if (!average) average = number_field(worker_boards, "power_session_average_w");
        double device_total = 0.0;
        bool all_devices = true;
        std::size_t index, max;
        yyjson_val* device;
        yyjson_arr_foreach(devices, index, max, device) {
            const auto session_avg = number_field(device, "power_session_average_w");
            if (!session_avg) {
                all_devices = false;
                break;
            }
            device_total += *session_avg;
        }
        if (average && all_devices && std::abs(*average - device_total) > 1.0) {
            b.note("Session average power (" + fmt_watts(average) + ") differs from the per-device "
                   "average total (" + fmt_watts(device_total) + "); windows or sources may differ.",
                   yellow);
        }
    }
    b.blank();
    b.note("GPU board energy only; total system electricity is not measured.", overlay);
    return b.finish();
}

Block shares_panel(yyjson_val* worker, yyjson_val* session, bool envelope,
                   const PanelContext& context) {
    (void)envelope;
    Builder b(context.width, context.unicode);
    auto* aggregate = object_field(session, "aggregate");
    auto* shares = object_field(worker, "shares");
    auto* pool = object_field(worker, "pool");

    const auto append_session = [&](Builder& out) {
        out.section("Session");
        auto* source = aggregate ? aggregate : shares;
        if (!source) {
            out.note("Waiting for share telemetry.", overlay);
            return;
        }
        const auto accepted = count_field(source, "accepted");
        const auto rejected = count_field(source, "rejected");
        const auto stale = count_field(source, "stale");
        const auto lost = count_field(source, "lost");
        out.field("Accepted", fmt_count(accepted), semantic_count_color(accepted, green));
        out.field("Rejected", fmt_count(rejected), semantic_count_color(rejected, red));
        out.field("Stale", fmt_count(stale), semantic_count_color(stale, yellow));
        if (lost) out.field("Lost", fmt_count(lost), semantic_count_color(lost, red));
        const auto acceptance = acceptance_metric(source);
        out.field_wrapped("Acceptance", acceptance.text, acceptance.color);
    };

    const auto append_worker = [&](Builder& out) {
        if (!shares) return;
        out.section("Worker");
        out.field("Submitted", fmt_count(count_field(shares, "submitted")), text);
        out.field("Verified", fmt_count(count_field(shares, "verified_solutions")), teal);
        const auto queue_full = count_field(shares, "queue_full");
        if (queue_full && *queue_full)
            out.field("Queue full", fmt_count(queue_full), yellow);
        const auto stale_dropped = count_field(shares, "stale_dropped");
        if (stale_dropped && *stale_dropped)
            out.field("Stale dropped", fmt_count(stale_dropped), yellow);
        if (pool) {
            const auto pending = count_field(pool, "pending_submissions");
            if (pending && *pending) out.field("Pending", fmt_count(pending), overlay);
            if (const auto latency = number_field(pool, "last_share_round_trip_ms"))
                out.field("Latency", fmt_number(latency, 0, " ms"), overlay);
        }
    };

    if (b.width >= 60 && aggregate && shares) {
        Builder left(style::column_left_width(b.width), context.unicode);
        Builder right(style::column_right_width(b.width), context.unicode);
        append_session(left);
        append_worker(right);
        b.lines = join_columns(std::move(left.lines), std::move(right.lines), b.width);
    } else {
        append_session(b);
        append_worker(b);
    }

    auto* devices = yyjson_obj_get(worker, "devices");
    if (yyjson_is_arr(devices) && yyjson_arr_size(devices) > 1) {
        std::size_t index, max;
        yyjson_val* device;
        yyjson_arr_foreach(devices, index, max, device) {
            auto* device_shares = object_field(device, "shares");
            if (!device_shares) continue;
            b.section("GPU " + std::to_string(index) + dot(context.unicode) +
                      device_name(device, context.unicode));
            const auto accepted = count_field(device_shares, "accepted");
            const auto rejected = count_field(device_shares, "rejected");
            const auto stale = count_field(device_shares, "stale");
            const auto lost = count_field(device_shares, "lost");
            b.field("Accepted", fmt_count(accepted), semantic_count_color(accepted, green));
            b.field("Rejected", fmt_count(rejected), semantic_count_color(rejected, red));
            b.field("Stale", fmt_count(stale), semantic_count_color(stale, yellow));
            if (lost) b.field("Lost", fmt_count(lost), semantic_count_color(lost, red));
            const auto acceptance = acceptance_metric(device_shares);
            b.field_wrapped("Acceptance", acceptance.text, acceptance.color);
        }
    }
    b.blank();
    b.note("Acceptance = accepted / (accepted + rejected + stale); lost and pending are excluded.", overlay);
    b.note("Accepted shares are pool shares, not confirmed blocks.", overlay);
    return b.finish();
}

Block network_panel(yyjson_val* worker, yyjson_val* session, yyjson_val* watchdog,
                    yyjson_val* guardian, yyjson_val* node, yyjson_val* integrations,
                    bool envelope, const PanelContext& context) {
    (void)integrations;
    Builder b(context.width, context.unicode);
    bool candidates_available = false;

    const auto append_pool = [&](Builder& out) {
        out.section("Pool");
        if (auto* pool = object_field(worker, "pool")) {
            const auto state = text_field(pool, "state");
            out.field("State", friendly_state(state), friendly_state_color(state));
            if (const auto endpoint = count_field(pool, "endpoint_index"))
                out.field("Endpoint", *endpoint ? "#" + std::to_string(*endpoint + 1) : "Primary", overlay);
            out.field("Connections", fmt_count(count_field(pool, "connections")), text);
            if (const auto reconnects = count_field(pool, "reconnects"); reconnects && *reconnects)
                out.field("Reconnects", fmt_count(reconnects), yellow);
            if (const auto failovers = count_field(pool, "failovers"); failovers && *failovers)
                out.field("Failovers", fmt_count(failovers), yellow);
            if (const auto pending = count_field(pool, "pending_submissions"); pending && *pending)
                out.field("Pending", fmt_count(pending), overlay);
            if (const auto latency = number_field(pool, "last_share_round_trip_ms"))
                out.field("Latency", fmt_number(latency, 0, " ms"), overlay);
            for (const auto& [label, key] : std::initializer_list<std::pair<const char*, const char*>>{
                     {"Failures", "failures"}, {"Timeouts", "timeouts"},
                     {"Protocol", "protocol_errors"}, {"Auth", "authentication_failures"}}) {
                if (const auto value = count_field(pool, key); value && *value)
                    out.field(label, fmt_count(value), red);
            }
        } else {
            out.note("Waiting for pool telemetry.", overlay);
        }
    };

    const auto append_node = [&](Builder& out) {
        out.section("Node");
        if (!yyjson_is_obj(node) || !bool_field(node, "enabled")) {
            out.field("State", "Disabled", overlay);
            return;
        }
        const auto state = text_field(node, "state");
        out.field("State", friendly_state(state), friendly_state_color(state));
        const auto height = count_field(node, "height");
        if (height) out.field("Height", fmt_count(height), text);
        if (const auto target = count_field(node, "target_height"); target && height && *target != *height)
            out.field("Target", fmt_count(target), overlay);
        if (auto* peers = object_field(node, "peers"))
            out.field("Peers", fmt_count(count_field(peers, "outgoing")) + " out" + dot(context.unicode) +
                fmt_count(count_field(peers, "incoming")) + " in", text);
        if (auto* net = object_field(node, "network")) {
            const auto nettype = text_field(net, "nettype");
            const auto version = text_field(net, "version");
            if (!nettype.empty() || !version.empty())
                out.field("Network", (nettype.empty() ? "Swap" : nettype) +
                    (version.empty() ? "" : dot(context.unicode) + version), overlay);
        }
        if (auto* blocks = object_field(node, "blocks")) {
            if (auto* accepted = object_field(blocks, "node_accepted"))
                out.field("Blocks seen", fmt_count(count_field(accepted, "observed_total")), text);
            if (auto* candidates = object_field(blocks, "candidates")) {
                bool available = false;
                const auto text = candidate_text(candidates, available);
                candidates_available = candidates_available || available;
                out.field_wrapped("Candidates", text, candidate_color(candidates, available));
            } else {
                out.field("Candidates", "Unavailable", overlay);
            }
        }
        if (const auto failures = count_field(node, "consecutive_failures"); failures && *failures)
            out.field("Node failures", fmt_count(failures), red);
    };

    const auto append_protection = [&](Builder& out) {
        out.section("Protection");
        if (yyjson_is_obj(guardian)) {
            const auto state = text_field(guardian, "state");
            const auto text = friendly_guardian(state, text_field(guardian, "reason"));
            out.field_wrapped("Guardian", text, friendly_state_color(state));
        } else {
            out.field("Guardian", context.guardian_enabled ? "Unavailable" : "Disabled",
                      context.guardian_enabled ? yellow : overlay);
        }
        if (yyjson_is_obj(guardian)) {
            if (auto* vram = object_field(guardian, "vram_protection"); vram) {
                const auto state = text_field(vram, "state");
                const auto mode = text_field(vram, "mode");
                const auto reason = text_field(vram, "reason");
                const auto limit = count_field(vram, "limit_c");
                std::string label;
                std::string_view tone = yellow;
                if (state == "armed") {
                    label = "Armed";
                    if (limit && *limit) label += " " + std::to_string(*limit) + " C";
                    if (!mode.empty()) label += " (" + mode + ")";
                    tone = green;
                } else if (state == "checking") {
                    label = "Checking";
                } else {
                    label = state.empty() ? "Unavailable" : state;
                    if (!reason.empty()) label += " (" + reason + ")";
                }
                out.field_wrapped("VRAM guard", label, tone);
            }
        }
        if (auto* health = object_field(worker, "productive_health"); health) {
            const auto state = text_field(health, "state");
            const auto label = state == "recovery_required" ? "Recovery required" :
                state == "recovery_failed" ? "Recovery failed" :
                state == "degraded" ? "Degraded" : state == "recovering" ? "Recovering" :
                state == "mining" ? "Mining" : "Starting";
            out.field("Productive", label, state == "recovery_required" || state == "recovery_failed" ? red : state == "mining" ? green : yellow);
            const auto retries = count_field(health, "solver_retries");
            const auto fallbacks = count_field(health, "solver_fallbacks");
            if ((retries && *retries) || (fallbacks && *fallbacks))
                out.field("Solver retries", fmt_count(retries) + " / " + fmt_count(fallbacks) + " recovered", yellow);
        }
        if (yyjson_is_obj(watchdog)) {
            const bool enabled = bool_field(watchdog, "enabled");
            out.field("Watchdog", enabled ? "On" : "Off", enabled ? green : overlay);
            if (const auto restarts = count_field(watchdog, "restarts"); restarts && *restarts)
                out.field("Restarts", fmt_count(restarts), yellow);
            if (const auto hangs = count_field(watchdog, "hangs"); hangs && *hangs)
                out.field("Hangs", fmt_count(hangs), red);
        } else {
            out.field("Watchdog", context.watchdog_enabled ? "Unavailable" : "Disabled",
                      context.watchdog_enabled ? yellow : overlay);
        }
    };

    const auto append_session = [&](Builder& out) {
        if (!envelope || !session) return;
        out.section("Session");
        const auto state = text_field(session, "state");
        out.field("Session", friendly_state(state), friendly_state_color(state));
        if (has_bool_field(session, "worker_active")) {
            const bool active = bool_field(session, "worker_active");
            out.field("Worker", active ? "Active" : "Inactive", active ? green : yellow);
        }
        if (has_bool_field(session, "worker_fresh") && !bool_field(session, "worker_fresh"))
            out.field("Worker data", "Stale", yellow);
    };

    if (b.width >= 84) {
        Builder left(style::column_left_width(b.width), context.unicode);
        Builder right(style::column_right_width(b.width), context.unicode);
        append_pool(left);
        append_node(left);
        append_protection(right);
        if (envelope && session) {
            right.blank();
            append_session(right);
        }
        b.lines = join_columns(std::move(left.lines), std::move(right.lines), b.width);
    } else {
        append_pool(b);
        append_node(b);
        append_protection(b);
        append_session(b);
    }
    if (!context.compact && !context.guardian_directory.empty()) {
        b.blank();
        b.field_wrapped("Guardian diagnostics", context.guardian_directory, overlay);
    }
    b.blank();
    b.note(candidates_available
               ? "Accepted shares are pool shares; candidate counts are reported by the node read-only interface."
               : "Accepted shares are not blocks; block candidates are unavailable.",
           overlay);
    return b.finish();
}

Block engine_panel(yyjson_val* worker, const PanelContext& context) {
    (void)worker;
    Builder b(context.width, context.unicode);
    const auto append_config = [&](Builder& out) {
        out.section("Configuration");
        out.field("Engine", friendly_engine(context.engine), text);
        out.field("Status", "Qualified", green);
        out.field("Profile", context.profile.empty() ? "default" : context.profile, text);
        out.field("Layout", context.memory_layout.empty() ? "Auto" : context.memory_layout, overlay);
        if (context.cpu_workers) out.field("CPU workers", std::to_string(context.cpu_workers), text);
    };
    const auto append_runtime = [&](Builder& out) {
        out.section("Runtime");
        out.field("Tuning", "Fixed", overlay);
        out.field("Fallback", "Disabled", overlay);
        out.field("Statistics", context.persistent_stats ? "On" : "Off",
                  context.persistent_stats ? green : overlay);
        out.field("History", context.history_enabled ? "On" : "Off",
                  context.history_enabled ? green : overlay);
    };
    if (b.width >= 72) {
        Builder left(style::column_left_width(b.width), context.unicode);
        Builder right(style::column_right_width(b.width), context.unicode);
        append_config(left);
        append_runtime(right);
        b.lines = join_columns(std::move(left.lines), std::move(right.lines), b.width);
    } else {
        append_config(b);
        append_runtime(b);
    }
    b.blank();
    b.note("Only SCH1-64K is implemented in this build.", overlay);
    return b.finish();
}

struct Shortcut { char key; std::string label; std::string state; };
void shortcuts(Builder& b, const std::vector<Shortcut>& items) {
    const bool two_columns = b.width >= 56;
    const auto column = two_columns ? style::column_left_width(b.width) + 2 : 0u;
    for (std::size_t i = 0; i < items.size(); i += two_columns ? 2 : 1) {
        auto make = [&](const Shortcut& item) {
            Line line{{"  ", text}, {std::string(1, item.key), mauve}, {"  ", text}, {item.label, text}};
            if (!item.state.empty()) {
                line.push_back({"  ", text});
                line.push_back({item.state, item.state == "On" ? green :
                    item.state == "Unavailable" ? yellow : overlay});
            }
            return line;
        };
        if (two_columns && i + 1 < items.size())
            b.add(join_lines(make(items[i]), make(items[i + 1]), column));
        else
            b.add(make(items[i]));
    }
}

Block help_panel(const PanelContext& context) {
    Builder b(context.width, context.unicode);
    b.section("Panels");
    std::vector<Shortcut> panel_keys;
    panel_keys.push_back({'H', "Performance", ""});
    panel_keys.push_back({'G', "GPU details", ""});
    panel_keys.push_back({'E', "Energy", ""});
    panel_keys.push_back({'S', "Shares", ""});
    panel_keys.push_back({'N', "Network", ""});
    panel_keys.push_back({'T', "Engine", ""});
    shortcuts(b, panel_keys);
    b.section("Console");
    std::vector<Shortcut> console_keys;
    console_keys.push_back({'A', "Accepted shares", on_off(context.accepted_notifications)});
    console_keys.push_back({'J', "New jobs", on_off(context.job_notifications)});
    console_keys.push_back({'V', "Verbosity " + context.verbosity, ""});
    console_keys.push_back({'C', "Display " + std::string(context.compact ? "compact" : "detailed"), ""});
    shortcuts(b, console_keys);
    b.section("Session");
    std::vector<Shortcut> session_keys;
    session_keys.push_back({'P', "Pause", context.supervised ? "" : "Unavailable"});
    session_keys.push_back({'R', "Resume", context.supervised ? "" : "Unavailable"});
    session_keys.push_back({'Q', "Quit", ""});
    session_keys.push_back({'?', "Help", ""});
    shortcuts(b, session_keys);
    b.note("Keys are case-insensitive. Panels scroll; the console stays line-oriented.");
    b.note("Pause/resume requires watchdog supervision.", yellow);
    b.note("Resume never overrides thermal or safety pauses.", yellow);
    b.note("Accepted shares are pool shares, not confirmed blocks.", overlay);
    return b.finish();
}
} // namespace

std::string render_panel_text(char key, std::string_view telemetry_json,
                              const PanelContext& context, const Options& options) {
    return style::flatten(render_panel(key, telemetry_json, context, options));
}

style::Block render_panel(char key, std::string_view telemetry_json,
                          const PanelContext& context, const Options&) {
    const char upper = key >= 'a' && key <= 'z' ? static_cast<char>(key - ('a' - 'A')) : key;
    if (upper == '?') return help_panel(context);
    std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> doc(
        telemetry_json.empty() ? nullptr : yyjson_read(telemetry_json.data(), telemetry_json.size(), 0),
        yyjson_doc_free);
    yyjson_val* root = doc ? yyjson_doc_get_root(doc.get()) : nullptr;
    const bool envelope = yyjson_is_obj(root) && yyjson_obj_get(root, "worker") &&
        yyjson_obj_get(root, "session");
    yyjson_val* worker = nullptr;
    yyjson_val* session = nullptr;
    yyjson_val* watchdog = nullptr;
    yyjson_val* guardian = nullptr;
    yyjson_val* node = nullptr;
    yyjson_val* integrations = nullptr;
    if (envelope) {
        session = yyjson_obj_get(root, "session");
        watchdog = yyjson_obj_get(root, "watchdog");
        guardian = yyjson_obj_get(root, "guardian");
        node = yyjson_obj_get(root, "node");
        integrations = yyjson_obj_get(root, "integrations");
        auto* value = yyjson_obj_get(root, "worker");
        if (yyjson_is_obj(value)) worker = value;
    } else if (yyjson_is_obj(root) && !yyjson_obj_get(root, "session")) {
        worker = root;
    }
    switch (upper) {
    case 'H': return performance_panel(worker, session, envelope, context);
    case 'G': return gpu_panel(worker, guardian, context);
    case 'E': return energy_panel(worker, session, envelope, context);
    case 'S': return shares_panel(worker, session, envelope, context);
    case 'N': return network_panel(worker, session, watchdog, guardian, node, integrations, envelope, context);
    case 'T': return engine_panel(worker, context);
    default: {
        Builder b(context.width, context.unicode);
        b.note("Unknown command. Press ? for help.", yellow);
        return b.finish();
    }
    }
}
} // namespace tst::console
