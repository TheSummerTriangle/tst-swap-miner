// SPDX-License-Identifier: GPL-3.0-or-later
// Audit probe (TST-UI-001-AUDIT-001): drives the public render_dashboard() API
// with synthetic fixtures. CPU-only; no hardware, no network.
#include "pool_display.hpp"
#include "console_style.hpp"
#include "console_panels.hpp"
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using namespace tst::console;

static std::string tag(std::string_view rgb) {
    if (rgb == style::red) return "red";
    if (rgb == style::green) return "green";
    if (rgb == style::yellow) return "yellow";
    if (rgb == style::blue) return "blue";
    if (rgb == style::teal) return "teal";
    if (rgb == style::peach) return "peach";
    if (rgb == style::overlay) return "ovl";
    if (rgb == style::text) return "text";
    if (rgb == style::mauve) return "mauve";
    if (rgb == style::surface) return "surf";
    return "?";
}

static std::string flat(const style::Block& block, bool color) {
    std::ostringstream out;
    for (const auto& line : block) {
        for (const auto& span : line) {
            if (color && !span.text.empty() && span.text.find_first_not_of(' ') != std::string::npos) {
                const std::string n = tag(span.rgb);
                out << (n == "text" || n == "?" ? "" : "<" + n + ">") << span.text
                    << (n == "text" || n == "?" ? "" : "</" + n + ">");
            } else out << span.text;
        }
        out << "\n";
    }
    return out.str();
}

static tst::observatory::DeviceSample device(unsigned i, double joules, double core) {
    tst::observatory::DeviceSample d;
    d.identity.name = "NVIDIA GeForce RTX 3080";
    d.identity.engine = "sch1-64k";
    d.identity.layout = "12G";
    d.identity.id = "gpu-" + std::to_string(i);
    d.state = "active";
    d.guardian_state = "armed";
    d.board.temperature = core;
    d.board.memory_junction_c = 78.0;
    d.board.watts = 340.0;
    d.board.joules = joules;
    d.board.energy_source = "hardware_counter";
    d.board.fan_speed_percent = 75.0;
    d.board.fan_count = 2;
    d.useful.rolling = 15.0;
    d.useful.cumulative = 14.5;
    d.useful_graphs_per_joule = 0.046;
    d.useful_completed = 1000;
    d.accepted = 10;
    d.rejected = 0;
    d.stale = 0;
    return d;
}

int main(int argc, char** argv) {
    const unsigned width = argc > 1 ? static_cast<unsigned>(std::stoul(argv[1])) : 100;
    const bool color = argc > 2 && std::string(argv[2]) == "color";
    tst::observatory::Snapshot s;
    s.guardian_state = "armed";
    s.mining.elapsed_ms = 600000;
    s.mining.statistics.accepted = 20;
    s.mining.statistics.useful_graphs_completed = 2000;
    s.useful.rolling = 30.0;
    s.useful.cumulative = 29.0;
    // Exactly 3600 J per GPU = exactly 1.00 Wh per GPU, 2.00 Wh aggregate.
    s.devices.push_back(device(0, 3600.0, 85.0));  // core above the 80 C limit
    s.devices.push_back(device(1, 3600.0, 60.0));
    Startup startup;
    startup.pool = "pool.example:14650";
    startup.worker = "probe";
    startup.guardian_limits = {80, 95, 95};   // core 80 C
    startup.guardian_memory_junction_limit_c = 95;
    startup.guardian_hysteresis_c = 5;
    std::cout << "### MULTI-GPU (3600 J each; expect 1.00 Wh per device, 2.00 Wh aggregate; GPU0 core 85 C > limit 80 C)\n";
    std::cout << flat(render_dashboard(s, startup, false, width, true, true), color);
    std::cout << "\n### EXIT-REASON COLORS (header line only)\n";
    for (const char* reason : {"duration_limit", "graph_limit", "submission_limit", "user_interrupt",
                               "device_lost", "gpu_lost", "reconnect_limit", "authentication_failed",
                               "verification_failed", "internal_error", "driver_error",
                               "productive_health_failed", "power_limit", "pool_session_failed"}) {
        auto e = s;
        e.exit_reason = reason;
        const auto block = render_dashboard(e, startup, true, width, true, true);
        std::cout << "  " << reason << " => " << flat({block.front()}, true);
    }
    std::cout << "\n### SINGLE-GPU, no Guardian limits configured / core 85 C (spec 6.4: neutral text)\n";
    {
        auto one = s;
        one.devices.resize(1);
        Startup nolimit = startup;
        nolimit.guardian_limits = {0, 0, 0};
        nolimit.guardian_memory_junction_limit_c = 0;
        const auto block = render_dashboard(one, nolimit, false, width, true, true);
        const auto text_out = flat(block, true);
        std::istringstream in(text_out);
        for (std::string line; std::getline(in, line);)
            if (line.find("Core") != std::string::npos || line.find("VRAM") != std::string::npos) std::cout << line << "\n";
    }
    std::cout << "\n### JSON FALLBACK: no rolling rate in JSON (Current rate must not show the average)\n";
    {
        const std::string json = R"({"worker":{"throughput":{"useful":{"cumulative_graphs_per_second":14.5}},"devices":[]},"session":{"aggregate":{"useful_graphs_per_second":14.5}}})";
        auto snap = snapshot_from_telemetry_json(json);
        if (snap) {
            const auto block = render_dashboard(*snap, startup, false, width, true, true);
            std::istringstream in(flat(block, true));
            for (std::string line; std::getline(in, line);)
                if (line.find("rate") != std::string::npos) std::cout << line << "\n";
        } else std::cout << "  (no snapshot)\n";
    }
    return 0;
}
