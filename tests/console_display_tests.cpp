// SPDX-License-Identifier: GPL-3.0-or-later
#include "pool_display.hpp"
#include "console_style.hpp"
#include "console_panels.hpp"
#include "setup_wizard.hpp"
#include "diagnostics.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace tst::console;
namespace {
int checks = 0;
void check(bool ok, const char* why) { ++checks; if (!ok) throw std::runtime_error(why); }
bool contains_colored(std::string_view text, std::string_view rgb,
                      std::string_view needle) {
    const std::string span = "\033[38;2;" + std::string(rgb) + "m" +
                             std::string(needle) + "\033[0m";
    return text.find(span) != std::string_view::npos;
}
bool line_contains_both(std::string_view text, std::string_view first,
                        std::string_view second) {
    std::size_t start = 0;
    while (start <= text.size()) {
        const auto end = text.find('\n', start);
        const auto line = text.substr(
            start, end == std::string_view::npos ? std::string_view::npos : end - start);
        if (line.find(first) != std::string_view::npos &&
            line.find(second) != std::string_view::npos)
            return true;
        if (end == std::string_view::npos) break;
        start = end + 1;
    }
    return false;
}
void set_columns(const std::string& value) {
#ifndef _WIN32
    if (value.empty()) unsetenv("COLUMNS"); else setenv("COLUMNS", value.c_str(), 1);
#else
    _putenv_s("COLUMNS", value.c_str());
#endif
}
std::string capture(const std::function<void()>& function) {
    std::ostringstream buffer;
    auto* previous = std::cerr.rdbuf(buffer.rdbuf());
    try { function(); } catch (...) {
        std::cerr.rdbuf(previous);
        throw;
    }
    std::cerr.rdbuf(previous);
    return buffer.str();
}
std::size_t max_line_width(const std::string& text) {
    std::size_t maximum = 0, current = 0;
    for (const unsigned char c : text) {
        if (c == '\n') { maximum = std::max(maximum, current); current = 0; }
        else if ((c & 0xC0) != 0x80) ++current;
    }
    return std::max(maximum, current);
}
tst::observatory::Snapshot snapshot(unsigned count, bool stale = false) {
    tst::observatory::Snapshot s;
    s.sampled_unix_ms = 20000;
    s.rolling_seconds = 10.0;
    s.useful.rolling = 100.0;
    s.useful.cumulative = 50.0;
    s.guardian_state = "armed";
    s.guardian_reason = "thermal_ok";
    s.exit_reason = "duration_limit";
    s.mining.elapsed_ms = 60000;
    s.mining.statistics.accepted = 3;
    s.mining.statistics.rejected = 1;
    s.mining.statistics.remote_stale = 1;
    s.mining.statistics.lost_submissions = 1;
    s.mining.statistics.useful_graphs_completed = 500;
    s.mining.statistics.share_latency_ms = 42;
    const std::vector<std::string> states{"active", "paused", "recovering", "unavailable",
                                           "quarantined", "active", "active", "active"};
    for (unsigned i = count; i > 0; --i) {
        const unsigned index = i - 1;
        tst::observatory::DeviceSample sample;
        sample.identity.id = "gpu-" + std::to_string(index);
        sample.identity.name = "Board " + std::to_string(index);
        sample.identity.architecture = "sm_86";
        sample.identity.backend = "cuda";
        sample.identity.engine = "sch1-64k";
        sample.identity.layout = "12G";
        sample.identity.state = states[index % states.size()];
        sample.state = states[index % states.size()];
        sample.guardian_state = sample.state == "active" ? "armed" : "paused";
        sample.guardian_reason = sample.state == "active" ? "" : "core_hot";
        sample.sampled_unix_ms = (stale && index == 1) ? 1000 : 20000;
        sample.board.temperature = 65.0 + index;
        sample.board.watts = 200.0 + index;
        sample.board.utilization = 90.0;
        sample.board.core_mhz = 1900.0;
        sample.board.memory_mhz = 9500.0;
        sample.board.used_gib = 2.0;
        sample.board.total_gib = 12.0;
        sample.board.joules = 36000.0;
        sample.board.fan_speed_percent = 75.0 + static_cast<double>(index);
        sample.board.fan_count = 1;
        tst::console::FanSample fan;
        fan.index = 0;
        fan.speed_percent = sample.board.fan_speed_percent;
        fan.speed_rpm = 2140.0;
        fan.target_percent = 80.0;
        fan.control_policy = "automatic";
        sample.board.fans = {fan};
        sample.useful.rolling = 100.0 / count;
        sample.useful.cumulative = 50.0 / count;
        sample.solver.rolling = 110.0 / count;
        sample.useful_graphs_per_joule = 0.125;
        sample.solver_completed = 100 + index;
        sample.useful_completed = 90 + index;
        auto distribute = [&](std::uint64_t total) {
            const auto base = total / count;
            return base + (index == count - 1 ? total % count : 0);
        };
        sample.accepted = distribute(3);
        sample.rejected = distribute(1);
        sample.stale = distribute(1);
        if (index == 0 && count > 1) {
            sample.board.temperature.reset();
            sample.board.watts.reset();
            sample.board.joules.reset();
            sample.useful.rolling.reset();
            sample.useful.rolling.reset();
            sample.useful_graphs_per_joule.reset();
            sample.state = "unavailable";
        }
        s.devices.push_back(sample);
    }
    return s;
}
Options options() {
    Options o;
    o.output = "human";
    o.color = "never";
    o.unicode = "never";
    o.summary_interval_ms = 60000;
    o.compact = false;
    return o;
}

tst::observatory::Snapshot preview_snapshot(unsigned count, bool exit, std::string_view scenario = {}) {
    tst::observatory::Snapshot s;
    s.sampled_unix_ms = 20000;
    s.rolling_seconds = 10.0;
    s.guardian_state = "armed";
    s.exit_reason = exit ? "duration_limit" : "";
    s.mining.elapsed_ms = exit ? 7384000 : 10000;
    s.mining.statistics.accepted = 459;
    s.mining.statistics.useful_graphs_completed = 11324;
    s.mining.statistics.share_latency_ms = 11;
    for (unsigned i = 0; i < count; ++i) {
        tst::observatory::DeviceSample d;
        d.identity.name = "NVIDIA GeForce RTX 3080";
        d.identity.architecture = "sm_86";
        d.identity.engine = "sch1-64k";
        d.identity.layout = "12G";
        d.identity.id = "gpu-" + std::to_string(i);
        d.state = "active";
        d.guardian_state = "armed";
        d.sampled_unix_ms = 20000;
        d.board.temperature = 61.0 + i;
        d.board.hotspot_c = 72.0 + i;
        d.board.memory_c = 68.0 + i;
        d.board.memory_junction_c = 78.0 + i;
        d.board.hotspot_delta_c = 11.0;
        d.board.watts = 341.0 + 4.0 * i;
        d.board.core_mhz = 1815.0;
        d.board.memory_mhz = 9601.0;
        d.board.used_gib = 8.8;
        d.board.total_gib = 12.0;
        d.board.joules = 4779.3;
        d.board.fan_speed_percent = 75.0;
        d.board.fan_count = 2;
        for (unsigned fan_index = 0; fan_index < 2; ++fan_index) {
            tst::console::FanSample fan;
            fan.index = fan_index;
            fan.speed_percent = 75.0;
            fan.speed_rpm = fan_index == 0 ? 2140.0 : 2105.0;
            fan.target_percent = 80.0;
            fan.control_policy = "automatic";
            d.board.fans.push_back(fan);
        }
        d.board.energy_coverage = 1.0;
        d.useful.rolling = 15.68;
        d.useful.cumulative = 15.11;
        d.useful_graphs_per_joule = 0.046;
        const auto base_share = 459u / count;
        d.accepted = base_share + (i == count - 1 ? 459u % count : 0);
        d.rejected = 0;
        d.stale = 0;
        s.devices.push_back(d);
    }
    if (scenario == "missing") {
        for (auto& d : s.devices) {
            d.board.hotspot_c.reset();
            d.board.memory_c.reset();
            d.board.memory_junction_c.reset();
            d.board.hotspot_delta_c.reset();
        }
    } else if (scenario == "partial") {
        if (!s.devices.empty()) {
            s.devices[0].board.joules.reset();
            s.devices[0].board.energy_source = "";
            s.devices[0].board.energy_coverage = 0.0;
        }
        for (std::size_t i = 1; i < s.devices.size(); ++i) {
            s.devices[i].board.estimated_energy = true;
            s.devices[i].board.energy_source = "integrated_power";
            s.devices[i].board.energy_coverage = 0.5;
        }
    } else if (scenario == "thermal") {
        s.guardian_state = "paused";
        s.guardian_reason = "core_hot";
        for (auto& d : s.devices) {
            d.state = "paused";
            d.guardian_state = "paused";
            d.guardian_reason = "core_hot";
            d.board.temperature = 86.0;
            d.board.hotspot_c = 98.0;
            d.board.thermal_throttle = true;
        }
    } else if (scenario == "recovery") {
        for (auto& d : s.devices) {
            d.state = "recovering";
            d.guardian_state = "armed";
            d.guardian_reason.clear();
        }
    }
    if (count == 1) {
        s.useful.rolling = 15.68;
        s.useful.cumulative = 15.11;
    } else {
        s.useful.rolling = 15.68 * count;
        s.useful.cumulative = 15.11 * count;
    }
    return s;
}
std::string render(const tst::observatory::Snapshot& s, Options o = options()) {
    return capture([&] {
        Display display(o, Startup{}, true);
        display.stats(s);
    });
}

std::string render_sequence(const std::vector<tst::observatory::Snapshot>& snapshots,
                            Options o = options()) {
    return capture([&] {
        Display display(o, Startup{}, true);
        for (const auto& s : snapshots) {
            display.stats(s);
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    });
}
}

std::string preview_envelope(unsigned count, std::string_view scenario = {}) {
    const bool missing = scenario == "missing";
    const bool partial = scenario == "partial";
    const bool thermal = scenario == "thermal";
    const bool recovery = scenario == "recovery";
    const bool owner = scenario == "owner";
    const bool fans = scenario == "fans" || owner;
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const double aggregate_energy = partial ? 174336.2 / 2.0 : 174336.2;
    std::ostringstream out;
    out << R"({"schema_version":1,"session":{"state":")" << (thermal ? "paused" : recovery ? "recovering" : "running")
        << R"(","exit_reason":null,"uptime_seconds":559.5,
      "worker_active":true,"worker_fresh":true,"aggregate":{"useful_graphs_per_second":14.478,
      "solver_graphs_per_second":14.478,"useful_completed_graphs":3850,"solver_completed_graphs":3850,
      "accepted":248,"rejected":0,"stale":0,"lost":0,"submissions":248,
      "board_energy_joules":)" << aggregate_energy
        << R"(,"energy_joules":)" << aggregate_energy
        << R"(,"energy_complete":)" << (partial ? "false" : "true")
        << R"(,"energy_coverage":")" << (partial ? "partial" : "complete")
        << R"(","energy_source":"estimated","energy_measured_joules":null,
      "energy_estimated_joules":)" << aggregate_energy
        << R"(,"energy_attempts":2,"missing_energy_attempts":)" << (partial ? 1 : 0)
        << R"(,"energy_active_joules":)" << (partial ? "null" : "120000")
        << R"(,"energy_inactive_joules":)" << (partial ? "null" : "54336.2")
        << R"(,"energy_average_power_w":311.6,"energy_average_power_source":")"
        << (partial ? "sampled_power_partial_coverage" : "complete_session_energy")
        << R"(","energy_daily_projection_kwh":7.48,"session_graphs_per_joule":)"
        << (partial ? "null" : "0.0221")
        << R"(,"session_joules_per_graph":)" << (partial ? "null" : "45.282")
        << R"(,"session_graphs_per_kj":)" << (partial ? "null" : "22.08")
        << R"(,"session_graphs_per_kwh":)" << (partial ? "null" : "79499") << R"(}},
      "watchdog":{"enabled":true,"restarts":)" << (recovery ? 1 : 0) << R"(,"hangs":0},
      "guardian":{"state":")" << (thermal ? "paused" : "armed")
        << R"(","reason":)" << (thermal ? R"("core_hot")" : "null")
        << R"(,"performance_degraded":false},
      "worker":{"throughput":{"rolling_seconds":10.0,"useful":{"rolling_graphs_per_second":15.68,
      "cumulative_graphs_per_second":14.478,"completed":3850},"solver":{"rolling_graphs_per_second":15.68,
      "cumulative_graphs_per_second":14.478,"completed":3850}},"graphs_started":3856,
      "graph_counts":{"started":3856,"completed":3850,"useful_current_job":3850,
      "stale_completed":0,"discarded":6},
      "job_switch":{"replacements":1,"dropped_graphs":6,"superseded_completed_graphs":0,
      "trim_seconds":0.02,"search_seconds":0.01,"recovery_seconds":0.03},
      "shares":{"accepted":248,"rejected":0,"stale":0,"lost":0,"submitted":248,"verified_solutions":248,
      "stale_dropped":0,"queue_full":0},
      "pool":{"state":"active","endpoint_index":0,"connections":1,"reconnects":0,"failovers":0,
      "failures":0,"timeouts":0,"protocol_errors":0,"authentication_failures":0,"pending_submissions":0,
      "last_share_round_trip_ms":11},
      "boards":{"power_watts":342.2,"power_session_average_w":)" << (330.0 * count)
        << R"(,"power_rolling_average_w":)" << (343.0 * count)
        << R"(,"power_p95_w":)" << (345.0 * count)
        << R"(,"energy_joules":)" << aggregate_energy
        << R"(,"rolling_useful_graphs_per_joule":0.0461,
      "rolling_useful_graphs_per_kwh":165960,"energy_source":"estimated"},
      "devices":[)";
    for (unsigned i = 0; i < count; ++i) {
        if (i) out << ',';
        const bool device_missing_energy = partial && i == 0;
        const auto state = thermal ? "paused" : recovery ? "recovering" : "active";
        const auto guardian_state = thermal ? "paused" : "armed";
        const auto guardian_reason = thermal ? R"("core_hot")" : "null";
        out << R"({"id":"gpu-)" << i << R"(","pci":"0000:0a:00.0","backend":"cuda",
        "name":"NVIDIA GeForce RTX 3080","architecture":"sm_86","layout":"12G","engine":"sch1-64k",
        "state":")" << state << R"(","guardian_state":")" << guardian_state
            << R"(","guardian_reason":)" << guardian_reason
            << R"(,"sampled_unix_ms":)" << now_ms
            << R"(,"power_watts":)" << (342.0 + 4.0 * i)
            << R"(,"power_instantaneous_w":329,"power_driver_average_w":340,"power_session_average_w":330,"power_peak_w":343,"power_p95_w":341,"enforced_power_limit_w":350)"
            << R"(,"availability":"available","core_temperature_c":)" << (thermal ? 86.0 : 60.0 + i)
            << R"(,"slowdown_temperature_c":93,"memory_max_temperature_c":105)";
        if (!missing) {
            out << R"(,"hotspot_temperature_c":)" << (thermal ? 98.0 : 72.0 + i)
                << R"(,"hotspot_delta_c":11.0)";
            if (!owner) out << R"(,"memory_temperature_c":)" << (68.0 + i);
            out << R"(,"memory_junction_temperature_c":)" << (owner ? 88.0 : 78.0 + i);
        }
        out << R"(,"utilization_percent":100,"core_clock_mhz":1815,"memory_clock_mhz":9601,
        "memory_used_gib":8.8,"memory_total_gib":12.0)";
        if (thermal) out << R"(,"thermal_throttle":true,"power_throttle":false)";
        if (owner) out << R"(,"thermal_throttle":false,"power_throttle":true,"advanced_thermal":{"state":"available"},"sensor_status":{"memory_temperature":{"validity":"unsupported"}})";
        if (!device_missing_energy) {
            out << R"(,"board_energy_joules":)" << (aggregate_energy / count)
                << R"(,"energy_source":")" << (partial ? "integrated_power" : "integrated_power")
                << R"(","energy_coverage_label":")" << (partial ? "partial" : "complete")
                << R"(","energy_coverage_pct":)" << (partial ? 50 : 100);
        } else {
            out << R"(,"energy_source":"unknown","energy_coverage_label":"unavailable")";
        }
        out << R"(,"rolling_useful_graphs_per_joule":0.0461,
        "rolling_useful_graphs_per_kwh":165960,"graph_counts":{"completed":)" << (3850u / count)
            << R"(,"useful_current_job":)" << (3850u / count)
            << R"(,"stale_completed":0,"discarded":)" << (6u / count)
            << R"(},"throughput":{"useful":{"rolling_graphs_per_second":15.68,
        "cumulative_graphs_per_second":14.478},"solver":{"rolling_graphs_per_second":15.68,
        "cumulative_graphs_per_second":14.478}},"shares":{"accepted":)" << (248u / count) << R"(,"rejected":0,"stale":0})";
        if (owner) {
            out << R"(,"fan_speed_percent":95,"fan_count":2,"fans":[
              {"fan_index":0,"speed_percent":95,"speed_rpm":1890,"target_percent":95,
               "control_policy":"manual","validity":"valid"},
              {"fan_index":1,"speed_percent":98,"speed_rpm":2923,"target_percent":98,
               "control_policy":"manual","validity":"valid"}])";
        } else if (fans) {
            out << R"(,"fan_speed_percent":42,"fan_count":2,"fans":[
              {"fan_index":0,"speed_percent":42,"speed_rpm":1850,"target_percent":45,
               "control_policy":"automatic","validity":"valid"},
              {"fan_index":1,"speed_percent":44,"speed_rpm":1910,"target_percent":45,
               "control_policy":"automatic","validity":"valid"}])";
        }
        if (missing) {
            out << R"(,"sensor_status":{"hotspot_temperature":{"validity":"unsupported"},
              "memory_temperature":{"validity":"unsupported"},
              "memory_junction_temperature":{"validity":"unsupported"}})";
        }
        out << '}';
    }
    out << R"(]},"node":{"schema_version":1,"enabled":true,"available":true,"fresh":true,"state":"synced",
      "height":16284854,"target_height":16284854,"difficulty":"0x2",
      "network":{"nettype":"mainnet","version":"3.4.1"},"peers":{"outgoing":3,"incoming":1},
      "blocks":{"candidates":{"status":"unavailable","reason":"no candidate API"},
      "node_accepted":{"observed_total":11,"reorgs":0},"observed":[]}},
      "integrations":{"pool":{"source":"miner_pool_connection","read_only_status_api":"unavailable",
      "note":"miner-observed only"},"block_semantics":{"block_candidates":"unavailable"}}})";
    return out.str();
}

std::string flatten_colored(const tst::console::style::Block& block, bool color) {
    std::string out;
    for (const auto& line : block) {
        for (const auto& span : line) out += tst::console::style::paint(span.text, span.rgb, color);
        out += '\n';
    }
    return out;
}

int main(int argc, char** argv) {
    try {
        if (argc >= 3 && std::string_view(argv[1]) == "--preview-events") {
            const unsigned width = static_cast<unsigned>(std::stoul(argv[2]));
            const bool ascii_preview = argc >= 4 && std::string_view(argv[3]) == "ascii";
            set_columns(std::to_string(width));
            auto o = options();
            o.color = ascii_preview ? "never" : "always";
            o.unicode = ascii_preview ? "never" : "always";
            o.accepted_notifications = true;
            o.job_notifications = true;
            const auto output = capture([&] {
                Display display(o, Startup{}, true);
                display.message("INFO", "Session live-production");
                display.message("CONSOLE", "Accepted shares On");
                display.event(R"({"event":"share_result","id":"454","outcome":"accepted","submit_ms":11})");
                display.event(R"({"event":"share_result","id":"455","outcome":"rejected","submit_ms":19,"message":"low difficulty"})");
                display.event(R"({"event":"job","height":16284342,"job_id":"1843","difficulty":1})");
                display.event(R"({"event":"reconnect","attempt":1,"backoff_ms":2000,"cause":"pool closed"})");
                display.event(R"({"event":"guardian","action":"pause","reason":"core_hot"})");
                display.event(R"({"event":"watchdog","action":"restart","restart":1,"backoff_ms":1000})");
                display.message("WARNING", "Guardian cooling; mining will resume automatically");
                display.message("ERROR", "GPU 0 telemetry is stale");
            });
            std::cout << output;
            return 0;
        }
        if (argc >= 4 && std::string_view(argv[1]) == "--preview-setup") {
            const std::string_view state(argv[2]);
            const unsigned width = static_cast<unsigned>(std::stoul(argv[3]));
            const bool ascii_preview = argc >= 5 && std::string_view(argv[4]) == "ascii";
            tst::wizard::Screen screen;
            screen.step = "STEP 1 OF 13";
            if (state == "welcome" || state == "compat" || state == "unsupported") {
                screen.title = "Welcome to TST Swap Miner";
                screen.body = {"A zero-fee Swap (XWP) Cuckaroo29s miner. This wizard only writes a configuration; it never starts mining, allocates a solver workspace or changes clocks, voltage, fans or power limits.",
                               "", "Enter: guided setup.   a: advanced defaults.   Esc: cancel."};
                const std::string gpu_driver = state == "compat"
                    ? "Detected RTX 3080 (total 12288 MiB · free 12000 MiB · reserved 512 MiB · usable 11488 MiB). CUDA driver API: CUDA 13.5 (API 13050). Kernel: Native sm_86. Compatibility: Eligible (compatible (native compiled sm_86 cubin; CUDA 13.5 (API 13050); release API baseline; physical qualification pending)). Physical qualification: pending (CUDA 13.5 / API 13050 is the release API baseline only; compatible but not physically qualified until a receipted GPU/OS/driver-release pairing is verified). Recommended layout: 12g."
                    : state == "unsupported"
                        ? "Driver unsupported: update or reinstall the official NVIDIA driver (a CUDA toolkit is not required). Automatic layout; GPU-dependent options stay limited."
                        : "Detected RTX 3080 12288 MiB. Recommended layout: 12g.";
                screen.fields = {{"GPU / driver", gpu_driver},
                                 {"Recommended layout", state == "unsupported" ? "auto" : "12g"},
                                 {"Mining config", "SCH1-64K (XWP) only; single GPU; automatic tuning unavailable."},
                                 {"Protections", "Guardian optional (thermal limits + watchdog); Observatory optional (loopback only)."},
                                 {"Advanced thermal", "Aurel optional, display-only, disabled by default; no NVIDIA library is bundled. The optional authenticated lightweight installer runs only with explicit consent, requires no root and makes no system changes."}};
                screen.note = "Configuration target: ~/.config/tst-swap-miner/config.json";
            } else if (state == "error") {
                screen.step = "STEP 2 OF 12";
                screen.title = "Primary mining pool";
                screen.body = {"Enter the host and port of your primary Swap pool."};
                screen.input = "https://pool.example";
                screen.error = "Use HOST:PORT without a scheme or path.";
                screen.hint = "Example: pool.example:3333  -  never include a URL scheme or credentials";
            } else if (state == "cancel") {
                screen.step = "CANCEL";
                screen.title = "Cancel setup?";
                screen.body = {"No configuration will be written. Existing files are left untouched.", "",
                               "y: cancel and exit    n: return to setup"};
                screen.footer = "n / Esc: continue  -  y: cancel";
            } else if (state == "cancelled") {
                screen.cancelled = true;
                screen.step = "CANCELLED";
                screen.title = "Setup cancelled";
                screen.body = {"No configuration was written.", "", "Existing files were left untouched."};
                screen.footer = "Press Enter to exit";
            } else if (state == "success") {
                screen.success = true;
                screen.step = "COMPLETE";
                screen.title = "Setup complete";
                screen.body = {"Configuration saved and validated.", ""};
                screen.fields = {{"File", "~/.config/tst-swap-miner/config.json"}, {"Profile", "default"},
                                 {"Start mining", "./tst-swap-miner --run --config \"~/.config/tst-swap-miner/config.json\" --profile \"default\""}};
                screen.note = "Mining never starts automatically. Run --diagnostics for a local health check.";
                screen.footer = "Press Enter to exit";
            } else if (state == "review") {
                screen.step = "STEP 12 OF 13";
                screen.title = "Review configuration";
                screen.fields = {{"Pool", "pool.example:3333  + backup"}, {"Login", "<redacted>"},
                                 {"Worker", "not set (x)"}, {"Layout", "auto"},
                                 {"Engine", "SCH1-64K (only implemented engine)"},
                                 {"Guardian", "enabled"}, {"Observatory", "127.0.0.1:9410"},
                                 {"Advanced thermal", "disabled (optional)"},
                                 {"Statistics", "persistent with history"}, {"Console", "compact"},
                                 {"Limits", "single GPU; automatic tuning unavailable"},
                                 {"Profile", "default"}, {"Save to", "~/.config/tst-swap-miner/config.json"}};
                screen.hint = "t: optional bounded pool connectivity check (no login, no shares)";
            } else {
                screen.title = "Setup";
            }
            std::cout << tst::wizard::render_screen(screen, width, !ascii_preview, !ascii_preview);
            return 0;
        }
        if (argc >= 4 && std::string_view(argv[1]) == "--preview-diagnostics") {
            const std::string_view state(argv[2]);
            const unsigned width = static_cast<unsigned>(std::stoul(argv[3]));
            const bool ascii_preview = argc >= 5 && std::string_view(argv[4]) == "ascii";
            tst::diagnostics::Report report;
            report.version = "2.3.0-early-access";
            report.build = "3dff389";
            report.platform = "Linux 6.8 x86_64";
            report.package_mode = "release package manifest";
            report.driver_available = state != "unsupported";
            report.groups = {
                {"Identity", {{"Version", "Mocha 2.3 (2.3.0-early-access)", "ok"},
                              {"Build identity", "3dff389", "info"},
                              {"Platform", "Linux 6.8 x86_64", "info"},
                              {"Package", "release package manifest", "ok"}}},
                {"Hardware", state == "unsupported"
                    ? std::vector<tst::diagnostics::Item>{
                          {"Driver API", "unavailable", "warn"},
                          {"Driver status", "driver_unavailable", "warn"},
                          {"Driver API version", "unknown (not measured)", "info"},
                          {"Driver API compatibility", "unsupported (driver API version not measured; requires an official NVIDIA R580+ driver with CUDA 13.x driver API, 13000 or newer)", "warn"},
                          {"Driver qualification", "unsupported", "warn"},
                          {"Physical qualification", "not applicable (driver unsupported)", "warn"},
                          {"Driver detail", "NVIDIA CUDA driver library is not available", "warn"},
                          {"Driver API target", "CUDA 13.x R580+ compatibility (API 13000 minimum; native cubins); PTX fallback requires API 13050+; physical qualification is separate; no CUDA toolkit required", "info"},
                          {"GPU", "no NVIDIA device detected", "info"}}
                    : std::vector<tst::diagnostics::Item>{
                          {"Driver API", "available", "ok"},
                          {"Driver status", "ready", "ok"},
                          {"Driver API version", "CUDA 13.5 (API 13050)", "ok"},
                          {"Driver release", "620.70.10", "info"},
                          {"Driver API compatibility", "compatible (CUDA 13.5 (API 13050); CUDA 13.x R580+ minor-version compatibility; not a physical qualification claim)", "ok"},
                          {"Driver qualification", "compatible; physical GPU/driver pairing qualification is separate", "info"},
                          {"Physical qualification", "pending (CUDA 13.5 / API 13050 is the release API baseline only; compatible but not physically qualified until a receipted GPU/OS/driver-release pairing is verified)", "info"},
                          {"Driver API target", "CUDA 13.x R580+ compatibility (API 13000 minimum; native cubins); PTX fallback requires API 13050+; physical qualification is separate; no CUDA toolkit required", "info"},
                          {"GPU 0", "RTX 3080 - sm_86 (Ampere) - 12288 MiB", "ok"},
                          {"GPU 0 engine", "SCH1-64K: native compiled sm_86 image; detection is not physical qualification", "info"},
                          {"GPU 0 multiprocessors", "68", "info"},
                          {"GPU UUIDs", "omitted by privacy policy", "info"}}},
                {"Engines and layouts", {{"SCH1-64K", "implemented", "ok"},
                                         {"Layout 12G", "solver present", "ok"},
                                         {"Layout 8G", "solver present", "ok"},
                                         {"CPU reference", "available (verification and tests only)", "ok"}}},
                {"Configuration", {{"Status", "valid", "ok"},
                                   {"Profile", "default", "info"},
                                   {"Pool endpoints", "1 endpoint(s) (values redacted)", "info"},
                                   {"Pool login", "set (redacted)", "info"},
                                   {"Guardian", "requested", "info"}}},
                {"Guardian and sensors", {{"Sensor backend", "NVML available", "ok"},
                                          {"Thermal coverage", "per-sensor availability is checked at session start; diagnostics never heats the board", "info"}}},
                {"Package integrity", {{"Manifest version", "2.3.0-early-access", "info"},
                                       {"Verification", "verified 9 file(s)", "ok"}}},
            };
            report.recommendations = state == "unsupported"
                ? std::vector<std::string>{"Install an official NVIDIA driver supporting the CUDA 13.5 driver API; a CUDA toolkit is not required."}
                : std::vector<std::string>{"No action required. Use --setup for a guided configuration.",
                                           "RTX 40-series builds exist but community verification is still pending."};
            report.redactions = {"wallet and pool login values", "worker credentials", "pool endpoint hostnames",
                                 "GPU UUIDs", "personal filesystem paths", "hostname and username",
                                 "environment variables"};
            std::cout << tst::diagnostics::render_human(report, width, !ascii_preview, !ascii_preview);
            return 0;
        }
        if (argc >= 2 && std::string_view(argv[1]) == "--benchmark-render") {
            const unsigned iterations = argc >= 3 ? static_cast<unsigned>(std::stoul(argv[2])) : 2000u;
            auto o = options();
            o.color = "always";
            o.unicode = "always";
            PanelContext context;
            context.engine = "sch1";
            context.profile = "live-production";
            context.memory_layout = "12G";
            context.cpu_workers = 3;
            context.interactive = true;
            context.supervised = true;
            context.persistent_stats = true;
            context.history_enabled = true;
            context.electricity_rate_per_kwh = 0.25;
            context.currency = "USD";
            context.width = 100;
            context.guardian_enabled = true;
            context.guardian_limits = {80, 95, 95};
            context.unicode = true;
            context.accepted_notifications = true;
            context.compact = false;
            context.verbosity = "normal";
            const std::string single = preview_envelope(1);
            const std::string multi = preview_envelope(2);
            for (const char key : {'H', 'G', 'E', 'S', 'N', 'T', '?'})
                (void)render_panel(key, single, context, o);
            volatile std::size_t sink = 0;
            const auto started = std::chrono::steady_clock::now();
            for (unsigned i = 0; i < iterations; ++i) {
                sink += render_panel('H', multi, context, o).size();
                sink += render_panel('G', multi, context, o).size();
                sink += render_panel('E', multi, context, o).size();
                sink += render_panel('S', multi, context, o).size();
                sink += render_panel('N', single, context, o).size();
                sink += render_panel('T', single, context, o).size();
                sink += render_panel('?', single, context, o).size();
            }
            const auto elapsed = std::chrono::duration<double, std::micro>(
                std::chrono::steady_clock::now() - started).count();
            std::cout << "BENCH " << iterations << " iterations, "
                      << (elapsed / (iterations * 7.0)) << " us/panel (sink "
                      << sink << ")\n";
            return 0;
        }
        if (argc >= 3 && std::string_view(argv[1]) == "--preview-panel") {
            if (argc < 4) throw std::runtime_error("usage: --preview-panel KEY WIDTH [single|multi|missing|partial|thermal|recovery|fans|owner] [ascii]");
            const char key = argv[2][0];
            const unsigned width = static_cast<unsigned>(std::stoul(argv[3]));
            std::string scenario = argc >= 5 && std::string_view(argv[4]) != "ascii"
                ? std::string(argv[4]) : std::string("single");
            const bool compact_preview = scenario.ends_with("-compact");
            if (compact_preview)
                scenario.resize(scenario.size() - std::string("-compact").size());
            const bool multi = scenario == "multi";
            const bool ascii_preview = argc >= 5 && std::string_view(argv[argc - 1]) == "ascii";
            set_columns(std::to_string(width));
            auto o = options();
            o.color = ascii_preview ? "never" : "always";
            o.unicode = ascii_preview ? "never" : "always";
            PanelContext context;
            context.engine = "sch1";
            context.profile = "live-production";
            context.memory_layout = "12G";
            context.cpu_workers = 3;
            context.interactive = true;
            context.supervised = true;
            context.persistent_stats = true;
            context.history_enabled = true;
            context.electricity_rate_per_kwh = 0.25;
            context.currency = "USD";
            context.width = width;
            context.guardian_enabled = true;
            context.guardian_limits = scenario == "owner" ? std::array<unsigned, 3>{80, 0, 0}
                                                        : std::array<unsigned, 3>{80, 95, 95};
            context.unicode = !ascii_preview;
            context.accepted_notifications = true;
            context.job_notifications = false;
            context.compact = compact_preview;
            context.verbosity = "normal";
            const unsigned count = (scenario == "multi" || scenario == "partial") ? 2u : 1u;
            const std::string envelope_scenario = (scenario == "single" || scenario == "multi")
                ? std::string{} : scenario;
            std::cout << flatten_colored(render_panel(key, preview_envelope(count, envelope_scenario), context, o),
                                         !ascii_preview);
            return 0;
        }
        // TST-UI-001R3 gallery fixtures: shared dashboard with Guardian limits and
        // nonzero energy. KIND: multi-hot | multi-warn | multi-ok | exit-lost | exit-limit,
        // optionally suffixed "-compact".
        if (argc >= 4 && std::string_view(argv[1]) == "--preview-dashboard") {
            std::string kind(argv[2]);
            const unsigned width = static_cast<unsigned>(std::stoul(argv[3]));
            const bool compact_preview = kind.ends_with("-compact");
            if (compact_preview) kind.resize(kind.size() - std::string("-compact").size());
            set_columns(std::to_string(width));
            tst::console::Startup st;
            st.pool = "pool.example:14650";
            st.worker = "rig7";
            st.guardian_state = "Armed";
            st.guardian_limits = {80, 95, 95};
            st.guardian_memory_junction_limit_c = 95;
            st.guardian_hysteresis_c = 5;
            const bool is_exit = kind.starts_with("exit");
            auto snapshot = preview_snapshot(kind.starts_with("multi") ? 2u : 1u, is_exit);
            snapshot.mining.pool_state = tst::stratum::PoolState::active;
            if (kind.starts_with("multi")) {
                snapshot.devices[0].board.joules = 7200.0;   // 2.00 Wh
                snapshot.devices[1].board.joules = 1800.0;   // 0.50 Wh
                snapshot.devices[0].board.temperature =
                    kind == "multi-hot" ? 85.0 : kind == "multi-warn" ? 76.0 : 62.0;
                snapshot.devices[1].board.temperature = 61.0;
            }
            if (kind == "exit-lost") snapshot.exit_reason = "device_lost";
            if (kind == "exit-limit") snapshot.exit_reason = "duration_limit";
            std::cout << flatten_colored(
                render_dashboard(snapshot, st, is_exit, width, true, compact_preview), true);
            return 0;
        }
        if (argc >= 3 && std::string_view(argv[1]) == "--preview-sequence") {
            if (argc < 4 || argc > 5)
                throw std::runtime_error("usage: --preview-sequence KIND WIDTH [COUNT]");
            const std::string_view kind(argv[2]);
            const unsigned width = static_cast<unsigned>(std::stoul(argv[3]));
            set_columns(std::to_string(width));
            auto o = options();
            const bool ascii_preview = std::getenv("TST_PREVIEW_ASCII") != nullptr;
            o.color = ascii_preview ? "never" : "always";
            o.unicode = ascii_preview ? "never" : "always";
            std::string scenario;
            if (kind.find("missing") != std::string_view::npos) scenario = "missing";
            else if (kind.find("partial") != std::string_view::npos) scenario = "partial";
            else if (kind.find("thermal") != std::string_view::npos) scenario = "thermal";
            else if (kind.find("recovery") != std::string_view::npos) scenario = "recovery";
            o.compact = kind.find("compact") != std::string_view::npos;
            const unsigned count = argc >= 5 ? static_cast<unsigned>(std::stoul(argv[4]))
                : (kind.starts_with("multi") ? 2u : 1u);
            auto present = preview_snapshot(count, false, scenario);
            present.mining.elapsed_ms = 10000;
            auto missing_efficiency = present;
            for (auto& device : missing_efficiency.devices)
                device.useful_graphs_per_joule.reset();
            std::cout << render_sequence({present, missing_efficiency, present}, o);
            return 0;
        }
        if (argc >= 2 && std::string_view(argv[1]) == "--preview") {
            if (argc < 4 || argc > 5)
                throw std::runtime_error("usage: --preview KIND WIDTH [COUNT]");
            const std::string_view kind(argv[2]);
            const unsigned width = static_cast<unsigned>(std::stoul(argv[3]));
            set_columns(std::to_string(width));
            auto o = options();
            const bool ascii_preview = std::getenv("TST_PREVIEW_ASCII") != nullptr;
            o.color = ascii_preview ? "never" : "always";
            o.unicode = ascii_preview ? "never" : "always";
            if (kind == "banner") {
                tst::console::Startup startup;
                startup.engine = "SWAP / CUCKAROO29S / SCH1-64K";
                startup.pool = "pool.example:14650";
                startup.worker = "rtx3080";
                startup.cpu_workers = 3;
                startup.profile = "default";
                startup.config_path = "~/.config/tst-swap-miner/config.json";
                startup.config_summary =
                    "profile: default (~/.config/tst-swap-miner/config.json) | login=<redacted> | "
                    "password=<redacted> | console detailed | guardian armed | stats on";
                startup.memory_layout = "12G";
                startup.guardian_state = "Armed";
                startup.guardian_detail = "core 80 C, hotspot 95 C, memory 95 C";
                startup.gpu = "NVIDIA GeForce RTX 3080";
                startup.architecture = "sm_86";
                startup.observatory_state = "127.0.0.1:9410";
                startup.advanced_thermal_state = "Disabled (optional)";
                startup.driver_compatibility =
                    "compatible (CUDA 13.5 (API 13050); CUDA 13.x R580+ minor-version compatibility; not a physical qualification claim)";
                startup.qualification =
                    "detected sm_86 native image; physical qualification not established";
                const auto banner = capture([&] {
                    tst::console::Display display(o, startup, false);
                    display.device({"NVIDIA GeForce RTX 3080", "sm_86", "0000:0a:00.0", "12G",
                                    "cuda", "gpu-0", "sch1-64k"});
                    std::this_thread::sleep_for(std::chrono::milliseconds(30));
                });
                std::cout << banner;
                return 0;
            }
            std::string scenario;
            if (kind.find("missing") != std::string_view::npos) scenario = "missing";
            else if (kind.find("partial") != std::string_view::npos) scenario = "partial";
            else if (kind.find("thermal") != std::string_view::npos) scenario = "thermal";
            else if (kind.find("recovery") != std::string_view::npos) scenario = "recovery";
            const bool compact = kind.find("compact") != std::string_view::npos;
            const bool exit = kind.find("summary") != std::string_view::npos;
            const unsigned count = argc >= 5 ? static_cast<unsigned>(std::stoul(argv[4]))
                : (kind.starts_with("multi") ? 2u : 1u);
            auto s = preview_snapshot(count, exit, scenario);
            if (!exit) s.mining.elapsed_ms = 10000;
            o.compact = compact;
            std::cout << render(s, o);
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--example") {
            set_columns("120");
            PanelContext context;
            context.engine = "sch1";
            context.profile = "simulated";
            context.interactive = true;
            context.supervised = true;
            std::cout << "# SIMULATED N-device console output (no multi-GPU mining is implemented)\n"
                      << render(snapshot(4, true), options())
                      << "\n# HELP PANEL\n"
                      << render_panel_text('?', "", context, options()) << "\n";
            return 0;
        }
        set_columns("120");
        for (const unsigned count : {1u, 2u, 4u, 8u}) {
            const auto s = snapshot(count, true);
            const auto output = render(s);
            if (count == 1)
                check(output.find("GPU 0") == std::string::npos, "single GPU has no redundant device index");
            else {
                const std::string device_count = std::to_string(count) + " GPUs";
                check(output.find("Devices") != std::string::npos &&
                      output.find(device_count) != std::string::npos,
                      "multi-GPU aggregate summary");
            }
            check(output.find("Guardian") != std::string::npos &&
                  (output.find("Armed") != std::string::npos || output.find("Paused") != std::string::npos),
                  "guardian protection state");
            check(output.find("SCH1-64K") != std::string::npos, "per-device engine");
            check(output.find(" C") != std::string::npos, "per-device temperatures");
            check(output.find("Shares") != std::string::npos, "share statistics");
            check(output.find("EXIT") != std::string::npos, "session summary");
            if (count > 1) {
                check(output.find("Board 0") < output.find("Board 1"), "stable device ordering");
                check(output.find("N/A") != std::string::npos, "missing measurements remain N/A");
                check(output.find("(stale)") != std::string::npos, "stale telemetry marked");
                if (count == 8) {
                    check(output.find("Recovering") != std::string::npos, "recovering device state");
                    check(output.find("Quarantined") != std::string::npos, "quarantined device state");
                    check(output.find("Paused") != std::string::npos, "paused device state");
                    check(output.find("Unavailable") != std::string::npos, "unavailable device state");
                }
            }
            if (count == 1)
                check(output.find("GPU 0") == std::string::npos, "single GPU omits redundant device index");
            else
                for (unsigned i = 0; i < count; ++i)
                    check(output.find("GPU " + std::to_string(i)) != std::string::npos, "per-device index");
        }
        const auto first_timestamp_line = [](const std::string& text, const std::string& needle) {
            auto position = text.find(needle);
            while (position != std::string::npos) {
                auto start = text.rfind('\n', position);
                start = start == std::string::npos ? 0 : start + 1;
                if (start + 8 < text.size() && text[start + 2] == ':' && text[start + 5] == ':')
                    return true;
                position = text.find(needle, position + 1);
            }
            return false;
        };
        const auto no_dangling_separator = [](const std::string& text) {
            for (std::size_t start = 0; start <= text.size();) {
                const auto end = text.find('\n', start);
                auto line = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                while (!line.empty() && line.back() == ' ') line.pop_back();
                if (line.ends_with("\u00b7") || line.ends_with("|")) return false;
                if (end == std::string::npos) break;
                start = end + 1;
            }
            return true;
        };
        for (const unsigned width : {32u, 40u, 60u, 80u, 120u}) {
            set_columns(std::to_string(width));
            for (const unsigned count : {1u, 2u}) {
                const auto mobile = render(preview_snapshot(count, false), options());
                check(max_line_width(mobile) <= width, "routine line exceeds width");
                check(first_timestamp_line(mobile, "GPU 0"), "routine line missing timestamp");
                check(no_dangling_separator(mobile), "routine line has a dangling separator");
                check(mobile.find("61 C  VRAM 78 C") != std::string::npos,
                      "routine line missing paired core and VRAM junction temperatures");
                if (count == 2)
                    check(mobile.find("VRAM 79 C") != std::string::npos,
                          "routine line missing second GPU junction temperature");
                auto missing_junction = preview_snapshot(count, false);
                for (auto& device : missing_junction.devices) device.board.memory_junction_c.reset();
                const auto missing = render(missing_junction, options());
                check(missing.find("61 C") != std::string::npos &&
                      missing.find("VRAM N/A") != std::string::npos,
                      "missing junction must report VRAM N/A while preserving core temperature");
                if (count == 1)
                    check(mobile.find("ALL") == std::string::npos, "single-GPU routine has aggregate row");
                else
                    check(mobile.find("GPU 1") != std::string::npos && mobile.find("ALL") != std::string::npos,
                          "multi-GPU routine missing per-device or aggregate row");
            }
            for (const unsigned count : {1u, 2u, 4u, 8u}) {
                const auto summary = render(preview_snapshot(count, true), options());
                check(max_line_width(summary) <= width, "summary line exceeds width");
                if (count > 1)
                    check(summary.find("Devices") != std::string::npos &&
                          summary.find("GPU " + std::to_string(count - 1)) != std::string::npos,
                          "multi-GPU shutdown summary missing per-device or aggregate result");
            }
        }
        for (const unsigned width : {32u, 40u, 60u, 80u, 120u}) {
            set_columns(std::to_string(width));
            for (const auto* scenario : {"missing", "partial", "thermal", "recovery"}) {
                const unsigned count = std::string_view(scenario) == "partial" ? 2u : 1u;
                const auto routine = render(preview_snapshot(count, false, scenario), options());
                const auto shutdown = render(preview_snapshot(count, true, scenario), options());
                check(max_line_width(routine) <= width, "scenario routine exceeds width");
                check(max_line_width(shutdown) <= width, "scenario summary exceeds width");
            }
            auto compact_scenario = options();
            compact_scenario.compact = true;
            for (const bool exit : {false, true}) {
                const auto rendered = render(preview_snapshot(2, exit, "partial"), compact_scenario);
                check(max_line_width(rendered) <= width, "compact scenario exceeds width");
            }
        }
        set_columns("80");
        auto compact_single = options();
        compact_single.compact = true;
        const auto compact_routine_single = render(preview_snapshot(1, false), compact_single);
        check(compact_routine_single.find("ALL") == std::string::npos,
              "compact single-GPU routine has redundant aggregate row");
        check(compact_routine_single.find("GPU 0") != std::string::npos &&
              first_timestamp_line(compact_routine_single, "GPU 0"),
              "compact single-GPU routine missing timestamp or identity");
        const auto compact_routine_multi = render(preview_snapshot(4, false), compact_single);
        check(compact_routine_multi.find("GPU 0") != std::string::npos &&
              compact_routine_multi.find("GPU 3") != std::string::npos &&
              compact_routine_multi.find("ALL") != std::string::npos,
              "compact multi-GPU routine missing individual or aggregate rows");
        const auto compact_summary_single = render(preview_snapshot(1, true), compact_single);
        check(compact_summary_single.find("Shares") != std::string::npos &&
              compact_summary_single.find("Efficiency") != std::string::npos &&
              compact_summary_single.find("Energy") != std::string::npos &&
              compact_summary_single.find("Current rate") != std::string::npos,
              "compact shutdown summary missing required session statistics");
        // TST-UI-001: structured session/performance dashboard for periodic and
        // shutdown summaries; single-GPU has seven upper and three lower rows.
        {
            set_columns("100");
            auto summary_options = options();
            summary_options.summary_interval_ms = 1000;
            summary_options.compact = true;
            auto periodic = preview_snapshot(1, false);
            periodic.mining.pool_state = tst::stratum::PoolState::active;
            tst::console::Startup startup;
            startup.pool = "pool.example:14650";
            startup.worker = "rig1";
            const auto output = capture([&] {
                tst::console::Display display(summary_options, startup, true);
                display.stats(periodic);
            });
            check(output.find("TST Swap Miner") != std::string::npos &&
                  output.find("Mining") != std::string::npos,
                  "periodic dashboard missing product identity or mining state");
            check(output.find("EXIT") == std::string::npos,
                  "periodic dashboard used EXIT state");
            for (const auto* label : {"Session", "Performance", "Uptime", "Device", "Engine",
                                      "Layout", "Guardian", "Core", "VRAM", "Current rate",
                                      "Average rate", "Graphs", "Efficiency", "Power", "Energy",
                                      "Fan", "Shares", "Accepted", "Rejected", "Stale",
                                      "Connection", "Pool", "Endpoint", "Worker"})
                check(output.find(label) != std::string::npos,
                      "structured session dashboard missing section or field");
            check(line_contains_both(output, "Uptime", "00:00:10") &&
                  line_contains_both(output, "Current rate", "15.68 g/s") &&
                  line_contains_both(output, "Average rate", "15.11 g/s") &&
                  line_contains_both(output, "Graphs", "11,324") &&
                  line_contains_both(output, "Efficiency", "0.046 g/J") &&
                  line_contains_both(output, "Power", "341 W") &&
                  line_contains_both(output, "Energy", "1.33 Wh") &&
                  line_contains_both(output, "Fan", "75%") &&
                  line_contains_both(output, "Accepted", "459") &&
                  line_contains_both(output, "Pool", "Connected") &&
                  line_contains_both(output, "Endpoint", "pool.example:14650") &&
                  line_contains_both(output, "Worker", "rig1"),
                  "structured session dashboard field mismatch");
            check(output.find("GPU Board Energy") == std::string::npos &&
                  output.find("Rate N/A") == std::string::npos &&
                  output.find("avg 15.11") == std::string::npos,
                  "structured session dashboard retained prose summary fragments");
            // Seven upper rows in each column and three lower rows in each.
            std::istringstream rows(output);
            std::vector<std::string> lines;
            for (std::string row; std::getline(rows, row);) lines.push_back(row);
            auto find_line = [&](std::string_view needle) {
                for (std::size_t i = 0; i < lines.size(); ++i)
                    if (lines[i].find(needle) != std::string::npos) return i;
                return lines.size();
            };
            const auto upper = find_line("-- Session");
            const auto lower = find_line("-- Shares");
            auto end = lines.size();
            for (std::size_t i = lower; i < lines.size(); ++i)
                if (!lines[i].empty() &&
                    lines[i].find_first_not_of('-') == std::string::npos) {
                    end = i;
                    break;
                }
            check(upper < lower && lower < end, "summary section geometry malformed");
            check(lower - upper == 9u, "upper columns are not seven rows");
            check(end - lower == 4u, "lower columns are not three rows");
            // R2: compact preserves R1 geometry; detailed adds diagnostics and
            // H/Overview reuses the same renderer as periodic summaries.
            auto detailed_options = options();
            detailed_options.summary_interval_ms = 1000;
            const auto compact_dashboard = flatten_colored(
                tst::console::render_dashboard(periodic, startup, false, 100, false, true), false);
            const auto detailed_dashboard = flatten_colored(
                tst::console::render_dashboard(periodic, startup, false, 100, false, false), false);
            check(compact_dashboard.find("Throughput diagnostics") == std::string::npos &&
                  compact_dashboard.find("Job diagnostics") == std::string::npos &&
                  detailed_dashboard.find("Throughput diagnostics") != std::string::npos &&
                  detailed_dashboard.find("Job diagnostics") != std::string::npos,
                  "dashboard compact/detailed diagnostic density mismatch");
            for (const bool compact_mode : {true, false}) {
                auto parity_options = options();
                parity_options.summary_interval_ms = 1000;
                parity_options.compact = compact_mode;
                const auto periodic_output = capture([&] {
                    tst::console::Display display(parity_options, startup, true);
                    display.stats(periodic);
                });
                const auto manual_output = capture([&] {
                    tst::console::Display display(parity_options, startup, true);
                    display.stats(periodic);
                    display.dashboard();
                });
                check(manual_output == periodic_output + periodic_output,
                      "H/Overview output differs from periodic dashboard");
            }
        }
        // TST-UI-001: temperature colors follow configured Guardian thresholds
        // and availability, never a universal fixed band.
        {
            set_columns("100");
            auto colored = options();
            colored.color = "always";
            colored.unicode = "always";
            tst::console::Startup startup;
            startup.guardian_state = "Armed";
            startup.guardian_limits = {80, 95, 95};
            startup.guardian_memory_junction_limit_c = 95;
            startup.guardian_hysteresis_c = 5;
            const auto render_threshold = [&](tst::observatory::Snapshot s,
                                              const tst::console::Startup& st) {
                return capture([&] {
                    tst::console::Display display(colored, st, true);
                    display.stats(s);
                });
            };
            auto s = preview_snapshot(1, true);
            s.devices[0].board.temperature = 61.0;
            s.devices[0].board.memory_junction_c = 78.0;
            auto out = render_threshold(s, startup);
            check(contains_colored(out, style::green, "61°C") &&
                  contains_colored(out, style::green, "78°C"),
                  "below Guardian warning band did not render healthy green");
            s.devices[0].board.temperature = 76.0;
            s.devices[0].board.memory_junction_c = 90.0;
            out = render_threshold(s, startup);
            check(contains_colored(out, style::yellow, "76°C") &&
                  contains_colored(out, style::yellow, "90°C"),
                  "Guardian warning band did not render yellow");
            s.devices[0].board.temperature = 80.0;
            s.devices[0].board.memory_junction_c = 95.0;
            out = render_threshold(s, startup);
            check(contains_colored(out, style::red, "80°C") &&
                  contains_colored(out, style::red, "95°C"),
                  "Guardian threshold reading did not render red");
            auto no_threshold = startup;
            no_threshold.guardian_limits = {};
            no_threshold.guardian_memory_junction_limit_c = 0;
            out = render_threshold(s, no_threshold);
            check(contains_colored(out, style::text, "80°C") &&
                  contains_colored(out, style::text, "95°C") &&
                  !contains_colored(out, style::red, "80°C"),
                  "temperature used arbitrary color without an applicable Guardian threshold");
            s.devices[0].board.temperature.reset();
            out = render_threshold(s, startup);
            check(contains_colored(out, style::yellow, "N/A"),
                  "unavailable temperature telemetry did not render explicitly");

            tst::console::PanelContext context;
            context.width = 100;
            context.unicode = true;
            context.guardian_enabled = true;
            context.guardian_limits = {80, 95, 95};
            context.guardian_memory_junction_limit_c = 95;
            context.guardian_hysteresis_c = 5;
            const auto gpu_panel = flatten_colored(
                render_panel('G', preview_envelope(1, "thermal"), context, options()), true);
            check(contains_colored(gpu_panel, style::red, "86°C") &&
                  contains_colored(gpu_panel, style::red, "98°C"),
                  "GPU panel temperature color ignored Guardian thresholds");
        }

        // TST-UI-001R3 (AUDIT-001 H-2): per-device and aggregate Energy use the same
        // unit. Nonzero, distinct fixtures: 7200 J = 2.00 Wh and 1800 J = 0.50 Wh.
        {
            const auto energy_values = [](const std::string& text) {
                std::vector<double> values;
                const std::regex pattern(R"(Energy +([0-9]+\.[0-9]{2}) Wh)");
                for (auto it = std::sregex_iterator(text.begin(), text.end(), pattern);
                     it != std::sregex_iterator(); ++it)
                    values.push_back(std::stod((*it)[1]));
                return values;
            };
            tst::console::Startup st;
            st.guardian_limits = {80, 95, 95};
            st.guardian_memory_junction_limit_c = 95;
            auto multi = preview_snapshot(2, false);
            multi.devices[0].board.joules = 7200.0;
            multi.devices[1].board.joules = 1800.0;
            for (const bool compact_mode : {true, false}) {
                const auto plain = flatten_colored(
                    render_dashboard(multi, st, false, 100, true, compact_mode), false);
                const auto values = energy_values(plain);
                check(values.size() == 3u, "R3: expected aggregate plus two device Energy rows");
                check(std::abs(values[0] - 2.50) < 0.006, "R3: aggregate Energy is not 2.50 Wh");
                check((std::abs(values[1] - 2.00) < 0.006 && std::abs(values[2] - 0.50) < 0.006) ||
                      (std::abs(values[1] - 0.50) < 0.006 && std::abs(values[2] - 2.00) < 0.006),
                      "R3: per-device Energy is not joules/3600 (expected 2.00 and 0.50 Wh)");
                check(std::abs(values[0] - (values[1] + values[2])) < 0.011,
                      "R3: aggregate Energy differs from the sum of device Energy");
                check(plain.find("7200") == std::string::npos &&
                      plain.find("1800.00") == std::string::npos,
                      "R3: raw joules leaked into a Wh field");
            }
            auto single = preview_snapshot(1, false);
            single.devices[0].board.joules = 3600.0;
            const auto single_plain = flatten_colored(
                render_dashboard(single, st, false, 100, true, true), false);
            check(std::regex_search(single_plain, std::regex(R"(Energy +1\.00 Wh)")),
                  "R3: 3600 J single-GPU Energy is not 1.00 Wh");
            // The JSON overview path (supervised H) obeys the same invariant on the
            // canonical two-device envelope (nonzero board_energy_joules).
            tst::console::PanelContext json_context;
            json_context.width = 100;
            json_context.unicode = true;
            json_context.compact = false;
            const auto json_h = flatten_colored(
                render_panel('H', preview_envelope(2), json_context, options()), false);
            const auto json_values = energy_values(json_h);
            check(json_values.size() == 3u && json_values[0] > 1.0 &&
                  std::abs(json_values[0] - (json_values[1] + json_values[2])) < 0.011,
                  "R3: JSON overview Energy aggregate differs from the device sum");
        }

        // TST-UI-001R3 (AUDIT-001 M-2): the multi-GPU aggregate Core range follows the
        // Guardian core limit (red at/above, yellow in the hysteresis band, green below,
        // neutral text without an applicable limit).
        {
            tst::console::Startup st;
            st.guardian_state = "Armed";
            st.guardian_limits = {80, 95, 95};
            st.guardian_memory_junction_limit_c = 95;
            st.guardian_hysteresis_c = 5;
            const auto aggregate_core = [&](double hot, double cool, const tst::console::Startup& startup) {
                auto s = preview_snapshot(2, false);
                s.devices[0].board.temperature = hot;
                s.devices[1].board.temperature = cool;
                return flatten_colored(render_dashboard(s, startup, false, 100, true, true), true);
            };
            auto out = aggregate_core(85.0, 60.0, st);
            check(contains_colored(out, style::red, "60–85°C"),
                  "R3: aggregate Core above the Guardian limit is not red");
            check(contains_colored(out, style::red, "85°C"),
                  "R3: per-device Core above the Guardian limit is not red");
            out = aggregate_core(80.0, 60.0, st);
            check(contains_colored(out, style::red, "60–80°C"),
                  "R3: aggregate Core exactly at the Guardian limit is not red");
            out = aggregate_core(76.0, 60.0, st);
            check(contains_colored(out, style::yellow, "60–76°C"),
                  "R3: aggregate Core in the hysteresis band is not yellow");
            out = aggregate_core(62.0, 61.0, st);
            check(contains_colored(out, style::green, "61–62°C"),
                  "R3: aggregate Core below the warning band is not green");
            auto none = st;
            none.guardian_limits = {};
            out = aggregate_core(85.0, 60.0, none);
            check(contains_colored(out, style::text, "60–85°C"),
                  "R3: aggregate Core without a Guardian limit is not neutral text");
        }

        // TST-UI-001R3 (AUDIT-001 L-2): failure-like exit reasons are red; normal limits
        // remain neutral.
        {
            tst::console::Startup st;
            for (const char* reason : {"device_lost", "gpu_lost", "reconnect_limit",
                                       "authentication_failed", "internal_error"}) {
                auto s = preview_snapshot(1, true);
                s.exit_reason = reason;
                const auto out = flatten_colored(render_dashboard(s, st, true, 100, true, true), true);
                check(contains_colored(out, style::red, reason), "R3: failure-like exit reason is not red");
            }
            for (const char* reason : {"duration_limit", "graph_limit", "submission_limit", "user_interrupt"}) {
                auto s = preview_snapshot(1, true);
                s.exit_reason = reason;
                const auto out = flatten_colored(render_dashboard(s, st, true, 100, true, true), true);
                check(contains_colored(out, style::overlay, reason) &&
                      !contains_colored(out, style::red, reason),
                      "R3: normal exit reason is not neutral");
            }
        }

        // TST-UI-001R3 (AUDIT-001 L-3, L-4): the JSON overview never presents the session
        // average as the current rate, shows N/A for unknown uptime, and carries the
        // configured endpoint/worker when the caller provides them.
        {
            const std::string sparse =
                R"({"worker":{"throughput":{"useful":{"cumulative_graphs_per_second":14.5}},"devices":[]},)"
                R"("session":{"aggregate":{"useful_graphs_per_second":14.5}}})";
            const auto snapshot = snapshot_from_telemetry_json(sparse);
            check(snapshot.has_value(), "R3: sparse telemetry JSON did not parse");
            const auto plain = flatten_colored(
                render_dashboard(*snapshot, tst::console::Startup{}, false, 100, true, true), false);
            check(std::regex_search(plain, std::regex(R"(Current rate +N/A)")),
                  "R3: missing rolling rate did not render N/A");
            check(std::regex_search(plain, std::regex(R"(Average rate +14\.50 g/s)")),
                  "R3: session average rate missing");
            check(std::regex_search(plain, std::regex(R"(Uptime +N/A)")),
                  "R3: unknown uptime did not render N/A");
            const std::string known =
                R"({"worker":{"devices":[]},"session":{"uptime_seconds":75}})";
            const auto known_snapshot = snapshot_from_telemetry_json(known);
            check(known_snapshot.has_value(), "R3: uptime telemetry JSON did not parse");
            const auto known_plain = flatten_colored(
                render_dashboard(*known_snapshot, tst::console::Startup{}, false, 100, true, true), false);
            check(std::regex_search(known_plain, std::regex(R"(Uptime +00:01:15)")),
                  "R3: known uptime not rendered");
            tst::console::PanelContext context;
            context.width = 100;
            context.unicode = true;
            context.endpoint = "pool.example:14650";
            context.worker = "rig7";
            const auto h = flatten_colored(
                render_panel('H', preview_envelope(1), context, options()), false);
            check(std::regex_search(h, std::regex(R"(Endpoint +pool\.example:14650)")) &&
                  std::regex_search(h, std::regex(R"(Worker +rig7)")),
                  "R3: H overview ignored PanelContext endpoint/worker");
        }

        // MOCHA-008-R1: stable routine layouts, consecutive samples and explicit N/A.
        {
            const auto timestamped = [](std::string_view row) {
                return row.size() >= 8 && row[2] == ':' && row[5] == ':';
            };
            const auto line_groups = [&](const std::string& text) {
                std::vector<std::size_t> groups;
                std::istringstream rows(text);
                for (std::string row; std::getline(rows, row);) {
                    if (!row.empty() && row.back() == '\r') row.pop_back();
                    if (timestamped(row)) groups.push_back(1);
                    else if (!groups.empty() && !row.empty()) ++groups.back();
                }
                return groups;
            };
            const auto same_group_sizes = [](const std::vector<std::size_t>& groups,
                                             std::size_t per_sample) {
                if (per_sample == 0 || groups.size() % per_sample != 0) return false;
                const auto expected = groups.front();
                for (std::size_t i = 0; i < groups.size(); ++i)
                    if (groups[i] != groups[i % per_sample]) return false;
                return expected > 0;
            };
            for (const unsigned width : {76u, 80u, 100u, 120u}) {
                set_columns(std::to_string(width));
                auto present = preview_snapshot(1, false);
                present.mining.elapsed_ms = 10000;
                auto missing_efficiency = present;
                for (auto& device : missing_efficiency.devices)
                    device.useful_graphs_per_joule.reset();
                auto compact_options = options();
                compact_options.compact = true;

                const auto detailed = render_sequence({present, missing_efficiency, present}, options());
                const auto detailed_groups = line_groups(detailed);
                check(max_line_width(detailed) <= width,
                      "consecutive detailed routine exceeds width");
                check(detailed_groups.size() == 3,
                      "consecutive detailed continuation repeated a timestamp");
                check(same_group_sizes(detailed_groups, 3),
                      "detailed routine reflowed when efficiency fluctuated");
                check(detailed.find("Eff N/A") != std::string::npos &&
                      detailed.find("0.046 g/J") != std::string::npos,
                      "detailed routine did not report intermittent efficiency honestly");
                if (width >= 100)
                    check(detailed.find("avg 15.11 g/s") != std::string::npos,
                          "detailed routine omitted session average at permitted width");
                else
                    check(detailed.find("avg ") == std::string::npos,
                          "detailed routine included session average at narrow width");

                const auto compact_sequence =
                    render_sequence({present, missing_efficiency, present}, compact_options);
                const auto compact_groups = line_groups(compact_sequence);
                check(max_line_width(compact_sequence) <= width,
                      "consecutive compact routine exceeds width");
                check(compact_groups == std::vector<std::size_t>{1, 1, 1},
                      "compact routine did not stay on one line per sample");
                check(compact_sequence.find("RTX 3080") != std::string::npos &&
                      compact_sequence.find("15.68 g/s") != std::string::npos &&
                      compact_sequence.find("Core 61 C  VRAM 78 C") != std::string::npos &&
                      compact_sequence.find("Fan 75%") != std::string::npos,
                      "compact routine omitted required fields");
                check(compact_sequence.find("341 W") == std::string::npos &&
                      compact_sequence.find("g/J") == std::string::npos &&
                      compact_sequence.find("avg ") == std::string::npos,
                      "compact routine included power, efficiency or average");
                check(compact_sequence.find("N/A") == std::string::npos,
                      "compact routine rendered unavailable efficiency it does not display");
                if (width == 80) {
                    auto coloured = options();
                    coloured.color = "always";
                    coloured.unicode = "always";
                    check(render(present, coloured).find("\033[38;2;") != std::string::npos,
                          "routine semantic ANSI colour missing");
                    const auto ascii = render(present, options());
                    for (const char c : ascii)
                        check(static_cast<unsigned char>(c) < 128,
                              "routine ASCII fallback contains high bytes");
                    check(ascii.find(" | ") != std::string::npos,
                          "routine ASCII fallback missing pipe separator");
                }
            }

            set_columns("80");
            auto multi = preview_snapshot(2, false);
            multi.mining.elapsed_ms = 10000;
            auto compact_options = options();
            compact_options.compact = true;
            const auto compact_multi = render(multi, compact_options);
            check(compact_multi.find("GPU 0") != std::string::npos &&
                  compact_multi.find("GPU 1") != std::string::npos &&
                  compact_multi.find("ALL") != std::string::npos &&
                  compact_multi.find("31.36 g/s") != std::string::npos,
                  "compact multi-GPU routine lost attribution or aggregate rate");
            check(compact_multi.find("686 W") == std::string::npos &&
                  compact_multi.find("g/J") == std::string::npos,
                  "compact multi-GPU ALL row retained power or efficiency");
            const auto detailed_multi = render(multi, options());
            check(detailed_multi.find("GPU 0") != std::string::npos &&
                  detailed_multi.find("GPU 1") != std::string::npos &&
                  detailed_multi.find("ALL") != std::string::npos &&
                  detailed_multi.find("686 W") != std::string::npos &&
                  detailed_multi.find("g/J") != std::string::npos,
                  "detailed multi-GPU routine lost attribution, power or efficiency");

            set_columns("120");
            auto unavailable = preview_snapshot(1, false);
            unavailable.mining.elapsed_ms = 10000;
            auto& device = unavailable.devices[0];
            device.board.watts.reset();
            device.board.temperature.reset();
            device.board.memory_junction_c.reset();
            device.board.fan_speed_percent.reset();
            device.board.fans.clear();
            device.board.fan_count.reset();
            device.useful.rolling.reset();
            device.useful.cumulative.reset();
            device.useful_graphs_per_joule.reset();
            const auto unavailable_detailed = render(unavailable, options());
            for (const auto* label : {"Rate N/A", "Power N/A", "Core N/A",
                                      "VRAM N/A", "Fan N/A", "Eff N/A", "avg N/A"})
                check(unavailable_detailed.find(label) != std::string::npos,
                      "routine omitted explicit unavailable value");
            set_columns("100");
            const auto unavailable_compact = render(unavailable, compact_options);
            check(unavailable_compact.find("Rate N/A") != std::string::npos &&
                  unavailable_compact.find("Core N/A") != std::string::npos &&
                  unavailable_compact.find("VRAM N/A") != std::string::npos &&
                  unavailable_compact.find("Fan N/A") != std::string::npos,
                  "compact routine omitted explicit unavailable displayed fields");
            check(unavailable_compact.find("Power N/A") == std::string::npos &&
                  unavailable_compact.find("Eff N/A") == std::string::npos &&
                  unavailable_compact.find("avg N/A") == std::string::npos,
                  "compact routine displayed unavailable fields it must omit");

            set_columns("120");
            auto zeros = preview_snapshot(1, false);
            zeros.mining.elapsed_ms = 10000;
            zeros.devices[0].board.watts = 0.0;
            zeros.devices[0].board.temperature = 0.0;
            zeros.devices[0].board.memory_junction_c = 0.0;
            zeros.devices[0].board.fan_speed_percent = 0.0;
            zeros.devices[0].board.fans.clear();
            zeros.devices[0].board.fan_count = 1;
            zeros.devices[0].useful.rolling = 0.0;
            zeros.devices[0].useful.cumulative = 0.0;
            zeros.devices[0].useful_graphs_per_joule = 0.0;
            const auto genuine_zeros = render(zeros, options());
            check(genuine_zeros.find("N/A") == std::string::npos &&
                  genuine_zeros.find("0 W") != std::string::npos &&
                  genuine_zeros.find("Core 0 C") != std::string::npos &&
                  genuine_zeros.find("VRAM 0 C") != std::string::npos &&
                  genuine_zeros.find("Fan 0%") != std::string::npos &&
                  genuine_zeros.find("0.00 g/s") != std::string::npos &&
                  genuine_zeros.find("0.000 g/J") != std::string::npos &&
                  genuine_zeros.find("avg 0.00 g/s") != std::string::npos,
                  "routine fabricated N/A for genuine zero measurements");
        }
        const auto partial_summary = render(preview_snapshot(2, true, "partial"), options());
        check(partial_summary.find("Wh partial") != std::string::npos &&
              partial_summary.find("1/2") != std::string::npos,
              "partial board-energy coverage was not reported honestly");
        const auto thermal_summary = render(preview_snapshot(1, true, "thermal"), options());
        check(thermal_summary.find("Paused") != std::string::npos &&
              thermal_summary.find("core_hot") != std::string::npos,
              "thermal pause state missing from shutdown summary");
        const auto recovery_summary = render(preview_snapshot(1, true, "recovery"), options());
        check(recovery_summary.find("Recovering") != std::string::npos,
              "worker recovery state missing from shutdown summary");
        {
            const auto multi_summary = render(snapshot(2, true), options());
            const auto aggregate = multi_summary.substr(0,
                multi_summary.find("GPU 0") == std::string::npos
                    ? multi_summary.size() : multi_summary.find("GPU 0"));
            check(aggregate.find("Efficiency") != std::string::npos &&
                  aggregate.find("N/A") != std::string::npos &&
                  aggregate.find("g/J") == std::string::npos,
                  "aggregate efficiency fabricated when measurements are unavailable");
        }
        check(tst::console::style::terminal_title_sequence("TST Swap Miner") ==
                  "\x1b]0;TST Swap Miner\a",
              "terminal title sequence does not carry the canonical product name");
        {
            const auto banner_startup = [&] {
                tst::console::Startup startup;
                startup.engine = "SWAP / CUCKAROO29S / SCH1-64K";
                startup.pool = "pool.example:14650";
                startup.worker = "rtx3080";
                startup.cpu_workers = 3;
                startup.profile = "default";
                startup.config_summary =
                    "profile: default (~/.config/tst-swap-miner/config.json) | login=<redacted> | "
                    "password=<redacted> | console detailed | guardian armed | stats on";
                startup.memory_layout = "12G";
                startup.guardian_state = "Armed";
                startup.observatory_state = "Off";
                startup.advanced_thermal_state = "Disabled (optional)";
                startup.driver_compatibility =
                    "compatible (CUDA 13.5 (API 13050); CUDA 13.x R580+ minor-version compatibility; not a physical qualification claim)";
                startup.qualification =
                    "detected sm_86 native image; physical qualification not established";
                return startup;
            }();
            auto banner_options = options();
            set_columns("80");
            const auto banner = capture([&] {
                Display display(banner_options, banner_startup, false);
                display.device({"NVIDIA GeForce RTX 3080", "sm_86", "0000:0a:00.0", "12G",
                                "cuda", "gpu-0", "sch1-64k"});
                std::this_thread::sleep_for(std::chrono::milliseconds(30));
            });
            for (const auto* phrase : {"TST Swap Miner", "Mocha 2.3", "profile: default", "login=<redacted>",
                                       "password=<redacted>", "Driver", "compatible", "Physical",
                                       "not established", "Guardian", "Armed",
                                       "Observatory", "disabled", "Aurel", "dev fee 0%",
                                       "waiting for the first pool job", "GPU initialized"}) {
                check(banner.find(phrase) != std::string::npos,
                      "startup summary missing structured field");
            }
            check(banner.find("not a physical qualification claim") == std::string::npos &&
                  banner.find("CUDA 13.x R580+ minor-version") == std::string::npos,
                  "startup summary repeats the long compatibility explanation");
            check(banner.find("Pool connected") == std::string::npos &&
                  banner.find("Mining started") == std::string::npos,
                  "startup summary claimed readiness before the first pool job");
            check(max_line_width(banner) <= 80, "startup summary exceeds terminal width");
            {
                // BRAND-001: compact TST mark shown once, with name and version, and its fallbacks.
                const auto count = [](const std::string& text, std::string_view needle) {
                    std::size_t found = 0;
                    for (auto at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) ++found;
                    return found;
                };
                const auto render = [&](const char* columns, const char* unicode_mode) {
                    auto o = banner_options;
                    o.unicode = unicode_mode;
                    set_columns(columns);
                    return capture([&] {
                        Display display(o, banner_startup, false);
                        display.device({"NVIDIA GeForce RTX 3080", "sm_86", "0000:0a:00.0", "12G",
                                        "cuda", "gpu-0", "sch1-64k"});
                        std::this_thread::sleep_for(std::chrono::milliseconds(30));
                    });
                };
                const std::string mark_top = "▀▀█▀▀ █▀▀▀  ▀▀█▀▀";
                const auto wide = render("100", "always");
                check(count(wide, mark_top) == 1, "wide startup does not show the TST mark exactly once");
                check(wide.find("version 2.3.0-early-access") != std::string::npos &&
                      wide.find("TST Swap Miner") != std::string::npos, "wide startup lacks name or version");
                check(wide.find("Profile") != std::string::npos && wide.find("dev fee 0%") != std::string::npos &&
                      wide.find("waiting for the first pool job") != std::string::npos,
                      "TST mark displaced the startup checklist");
                check(max_line_width(wide) <= 100, "wide startup exceeds terminal width");
                const auto narrow = render("40", "always");
                check(count(narrow, mark_top) == 1 && narrow.find("2.3.0-early-access") != std::string::npos,
                      "narrow startup lost the mark or version");
                check(narrow.find("Profile") != std::string::npos, "narrow startup lost the checklist");
                const auto tiny = render("20", "always");
                check(tiny.find("▀") == std::string::npos && tiny.find("TST Swap Miner") != std::string::npos &&
                      tiny.find("2.3.0-early-access") != std::string::npos, "tiny terminal did not fall back to one plain line");
                const auto plain = render("100", "never");
                check(plain.find("▀") == std::string::npos && plain.find("█") == std::string::npos,
                      "plain-text startup contains block glyphs");
                for (const unsigned char c : plain) check(c < 128, "plain-text startup is not pure ASCII");
                check(plain.find("TST Swap Miner | 2.3.0-early-access | Mocha 2.3") != std::string::npos,
                      "plain-text startup lacks name, version and console version");
                set_columns("80");
            }
            {
                // Authoritative Observatory state and readiness only after the first job.
                auto active = banner_startup;
                active.observatory_state = "127.0.0.1:9410";
                const auto ready = capture([&] {
                    Display display(banner_options, active, false);
                    std::this_thread::sleep_for(std::chrono::milliseconds(30));
                    display.event(R"({"event":"job","job_id":"7","height":123,"difficulty":1})");
                    std::this_thread::sleep_for(std::chrono::milliseconds(60));
                });
                check(ready.find("listening on 127.0.0.1:9410") != std::string::npos,
                      "startup summary did not report the active Observatory endpoint");
                check(ready.find("Pool connected") != std::string::npos &&
                      ready.find("Mining started") != std::string::npos &&
                      ready.find("height 123") != std::string::npos,
                      "readiness not reported after the first pool job");
                check(ready.find("Pool connected") > ready.find("waiting for the first pool job"),
                      "readiness reported before the pending startup checks");
                const auto failed = capture([&] {
                    Display display(banner_options, active, false);
                    std::this_thread::sleep_for(std::chrono::milliseconds(30));
                    display.startup_failure("pool authentication failed", "Check the pool login.");
                    std::this_thread::sleep_for(std::chrono::milliseconds(30));
                });
                check(failed.find("STARTUP FAILED") != std::string::npos &&
                      failed.find("pool authentication failed") != std::string::npos &&
                      failed.find("not started") != std::string::npos &&
                      failed.find("Check the pool login.") != std::string::npos,
                      "startup failure missing cause, mining status or recommendation");
            }
            set_columns("40");
            const auto narrow_banner = capture([&] {
                Display display(banner_options, banner_startup, false);
                std::this_thread::sleep_for(std::chrono::milliseconds(30));
            });
            check(max_line_width(narrow_banner) <= 40 &&
                  narrow_banner.find("login=<redacted>") != std::string::npos &&
                  narrow_banner.find("password=<redacted>") != std::string::npos &&
                  narrow_banner.find("console detailed") != std::string::npos &&
                  narrow_banner.find("\npassword=") == std::string::npos,
                  "narrow startup settings wrap without preserving alignment");
            const auto narrow_failure = capture([&] {
                Display display(banner_options, banner_startup, false);
                std::this_thread::sleep_for(std::chrono::milliseconds(30));
                display.startup_failure("pool authentication failed",
                                        "Check the pool login and retry.");
                std::this_thread::sleep_for(std::chrono::milliseconds(30));
            });
            check(max_line_width(narrow_failure) <= 40 &&
                  narrow_failure.find("pool authentication") != std::string::npos &&
                  narrow_failure.find("Check the pool login") != std::string::npos &&
                  narrow_failure.find("\nfailed") == std::string::npos,
                  "narrow startup failure wrap lost alignment or content");
            set_columns("80");
        }
        const auto four = snapshot(4, true);
        set_columns("32");
        const auto narrow = render(four);
        check(max_line_width(narrow) <= 32, "narrow rendering exceeds terminal width");
        check(narrow.find("Board 0") != std::string::npos, "narrow rendering keeps device identity");
        check(narrow.find("EXIT") != std::string::npos, "narrow rendering keeps summary");
        for (const char c : narrow) check(static_cast<unsigned char>(c) < 128, "unicode fallback was not ASCII");
        set_columns("");
        auto compact = options();
        compact.compact = true;
        const auto compact_output = render(snapshot(4), compact);
        const auto detailed_output = render(snapshot(4), options());
        check(compact_output != detailed_output &&
              compact_output.find("Throughput diagnostics") == std::string::npos &&
              detailed_output.find("Throughput diagnostics") != std::string::npos &&
              detailed_output.find("Job diagnostics") != std::string::npos,
              "session summary compact/detailed diagnostic density mismatch");
        check(compact_output.find("AGG") == std::string::npos, "compact mode omits detailed table");
        check(compact_output.find("Devices") != std::string::npos &&
              compact_output.find("GPU 0") != std::string::npos,
              "compact summary keeps aggregate and per-device output");
        auto color = options();
        color.color = "always";
        const auto colored = render(snapshot(2), color);
        check(colored.find("\033[38;2;") != std::string::npos, "catppuccin ANSI styling missing");
        auto quiet = options();
        quiet.event_verbosity = Verbosity::quiet;
        const auto suppressed = capture([&] {
            Display display(quiet, Startup{}, true);
            display.event(R"({"event":"share_result","id":"1","outcome":"accepted","submit_ms":1})");
        });
        check(suppressed.find("ACCEPT") == std::string::npos, "quiet event verbosity");
        auto accepted = options();
        accepted.accepted_notifications = true;
        const auto normal = capture([&] {
            Display display(accepted, Startup{}, true);
            display.event(R"({"event":"share_result","id":"1","outcome":"accepted","submit_ms":1})");
        });
        check(normal.find("ACCEPT") != std::string::npos, "accepted notification toggle");
        const auto default_noise = capture([&] {
            Display display(options(), Startup{}, true);
            display.event(R"({"event":"share_result","id":"1","outcome":"accepted","submit_ms":1})");
            display.event(R"({"event":"job","height":1,"job_id":"1","difficulty":1})");
        });
        check(default_noise.find("ACCEPT") == std::string::npos &&
              default_noise.find("JOB") == std::string::npos,
              "accepted shares and jobs are quiet by default");
        const auto rejected = capture([&] {
            Display display(options(), Startup{}, true);
            display.event(R"({"event":"share_result","id":"2","outcome":"rejected","submit_ms":1})");
        });
        check(rejected.find("REJECT") != std::string::npos, "rejected shares remain visible");
        // AUDIT-002 R-4: an expected late-epoch candidate is one informational
        // line (no WATCH duplicate, no red REJECT); genuine candidate
        // rejections stay red and are also reported once.
        const auto late_candidate = capture([&] {
            Display display(options(), Startup{}, true);
            display.event(R"({"event":"constellation","action":"worker","detail":"candidate_stale_rejected:cuda:GPU-a:late_epoch"})");
            display.event(R"({"event":"constellation","action":"candidate_rejected","detail":"late_epoch","device_id":"cuda:GPU-a"})");
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        });
        check(late_candidate.find("Late candidate discarded") != std::string::npos &&
              late_candidate.find("cuda:GPU-a") != std::string::npos &&
              late_candidate.find("REJECT") == std::string::npos &&
              late_candidate.find("WATCH") == std::string::npos,
              "expected late-epoch candidate was rendered as an alarm or duplicated");
        const auto genuine_candidate = capture([&] {
            Display display(options(), Startup{}, true);
            display.event(R"({"event":"constellation","action":"worker","detail":"candidate_spoof_rejected:cuda:GPU-a:claimed=gpu-x"})");
            display.event(R"({"event":"constellation","action":"candidate_rejected","detail":"spoofed_device_id","device_id":"cuda:GPU-a"})");
            display.event(R"({"event":"constellation","action":"worker","detail":"heartbeat_stale_rejected:cuda:GPU-a:token"})");
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        });
        check(genuine_candidate.find("REJECT") != std::string::npos &&
              genuine_candidate.find("spoofed_device_id") != std::string::npos &&
              genuine_candidate.find("claimed=gpu-x") == std::string::npos,
              "genuine candidate rejection missing or duplicated as a WATCH line");
        check(genuine_candidate.find("WATCH") != std::string::npos &&
              genuine_candidate.find("heartbeat_stale_rejected") != std::string::npos,
              "genuine heartbeat identity failure no longer surfaces as a WATCH line");
        const auto auto_armed_only = capture([&] {
            Display display(options(), Startup{}, true);
            display.event(R"({"event":"guardian","action":"vram_protection","state":"armed","mode":"auto","limit_c":95,"sensor":"nvapi:GetThermalSensors[ch9]","qualification":"reference_physically_correlated","reason":"auto_armed"})");
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        });
        check(auto_armed_only.find("VRAM protection") == std::string::npos &&
              auto_armed_only.find("auto armed") == std::string::npos,
              "redundant initial VRAM auto-armed notification was not suppressed");
        // Constellation: initial auto-armed suppression is per device, and every
        // VRAM status line names the GPU it belongs to.
        const auto per_device = capture([&] {
            Display display(options(), Startup{}, true);
            display.event(R"({"event":"guardian","action":"vram_protection","device_id":"cuda:GPU-a","pci":"0000:01:00.0","uuid":"GPU-a","state":"armed","mode":"auto","limit_c":95,"sensor":"nvapi:GetThermalSensors[ch9]","qualification":"reference_physically_correlated","reason":"auto_armed"})");
            display.event(R"({"event":"guardian","action":"vram_protection","device_id":"cuda:GPU-b","pci":"0000:02:00.0","uuid":"GPU-b","state":"armed","mode":"auto","limit_c":95,"sensor":"nvapi:GetThermalSensors[ch9]","qualification":"reference_physically_correlated","reason":"auto_armed"})");
            display.event(R"({"event":"guardian","action":"vram_protection","device_id":"cuda:GPU-b","pci":"0000:02:00.0","uuid":"GPU-b","state":"cooling","mode":"auto","limit_c":95,"sensor":"nvapi:GetThermalSensors[ch9]","qualification":"reference_physically_correlated","reason":"memory_junction_hot"})");
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        });
        check(per_device.find("auto armed") == std::string::npos,
              "initial per-device VRAM auto-armed notifications were not suppressed per device");
        check(per_device.find("cooling") != std::string::npos &&
              per_device.find("cuda:GPU-b") != std::string::npos &&
              per_device.find("cuda:GPU-a") == std::string::npos,
              "Constellation VRAM status line did not carry its device attribution");
        const auto recovery_events = capture([&] {
            Display display(options(), Startup{}, true);
            display.event(R"({"event":"guardian","action":"vram_protection","state":"armed","mode":"auto","limit_c":95,"sensor":"nvapi:GetThermalSensors[ch9]","qualification":"reference_physically_correlated","reason":"auto_armed"})");
            display.event(R"({"event":"watchdog","action":"solver_recovery","attempt":1,"max_attempts":2,"cooldown_ms":5000,"reason":"productive_health_failed"})");
            display.event(R"({"event":"watchdog","action":"recovery_failed","reason":"solver_recovery_failed","attempts":2})");
            display.event(R"({"event":"guardian","action":"vram_protection","state":"stale","mode":"auto","limit_c":95,"sensor":"nvapi:GetThermalSensors[ch9]","qualification":"reference_physically_correlated","reason":"memory_junction_stale"})");
            display.event(R"({"event":"guardian","action":"vram_protection","state":"armed","mode":"auto","limit_c":95,"sensor":"nvapi:GetThermalSensors[ch9]","qualification":"reference_physically_correlated","reason":"auto_armed"})");
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        });
        check(recovery_events.find("VRAM protection") != std::string::npos &&
              recovery_events.find("auto armed") != std::string::npos &&
              recovery_events.find("95 C") != std::string::npos &&
              recovery_events.find("Solver recovery") != std::string::npos &&
              recovery_events.find("Recovery failed") != std::string::npos &&
              recovery_events.find("stale") != std::string::npos,
              "genuine VRAM warning or solver recovery events missing from Mocha console");
        const auto state_path = std::filesystem::temp_directory_path() /
            ("tst-console-state-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        {
            std::ofstream file(state_path);
            file << R"({"accepted_notifications":true,"job_notifications":true,"compact":true,"verbosity":"quiet"})";
        }
        const auto state_output = capture([&] {
            Display display(options(), Startup{}, true);
            display.set_state_path(state_path);
            display.event(R"({"event":"share_result","id":"3","outcome":"accepted","submit_ms":1})");
            display.event(R"({"event":"job","height":1,"job_id":"1","difficulty":1})");
        });
        check(state_output.find("ACCEPT") != std::string::npos &&
              state_output.find("JOB") != std::string::npos,
              "runtime console state file did not enable notifications");
        std::filesystem::remove(state_path);
        const auto panel = capture([&] {
            Display display(options(), Startup{}, true);
            display.panel("HELP", "Interactive keys preserved scrolling output");
        });
        check(panel.find("HELP") != std::string::npos && panel.find("Interactive keys") != std::string::npos,
              "panel rendering");
        PanelContext context;
        context.engine = "sch1";
        context.profile = "simulated";
        context.interactive = true;
        context.supervised = true;
        const auto help_panel = render_panel_text('?', "", context, options());
        check(help_panel.find("Panels") != std::string::npos &&
              help_panel.find("Accepted shares") != std::string::npos &&
              help_panel.find("Overview") != std::string::npos &&
              help_panel.find("New jobs") != std::string::npos &&
              help_panel.find("Verbosity") != std::string::npos &&
              help_panel.find("Display") != std::string::npos &&
              help_panel.find("never overrides thermal") != std::string::npos, "keyboard help panel safety");
        const auto engine_panel = render_panel_text('T', "", context, options());
        check(engine_panel.find("SCH1-64K") != std::string::npos &&
              engine_panel.find("Configuration") != std::string::npos &&
              engine_panel.find("Runtime") != std::string::npos &&
              engine_panel.find("Qualified") != std::string::npos &&
              engine_panel.find("Tuning") != std::string::npos &&
              engine_panel.find("Supernova") == std::string::npos &&
              engine_panel.find("unavailable") == std::string::npos &&
              engine_panel.find("Only SCH1-64K is implemented in this build.") != std::string::npos,
              "engine panel configuration and runtime");
        PanelContext unsupervised = context;
        unsupervised.supervised = false;
        const auto unsupervised_help = render_panel_text('?', "", unsupervised, options());
        check(unsupervised_help.find("Pause/resume requires watchdog supervision.") != std::string::npos &&
              unsupervised_help.find("Unavailable") != std::string::npos,
              "unsupervised help reports pause/resume as unavailable");
        const auto empty_panel = render_panel_text('H', "", context, options());
        check(empty_panel.find("Waiting for telemetry") != std::string::npos,
              "missing telemetry panel handled");
        const std::string enriched = R"({
          "schema_version":1,
          "session":{"state":"running","uptime_seconds":12,"worker_active":true,"worker_fresh":true,
            "aggregate":{"useful_graphs_per_second":4.0,"solver_graphs_per_second":5.0,
              "accepted":2,"rejected":1,"stale":1,"lost":0,"submissions":4,
              "energy_joules":3600000,"energy_complete":true}},
          "watchdog":{"enabled":true,"restarts":1,"hangs":0},
          "guardian":{"state":"armed","reason":"thermal_ok","performance_degraded":false,
            "vram_protection":{"state":"armed","mode":"auto","limit_c":95,
              "sensor":"nvapi:GetThermalSensors[ch9]","qualification":"reference_physically_correlated","reason":"auto_armed"}},
          "worker":{"shares":{"accepted":2,"rejected":1,"stale":1,"lost":0,"submitted":4,"verified_solutions":5},
            "pool":{"state":"active","last_share_round_trip_ms":42,"endpoint_index":0,
                    "connections":1,"reconnects":0,"failovers":0,"failures":0,"timeouts":0,
                    "protocol_errors":0,"authentication_failures":0,"pending_submissions":0},
            "boards":{"power_watts":200,"energy_joules":3600000,"rolling_useful_graphs_per_joule":0.125,
                      "rolling_useful_graphs_per_kwh":450000},
            "devices":[{"id":"gpu-0","state":"active","power_watts":200,"board_energy_joules":3600000,
                        "energy_source":"hardware_counter","rolling_useful_graphs_per_joule":0.125,
                        "rolling_useful_graphs_per_kwh":450000}]},
          "node":{"schema_version":1,"enabled":true,"available":true,"fresh":true,"state":"synced",
            "height":12346,"target_height":12346,"difficulty":"0x2",
            "network":{"nettype":"mainnet","version":"3.4.1"},
            "peers":{"outgoing":3,"incoming":1},
            "blocks":{"candidates":{"status":"unavailable","reason":"no candidate API"},
              "node_accepted":{"observed_total":2,"reorgs":0},
              "observed":[{"height":12345,"hash":"abc","confirmations":2,"confirmed":false}]}},
          "integrations":{"pool":{"source":"miner_pool_connection","read_only_status_api":"unavailable",
              "note":"miner-observed only"},
            "block_semantics":{"locally_discovered_proofs":"worker.shares.verified_solutions",
              "pool_accepted_shares":"worker.shares.accepted","block_candidates":"unavailable",
              "node_accepted_blocks":"node.blocks.observed"}}
        })";
        PanelContext rich;
        rich.engine = "sch1";
        rich.profile = "fixture";
        rich.electricity_rate_per_kwh = 0.25;
        rich.currency = "USD";
        const auto gpu_panel = render_panel_text('G', enriched, rich, options());
        check(gpu_panel.find("Guardian") != std::string::npos &&
              gpu_panel.find("Armed") != std::string::npos,
              "GPU panel uses the authoritative envelope guardian state when device telemetry omits it");
        {
            auto panel_context = rich;
            panel_context.width = 60;
            panel_context.unicode = true;
            const auto details = flatten_colored(render_panel('G', preview_envelope(1), panel_context, options()), false);
            for (const auto* section : {"Thermals and cooling", "Performance", "Hardware", "Efficiency",
                                        "Core", "Hotspot", "Memory temp", "VRAM junction", "Ampere",
                                        "SCH1-64K", "12G", "Graph rate", "Board power"}) {
                check(details.find(section) != std::string::npos,
                      "GPU panel missing logical group or detail field");
            }
            const auto missing = flatten_colored(
                render_panel('G', preview_envelope(1, "missing"), panel_context, options()), false);
            check(missing.find("N/A (unsupported)") != std::string::npos,
                  "GPU panel did not report unsupported sensors honestly");
            const auto fans = flatten_colored(
                render_panel('G', preview_envelope(1, "fans"), panel_context, options()), false);
            check(fans.find("Fan 1") != std::string::npos && fans.find("Fan 2") != std::string::npos &&
                  fans.find("1850 RPM") != std::string::npos && fans.find("Fan policy") != std::string::npos,
                  "GPU panel did not render optional Zephyr fan fields");
            const auto paused = flatten_colored(
                render_panel('G', preview_envelope(1, "thermal"), panel_context, options()), false);
            check(paused.find("Paused") != std::string::npos &&
                  paused.find("core_hot") != std::string::npos &&
                  paused.find("Throttling") != std::string::npos,
                  "GPU panel missing thermal pause or throttling state");
            const auto recovering = flatten_colored(
                render_panel('G', preview_envelope(1, "recovery"), panel_context, options()), false);
            check(recovering.find("Recovering") != std::string::npos,
                  "GPU panel missing worker recovery state");
            const auto partial_energy = flatten_colored(
                render_panel('E', preview_envelope(2, "partial"), panel_context, options()), false);
            check(partial_energy.find("Partial (50%)") != std::string::npos &&
                  partial_energy.find("Unavailable") != std::string::npos &&
                  partial_energy.find("Integrated/est.") != std::string::npos,
                  "energy panel did not report partial coverage or provenance");

            // Owner-like single-GPU presentation: a supported junction supersedes the
            // optional unsupported temperature row, with complete power details on E.
            panel_context.width = 100;
            panel_context.guardian_enabled = true;
            panel_context.guardian_limits = {80, 0, 0};
            const auto owner = flatten_colored(render_panel('G', preview_envelope(1, "owner"), panel_context, options()), false);
            check(owner.find("Core") != std::string::npos && owner.find("VRAM junction") != std::string::npos &&
                  owner.find("88") != std::string::npos && owner.find("Memory temp") == std::string::npos &&
                  owner.find("Guard core") != std::string::npos && owner.find("Throttling") != std::string::npos &&
                  owner.find("342 W / 350 W limit") != std::string::npos &&
                  owner.find("NVML active") != std::string::npos && owner.find("Aurel active") != std::string::npos,
                  "operator GPU panel lost health, useful telemetry, or displayed irrelevant unavailable sensor");
            const auto owner_energy = flatten_colored(render_panel('E', preview_envelope(1, "owner"), panel_context, options()), false);
            for (const auto* field : {"Instantaneous", "Driver avg", "Session avg", "Observed peak", "P95", "Power limit", "Energy source", "Coverage"}) {
                check(owner.find(field) == std::string::npos && owner_energy.find(field) != std::string::npos,
                      "detailed energy measurement was duplicated in G or missing from E");
            }
            const auto auto_vram = flatten_colored(render_panel('G', enriched, panel_context, options()), false);
            check(auto_vram.find("Guard VRAM") != std::string::npos &&
                  auto_vram.find("95") != std::string::npos &&
                  auto_vram.find("(auto)") != std::string::npos,
                  "GPU panel omitted automatic VRAM guard status");
            const std::string multi_vram = R"({
              "schema_version":1,
              "session":{"state":"running","uptime_seconds":12,"worker_active":true,"worker_fresh":true,
                "aggregate":{"useful_graphs_per_second":32.0,"solver_graphs_per_second":32.0,
                  "accepted":2,"rejected":0,"stale":0,"lost":0,"submissions":2}},
              "watchdog":{"enabled":true,"restarts":0,"hangs":0},
              "guardian":{"state":"armed","reason":"thermal_ok","performance_degraded":false,
                "vram_protection":{"state":"fault","mode":"auto","limit_c":95,
                  "sensor":"nvapi:GetThermalSensors[ch9]","qualification":"reference_physically_correlated","reason":"gpu_lost"}},
              "worker":{"devices":[
                {"id":"cuda:GPU-A","name":"NVIDIA GeForce RTX 3080","architecture":"sm_86","layout":"12G",
                 "engine":"sch1-64k","state":"active","availability":"available","pci":"0000:01:00.0",
                 "uuid":"GPU-A","guardian_state":"armed","core_temperature_c":55,
                 "memory_junction_temperature_c":95,
                 "vram_protection":{"state":"cooling","mode":"auto","limit_c":95,
                   "sensor":"nvapi:GetThermalSensors[ch9]","qualification":"reference_physically_correlated","reason":"memory_junction_hot"}},
                {"id":"cuda:GPU-B","name":"NVIDIA GeForce RTX 3080","architecture":"sm_86","layout":"12G",
                 "engine":"sch1-64k","state":"active","availability":"available","pci":"0000:02:00.0",
                 "uuid":"GPU-B","guardian_state":"armed",
                 "vram_protection":{"state":"fault","mode":"auto","limit_c":95,
                   "sensor":"nvapi:GetThermalSensors[ch9]","qualification":"reference_physically_correlated","reason":"gpu_lost"}}
              ]}
            })";
            const auto multi_vram_panel = flatten_colored(
                render_panel('G', multi_vram, panel_context, options()), false);
            check(multi_vram_panel.find("GPU 0") != std::string::npos &&
                  multi_vram_panel.find("GPU 1") != std::string::npos &&
                  multi_vram_panel.find("Cooling (memory_junction_hot)") != std::string::npos &&
                  multi_vram_panel.find("Fault (gpu_lost)") != std::string::npos,
                  "GPU panel did not keep per-device VRAM protection attribution");
            const auto multi_vram_network = flatten_colored(
                render_panel('N', multi_vram, panel_context, options()), false);
            check(multi_vram_network.find("VRAM guard") != std::string::npos &&
                  multi_vram_network.find("fault") != std::string::npos,
                  "network panel did not reflect aggregate VRAM protection state");
            panel_context.guardian_limits = {80, 0, 95};
            const auto protected_memory = flatten_colored(render_panel('G', preview_envelope(1, "owner"), panel_context, options()), false);
            check(protected_memory.find("Memory temp") != std::string::npos &&
                  protected_memory.find("N/A (unsupported)") != std::string::npos,
                  "GPU panel hid an unavailable configured Guardian memory sensor");
        }
        {
            // MOCHA-006: default summary cadence, concise energy label and no duplicate fan label.
            check(tst::console::Options{}.compact, "routine display defaults to compact");
            check(tst::console::Options{}.summary_interval_ms == 180000,
                  "default SESSION summary interval is not three minutes");
            const auto measured = render(preview_snapshot(1, true), options());
            check(line_contains_both(measured, "Energy", "Wh") &&
                  measured.find(" Wh measured") == std::string::npos &&
                  measured.find("not measured") == std::string::npos &&
                  measured.find("GPU board energy only") == std::string::npos,
                  "fully measured summary energy label is not concise");
            auto estimated = preview_snapshot(1, true);
            estimated.devices[0].board.estimated_energy = true;
            estimated.devices[0].board.energy_source = "integrated_power";
            check(render(estimated, options()).find("Wh estimated") != std::string::npos,
                  "estimated summary energy status was dropped");
            auto unavailable = preview_snapshot(1, true);
            unavailable.devices[0].board.joules.reset();
            check(line_contains_both(render(unavailable, options()), "Energy", "N/A"),
                  "unavailable summary energy status was dropped");
            check(render(preview_snapshot(2, true, "partial"), options()).find("Wh partial") != std::string::npos,
                  "partial summary energy status was dropped");
            // The GPU panel is two-column on wide terminals and single-column on narrow ones.
            for (const unsigned width : {100u, 60u}) {
                auto panel_context = rich;
                panel_context.width = width;
                panel_context.unicode = true;
                panel_context.guardian_enabled = true;
                panel_context.guardian_limits = {80, 95, 95};
                const auto panel = flatten_colored(render_panel('G', preview_envelope(1), panel_context, options()), false);
                std::istringstream rows(panel);
                bool side_by_side = false;
                for (std::string row; std::getline(rows, row);)
                    if (row.find("Thermals and cooling") != std::string::npos &&
                        row.find("Performance") != std::string::npos) side_by_side = true;
                check(side_by_side == (width >= 84), "GPU panel column layout does not match the terminal width");
                check(max_line_width(panel) <= width, "GPU panel exceeds its terminal width");
                for (const auto* label : {"Thermals and cooling", "Performance", "Protection",
                                          "Hardware", "Guard core", "Driver limit"})
                    check(panel.find(label) != std::string::npos, "GPU panel missing grouped section or limit label");
                check(panel.find("GPU limit") == std::string::npos && panel.find("Fan  Fan") == std::string::npos,
                      "GPU panel kept an ambiguous limit label or duplicated a fan label");
            }
            auto fan_summary = preview_snapshot(1, true);
            fan_summary.devices[0].board.fan_speed_percent = 86.0;
            const auto fan_text = render(fan_summary, options());
            check(line_contains_both(fan_text, "Fan", "86%") &&
                  fan_text.find("Fan  Fan") == std::string::npos &&
                  fan_text.find("Fan Fan") == std::string::npos,
                  "summary fan row duplicated its label");
        }
        // TST-UI-001R1: compact Energy panel is a balanced operator view with
        // no repeated single-GPU energy and detailed telemetry retained below.
        {
            PanelContext compact_energy = rich;
            compact_energy.compact = true;
            compact_energy.width = 100;
            compact_energy.unicode = true;
            const auto single = flatten_colored(
                render_panel('E', preview_envelope(1), compact_energy, options()), false);
            for (const auto* label : {"Session Energy", "GPU 0", "Consumed", "Daily est.",
                                      "Energy cost", "Electricity", "Coverage", "Power",
                                      "Average", "Efficiency", "Source"})
                check(single.find(label) != std::string::npos,
                      "compact energy panel missing required field");
            check(line_contains_both(single, "Session Energy", "GPU 0") &&
                  line_contains_both(single, "Consumed", "342 / 350 W") &&
                  line_contains_both(single, "Daily est.", "7.48 kWh") &&
                  line_contains_both(single, "Electricity", "$0.25/kWh") &&
                  line_contains_both(single, "Coverage", "Complete") &&
                  line_contains_both(single, "Efficiency", "0.046 g/J"),
                  "compact energy panel balance or values changed");
            check(single.find("Device energy") == std::string::npos,
                  "compact single-GPU energy repeated the identical device energy");
            for (const auto* detailed : {"Instantaneous", "Driver avg", "Observed peak",
                                         "P95", "Active energy", "Inactive GPU",
                                         "Graphs/kJ", "J/Graph", "Board power"})
                check(single.find(detailed) == std::string::npos,
                      "compact energy panel retained detailed-only telemetry");
            const auto single_colored = flatten_colored(
                render_panel('E', preview_envelope(1), compact_energy, options()), true);
            check(contains_colored(single_colored, style::peach, "342 / 350 W") &&
                  contains_colored(single_colored, style::blue, "7.48 kWh") &&
                  contains_colored(single_colored, style::teal, "0.046 g/J") &&
                  contains_colored(single_colored, style::green, "Complete"),
                  "compact energy panel semantic colors missing");

            const auto multi = flatten_colored(
                render_panel('E', preview_envelope(2), compact_energy, options()), false);
            check(multi.find("GPU 0") != std::string::npos &&
                  multi.find("GPU 1") != std::string::npos &&
                  multi.find("Device energy") != std::string::npos &&
                  multi.find("24.2 Wh") != std::string::npos,
                  "compact multi-GPU energy lost per-device attribution");
            check(multi.find("346 / 350 W") != std::string::npos,
                  "compact multi-GPU energy lost later device fields");

            auto differing = preview_envelope(1);
            const auto device_section = differing.find("\"devices\"");
            const auto board_energy = differing.find("\"board_energy_joules\":", device_section);
            check(board_energy != std::string::npos, "fixture device energy missing");
            const auto board_energy_end = differing.find_first_of(",}", board_energy);
            differing.replace(board_energy, board_energy_end - board_energy,
                              "\"board_energy_joules\":160000.0");
            const auto differing_panel = flatten_colored(
                render_panel('E', differing, compact_energy, options()), false);
            check(differing_panel.find("Device energy") != std::string::npos &&
                  differing_panel.find("44.4 Wh") != std::string::npos,
                  "compact single-GPU energy hid a differing device energy");

            const auto partial = flatten_colored(
                render_panel('E', preview_envelope(1, "partial"), compact_energy, options()), false);
            check(line_contains_both(partial, "Coverage", "Partial") &&
                  line_contains_both(partial, "Device energy", "N/A"),
                  "compact energy partial/unavailable state not explicit");

            for (const unsigned width : {40u, 80u, 100u, 120u}) {
                auto narrow = compact_energy;
                narrow.width = width;
                for (const auto* scenario : {"", "partial"}) {
                    const auto panel = flatten_colored(
                        render_panel('E', preview_envelope(1, scenario), narrow, options()), false);
                    check(max_line_width(panel) <= width,
                          "compact energy panel exceeds terminal width");
                }
            }
        }

        const auto energy_panel = render_panel_text('E', enriched, rich, options());
        check(energy_panel.find("Board energy") != std::string::npos &&
              energy_panel.find("1.00 kWh") != std::string::npos &&
              energy_panel.find("$0.25") != std::string::npos &&
              energy_panel.find("$0.25/kWh") != std::string::npos,
              "energy panel session cost");
        {
            PanelContext compact_h = rich;
            compact_h.compact = true;
            compact_h.width = 100;
            compact_h.unicode = true;
            const auto compact_performance = flatten_colored(
                render_panel('H', preview_envelope(1), compact_h, options()), false);
            check(compact_performance.find("Session") != std::string::npos &&
                  compact_performance.find("Performance") != std::string::npos &&
                  compact_performance.find("Shares") != std::string::npos &&
                  compact_performance.find("Connection") != std::string::npos &&
                  compact_performance.find("Current rate") != std::string::npos,
                  "compact H panel dropped overview operator fields");
            for (const auto* detailed : {"Solver rate", "Solver graphs", "Started",
                                         "Completed", "Trim time", "Search time", "Recovery",
                                         "Throughput diagnostics", "Job diagnostics"})
                check(compact_performance.find(detailed) == std::string::npos,
                      "compact H panel retained developer-only fields");
            const auto detailed_performance = flatten_colored(
                render_panel('H', preview_envelope(1), rich, options()), false);
            check(detailed_performance.find("Solver rate") != std::string::npos &&
                  detailed_performance.find("Trim time") != std::string::npos &&
                  detailed_performance.find("Throughput diagnostics") != std::string::npos &&
                  detailed_performance.find("Job diagnostics") != std::string::npos,
                  "detailed H panel lost diagnostic fields");
        }

        const auto network_panel = render_panel_text('N', enriched, rich, options());
        check(network_panel.find("Pool") != std::string::npos &&
              network_panel.find("Height") != std::string::npos &&
              network_panel.find("12346") != std::string::npos &&
              network_panel.find("VRAM guard") != std::string::npos &&
              network_panel.find("Armed 95 C (auto)") != std::string::npos &&
              network_panel.find("Candidates") != std::string::npos &&
              network_panel.find("Unavailable") != std::string::npos &&
              network_panel.find("block candidates are unavailable") != std::string::npos,
              "network panel node and integration semantics");
        {
            auto wide = rich;
            wide.width = 100;
            wide.unicode = true;
            const auto performance = flatten_colored(render_panel('H', preview_envelope(2), wide, options()), false);
            for (const auto* label : {"Session", "Performance", "Shares", "Connection",
                                      "Throughput diagnostics", "Job diagnostics", "Started",
                                      "Completed", "Stale done", "Discarded", "Job switches",
                                      "Trim time", "Search time", "Recovery", "GPU 0", "RTX 3080"})
                check(performance.find(label) != std::string::npos,
                      "overview panel missing dashboard or diagnostics detail");
            check(performance.find("Superseded") == std::string::npos,
                  "overview panel duplicated legacy job-switch counters");
            const auto energy = flatten_colored(render_panel('E', preview_envelope(2), wide, options()), false);
            for (const auto* label : {"Board energy", "Avg GPU power", "Active energy", "Inactive GPU",
                                      "Graphs/kJ", "J/Graph", "Daily GPU est", "Efficiency",
                                      "0.022 g/J / 79499 g/kWh", "Session average power (312 W)",
                                      "per-device average total (660 W)",
                                      "GPU board energy only; total system electricity is not measured."})
                check(energy.find(label) != std::string::npos,
                      "energy panel missing session, efficiency, or energy semantics");
            check(energy.find("Yield") == std::string::npos,
                  "energy panel kept legacy yield label");
            std::istringstream energy_rows(energy);
            bool energy_columns = false;
            for (std::string row; std::getline(energy_rows, row);)
                if (row.find("Session") != std::string::npos && row.find("GPU 0") != std::string::npos)
                    energy_columns = true;
            check(energy_columns, "energy panel did not use session/device columns on wide terminals");
            const auto partial = flatten_colored(
                render_panel('E', preview_envelope(1, "partial"), wide, options()), false);
            check(partial.find("Active energy") == std::string::npos &&
                  partial.find("J/Graph") == std::string::npos &&
                  partial.find("(partial coverage)") != std::string::npos,
                  "partial energy panel invented efficiency or active energy metrics");
            const auto shares = flatten_colored(render_panel('S', preview_envelope(1), wide, options()), false);
            for (const auto* label : {"Session", "Worker", "Acceptance", "100.0% (248/248)",
                                      "Acceptance = accepted / (accepted + rejected + stale); lost and pending are excluded.",
                                      "Accepted shares are pool shares, not confirmed blocks."})
                check(shares.find(label) != std::string::npos,
                      "shares panel missing acceptance denominator or block distinction");
            const auto shares_colored = flatten_colored(
                render_panel('S', preview_envelope(1), wide, options()), true);
            auto row_has = [](const std::string& text, const std::string& needle,
                              std::string_view color) {
                std::istringstream rows(text);
                for (std::string row; std::getline(rows, row);)
                    if (row.find(needle) != std::string::npos)
                        return row.find(color) != std::string::npos;
                return false;
            };
            check(row_has(shares_colored, "Accepted", style::green) &&
                  !row_has(shares_colored, "Rejected", style::red) &&
                  row_has(shares_colored, "Rejected", style::overlay),
                  "zero-error shares were not rendered with neutral semantic colour");
            std::string rejected_json = preview_envelope(1);
            for (std::size_t pos = rejected_json.find("\"rejected\":0"); pos != std::string::npos;
                 pos = rejected_json.find("\"rejected\":0", pos + 1))
                rejected_json.replace(pos, std::string("\"rejected\":0").size(), "\"rejected\":2");
            const auto rejected_colored = flatten_colored(
                render_panel('S', rejected_json, wide, options()), true);
            check(row_has(rejected_colored, "Rejected", style::red),
                  "nonzero rejected shares were not highlighted");
            std::string zero_json = preview_envelope(1);
            for (std::size_t pos = zero_json.find("\"accepted\":248"); pos != std::string::npos;
                 pos = zero_json.find("\"accepted\":248", pos + 1))
                zero_json.replace(pos, std::string("\"accepted\":248").size(), "\"accepted\":0");
            const auto zero_shares = flatten_colored(render_panel('S', zero_json, wide, options()), false);
            check(zero_shares.find("Unavailable") != std::string::npos,
                  "shares panel acceptance did not report unavailable with no eligible shares");
            const auto network = flatten_colored(render_panel('N', preview_envelope(1), wide, options()), false);
            std::istringstream network_rows(network);
            bool network_columns = false;
            for (std::string row; std::getline(network_rows, row);)
                if (row.find("Pool") != std::string::npos && row.find("Protection") != std::string::npos)
                    network_columns = true;
            check(network_columns, "network panel did not use pool/protection columns");
            std::string available_json = preview_envelope(1);
            const std::string unavailable_candidates = R"({"status":"unavailable","reason":"no candidate API"})";
            const auto candidates_pos = available_json.find(unavailable_candidates);
            check(candidates_pos != std::string::npos, "preview candidate fixture changed");
            available_json.replace(candidates_pos, unavailable_candidates.size(),
                                   R"({"status":"available","count":4})");
            const auto available_network = flatten_colored(
                render_panel('N', available_json, wide, options()), false);
            check(available_network.find("4 candidates") != std::string::npos &&
                  available_network.find("candidate counts are reported by the node read-only interface.") != std::string::npos,
                  "network panel did not surface available block candidates dynamically");
            std::string error_json = available_json;
            const auto available_pos = error_json.find(R"({"status":"available","count":4})");
            error_json.replace(available_pos, std::string(R"({"status":"available","count":4})").size(),
                               R"({"status":"error","count":1})");
            const auto error_network = flatten_colored(render_panel('N', error_json, wide, options()), false);
            check(error_network.find("Error (1)") != std::string::npos &&
                  error_network.find("block candidates are unavailable") != std::string::npos,
                  "network panel treated candidate errors as available");
        }
        for (const char key : {'H', 'G', 'E', 'S', 'N', 'T', '?'}) {
            for (const unsigned width : {32u, 40u, 60u, 80u, 120u}) {
                for (const bool multi : {false, true}) {
                    auto panel_context = rich;
                    panel_context.width = width;
                    panel_context.unicode = true;
                    const auto block = render_panel(key, preview_envelope(multi ? 2u : 1u),
                                                   panel_context, options());
                    const auto rendered = flatten_colored(block, false);
                    check(max_line_width(rendered) <= width,
                          "panel exceeds requested width");
                    check(rendered.find("──") != std::string::npos, "panel header rule missing");
                    const auto colored_panel = flatten_colored(block, true);
                    check(colored_panel.find("\033[38;2;") != std::string::npos,
                          "panel semantic ANSI colour missing");
                    auto ascii_panel_context = panel_context;
                    ascii_panel_context.unicode = false;
                    const auto ascii_panel = flatten_colored(
                        render_panel(key, preview_envelope(multi ? 2u : 1u), ascii_panel_context, options()), false);
                    check(max_line_width(ascii_panel) <= width, "ASCII panel exceeds width");
                    for (const char c : ascii_panel)
                        check(static_cast<unsigned char>(c) < 128, "ASCII panel contains high bytes");
                }
            }
        }
        // Compact normal-console fan reporting (board-level or single fan).
        {
            auto live = preview_snapshot(1, false);
            live.mining.elapsed_ms = 1000;
            live.devices[0].board.fan_speed_percent = 75.0;
            const auto routine = render(live, options());
            check(routine.find("Fan 75%") != std::string::npos,
                  "compact routine console reports fan percentage");
            live.devices[0].board.fan_speed_percent = 0.0;
            check(render(live, options()).find("Fan 0%") != std::string::npos,
                  "compact console preserves genuine zero fan");
            live.devices[0].board.fan_speed_percent = 105.0;
            check(render(live, options()).find("Fan 105%") != std::string::npos,
                  "compact console preserves >100% fan");
            auto summary_options = options();
            summary_options.compact = true;
            live.mining.elapsed_ms = 60000;
            live.devices[0].board.fan_speed_percent = 75.0;
            check(line_contains_both(render(live, summary_options), "Fan", "75%"),
                  "compact session summary reports fan percentage");
        }

        // Hardware panel fan lines, target distinction, policy, partial sensors.
        {
            PanelContext fan_context = context;
            fan_context.width = 80;
            fan_context.unicode = false;
            const auto fan_envelope = preview_envelope(1, "fans");
            for (const unsigned width : {40u, 60u, 80u}) {
                auto c = fan_context;
                c.width = width;
                const auto panel = render_panel_text('G', fan_envelope, c, options());
                check(panel.find("Fan 1") != std::string::npos &&
                      panel.find("Fan 2") != std::string::npos &&
                      panel.find("42%") != std::string::npos &&
                      panel.find("44%") != std::string::npos &&
                      panel.find("1850 RPM") != std::string::npos &&
                      panel.find("1910 RPM") != std::string::npos &&
                      panel.find("Fan policy") != std::string::npos &&
                      panel.find("Automatic") != std::string::npos &&
                      panel.find("Fan 1 target") != std::string::npos &&
                      panel.find("45%") != std::string::npos,
                      "hardware panel fan reporting");
                std::size_t line_width = 0;
                for (const char ch : panel) {
                    if (ch == '\n') line_width = 0;
                    else if (static_cast<unsigned char>(ch) < 128 && ++line_width > width)
                        throw std::runtime_error("fan panel exceeds width");
                }
                auto unicode_context = c;
                unicode_context.unicode = true;
                const auto unicode_panel = render_panel_text('G', fan_envelope, unicode_context, options());
                check(unicode_panel.find("Fan 1") != std::string::npos &&
                      unicode_panel.find("1850 RPM") != std::string::npos,
                      "unicode hardware panel fan reporting");
            }
            const std::string partial = R"({"devices":[{"id":"gpu-0","state":"active",
              "fan_count":4,"fans":[
                {"fan_index":0,"speed_percent":75,"speed_rpm":null,"target_percent":75,
                 "control_policy":"automatic","validity":"partial"},
                {"fan_index":1,"speed_percent":null,"speed_rpm":2100,"target_percent":null,
                 "control_policy":"manual","validity":"partial"},
                {"fan_index":2,"speed_percent":null,"speed_rpm":null,"target_percent":null,
                 "control_policy":null,"validity":"unsupported"},
                {"fan_index":3,"speed_percent":0,"speed_rpm":0,"target_percent":0,
                 "control_policy":null,"validity":"partial"}]}]})";
            const auto partial_panel = render_panel_text('G', partial, fan_context, options());
            check(partial_panel.find("75%") != std::string::npos &&
                  partial_panel.find("N/A RPM") != std::string::npos &&
                  partial_panel.find("N/A") != std::string::npos &&
                  partial_panel.find("2100 RPM") != std::string::npos &&
                  partial_panel.find("N/A (unsupported)") != std::string::npos &&
                  partial_panel.find("Fan 1 policy") != std::string::npos &&
                  partial_panel.find("Fan 2 policy") != std::string::npos &&
                  partial_panel.find("Fan 4") != std::string::npos &&
                  partial_panel.find("0%") != std::string::npos &&
                  partial_panel.find("0 RPM") != std::string::npos,
                  "partial fan panel representation");
            const std::string board_only = R"({"devices":[{"id":"gpu-0","state":"active",
              "fan_speed_percent":105,"fan_count":null,"fans":null,
              "sensor_status":{"fan_speed":{"validity":"valid"},
                               "fan_count":{"validity":"unsupported"}}}]})";
            const auto board_only_panel = render_panel_text('G', board_only, fan_context, options());
            check(board_only_panel.find("Fan") != std::string::npos &&
                  board_only_panel.find("105%") != std::string::npos,
                  "board-only hardware panel fan percentage");
            const std::string no_fans = R"({"devices":[{"id":"gpu-0","state":"active",
              "fan_speed_percent":null,"fan_count":0,"fans":[],
              "sensor_status":{"fan_speed":{"validity":"unsupported"},
                               "fan_count":{"validity":"valid"}}}]})";
            check(render_panel_text('G', no_fans, fan_context, options()).find("None reported") != std::string::npos,
                  "fanless hardware panel handled");
        }
        std::cout << "PASS: " << checks << " console display, panel and formatting assertions\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
