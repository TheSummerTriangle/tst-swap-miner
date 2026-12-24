// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "observatory.hpp"
#include "console_style.hpp"
#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace tst::console {
enum class Verbosity { quiet, normal, verbose };
struct Options {
    std::string output = "auto", color = "auto";
    Verbosity verbosity = Verbosity::normal;
    std::string unicode = "auto";
    bool compact = true;
    bool accepted_notifications = false;
    bool job_notifications = false;
    Verbosity event_verbosity = Verbosity::normal;
    unsigned summary_interval_ms = 180000;
};
bool human_output(const Options& options);
using Device = observatory::Device;
struct Startup {
    std::string engine, pool, worker;
    unsigned cpu_workers = 0;
    std::string profile;
    std::string config_path;
    std::string config_summary;
    std::vector<std::string> warnings;
    std::string driver_compatibility;
    std::string memory_layout;
    std::string guardian_state;
    std::string observatory_state;
    std::string advanced_thermal_state;
    std::string qualification;
    std::string gpu, architecture;      // from the launch-time hardware probe
    std::string guardian_detail;        // effective sensor coverage and configured limits
    bool guardian_degraded = false;     // armed, but a configured limit lacks a readable sensor
    // Presentation-only copy of the active Guardian thresholds and hysteresis.
    std::array<unsigned, 3> guardian_limits{}; // core, hotspot, memory (0 = unset)
    unsigned guardian_memory_junction_limit_c = 0;
    unsigned guardian_hysteresis_c = 5;
};
class Display {
public:
    Display(const Options&, Startup, bool supervisor_only = false);
    ~Display();
    void device(Device);
    void event(std::string_view json);
    void stats(const observatory::Snapshot& snapshot);
    // Request the same overview dashboard used by periodic summaries and exit.
    // The JSON overload is for supervisor consoles that only have telemetry JSON.
    void dashboard();
    void dashboard(std::string_view telemetry_json);
    void message(std::string_view label, std::string_view text);
    // Startup failure block: cause, whether mining started, and a recommended next step.
    void startup_failure(std::string_view cause, std::string_view recommendation);
    void panel(std::string_view title, std::string_view body);
    void panel(std::string_view title, const style::Block& body);
    void set_event_verbosity(Verbosity value);
    void set_compact(bool value);
    void set_accepted_notifications(bool value);
    void set_job_notifications(bool value);
    void set_state_path(std::filesystem::path path);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
// Shared overview dashboard renderer used by periodic summaries, H/Overview and
// shutdown output. `snapshot_from_telemetry_json` converts the existing
// Observatory envelope/worker JSON for panel callers that only have JSON.
style::Block render_dashboard(const observatory::Snapshot& snapshot,
                              const Startup& startup, bool exit,
                              unsigned width, bool unicode, bool compact);
std::optional<observatory::Snapshot> snapshot_from_telemetry_json(std::string_view json);
} // namespace tst::console
