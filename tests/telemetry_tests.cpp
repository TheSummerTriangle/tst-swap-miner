// SPDX-License-Identifier: GPL-3.0-or-later
#include "energy_accounting.hpp"
#include "nvml_abi.hpp"
#include "observatory.hpp"
#include "pool_telemetry.hpp"
#include "console_panels.hpp"
#include "yyjson.h"
#include "fake_nvml_control.h"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {
int checks = 0;
void check(bool ok, const char* why) {
    ++checks;
    if (!ok) throw std::runtime_error(why);
}
void near(double a, double b, double epsilon, const char* why) {
    if (!(std::abs(a - b) <= epsilon)) {
        std::cerr << "got " << a << " expected " << b << "\n";
        throw std::runtime_error(why);
    }
    ++checks;
}
using namespace tst::telemetry;
using Parsed = std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)>;
Parsed parse(const std::string& text) {
    Parsed document(yyjson_read(text.data(), text.size(), 0), yyjson_doc_free);
    check(bool(document), "invalid JSON");
    return document;
}

void abi_values() {
    check(sizeof(nvmlTemperature_v1_t) == 12, "temperature struct size");
    check(nvmlTemperature_v1 == 0x0100000CU, "temperature version encoding");
    check(sizeof(nvmlGpuThermalSettings_t) == 64, "thermal settings size");
    check(offsetof(nvmlGpuThermalSettings_t, count) == 0, "thermal count offset");
    check(offsetof(nvmlGpuThermalSettings_t, sensor) == 4, "thermal sensors offset");
    check(sizeof(nvmlFieldValue_t) == 40, "field value size");
    check(offsetof(nvmlFieldValue_t, value) == 32, "field value offset");
    check(nvmlMarginTemperature_v1 == 0x01000008U, "margin version encoding");
    check(sizeof(nvmlFanSpeedInfo_v1_t) == 12, "fan speed info size");
    check(offsetof(nvmlFanSpeedInfo_v1_t, version) == 0 &&
          offsetof(nvmlFanSpeedInfo_v1_t, fan) == 4 &&
          offsetof(nvmlFanSpeedInfo_v1_t, speed) == 8, "fan speed info offsets");
    check(nvmlFanSpeedInfo_v1 == 0x0100000CU, "fan version encoding");
    check(NVML_FAN_POLICY_TEMPERATURE_CONTINOUS_SW == 0 && NVML_FAN_POLICY_MANUAL == 1,
          "fan control policy enum values");
    check(static_cast<int>(NVML_VALUE_TYPE_UNSIGNED_LONG_LONG) == 3, "value type enum");
    check(NVML_CLOCKS_EVENT_REASON_SW_THERMAL_SLOWDOWN == 0x20ULL, "sw thermal mask");
    check(NVML_CLOCKS_EVENT_REASON_HW_THERMAL_SLOWDOWN == 0x40ULL, "hw thermal mask");
    check(NVML_CLOCKS_EVENT_REASON_HW_POWER_BRAKE == 0x80ULL, "hw power brake mask");
    check(NVML_FI_DEV_MEMORY_TEMP == 82 && NVML_FI_DEV_GPU_TEMP == 308, "field ids");
}

void energy_units() {
    near(joules_from_millijoules(1000), 1.0, 1e-12, "mJ to J");
    near(watts_from_milliwatts(340000), 340.0, 1e-12, "mW to W");
    near(kwh_from_joules(3600000.0), 1.0, 1e-12, "J to kWh");
    near(joules_from_kwh(1.0), 3600000.0, 1e-9, "kWh to J");
    near(daily_kwh_from_average_watts(1000.0), 24.0, 1e-12, "daily projection");
    check(electricity_cost(3600000.0, 0.25) && *electricity_cost(3600000.0, 0.25) == 0.25,
          "electricity cost");
    check(!electricity_cost(3600000.0, -0.25), "negative rate rejected");
    check(!electricity_cost(-1.0, 0.25), "negative energy rejected");
}

void energy_counter_and_discontinuity() {
    EnergyAccounting accounting;
    accounting.on_sample(0, 300.0, 100000);
    accounting.on_sample(1000000, 300.0, 300000);
    accounting.on_sample(2000000, 300.0, 500000);
    auto totals = accounting.totals();
    near(totals.counter_j, 400.0, 1e-9, "counter energy");
    near(totals.integrated_j, 0.0, 1e-9, "no integrated when counter valid");
    check(totals.source() == EnergySource::counter, "counter source");
    near(totals.coverage_fraction(), 1.0, 1e-12, "counter coverage");
    near(*totals.average_power_w(), 300.0, 1e-9, "average power");
    check(totals.peak_power_w == 300.0, "peak power");

    EnergyAccounting discontinuity;
    discontinuity.on_sample(0, 300.0, 1000000);
    discontinuity.on_sample(1000000, 300.0, 1200000);
    discontinuity.on_sample(2000000, 300.0, 500000); // unexpected decrease
    totals = discontinuity.totals();
    check(totals.counter_discontinuities == 1, "counter decrease is a discontinuity");
    near(totals.counter_j, 200.0, 1e-9, "pre-discontinuity counter energy");
    near(totals.integrated_j, 300.0, 1e-9, "discontinuity interval falls back to integration");
    check(totals.source() == EnergySource::mixed, "mixed source after discontinuity");
    discontinuity.on_sample(3000000, 300.0, 600000);
    totals = discontinuity.totals();
    near(totals.counter_j, 300.0, 1e-9, "counter resumes from new baseline");
    near(totals.session_j(), 600.0, 1e-9, "no rollover or double count");
}

void energy_source_switching_and_gaps() {
    EnergyAccounting source;
    source.on_sample(0, 300.0, 100000);
    source.on_sample(1000000, 310.0, std::nullopt); // integrated 305 J
    source.on_sample(2000000, 320.0, 500000);       // integrated 315 J; new baseline
    source.on_sample(3000000, 320.0, 600000);       // counter 100 J
    auto totals = source.totals();
    near(totals.integrated_j, 620.0, 1e-9, "switched intervals integrated once");
    near(totals.counter_j, 100.0, 1e-9, "counter resumes after missing sample");
    check(totals.source() == EnergySource::mixed, "source switch is mixed");
    check(totals.unknown_intervals == 0, "adjacent power covers switch");

    EnergyAccounting gap;
    gap.set_max_integration_gap(3.0);
    gap.on_sample(0, 300.0, std::nullopt);
    gap.on_sample(10000000, 300.0, std::nullopt);
    totals = gap.totals();
    near(totals.integrated_j, 0.0, 1e-9, "long power gap not integrated");
    near(totals.unknown_seconds, 10.0, 1e-9, "gap is unknown interval");
    check(totals.unknown_intervals == 1, "unknown interval counted");
    near(totals.coverage_fraction(), 0.0, 1e-12, "gap coverage");

    EnergyAccounting counter_gap;
    counter_gap.on_sample(0, 300.0, 100000);
    counter_gap.on_sample(10000000, 300.0, 500000);
    totals = counter_gap.totals();
    near(totals.counter_j, 400.0, 1e-9, "counter covers missing sample interval");
    near(totals.coverage_fraction(), 1.0, 1e-12, "counter coverage across gap");

    EnergyAccounting timestamps;
    timestamps.on_sample(1000000, 300.0, 100000);
    timestamps.on_sample(1000000, 300.0, 100000);
    timestamps.on_sample(500000, 300.0, 100000);
    timestamps.on_sample(1500000, 300.0, 200000);
    totals = timestamps.totals();
    check(totals.repeated_timestamps == 1 && totals.non_monotonic_timestamps == 1,
          "timestamp anomalies counted");
    near(totals.counter_j, 100.0, 1e-9, "non-monotonic interval not negative or double counted");

    EnergyAccounting paused;
    paused.on_sample(0, 100.0, 100000, true);
    paused.on_sample(1000000, 100.0, 200000, true);
    paused.on_sample(2000000, 100.0, 300000, false);
    totals = paused.totals();
    near(totals.session_j(), 200.0, 1e-9, "session energy includes paused interval");
    near(totals.inactive_j, 100.0, 1e-9, "paused energy separated");
    near(totals.active_j(), 100.0, 1e-9, "active mining energy separated");
}

void energy_continuity_and_provenance() {
    EnergyAccounting continuity;
    continuity.on_sample(0, std::nullopt, 100000, true,
                         EnergyPowerSource::unknown, EnergyCounterSource::total_energy_consumption);
    continuity.on_sample(1000000, std::nullopt, 200000, true,
                         EnergyPowerSource::unknown, EnergyCounterSource::total_energy_consumption);
    continuity.on_unavailable(2000000, true);
    // Counter jumps while unavailable. The new sample must only establish a
    // fresh anchor; the unverified gap is unknown and the old energy stays.
    continuity.on_sample(5000000, std::nullopt, 700000, true,
                         EnergyPowerSource::unknown, EnergyCounterSource::total_energy_consumption);
    auto totals = continuity.totals();
    near(totals.counter_j, 100.0, 1e-9, "unavailable gap not bridged by counter jump");
    check(totals.continuity_breaks == 1, "continuity break counted");
    check(totals.unknown_intervals >= 2, "unavailable and recovery intervals unknown");
    near(totals.unknown_seconds, 4.0, 1e-9, "unknown seconds include outage and recovery gap");
    continuity.on_sample(6000000, std::nullopt, 800000, true,
                         EnergyPowerSource::unknown, EnergyCounterSource::total_energy_consumption);
    totals = continuity.totals();
    near(totals.counter_j, 200.0, 1e-9, "counter resumes after fresh anchor");

    EnergyAccounting counter_domains;
    counter_domains.on_sample(0, 300.0, 100000, true,
                              EnergyPowerSource::conventional_usage,
                              EnergyCounterSource::total_energy_consumption);
    counter_domains.on_sample(1000000, 300.0, 200000, true,
                              EnergyPowerSource::conventional_usage,
                              EnergyCounterSource::total_energy_consumption);
    // Different counter provenance with a much larger value: re-anchor and
    // use the independent power fallback, never subtract unrelated domains.
    counter_domains.on_sample(2000000, 300.0, 5000000, true,
                              EnergyPowerSource::conventional_usage,
                              EnergyCounterSource::field_energy);
    counter_domains.on_sample(3000000, 300.0, 5100000, true,
                              EnergyPowerSource::conventional_usage,
                              EnergyCounterSource::field_energy);
    totals = counter_domains.totals();
    check(totals.counter_source_transitions == 1, "counter source transition counted");
    near(totals.counter_j, 200.0, 1e-9, "counter domains never subtracted");
    near(totals.integrated_j, 300.0, 1e-9, "transition interval covered by power fallback");
    near(totals.unknown_seconds, 0.0, 1e-9, "transition interval explicitly covered");

    EnergyAccounting power_domains;
    power_domains.on_sample(0, 200.0, std::nullopt, true, EnergyPowerSource::driver_average);
    power_domains.on_sample(1000000, 200.0, std::nullopt, true, EnergyPowerSource::driver_average);
    power_domains.on_sample(2000000, 400.0, std::nullopt, true, EnergyPowerSource::driver_instant);
    power_domains.on_sample(3000000, 400.0, std::nullopt, true, EnergyPowerSource::driver_instant);
    totals = power_domains.totals();
    check(totals.power_source_transitions == 1, "power source transition counted");
    near(totals.integrated_j, 600.0, 1e-9, "power domains not bridged across transition");
    check(totals.unknown_intervals == 1, "power source transition interval unknown");
    check(totals.counter_average_power_w() == std::nullopt, "no counter average without counter");
    near(*totals.integrated_average_power_w(), 300.0, 1e-9, "integrated average power");

    EnergyAccounting active_coverage;
    active_coverage.on_sample(0, 100.0, std::nullopt, false);
    active_coverage.on_sample(1000000, 100.0, std::nullopt, false);
    active_coverage.on_sample(2000000, 100.0, std::nullopt, true);
    active_coverage.on_sample(3000000, 100.0, std::nullopt, true);
    totals = active_coverage.totals();
    near(totals.session_j(), 300.0, 1e-9, "session energy includes inactive and active");
    near(totals.inactive_j, 200.0, 1e-9, "inactive energy separated conservatively around transitions");
    near(totals.active_j(), 100.0, 1e-9, "active energy separated");
    near(totals.active_coverage_fraction(), 1.0, 1e-12, "active coverage complete");
    near(*totals.session_average_power_w(), 100.0, 1e-9, "complete session average");
}

void efficiency_math() {
    const auto matched = efficiency_window(
        100, 300, 1000000, 3000000,
        1000.0, 1400.0, 1000000, 3000000);
    check(matched.matched_window, "matched window");
    near(*matched.graphs_per_joule, 0.5, 1e-12, "graphs/J");
    near(*matched.joules_per_graph, 2.0, 1e-12, "J/graph");
    near(*matched.graphs_per_kj, 500.0, 1e-9, "graphs/kJ");
    near(*matched.graphs_per_kwh, 1.8e6, 1e-6, "graphs/kWh");
    near(*matched.average_power_w, 200.0, 1e-9, "window average power");
    check(!efficiency_window(100, 100, 0, 1000000, 0, 100, 0, 1000000).matched_window,
          "zero graph delta rejected");
    check(!efficiency_window(100, 200, 0, 1000000, 100, 100, 0, 1000000).matched_window,
          "zero energy delta rejected");
    check(!efficiency_window(100, 200, 0, 1000000, 0, 100, 0, 5000000).matched_window,
          "mismatched windows rejected");
    check(!efficiency_window(100, 200, 0, 2000000, 0, 100, 0, 3000000).matched_window,
          "1.5 second skew no longer accepted as matched default");
    check(efficiency_window(100, 200, 0, 2000000, 0, 100, 0, 2100000).matched_window,
          "within 250 ms skew accepted");
    check(!efficiency_window(std::nullopt, 200, 0, 1000000, 0, 100, 0, 1000000).matched_window,
          "missing start rejected");
}

void energy_monotonic_high_water() {
    // Mandatory adversarial case: 100 W at 0, 2, 1, 2 s must never exceed 200 J.
    EnergyAccounting backward;
    backward.on_sample(0, 100.0, std::nullopt);
    backward.on_sample(2000000, 100.0, std::nullopt);
    backward.on_sample(1000000, 100.0, std::nullopt);
    backward.on_sample(2000000, 100.0, std::nullopt);
    auto totals = backward.totals();
    check(totals.session_j() <= 200.0 + 1e-9, "backward timestamp never re-counts interval");
    near(totals.session_j(), 200.0, 1e-9, "0,2,1,2 seconds at 100W");
    check(totals.non_monotonic_timestamps == 1 && totals.repeated_timestamps == 1,
          "backward and repeated timestamp anomalies counted");
    check(totals.unknown_intervals == 0, "backward observation does not invent unknown time");
    backward.on_sample(3000000, 100.0, std::nullopt);
    near(backward.totals().session_j(), 300.0, 1e-9, "high-water mark continues after backward sample");

    // Repeated same timestamp updates anchors without carrying an interval.
    EnergyAccounting repeated;
    repeated.on_sample(0, 100.0, std::nullopt);
    repeated.on_sample(1000000, 100.0, std::nullopt);
    repeated.on_sample(1000000, 200.0, std::nullopt);
    repeated.on_sample(2000000, 200.0, std::nullopt);
    totals = repeated.totals();
    near(totals.session_j(), 300.0, 1e-9, "repeated timestamp anchor update without double count");
    check(totals.repeated_timestamps == 1, "repeated timestamp counted once");

    // Repeated timestamp with a missing endpoint clears the anchor.
    EnergyAccounting repeated_missing;
    repeated_missing.on_sample(0, 100.0, std::nullopt);
    repeated_missing.on_sample(1000000, 100.0, std::nullopt);
    repeated_missing.on_sample(1000000, std::nullopt, std::nullopt);
    repeated_missing.on_sample(2000000, 100.0, std::nullopt);
    totals = repeated_missing.totals();
    near(totals.session_j(), 100.0, 1e-9, "repeated missing endpoint breaks integration");
    near(totals.unknown_seconds, 1.0, 1e-9, "repeated missing endpoint records unknown interval");

    // Missing endpoints must not bridge across the missing observation.
    EnergyAccounting missing;
    missing.on_sample(0, 100.0, std::nullopt);
    missing.on_sample(1000000, std::nullopt, std::nullopt);
    missing.on_sample(2000000, 100.0, std::nullopt);
    totals = missing.totals();
    near(totals.integrated_j, 0.0, 1e-9, "missing power endpoint not bridged");
    near(totals.unknown_seconds, 2.0, 1e-9, "missing endpoint intervals unknown");

    // Counter resets preserve prior valid energy and re-anchor safely.
    EnergyAccounting counter_reset;
    counter_reset.on_sample(0, 100.0, 1000000);
    counter_reset.on_sample(1000000, 100.0, 1100000);
    counter_reset.on_sample(2000000, 100.0, 500000);
    counter_reset.on_sample(3000000, 100.0, 600000);
    totals = counter_reset.totals();
    near(totals.counter_j, 200.0, 1e-9, "counter reset preserves and resumes counter energy");
    near(totals.integrated_j, 100.0, 1e-9, "reset interval covered once by power fallback");
    check(totals.counter_discontinuities == 1, "counter reset discontinuity");

    // Backward outage timestamp cannot rewind high-water or discard newer anchor.
    EnergyAccounting outage;
    outage.on_sample(0, 100.0, std::nullopt);
    outage.on_sample(2000000, 100.0, std::nullopt);
    outage.on_unavailable(1000000, true);
    outage.on_sample(3000000, 100.0, std::nullopt);
    totals = outage.totals();
    near(totals.session_j(), 300.0, 1e-9, "backward unavailable timestamp rejected safely");
    check(totals.non_monotonic_timestamps == 1, "backward unavailable timestamp counted");
    check(totals.unknown_seconds == 0.0, "backward unavailable timestamp adds no interval");

    // Forward unavailable interval records unknown time and resumes with a new anchor.
    EnergyAccounting recovery;
    recovery.on_sample(0, 100.0, std::nullopt);
    recovery.on_sample(1000000, 100.0, std::nullopt);
    recovery.on_unavailable(2000000, true);
    recovery.on_unavailable(3000000, true);
    recovery.on_sample(4000000, 100.0, std::nullopt);
    recovery.on_sample(5000000, 100.0, std::nullopt);
    totals = recovery.totals();
    near(totals.session_j(), 200.0, 1e-9, "recovery preserves valid energy and counts only new interval");
    near(totals.unknown_seconds, 3.0, 1e-9, "unavailable and recovery boundaries explicit unknown");
}

void concurrency_and_multi_gpu() {
    EnergyAccounting accounting;
    accounting.on_sample(0, 300.0, 100000);
    std::thread reader([&] {
        for (int i = 0; i < 500; ++i) {
            auto totals = accounting.totals();
            check(totals.session_j() >= 0.0, "concurrent totals readable");
        }
    });
    for (int i = 1; i <= 100; ++i)
        accounting.on_sample(static_cast<std::int64_t>(i) * 1000000, 300.0,
                             100000ULL + static_cast<unsigned long long>(i) * 1000ULL);
    reader.join();
    auto totals = accounting.totals();
    check(totals.samples == 101 && totals.intervals == 100, "concurrent accounting sample count");
    near(totals.counter_j, 100.0, 1e-9, "concurrent accounting energy");

    EnergyAccounting gpu0, gpu1;
    for (int i = 0; i <= 10; ++i) {
        gpu0.on_sample(static_cast<std::int64_t>(i) * 1000000, 200.0,
                       static_cast<std::uint64_t>(i) * 200000ULL);
        gpu1.on_sample(static_cast<std::int64_t>(i) * 1000000, 300.0,
                       static_cast<std::uint64_t>(i) * 300000ULL);
    }
    near(gpu0.totals().session_j(), 2000.0, 1e-9, "GPU 0 accounting");
    near(gpu1.totals().session_j(), 3000.0, 1e-9, "GPU 1 accounting");
    near(gpu0.totals().session_j() + gpu1.totals().session_j(), 5000.0, 1e-9,
         "multi-GPU aggregate");

    EnergyAccounting pause_flag;
    pause_flag.on_sample(0, 100.0, 100000);
    pause_flag.set_paused(true);
    pause_flag.on_sample(1000000, 100.0, 200000);
    pause_flag.set_paused(false);
    check(pause_flag.totals().inactive_j == 100.0, "pause flag separates inactive interval");
}

struct FakeControl {
    void* handle = nullptr;
    void (*reset)() = nullptr;
    void (*set_core_temp)(int) = nullptr;
    void (*set_hotspot_temp)(int) = nullptr;
    void (*set_memory_temp)(int) = nullptr;
    void (*set_power_mw)(unsigned int) = nullptr;
    void (*set_power_usage_mw)(unsigned int) = nullptr;
    void (*set_power_instant_mw)(unsigned int) = nullptr;
    void (*set_power_average_mw)(unsigned int) = nullptr;
    void (*set_power_usage_supported)(int) = nullptr;
    void (*set_power_fields_supported)(int) = nullptr;
    void (*set_field_timestamp_us)(long long) = nullptr;
    void (*set_field_latency_us)(long long) = nullptr;
    void (*set_power_scope_required)(unsigned int) = nullptr;
    void (*set_compute_capability)(int, int) = nullptr;
    void (*set_energy_mj)(unsigned long long) = nullptr;
    void (*set_energy_field_mj)(unsigned long long) = nullptr;
    void (*set_energy_field_supported)(int) = nullptr;
    void (*set_energy_increment)(unsigned long long) = nullptr;
    void (*set_energy_supported)(int) = nullptr;
    void (*set_handle_available)(int) = nullptr;
    void (*set_handle_error)(int) = nullptr;
    void (*set_temperature_v_supported)(int) = nullptr;
    void (*set_thermal_settings_supported)(int) = nullptr;
    void (*set_field_values_supported)(int) = nullptr;
    void (*set_field_failure)(unsigned int, int) = nullptr;
    void (*set_margin_supported)(int) = nullptr;
    void (*set_margin)(int) = nullptr;
    void (*set_throttle_reasons)(unsigned long long) = nullptr;
    void (*set_power_limits)(unsigned int, unsigned int) = nullptr;
    void (*set_architecture)(unsigned int) = nullptr;
    void (*set_device_lost)(int) = nullptr;
    void (*set_version_reject)(int) = nullptr;
    void (*set_legacy_temperature_supported)(int) = nullptr;
    void (*set_uuid)(const char*) = nullptr;
    void (*set_fan_speed)(unsigned int) = nullptr;
    void (*set_fan_count)(unsigned int) = nullptr;
    void (*set_fan_speed_supported)(int) = nullptr;
    void (*set_num_fans_supported)(int) = nullptr;
    void (*set_fan_v2_supported)(int) = nullptr;
    void (*set_fan_rpm_supported)(int) = nullptr;
    void (*set_fan_target_supported)(int) = nullptr;
    void (*set_fan_policy_supported)(int) = nullptr;
    void (*set_fan_rpm_version_reject)(int) = nullptr;
    void (*set_fan_speed_error)(int) = nullptr;
    void (*set_num_fans_error)(int) = nullptr;
    void (*set_fan_values)(unsigned int, unsigned int, unsigned int, unsigned int, unsigned int) = nullptr;
    void (*set_fan_percent)(unsigned int, unsigned int) = nullptr;
    void (*set_fan_rpm)(unsigned int, unsigned int) = nullptr;
    void (*set_fan_target)(unsigned int, unsigned int) = nullptr;
    void (*set_fan_policy)(unsigned int, unsigned int) = nullptr;
    void (*set_fan_v2_error)(unsigned int, int) = nullptr;
    void (*set_fan_rpm_error)(unsigned int, int) = nullptr;
    void (*set_fan_target_error)(unsigned int, int) = nullptr;
    void (*set_fan_policy_error)(unsigned int, int) = nullptr;
    unsigned int (*temperature_v_calls)() = nullptr;
    unsigned int (*thermal_settings_calls)() = nullptr;
    unsigned int (*field_calls)() = nullptr;
    unsigned int (*total_energy_calls)() = nullptr;
    unsigned int (*fan_speed_calls)() = nullptr;
    unsigned int (*num_fans_calls)() = nullptr;
    unsigned int (*fan_v2_calls)() = nullptr;
    unsigned int (*fan_rpm_calls)() = nullptr;
    unsigned int (*fan_target_calls)() = nullptr;
    unsigned int (*fan_policy_calls)() = nullptr;

    template <class Fn> Fn sym(const char* name) const {
        return reinterpret_cast<Fn>(dlsym(handle, name));
    }
    explicit FakeControl(const char* path) {
        handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        check(handle != nullptr, "fake NVML dlopen failed");
        reset = sym<void (*)()>("tst_fake_nvml_reset");
        set_core_temp = sym<void (*)(int)>("tst_fake_nvml_set_core_temp");
        set_hotspot_temp = sym<void (*)(int)>("tst_fake_nvml_set_hotspot_temp");
        set_memory_temp = sym<void (*)(int)>("tst_fake_nvml_set_memory_temp");
        set_power_mw = sym<void (*)(unsigned int)>("tst_fake_nvml_set_power_mw");
        set_power_usage_mw = sym<void (*)(unsigned int)>("tst_fake_nvml_set_power_usage_mw");
        set_power_instant_mw = sym<void (*)(unsigned int)>("tst_fake_nvml_set_power_instant_mw");
        set_power_average_mw = sym<void (*)(unsigned int)>("tst_fake_nvml_set_power_average_mw");
        set_power_usage_supported = sym<void (*)(int)>("tst_fake_nvml_set_power_usage_supported");
        set_power_fields_supported = sym<void (*)(int)>("tst_fake_nvml_set_power_fields_supported");
        set_field_timestamp_us = sym<void (*)(long long)>("tst_fake_nvml_set_field_timestamp_us");
        set_field_latency_us = sym<void (*)(long long)>("tst_fake_nvml_set_field_latency_us");
        set_power_scope_required = sym<void (*)(unsigned int)>("tst_fake_nvml_set_power_scope_required");
        set_compute_capability = sym<void (*)(int, int)>("tst_fake_nvml_set_compute_capability");
        set_energy_mj = sym<void (*)(unsigned long long)>("tst_fake_nvml_set_energy_mj");
        set_energy_field_mj = sym<void (*)(unsigned long long)>("tst_fake_nvml_set_energy_field_mj");
        set_energy_field_supported = sym<void (*)(int)>("tst_fake_nvml_set_energy_field_supported");
        set_energy_increment = sym<void (*)(unsigned long long)>("tst_fake_nvml_set_energy_increment");
        set_energy_supported = sym<void (*)(int)>("tst_fake_nvml_set_energy_supported");
        set_handle_available = sym<void (*)(int)>("tst_fake_nvml_set_handle_available");
        set_handle_error = sym<void (*)(int)>("tst_fake_nvml_set_handle_error");
        set_temperature_v_supported = sym<void (*)(int)>("tst_fake_nvml_set_temperature_v_supported");
        set_thermal_settings_supported = sym<void (*)(int)>("tst_fake_nvml_set_thermal_settings_supported");
        set_field_values_supported = sym<void (*)(int)>("tst_fake_nvml_set_field_values_supported");
        set_field_failure = sym<void (*)(unsigned int, int)>("tst_fake_nvml_set_field_failure");
        set_margin_supported = sym<void (*)(int)>("tst_fake_nvml_set_margin_supported");
        set_margin = sym<void (*)(int)>("tst_fake_nvml_set_margin");
        set_throttle_reasons = sym<void (*)(unsigned long long)>("tst_fake_nvml_set_throttle_reasons");
        set_power_limits = sym<void (*)(unsigned int, unsigned int)>("tst_fake_nvml_set_power_limits");
        set_architecture = sym<void (*)(unsigned int)>("tst_fake_nvml_set_architecture");
        set_device_lost = sym<void (*)(int)>("tst_fake_nvml_set_device_lost");
        set_version_reject = sym<void (*)(int)>("tst_fake_nvml_set_version_reject");
        set_legacy_temperature_supported = sym<void (*)(int)>("tst_fake_nvml_set_legacy_temperature_supported");
        set_uuid = sym<void (*)(const char*)>("tst_fake_nvml_set_uuid");
        set_fan_speed = sym<void (*)(unsigned int)>("tst_fake_nvml_set_fan_speed");
        set_fan_count = sym<void (*)(unsigned int)>("tst_fake_nvml_set_fan_count");
        set_fan_speed_supported = sym<void (*)(int)>("tst_fake_nvml_set_fan_speed_supported");
        set_num_fans_supported = sym<void (*)(int)>("tst_fake_nvml_set_num_fans_supported");
        set_fan_v2_supported = sym<void (*)(int)>("tst_fake_nvml_set_fan_v2_supported");
        set_fan_rpm_supported = sym<void (*)(int)>("tst_fake_nvml_set_fan_rpm_supported");
        set_fan_target_supported = sym<void (*)(int)>("tst_fake_nvml_set_fan_target_supported");
        set_fan_policy_supported = sym<void (*)(int)>("tst_fake_nvml_set_fan_policy_supported");
        set_fan_rpm_version_reject = sym<void (*)(int)>("tst_fake_nvml_set_fan_rpm_version_reject");
        set_fan_speed_error = sym<void (*)(int)>("tst_fake_nvml_set_fan_speed_error");
        set_num_fans_error = sym<void (*)(int)>("tst_fake_nvml_set_num_fans_error");
        set_fan_values = sym<void (*)(unsigned int, unsigned int, unsigned int, unsigned int, unsigned int)>("tst_fake_nvml_set_fan_values");
        set_fan_percent = sym<void (*)(unsigned int, unsigned int)>("tst_fake_nvml_set_fan_percent");
        set_fan_rpm = sym<void (*)(unsigned int, unsigned int)>("tst_fake_nvml_set_fan_rpm");
        set_fan_target = sym<void (*)(unsigned int, unsigned int)>("tst_fake_nvml_set_fan_target");
        set_fan_policy = sym<void (*)(unsigned int, unsigned int)>("tst_fake_nvml_set_fan_policy");
        set_fan_v2_error = sym<void (*)(unsigned int, int)>("tst_fake_nvml_set_fan_v2_error");
        set_fan_rpm_error = sym<void (*)(unsigned int, int)>("tst_fake_nvml_set_fan_rpm_error");
        set_fan_target_error = sym<void (*)(unsigned int, int)>("tst_fake_nvml_set_fan_target_error");
        set_fan_policy_error = sym<void (*)(unsigned int, int)>("tst_fake_nvml_set_fan_policy_error");
        temperature_v_calls = sym<unsigned int (*)()>("tst_fake_nvml_temperature_v_calls");
        thermal_settings_calls = sym<unsigned int (*)()>("tst_fake_nvml_thermal_settings_calls");
        field_calls = sym<unsigned int (*)()>("tst_fake_nvml_field_calls");
        total_energy_calls = sym<unsigned int (*)()>("tst_fake_nvml_total_energy_calls");
        fan_speed_calls = sym<unsigned int (*)()>("tst_fake_nvml_fan_speed_calls");
        num_fans_calls = sym<unsigned int (*)()>("tst_fake_nvml_num_fans_calls");
        fan_v2_calls = sym<unsigned int (*)()>("tst_fake_nvml_fan_v2_calls");
        fan_rpm_calls = sym<unsigned int (*)()>("tst_fake_nvml_fan_rpm_calls");
        fan_target_calls = sym<unsigned int (*)()>("tst_fake_nvml_fan_target_calls");
        fan_policy_calls = sym<unsigned int (*)()>("tst_fake_nvml_fan_policy_calls");
        check(reset && set_core_temp && set_energy_increment && set_device_lost && set_uuid &&
              set_power_instant_mw && set_power_average_mw && set_power_usage_supported &&
              set_field_timestamp_us && set_power_scope_required && set_energy_field_mj &&
              set_compute_capability && set_handle_available &&
              set_fan_speed && set_fan_count && set_fan_speed_supported && set_num_fans_supported &&
              set_fan_v2_supported && set_fan_rpm_supported && set_fan_target_supported &&
              set_fan_policy_supported && set_fan_rpm_version_reject && set_fan_speed_error &&
              set_num_fans_error && set_fan_values && set_fan_percent && set_fan_rpm &&
              set_fan_target && set_fan_policy && set_fan_v2_error && set_fan_rpm_error &&
              set_fan_target_error && set_fan_policy_error && fan_speed_calls && num_fans_calls &&
              fan_v2_calls && fan_rpm_calls && fan_target_calls && fan_policy_calls,
              "fake control symbols missing");
    }
};

tst::console::BoardSample wait_sample(tst::console::BoardMonitor& monitor, unsigned ms = 240) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    return monitor.read();
}

class FeedCapture {
public:
    FeedCapture()
        : feed(100, [this](const tst::observatory::Snapshot& snapshot, bool) {
              std::lock_guard lock(mutex);
              last = snapshot;
              ++received;
              changed.notify_all();
          }) {
        feed.device({"Fake RTX 3080", "ada", "0000:01:00.0", "12G", "cuda", "gpu-0",
                     "sch1-64k", "active", "GPU-FAKE-0001"});
    }
    tst::observatory::Snapshot submit(std::uint64_t elapsed_ms, std::uint64_t useful,
                                      tst::stratum::PoolState state = tst::stratum::PoolState::active) {
        tst::stratum::TelemetrySample sample;
        sample.elapsed_ms = elapsed_ms;
        sample.pool_state = state;
        sample.statistics.useful_graphs_completed = useful;
        sample.statistics.solver_graphs_completed = useful;
        const auto expected = ++submitted;
        feed.submit(sample);
        std::unique_lock lock(mutex);
        const bool arrived = changed.wait_for(lock, std::chrono::seconds(3),
            [&] { return received >= expected; });
        check(arrived, "Feed efficiency snapshot arrived");
        return *last;
    }
private:
    std::mutex mutex;
    std::condition_variable changed;
    std::optional<tst::observatory::Snapshot> last;
    std::uint64_t received = 0, submitted = 0;
public:
    tst::observatory::Feed feed;
};

void feed_efficiency_adversarial(const char* fake_path) {
    setenv("TST_NVML_LIBRARY", fake_path, 1);
    FakeControl fake(fake_path);

    auto configure_power_only = [&] {
        fake.reset();
        fake.set_energy_supported(0);
        fake.set_energy_field_supported(0);
        fake.set_power_usage_supported(1);
        fake.set_power_fields_supported(1);
        fake.set_power_mw(100000);
        fake.set_power_usage_mw(100000);
        fake.set_power_instant_mw(100000);
        fake.set_power_average_mw(100000);
    };

    // Complete matched active window produces a real efficiency value.
    configure_power_only();
    {
        FeedCapture capture;
        capture.submit(1000, 0); // creates monitor
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const auto baseline = capture.submit(1100, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(650));
        const auto current = capture.submit(1800, 100);
        const auto& b0 = baseline.devices.front().board;
        const auto& b1 = current.devices.front().board;
        const auto efficiency = current.devices.front().useful_graphs_per_joule;
        check(efficiency && *efficiency > 0.0, "matched complete active window yields efficiency");
        const double expected = 100.0 / (*b1.energy_active_j - *b0.energy_active_j);
        near(*efficiency, expected, expected * 1e-6 + 1e-9,
             "Feed efficiency divides matched active energy and graph deltas");
        check(b1.energy_unknown_intervals == 0 &&
              b1.energy_counter_discontinuities == 0,
              "clean matched window has no quality anomalies");
    }

    // Unknown energy interval inside the window invalidates rolling efficiency.
    configure_power_only();
    {
        FeedCapture capture;
        capture.submit(1000, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const auto baseline = capture.submit(1100, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        fake.set_power_usage_supported(0);
        fake.set_power_fields_supported(0);
        fake.set_energy_supported(0);
        fake.set_energy_field_supported(0);
        std::this_thread::sleep_for(std::chrono::milliseconds(260));
        const auto current = capture.submit(1800, 100);
        check(current.devices.front().board.energy_unknown_intervals >
              baseline.devices.front().board.energy_unknown_intervals,
              "unavailable interval recorded as unknown in Feed");
        check(!current.devices.front().useful_graphs_per_joule,
              "unknown energy interval invalidates Feed efficiency");
        configure_power_only();
    }

    // Cached field timestamp invalidates rolling efficiency (stale is also checked).
    configure_power_only();
    {
        FeedCapture capture;
        capture.submit(1000, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        capture.submit(1100, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(550));
        const auto cached_time = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        fake.set_field_timestamp_us(cached_time);
        fake.set_power_usage_supported(0);
        std::this_thread::sleep_for(std::chrono::milliseconds(320));
        const auto cached = capture.submit(1700, 100);
        check(cached.devices.front().board.power_driver_average_sensor.validity == "cached" ||
              cached.devices.front().board.power_driver_average_sensor.freshness == "cached",
              "cached field observation reached Feed");
        check(!cached.devices.front().useful_graphs_per_joule,
              "cached observation invalidates Feed efficiency");
        fake.set_field_timestamp_us(cached_time - 10'000'000LL);
        std::this_thread::sleep_for(std::chrono::milliseconds(220));
        const auto stale = capture.submit(1900, 120);
        check(stale.devices.front().board.power_driver_average_sensor.validity == "stale" ||
              stale.devices.front().board.power_driver_average_sensor.freshness == "stale",
              "stale field observation reached Feed");
        check(!stale.devices.front().useful_graphs_per_joule,
              "stale observation invalidates Feed efficiency");
    }

    // Counter discontinuity invalidates rolling efficiency for the window.
    fake.reset();
    fake.set_energy_supported(1);
    fake.set_energy_field_supported(1);
    fake.set_energy_mj(1000000);
    fake.set_energy_increment(10000);
    {
        FeedCapture capture;
        capture.submit(1000, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const auto baseline = capture.submit(1100, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(550));
        fake.set_energy_increment(0);
        fake.set_energy_mj(100000);
        std::this_thread::sleep_for(std::chrono::milliseconds(320));
        const auto current = capture.submit(1700, 100);
        check(current.devices.front().board.energy_counter_discontinuities >
              baseline.devices.front().board.energy_counter_discontinuities,
              "counter discontinuity recorded in Feed");
        check(!current.devices.front().useful_graphs_per_joule,
              "counter discontinuity invalidates Feed efficiency");
    }

    // Active/inactive transitions make the spanning window ambiguous.
    configure_power_only();
    {
        FeedCapture capture;
        capture.submit(1000, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        capture.submit(1100, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(550));
        capture.submit(1650, 50, tst::stratum::PoolState::offline);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const auto resumed = capture.submit(1950, 100);
        check(!resumed.devices.front().useful_graphs_per_joule,
              "ambiguous active/inactive transition invalidates Feed efficiency");
    }

    // Device identity change invalidates the efficiency window.
    configure_power_only();
    {
        FeedCapture capture;
        capture.submit(1000, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        capture.submit(1100, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(550));
        fake.set_device_lost(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(180));
        fake.set_uuid("GPU-FAKE-0002");
        fake.set_device_lost(0);
        tst::observatory::Snapshot current;
        bool recovered = false;
        for (int i = 0; i < 60 && !recovered; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            current = capture.submit(1200 + static_cast<std::uint64_t>(i) * 50, 50 + i);
            recovered = current.devices.size() == 1 &&
                current.devices.front().identity.uuid == "GPU-FAKE-0002" &&
                !current.devices.front().board.device_lost;
        }
        check(recovered, "Feed observed identity change reacquisition");
        check(!current.devices.front().useful_graphs_per_joule,
              "device identity change invalidates Feed efficiency");
    }

    // Unmatched measurement boundaries (graph span 4 s vs board span ~0.1 s)
    // reject the window instead of dividing complete graphs by partial energy.
    configure_power_only();
    {
        FeedCapture capture;
        capture.submit(1000, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        capture.submit(1100, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(140));
        const auto skewed = capture.submit(5100, 100);
        check(!skewed.devices.front().useful_graphs_per_joule,
              "unmatched graph/energy measurement boundaries invalidate Feed efficiency");
    }
}

void fan_runtime_scenarios(const char* fake_path) {
    setenv("TST_NVML_LIBRARY", fake_path, 1);
    FakeControl fake(fake_path);
    using Clock = std::chrono::steady_clock;
    using tst::console::BoardMonitor;
    using tst::console::probe_nvml;

    // Multiple fans with independent percentage/RPM, target speed differing
    // from reported speed, and automatic/manual control policies. Readings are
    // vendor-reported intended speeds, never measured tachometer provenance.
    fake.reset();
    fake.set_fan_speed(75);
    fake.set_fan_count(2);
    fake.set_fan_values(0, 75, 2140, 80, 0);
    fake.set_fan_values(1, 72, 2105, 80, 1);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        auto sample = wait_sample(monitor);
        check(sample.fan_speed_percent && *sample.fan_speed_percent == 75.0,
              "board-level fan percentage");
        check(sample.fan_count && *sample.fan_count == 2, "fan count");
        check(sample.fans.size() == 2, "two individual fans");
        const auto& f0 = sample.fans[0];
        const auto& f1 = sample.fans[1];
        check(f0.index == 0 && f1.index == 1, "zero-based stable fan indices");
        check(f0.speed_percent && *f0.speed_percent == 75.0 &&
              f0.speed_rpm && *f0.speed_rpm == 2140.0 &&
              f0.target_percent && *f0.target_percent == 80.0 &&
              f0.control_policy && *f0.control_policy == "automatic",
              "fan 0 independent readings and automatic policy");
        check(f1.speed_percent && *f1.speed_percent == 72.0 &&
              f1.speed_rpm && *f1.speed_rpm == 2105.0 &&
              f1.target_percent && *f1.target_percent == 80.0 &&
              f1.control_policy && *f1.control_policy == "manual",
              "fan 1 independent readings and manual policy");
        check(f0.speed_sensor.source == "nvmlDeviceGetFanSpeed_v2" &&
              f0.speed_sensor.validity == "valid" &&
              f0.rpm_sensor.source == "nvmlDeviceGetFanSpeedRPM" &&
              f0.target_sensor.source == "nvmlDeviceGetTargetFanSpeed" &&
              f0.policy_sensor.source == "nvmlDeviceGetFanControlPolicy_v2",
              "fan provenance sources");
        check(f0.speed_sensor.display_only && f0.rpm_sensor.display_only &&
              sample.fan_speed_sensor.display_only, "fan telemetry display-only");
        check(f0.speed_sensor.qualification == "vendor_reported" &&
              (sample.fan_speed_sensor.freshness == "collection_time_only" ||
               sample.fan_speed_sensor.freshness == "cached") &&
              sample.fan_sampled_unix_ms > 0, "fan freshness and timestamp");
        check(sample.fan_speed_sensor.source == "nvmlDeviceGetFanSpeed" &&
              sample.fan_count_sensor.source == "nvmlDeviceGetNumFans" &&
              sample.fan_count_sensor.validity == "valid", "board fan sensor status");

        std::this_thread::sleep_for(std::chrono::milliseconds(90));
        const auto cached = monitor.read();
        check(cached.fan_speed_percent && *cached.fan_speed_percent == 75.0 &&
              cached.fan_speed_sensor.freshness == "cached" &&
              cached.fan_speed_sensor.repeated_cached &&
              cached.fan_speed_sensor.sample_age_ms >= 0 &&
              cached.fans.size() == 2 && cached.fans[0].speed_sensor.freshness == "cached",
              "fan readings cached between low-frequency polls");
    }

    // Zero percent and zero RPM are legitimate; percentages above 100% are preserved.
    fake.reset();
    fake.set_fan_count(1);
    fake.set_fan_speed(0);
    fake.set_fan_values(0, 0, 0, 0, 0);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        const auto sample = wait_sample(monitor);
        check(sample.fan_speed_percent && *sample.fan_speed_percent == 0.0 &&
              sample.fans.size() == 1 && sample.fans[0].speed_percent &&
              *sample.fans[0].speed_percent == 0.0 && sample.fans[0].speed_rpm &&
              *sample.fans[0].speed_rpm == 0.0 && sample.fans[0].target_percent &&
              *sample.fans[0].target_percent == 0.0,
              "genuine zero fan percentage and RPM preserved");
    }
    fake.reset();
    fake.set_fan_count(2);
    fake.set_fan_speed(105);
    fake.set_fan_values(0, 112, 3300, 120, 1);
    fake.set_fan_values(1, 101, 3000, 105, 0);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        const auto sample = wait_sample(monitor);
        check(sample.fan_speed_percent && *sample.fan_speed_percent == 105.0 &&
              sample.fans[0].speed_percent && *sample.fans[0].speed_percent == 112.0 &&
              sample.fans[1].speed_percent && *sample.fans[1].speed_percent == 101.0 &&
              sample.fans[0].target_percent && *sample.fans[0].target_percent == 120.0,
              "percentages above 100 preserved and target distinct");
    }

    // Legacy board percentage only; no per-fan identities are invented.
    fake.reset();
    fake.set_fan_speed(80);
    fake.set_num_fans_supported(0);
    fake.set_fan_v2_supported(0);
    fake.set_fan_rpm_supported(0);
    fake.set_fan_target_supported(0);
    fake.set_fan_policy_supported(0);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        const auto sample = wait_sample(monitor);
        check(sample.fan_speed_percent && *sample.fan_speed_percent == 80.0,
              "legacy board fan percentage");
        check(!sample.fan_count && sample.fans.empty(),
              "legacy board percentage does not invent fan identities");
        check(sample.fan_count_sensor.validity == "unsupported" &&
              sample.fan_speed_sensor.validity == "valid", "legacy fan validity");
    }
    // Missing fan count prevents per-fan enumeration even if v2 symbols exist.
    fake.reset();
    fake.set_fan_speed(81);
    fake.set_num_fans_supported(0);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        const auto sample = wait_sample(monitor);
        check(sample.fan_speed_percent && *sample.fan_speed_percent == 81.0 &&
              !sample.fan_count && sample.fans.empty(), "unavailable fan count");
        check(fake.fan_v2_calls() == 0, "no per-fan query without fan count");
    }

    // Unsupported functions degrade to null with explicit validity.
    fake.reset();
    fake.set_fan_speed_supported(0);
    fake.set_num_fans_supported(0);
    fake.set_fan_v2_supported(0);
    fake.set_fan_rpm_supported(0);
    fake.set_fan_target_supported(0);
    fake.set_fan_policy_supported(0);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        const auto sample = wait_sample(monitor);
        check(!sample.fan_speed_percent && !sample.fan_count && sample.fans.empty(),
              "unsupported fan functions remain null");
        check(sample.fan_speed_sensor.validity == "unsupported" &&
              sample.fan_count_sensor.validity == "unsupported", "unsupported fan validity");
        check(sample.temperature && sample.watts, "core telemetry survives unsupported fans");
    }

    // Unsupported RPM structure version is contained and not retried forever.
    fake.reset();
    fake.set_fan_rpm_version_reject(1);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        const auto sample = wait_sample(monitor);
        check(sample.fans.size() == 2 && sample.fans[0].speed_percent &&
              sample.fans[0].speed_percent == 75.0, "per-fan speed survives RPM mismatch");
        check(!sample.fans[0].speed_rpm && sample.fans[0].rpm_sensor.validity == "version_mismatch",
              "RPM version mismatch explicit");
        const auto calls = fake.fan_rpm_calls();
        check(calls == 2, "RPM mismatch attempt bounded");
        std::this_thread::sleep_for(std::chrono::milliseconds(180));
        (void)monitor.read();
        check(fake.fan_rpm_calls() == calls, "terminal RPM mismatch not polled repeatedly");
    }

    // Excessive/malformed fan count is rejected defensively.
    fake.reset();
    fake.set_fan_count(1000);
    fake.set_fan_speed(77);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        const auto sample = wait_sample(monitor);
        check(sample.fan_speed_percent && *sample.fan_speed_percent == 77.0 &&
              !sample.fan_count && sample.fans.empty(), "malformed fan count rejected");
        check(sample.fan_count_sensor.validity == "invalid", "malformed count invalid");
        check(fake.fan_v2_calls() == 0 && fake.fan_rpm_calls() == 0,
              "malformed fan count does not enumerate fans");
    }

    // Partial per-fan availability and invalid fan index do not fabricate data.
    fake.reset();
    fake.set_fan_count(3);
    fake.set_fan_values(0, 70, 2000, 70, 0);
    fake.set_fan_values(1, 71, 2010, 71, 0);
    fake.set_fan_values(2, 72, 2020, 72, 0);
    fake.set_fan_v2_error(1, 2);  // NVML_ERROR_INVALID_ARGUMENT
    fake.set_fan_rpm_error(2, 3); // NVML_ERROR_NOT_SUPPORTED
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        const auto sample = wait_sample(monitor);
        check(sample.fans.size() == 3, "three fan identities from valid count");
        check(sample.fans[0].speed_percent && sample.fans[0].speed_rpm &&
              sample.fans[0].target_percent && sample.fans[0].control_policy,
              "fan 0 fully available");
        check(!sample.fans[1].speed_percent &&
              sample.fans[1].speed_sensor.validity == "invalid" &&
              sample.fans[1].speed_rpm && *sample.fans[1].speed_rpm == 2010.0,
              "invalid fan index leaves value null and other sensors available");
        check(sample.fans[2].speed_percent && *sample.fans[2].speed_percent == 72.0 &&
              !sample.fans[2].speed_rpm &&
              sample.fans[2].rpm_sensor.validity == "unsupported",
              "partial per-fan RPM support");
    }

    // Fanless device: successful zero count is valid and no fan identities exist.
    fake.reset();
    fake.set_fan_count(0);
    fake.set_fan_speed_supported(0);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        const auto sample = wait_sample(monitor);
        check(sample.fan_count && *sample.fan_count == 0 && sample.fans.empty(),
              "fanless zero fan count preserved");
        check(!sample.fan_speed_percent &&
              sample.fan_speed_sensor.validity == "unsupported",
              "fanless board speed unsupported");
        check(fake.fan_v2_calls() == 0, "fanless device does not query individual fans");
    }

    // Insufficient permissions remain explicit and are not fabricated as zero.
    fake.reset();
    fake.set_fan_count(1);
    fake.set_fan_speed(75);
    fake.set_fan_values(0, 70, 2000, 70, 0);
    fake.set_fan_speed_error(4); // NVML_ERROR_NO_PERMISSION
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        const auto sample = wait_sample(monitor, 160);
        check(!sample.fan_speed_percent &&
              sample.fan_speed_sensor.validity == "permission_denied",
              "fan permission denied explicit");
        check(sample.fans.size() == 1 && sample.fans[0].speed_percent &&
              sample.fans[0].speed_percent == 70.0,
              "individual fan query unaffected by board permission failure");
    }

    // Temporary errors are isolated and recover on a bounded cadence.
    fake.reset();
    fake.set_fan_count(1);
    fake.set_fan_values(0, 65, 1800, 65, 0);
    fake.set_fan_speed_error(10); // NVML_ERROR_TIMEOUT
    fake.set_fan_v2_error(0, 27); // NVML_ERROR_NOT_READY
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        const auto failed = wait_sample(monitor, 160);
        check(!failed.fan_speed_percent &&
              failed.fan_speed_sensor.validity == "temporarily_unavailable",
              "temporary board fan failure not fabricated");
        check(failed.fans.size() == 1 && !failed.fans[0].speed_percent &&
              failed.fans[0].speed_sensor.validity == "temporarily_unavailable" &&
              failed.fans[0].speed_rpm && *failed.fans[0].speed_rpm == 1800.0,
              "per-fan temporary failure isolated");
        const auto failed_board_calls = fake.fan_speed_calls();
        const auto failed_fan_calls = fake.fan_v2_calls();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        check(fake.fan_speed_calls() == failed_board_calls &&
              fake.fan_v2_calls() == failed_fan_calls,
              "transient fan failures do not retry in a tight loop");
        fake.set_fan_speed_error(0);
        fake.set_fan_v2_error(0, 0);
        bool recovered = false;
        tst::console::BoardSample sample;
        const auto deadline = Clock::now() + std::chrono::seconds(3);
        while (Clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            sample = monitor.read();
            if (sample.fan_speed_percent && sample.fans.size() == 1 &&
                sample.fans[0].speed_percent) {
                recovered = true;
                break;
            }
        }
        check(recovered, "fan telemetry recovers after transient failure");
        check(sample.fan_speed_percent && *sample.fan_speed_percent == 75.0 &&
              sample.fans[0].speed_percent && *sample.fans[0].speed_percent == 65.0,
              "recovered fan values");
    }

    // Device loss and identity change clear fan state and never carry stale values.
    fake.reset();
    fake.set_fan_count(1);
    fake.set_fan_speed(75);
    fake.set_fan_values(0, 70, 2000, 70, 0);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        auto sample = wait_sample(monitor);
        check(sample.gpu_uuid == "GPU-FAKE-0001" && sample.fans.size() == 1 &&
              sample.fans[0].speed_percent && *sample.fans[0].speed_percent == 70.0,
              "initial fan identity");
        fake.set_uuid("GPU-FAKE-0002");
        fake.set_fan_speed(90);
        fake.set_fan_values(0, 88, 2500, 88, 1);
        fake.set_device_lost(1);
        bool saw_lost = false;
        const auto lost_deadline = Clock::now() + std::chrono::seconds(2);
        while (Clock::now() < lost_deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            sample = monitor.read();
            if (sample.device_lost) { saw_lost = true; break; }
        }
        check(saw_lost, "device loss observed");
        check(!sample.fan_speed_percent && !sample.fan_count && sample.fans.empty(),
              "device loss clears fan readings");
        fake.set_device_lost(0);
        bool recovered = false;
        const auto recovered_deadline = Clock::now() + std::chrono::seconds(4);
        while (Clock::now() < recovered_deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
            sample = monitor.read();
            if (sample.gpu_uuid == "GPU-FAKE-0002" && sample.fans.size() == 1 &&
                sample.fans[0].speed_percent && sample.fan_speed_percent) {
                recovered = true;
                break;
            }
        }
        check(recovered && sample.fan_speed_percent && *sample.fan_speed_percent == 90.0 &&
              sample.fans[0].speed_percent && *sample.fans[0].speed_percent == 88.0 &&
              sample.fans[0].speed_rpm && *sample.fans[0].speed_rpm == 2500.0,
              "reacquired device exposes new fan values");
        check(sample.identity_changed || sample.reacquired,
              "fan identity change flagged");
    }

    // Diagnostics summary classification for capability and availability.
    fake.reset();
    {
        const auto summary = probe_nvml();
        check(summary.available && summary.devices.size() == 1, "fan summary available");
        const auto& device = summary.devices[0];
        check(device.fan_speed && device.fan_count && device.fan_count_value == 2 &&
              device.fan_individual_speed && device.fan_rpm && device.fan_target &&
              device.fan_policy && device.fan_status == "supported",
              "fan summary full capability");
    }
    fake.reset();
    fake.set_num_fans_supported(0);
    fake.set_fan_v2_supported(0);
    fake.set_fan_rpm_supported(0);
    fake.set_fan_target_supported(0);
    fake.set_fan_policy_supported(0);
    {
        const auto summary = probe_nvml();
        check(summary.devices.size() == 1 && summary.devices[0].fan_speed &&
              !summary.devices[0].fan_individual_speed &&
              summary.devices[0].fan_status == "board_percentage_only",
              "fan summary board percentage only");
    }
    fake.reset();
    fake.set_fan_speed_supported(0);
    fake.set_num_fans_supported(0);
    {
        const auto summary = probe_nvml();
        check(summary.devices.size() == 1 &&
              summary.devices[0].fan_status == "unsupported",
              "fan summary unsupported");
    }
    fake.reset();
    fake.set_fan_speed_error(10);
    fake.set_num_fans_supported(0);
    {
        const auto summary = probe_nvml();
        check(summary.devices.size() == 1 &&
              summary.devices[0].fan_status == "temporarily_unavailable",
              "fan summary temporarily unavailable");
    }
}

void runtime_scenarios(const char* fake_path) {
    setenv("TST_NVML_LIBRARY", fake_path, 1);
    FakeControl fake(fake_path);
    using tst::console::BoardMonitor;
    using tst::console::probe_nvml;

    // Full ABI path with Ada thermal limits and power metadata.
    fake.reset();
    fake.set_energy_increment(1000);
    fake.set_throttle_reasons(NVML_CLOCKS_EVENT_REASON_SW_POWER_CAP |
                             NVML_CLOCKS_EVENT_REASON_HW_THERMAL_SLOWDOWN);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        auto sample = wait_sample(monitor);
        check(sample.temperature && std::abs(*sample.temperature - 58.0) < 1e-9, "core temperature");
        check(sample.hotspot_c && *sample.hotspot_c == 72.0, "hotspot die maximum");
        check(sample.memory_c && *sample.memory_c == 68.0, "VRAM temperature");
        near(sample.hotspot_delta_c.value_or(-1000), 14.0, 1e-9, "hotspot delta");
        check(sample.watts && *sample.watts == 340.0, "mW to W conversion");
        check(sample.power_usage_w && *sample.power_usage_w == 340.0, "conventional power usage");
        check(sample.power_usage_semantics == "driver_averaged_1s", "conventional usage semantics");
        check(sample.power_instantaneous_w && *sample.power_instantaneous_w == 343.8,
              "field instantaneous power mW to W");
        check(sample.power_driver_average_w && *sample.power_driver_average_w == 339.7,
              "field averaged power mW to W");
        check(sample.power_integration_w && *sample.power_integration_w == 339.7,
              "integration selects averaged field source");
        check(sample.power_integration_source == "NVML_FI_DEV_POWER_AVERAGE",
              "integration source identity");
        check(sample.power_average_w && *sample.power_average_w > 0.0, "average power");
        check(sample.power_peak_w && *sample.power_peak_w == 339.7, "peak power");
        check(sample.power_limit_w && *sample.power_limit_w == 350.0, "power limit");
        check(sample.enforced_power_limit_w && *sample.enforced_power_limit_w == 345.0, "enforced limit");
        check(sample.shutdown_threshold_c && *sample.shutdown_threshold_c == 90.0, "Ada shutdown field limit");
        check(sample.slowdown_threshold_c && *sample.slowdown_threshold_c == 85.0, "Ada slowdown field limit");
        check(sample.memory_max_threshold_c && *sample.memory_max_threshold_c == 95.0, "Ada memory limit");
        check(sample.gpu_max_threshold_c && *sample.gpu_max_threshold_c == 88.0, "Ada GPU max limit");
        check(sample.thermal_margin_c && *sample.thermal_margin_c == 13.0, "signed thermal margin");
        check(sample.thermal_margin_delta_c && *sample.thermal_margin_delta_c == 13.0,
              "relative thermal margin delta separate");
        check(sample.thermal_margin_unit == "relative_delta_c", "margin unit is relative delta");
        check(sample.thermal_throttle && sample.power_throttle, "thermally/power throttled");
        check(sample.throttle_reasons && *sample.throttle_reasons == 0x44ULL, "throttle bitmask");
        check(sample.energy_source == "hardware_counter", "counter energy source");
        check(sample.energy_counter_j && *sample.energy_counter_j > 0.0, "counter energy delta");
        check(sample.estimated_energy == false, "counter is measured");
        check(sample.core_sensor.validity == "valid" &&
              sample.core_sensor.source.find("NVML_FI_DEV_GPU_TEMP") != std::string::npos,
              "core sensor metadata");
        check(sample.core_sensor.freshness == "fresh" && sample.core_sensor.timestamp_known &&
              sample.core_sensor.driver_timestamp_us > 0 && sample.core_sensor.sample_age_ms >= 0 &&
              sample.core_sensor.latency_us == 120,
              "field timestamp/latency freshness metadata");
        check(sample.power_driver_average_sensor.freshness == "fresh" &&
              sample.power_instantaneous_sensor.freshness == "fresh",
              "power field freshness metadata");
        check(sample.power_valid_samples > 0 && sample.power_session_average_w &&
              sample.power_rolling_average_w && sample.power_p95_w,
              "sampled/session/rolling/p95 power present");
        check(sample.hotspot_sensor.qualification == "experimental", "hotspot display-only metadata");
        check(sample.memory_sensor.qualification == "experimental", "memory display-only metadata");
        check(sample.gpu_uuid == "GPU-FAKE-0001", "stable GPU identity");
        check(sample.core_mhz && *sample.core_mhz == 1900.0 && sample.memory_mhz &&
              *sample.memory_mhz == 9500.0 && sample.utilization && *sample.utilization == 99.0,
              "existing clocks/utilization preserved");
    }

    // Older architecture prefers legacy thresholds (GetTemperatureThreshold).
    fake.reset();
    fake.set_architecture(NVML_DEVICE_ARCH_AMPERE);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        auto sample = wait_sample(monitor);
        check(sample.shutdown_threshold_c && *sample.shutdown_threshold_c == 91.0, "legacy shutdown limit");
        check(sample.slowdown_threshold_c && *sample.slowdown_threshold_c == 86.0, "legacy slowdown limit");
    }

    // Counter discontinuity through the production monitor.
    fake.reset();
    fake.set_energy_mj(1000000);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        auto sample = wait_sample(monitor, 180);
        check(sample.energy_source == "hardware_counter", "initial counter source");
        fake.set_energy_mj(100000);
        sample = wait_sample(monitor, 180);
        check(sample.energy_counter_discontinuities >= 1, "monitor detected counter discontinuity");
        check(sample.joules && *sample.joules >= 0.0, "energy never negative on discontinuity");
    }

    // Missing counter falls back to timestamped power integration.
    fake.reset();
    fake.set_energy_supported(0);
    fake.set_field_values_supported(0);
    fake.set_power_mw(300000);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        auto sample = wait_sample(monitor);
        check(sample.energy_source == "integrated_power", "integrated fallback");
        check(sample.estimated_energy, "integrated labelled estimated");
        check(sample.energy_integrated_j && *sample.energy_integrated_j > 0.0, "integrated energy total");
        check(sample.energy_sensor.validity == "unsupported", "missing counter marked unsupported");
        check(sample.energy_sensor.source == "nvmlDeviceGetTotalEnergyConsumption", "counter identity");
    }

    // Structure version rejection falls back to legacy temperature.
    fake.reset();
    fake.set_version_reject(1);
    fake.set_field_values_supported(0);
    fake.set_temperature_v_supported(1);
    fake.set_legacy_temperature_supported(1);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        auto sample = wait_sample(monitor);
        check(sample.temperature && *sample.temperature == 58.0, "legacy core fallback");
        check(sample.core_sensor.source.find("nvmlDeviceGetTemperature[") != std::string::npos,
              "core fallback source");
        check(sample.hotspot_c && *sample.hotspot_c == 72.0, "legacy hotspot fallback");
        check(fake.temperature_v_calls() > 0, "versioned API was attempted");
    }

    // Unsupported optional sensors and per-field failure degrade independently.
    fake.reset();
    fake.set_field_values_supported(0);
    fake.set_thermal_settings_supported(0);
    fake.set_temperature_v_supported(0);
    fake.set_legacy_temperature_supported(1);
    fake.set_margin_supported(0);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        auto sample = wait_sample(monitor);
        check(sample.core_sensor.validity == "valid", "core survives missing optional APIs");
        check(sample.memory_c == std::nullopt, "unsupported memory remains null");
        check(sample.memory_sensor.validity == "unsupported", "memory validity unsupported");
        check(sample.thermal_margin_c == std::nullopt, "unsupported margin remains null");
        check(sample.thermal_margin_sensor.validity == "unsupported", "margin validity");
    }
    fake.reset();
    fake.set_field_failure(82, NVML_ERROR_NOT_SUPPORTED);
    fake.set_field_failure(194, NVML_ERROR_NOT_SUPPORTED);
    fake.set_memory_temp(67);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        auto sample = wait_sample(monitor);
        check(sample.memory_c && *sample.memory_c == 67.0, "memory fallback thermal settings");
        check(sample.memory_sensor.source.find("nvmlDeviceGetThermalSettings") != std::string::npos,
              "memory fallback source");
        check(sample.slowdown_threshold_c && *sample.slowdown_threshold_c == 86.0,
              "field failure falls back to legacy threshold");
    }

    // Device loss.
    fake.reset();
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        auto sample = wait_sample(monitor, 120);
        fake.set_device_lost(1);
        sample = wait_sample(monitor, 120);
        check(sample.device_lost, "device loss propagated");
        check(!sample.temperature && !sample.watts, "lost device physical values cleared");
        check(sample.joules.has_value() && sample.energy_continuity_breaks >= 1,
              "lost device preserves accumulated energy and records continuity break");
    }

    // Unknown thermal target is not invented as a hotspot; thresholds are not
    // substituted for missing measurements; implausible units are rejected.
    fake.reset();
    fake.set_field_values_supported(0);
    fake.set_temperature_v_supported(0);
    fake.set_thermal_settings_supported(1);
    fake.set_legacy_temperature_supported(0);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        auto sample = wait_sample(monitor);
        check(sample.temperature && *sample.temperature == 58.0, "thermal settings GPU fallback");
        check(sample.memory_c && *sample.memory_c == 68.0, "thermal settings memory target");
        check(!sample.hotspot_c, "unknown/board target is not hotspot");
        check(sample.memory_max_threshold_c && *sample.memory_max_threshold_c == 96.0,
              "legacy memory threshold separate");
    }
    fake.reset();
    fake.set_field_values_supported(0);
    fake.set_temperature_v_supported(0);
    fake.set_thermal_settings_supported(0);
    fake.set_legacy_temperature_supported(1);
    fake.set_core_temp(58000);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        auto sample = wait_sample(monitor);
        check(!sample.temperature, "implausible temperature unit rejected as invalid");
        check(sample.core_sensor.validity == "invalid", "invalid temperature metadata");
    }
    // R2: missing power fields, unsupported scope and older architecture.
    fake.reset();
    fake.set_power_fields_supported(0);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        auto sample = wait_sample(monitor);
        check(sample.power_instantaneous_w == std::nullopt &&
              sample.power_driver_average_w == std::nullopt,
              "missing power fields remain null");
        check(sample.power_instantaneous_sensor.validity == "unsupported" &&
              sample.power_driver_average_sensor.validity == "unsupported",
              "missing power fields marked unsupported");
        check(sample.power_integration_source == "nvmlDeviceGetPowerUsage" &&
              sample.power_integration_w && *sample.power_integration_w == 340.0 &&
              sample.power_usage_semantics == "driver_averaged_1s",
              "conventional averaged power fallback");
    }
    fake.reset();
    fake.set_power_scope_required(NVML_FI_POWER_SCOPE_MODULE);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        auto sample = wait_sample(monitor);
        check(sample.power_driver_average_w == std::nullopt &&
              sample.power_instantaneous_w == std::nullopt &&
              sample.power_driver_average_sensor.validity == "unsupported",
              "unsupported GPU field scope rejected");
        check(sample.power_integration_source == "nvmlDeviceGetPowerUsage",
              "scope rejection falls back to conventional usage");
    }
    fake.reset();
    fake.set_field_values_supported(0);
    fake.set_architecture(NVML_DEVICE_ARCH_PASCAL);
    fake.set_compute_capability(6, 1);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        auto sample = wait_sample(monitor);
        check(sample.power_usage_semantics == "instantaneous" &&
              sample.power_integration_source == "nvmlDeviceGetPowerUsage" &&
              sample.power_integration_w && *sample.power_integration_w == 340.0,
              "older driver/architecture instantaneous conventional semantics");
    }

    // R2: stale and repeated-cached driver field timestamps.
    fake.reset();
    const auto fresh_now = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    fake.set_field_timestamp_us(fresh_now - 60'000'000LL);
    fake.set_field_latency_us(250);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        auto sample = wait_sample(monitor);
        check(sample.power_driver_average_w == std::nullopt, "stale field not used as measurement");
        check(sample.power_driver_average_sensor.validity == "stale" &&
              sample.power_driver_average_sensor.freshness == "stale" &&
              sample.power_driver_average_sensor.timestamp_known &&
              sample.power_driver_average_sensor.sample_age_ms >= 59000 &&
              sample.power_driver_average_sensor.latency_us == 250,
              "stale field metadata and age");
        check(sample.power_integration_source == "nvmlDeviceGetPowerUsage" &&
              sample.power_usage_w && *sample.power_usage_w == 340.0,
              "stale fields fall back to fresh conventional API");
    }
    fake.reset();
    fake.set_power_usage_supported(0);
    fake.set_energy_supported(0);
    fake.set_energy_field_supported(0);
    const auto cached_timestamp = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    fake.set_field_timestamp_us(cached_timestamp);
    fake.set_field_latency_us(180);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        auto sample = wait_sample(monitor, 220);
        check(sample.power_driver_average_sensor.validity == "cached" &&
              sample.power_driver_average_sensor.freshness == "cached" &&
              sample.power_driver_average_sensor.repeated_cached &&
              sample.power_driver_average_w == std::nullopt,
              "repeated cached field timestamp not used as fresh measurement");
        check(sample.power_valid_samples <= 1 && sample.power_valid_samples >= 1,
              "cached sample not counted as independent physical update");
        check(sample.energy_continuity_breaks >= 1 || sample.energy_unknown_intervals >= 1,
              "unverified cached interval explicitly unknown");
    }

    // R2: relative thermal margin distinct from absolute thresholds.
    fake.reset();
    fake.set_margin(-5);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        auto sample = wait_sample(monitor);
        check(sample.thermal_margin_c && *sample.thermal_margin_c == -5.0 &&
              sample.thermal_margin_delta_c && *sample.thermal_margin_delta_c == -5.0 &&
              sample.thermal_margin_unit == "relative_delta_c",
              "signed relative margin remains relative");
        check(sample.shutdown_threshold_c && *sample.shutdown_threshold_c == 90.0 &&
              sample.slowdown_threshold_c && *sample.slowdown_threshold_c == 85.0 &&
              sample.memory_max_threshold_c && *sample.memory_max_threshold_c == 95.0 &&
              sample.gpu_max_threshold_c && *sample.gpu_max_threshold_c == 88.0,
              "absolute thresholds distinct from relative margin");
        check(sample.thermal_margin_sensor.qualification == "experimental",
              "margin display-only qualification");
    }

    // R2: device loss and recovery with the same UUID must not bridge counter.
    fake.reset();
    fake.set_energy_increment(100000);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        auto sample = wait_sample(monitor, 180);
        const double before = sample.energy_counter_j.value_or(-1.0);
        check(before > 0.0, "valid energy accumulated before loss");
        fake.set_energy_increment(0);
        fake.set_device_lost(1);
        sample = wait_sample(monitor, 150);
        check(sample.device_lost && sample.energy_continuity_breaks >= 1,
              "loss invalidates continuity anchor");
        // Simulate disappearance from the PCI bus, then return.
        fake.set_handle_available(0);
        fake.set_device_lost(0);
        sample = wait_sample(monitor, 150);
        check(sample.telemetry_stale && sample.energy_continuity_breaks >= 1,
              "missing device marked stale and continuity broken");
        fake.set_energy_mj(900000000);
        fake.set_handle_available(1);
        tst::console::BoardSample returned;
        bool recovered = false;
        for (int i = 0; i < 100 && !recovered; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            const auto current = monitor.read();
            if (!current.device_lost && current.gpu_uuid == "GPU-FAKE-0001" &&
                current.energy_counter_j.has_value()) {
                returned = current;
                recovered = true;
            }
        }
        check(recovered, "same-UUID device reacquired");
        check(returned.reacquired, "same-UUID reacquisition flagged");
        check(returned.energy_continuity_breaks >= 1, "recovery records continuity break");
        check(returned.energy_counter_j && *returned.energy_counter_j <= before + 1e-6,
              "counter jump across outage not attributed");
        check(returned.joules && *returned.joules >= before - 1e-6,
              "prior valid energy preserved across loss");
    }

    // R2: recovery with a different UUID is detected as identity change.
    fake.reset();
    fake.set_energy_mj(100000);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        auto sample = wait_sample(monitor, 150);
        check(sample.gpu_uuid == "GPU-FAKE-0001", "initial UUID");
        fake.set_device_lost(1);
        sample = wait_sample(monitor, 120);
        check(sample.device_lost, "device lost before UUID change");
        fake.set_uuid("GPU-FAKE-0002");
        fake.set_energy_mj(8000000);
        fake.set_device_lost(0);
        tst::console::BoardSample returned;
        bool recovered = false;
        for (int i = 0; i < 100 && !recovered; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            const auto current = monitor.read();
            if (!current.device_lost && current.gpu_uuid == "GPU-FAKE-0002") {
                returned = current;
                recovered = true;
            }
        }
        check(recovered && returned.identity_changed, "different UUID identity change detected");
        check(returned.energy_counter_j && *returned.energy_counter_j <= 0.1,
              "different UUID counter domain not bridged");
        check(returned.energy_continuity_breaks >= 1, "UUID change keeps continuity break");
    }

    // R2: temporary telemetry failure and recovery with same UUID.
    fake.reset();
    fake.set_energy_increment(100000);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        auto sample = wait_sample(monitor, 180);
        const double before = sample.energy_counter_j.value_or(-1.0);
        fake.set_energy_increment(0);
        fake.set_energy_supported(0);
        fake.set_energy_field_supported(0);
        fake.set_power_usage_supported(0);
        fake.set_power_fields_supported(0);
        sample = wait_sample(monitor, 150);
        check(sample.energy_continuity_breaks >= 1, "temporary telemetry failure breaks continuity");
        fake.set_energy_mj(7000000);
        fake.set_energy_supported(1);
        fake.set_energy_field_supported(1);
        fake.set_power_usage_supported(1);
        fake.set_power_fields_supported(1);
        auto recovered_sample = wait_sample(monitor, 180);
        check(recovered_sample.energy_counter_j &&
              *recovered_sample.energy_counter_j <= before + 1e-6,
              "counter increase after temporary failure not bridged");
        check(recovered_sample.joules && *recovered_sample.joules >= before - 1e-6,
              "temporary failure preserves accumulated energy");
    }

    // R2: active vs inactive energy separated using authoritative activity flag.
    fake.reset();
    fake.set_energy_supported(0);
    fake.set_energy_field_supported(0);
    fake.set_power_usage_supported(1);
    fake.set_power_fields_supported(1);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        monitor.set_active(false);
        auto inactive = wait_sample(monitor, 180);
        check(!inactive.mining_active, "inactive state propagated");
        check(inactive.energy_inactive_j && *inactive.energy_inactive_j > 0.0 &&
              inactive.energy_active_j && *inactive.energy_active_j == 0.0,
              "inactive interval not attributed to active mining");
        monitor.set_active(true);
        auto active = wait_sample(monitor, 240);
        check(active.mining_active && active.energy_active_j && *active.energy_active_j > 0.0,
              "active interval attributed after resume");
        const double session = active.joules.value_or(0.0);
        const double active_j = active.energy_active_j.value_or(0.0);
        const double inactive_j = active.energy_inactive_j.value_or(0.0);
        near(active_j + inactive_j, session, 1e-6, "active and inactive partition session energy");
        check(active.energy_active_coverage > 0.0, "active coverage reported");
    }

    // R2: switching driver energy counter provenance re-anchors safely.
    fake.reset();
    fake.set_energy_mj(1000000);
    fake.set_energy_increment(100000);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        auto sample = wait_sample(monitor, 180);
        check(sample.energy_counter_source == "nvmlDeviceGetTotalEnergyConsumption",
              "initial counter provenance");
        const double before = sample.energy_counter_j.value_or(-1.0);
        check(before > 0.0, "total energy counter accumulated");
        fake.set_energy_increment(0);
        fake.set_energy_supported(0);
        fake.set_energy_field_mj(900000000);
        fake.set_energy_field_supported(1);
        sample = wait_sample(monitor, 220);
        check(sample.energy_counter_source == "NVML_FI_DEV_ENERGY",
              "field energy provenance tracked");
        check(sample.energy_counter_source_transitions >= 1,
              "counter source transition counted");
        check(sample.energy_counter_j && *sample.energy_counter_j <= before + 1e-6,
              "unrelated counter domains not subtracted on transition");
    }

    // R3/R4: initial device acquisition failures recover boundedly without
    // exiting the sampler; unsupported devices are distinguished.
    fake.reset();
    fake.set_handle_available(0);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        auto sample = wait_sample(monitor, 180);
        check(sample.availability == "temporarily_unavailable" &&
              sample.telemetry_stale && !sample.device_lost &&
              !sample.temperature,
              "initial acquisition failure is temporary unavailable, not exit/device loss");
        check(sample.energy_unavailable_observations > 0,
              "initial unavailable observations recorded");
        fake.set_handle_available(1);
        bool recovered = false;
        tst::console::BoardSample returned;
        for (int i = 0; i < 100 && !recovered; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            const auto current = monitor.read();
            if (current.availability == "available" && current.temperature &&
                current.energy_unknown_intervals > 0) {
                returned = current;
                recovered = true;
            }
        }
        check(recovered, "bounded monitor recovers after initial device acquisition failure");
        check(returned.reacquired && returned.energy_continuity_breaks >= 1,
              "initial recovery records reacquisition and explicit unknown interval");
    }
    fake.reset();
    fake.set_handle_available(0);
    fake.set_handle_error(NVML_ERROR_NOT_SUPPORTED);
    {
        BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
        auto sample = wait_sample(monitor, 180);
        check(sample.availability == "unsupported_device" && !sample.device_lost,
              "unsupported device distinguished from temporary acquisition failure");
    }

    // Diagnostics summary uses the same runtime and reports coverage.
    fake.reset();
    const auto summary = probe_nvml();
    check(summary.available, "NVML summary available");
    check(summary.driver_version == "560.35.03" && summary.nvml_version == "12.6",
          "NVML versions");
    check(summary.devices.size() == 1 && summary.devices[0].core_temp &&
          summary.devices[0].hotspot_temp && summary.devices[0].memory_temp &&
          summary.devices[0].power && summary.devices[0].power_average &&
          summary.devices[0].power_instantaneous && summary.devices[0].energy_counter &&
          summary.devices[0].temperature_thresholds && summary.devices[0].thermal_margin,
          "NVML summary sensor coverage");

    feed_efficiency_adversarial(fake_path);
}

void mocha_and_api() {
    using namespace tst::console;
    tst::observatory::Snapshot s;
    s.sampled_unix_ms = 20000;
    s.mining.elapsed_ms = 1000000;
    s.mining.statistics.useful_graphs_completed = 60;
    s.mining.statistics.accepted = 1;
    s.guardian_state = "armed";
    tst::observatory::DeviceSample device;
    device.identity.id = "gpu-0";
    device.identity.name = "RTX 3080";
    device.identity.architecture = "sm_86";
    device.identity.uuid = "GPU-UUID-0001";
    device.identity.pci = "0000:01:00.0";
    device.state = "active";
    device.guardian_state = "armed";
    device.sampled_unix_ms = 20000;
    device.board.sampled_at = std::chrono::steady_clock::now();
    device.board.temperature = 58.0;
    device.board.hotspot_c = 72.0;
    device.board.memory_c = 68.0;
    device.board.hotspot_delta_c = 14.0;
    device.board.watts = 340.0;
    device.board.power_usage_w = 340.0;
    device.board.power_usage_semantics = "driver_averaged_1s";
    device.board.power_instantaneous_w = 343.8;
    device.board.power_driver_average_w = 339.7;
    device.board.power_integration_w = 339.7;
    device.board.power_integration_source = "NVML_FI_DEV_POWER_AVERAGE";
    device.board.power_average_w = 335.0;
    device.board.power_sample_average_w = 335.0;
    device.board.power_session_average_w = 338.4;
    device.board.power_session_average_source = "session_energy_counter";
    device.board.power_rolling_average_w = 337.1;
    device.board.power_p95_w = 345.2;
    device.board.power_p95_samples = 100;
    device.board.power_valid_samples = 100;
    device.board.power_peak_w = 350.0;
    device.board.power_limit_w = 350.0;
    device.board.enforced_power_limit_w = 345.0;
    device.board.slowdown_threshold_c = 85.0;
    device.board.memory_max_threshold_c = 95.0;
    device.board.thermal_margin_c = 13.0;
    device.board.thermal_margin_delta_c = 13.0;
    device.board.throttle_reasons = NVML_CLOCKS_EVENT_REASON_SW_POWER_CAP;
    device.board.power_throttle = true;
    device.board.joules = 360000.0;
    device.board.energy_counter_j = 360000.0;
    device.board.energy_integrated_j = 0.0;
    device.board.energy_estimated_j = 0.0;
    device.board.energy_active_j = 300000.0;
    device.board.energy_inactive_j = 60000.0;
    device.board.energy_source = "hardware_counter";
    device.board.energy_coverage = 1.0;
    device.board.energy_active_coverage = 1.0;
    device.board.energy_counter_source = "nvmlDeviceGetTotalEnergyConsumption";
    device.board.energy_power_source = "NVML_FI_DEV_POWER_AVERAGE";
    auto make_sensor = [](std::string source, std::string validity, std::string qualification) {
        tst::console::SensorInfo info;
        info.source = std::move(source);
        info.validity = std::move(validity);
        info.qualification = std::move(qualification);
        info.freshness = info.validity == "valid" ? "fresh" : info.validity;
        info.driver_timestamp_us = 1700000000000000LL;
        info.latency_us = 120;
        info.sample_age_ms = 25;
        info.timestamp_known = true;
        return info;
    };
    device.board.core_sensor = make_sensor("NVML_FI_DEV_GPU_TEMP", "valid", "qualified");
    device.board.hotspot_sensor = make_sensor("nvmlDeviceGetTemperatureV[NVML_TEMPERATURE_GPU_MAX]", "valid", "experimental");
    device.board.memory_sensor = make_sensor("NVML_FI_DEV_MEMORY_TEMP", "valid", "experimental");
    device.board.power_sensor = make_sensor("nvmlDeviceGetPowerUsage", "valid", "qualified");
    device.board.power_usage_sensor = device.board.power_sensor;
    device.board.power_instantaneous_sensor = make_sensor("NVML_FI_DEV_POWER_INSTANT", "valid", "qualified");
    device.board.power_driver_average_sensor = make_sensor("NVML_FI_DEV_POWER_AVERAGE", "valid", "qualified");
    device.board.power_integration_sensor = device.board.power_driver_average_sensor;
    device.board.power_limit_sensor = make_sensor("nvmlDeviceGetEnforcedPowerLimit", "valid", "qualified");
    device.board.energy_sensor = make_sensor("nvmlDeviceGetTotalEnergyConsumption", "valid", "qualified");
    device.board.throttle_sensor = make_sensor("nvmlDeviceGetCurrentClocksThrottleReasons", "valid", "qualified");
    device.board.thermal_margin_sensor = make_sensor("nvmlDeviceGetMarginTemperature", "valid", "experimental");
    auto fan_sensor = [&](std::string source, std::string validity = "valid") {
        auto info = make_sensor(std::move(source), std::move(validity), "vendor_reported");
        info.freshness = validity == "valid" ? "collection_time_only" : validity;
        info.display_only = true;
        return info;
    };
    device.board.fan_speed_percent = 75.0;
    device.board.fan_count = 2;
    device.board.fan_sampled_unix_ms = 1700000000000LL;
    device.board.fan_speed_sensor = fan_sensor("nvmlDeviceGetFanSpeed");
    device.board.fan_count_sensor = fan_sensor("nvmlDeviceGetNumFans");
    tst::console::FanSample fan0;
    fan0.index = 0;
    fan0.speed_percent = 75.0;
    fan0.speed_rpm = 2140.0;
    fan0.target_percent = 80.0;
    fan0.control_policy = "automatic";
    fan0.speed_sensor = fan_sensor("nvmlDeviceGetFanSpeed_v2");
    fan0.rpm_sensor = fan_sensor("nvmlDeviceGetFanSpeedRPM");
    fan0.target_sensor = fan_sensor("nvmlDeviceGetTargetFanSpeed");
    fan0.policy_sensor = fan_sensor("nvmlDeviceGetFanControlPolicy_v2");
    tst::console::FanSample fan1;
    fan1.index = 1;
    fan1.speed_percent = 72.0;
    fan1.speed_rpm = 2105.0;
    fan1.target_percent = 80.0;
    fan1.control_policy = "manual";
    fan1.speed_sensor = fan0.speed_sensor;
    fan1.rpm_sensor = fan0.rpm_sensor;
    fan1.target_sensor = fan0.target_sensor;
    fan1.policy_sensor = fan0.policy_sensor;
    device.board.fans = {fan0, fan1};
    device.useful.rolling = 10.0;
    device.useful.cumulative = 10.0;
    device.useful_graphs_per_joule = 0.1;
    device.solver_completed = 60;
    device.useful_completed = 60;
    s.devices.push_back(device);

    const auto raw = tst::observatory::json(s);
    const auto doc = parse(raw);
    auto* root = yyjson_doc_get_root(doc.get());
    auto* devices = yyjson_obj_get(root, "devices");
    auto* item = yyjson_arr_get(devices, 0);
    check(yyjson_get_num(yyjson_obj_get(item, "hotspot_delta_c")) == 14.0, "API hotspot delta");
    check(yyjson_get_num(yyjson_obj_get(item, "power_average_w")) == 335.0, "API average power");
    check(yyjson_get_num(yyjson_obj_get(item, "power_usage_w")) == 340.0, "API conventional usage power");
    check(yyjson_get_num(yyjson_obj_get(item, "power_instantaneous_w")) == 343.8,
          "API instantaneous field power");
    check(yyjson_get_num(yyjson_obj_get(item, "power_driver_average_w")) == 339.7,
          "API driver averaged field power");
    check(yyjson_get_num(yyjson_obj_get(item, "power_session_average_w")) == 338.4,
          "API session average power");
    check(std::string(yyjson_get_str(yyjson_obj_get(item, "power_session_average_source"))) ==
          "session_energy_counter", "API session average source");
    check(yyjson_get_num(yyjson_obj_get(item, "power_p95_w")) == 345.2, "API p95 power");
    check(yyjson_get_num(yyjson_obj_get(item, "enforced_power_limit_w")) == 345.0, "API enforced limit");
    check(yyjson_get_num(yyjson_obj_get(item, "thermal_margin_delta_c")) == 13.0,
          "API relative thermal margin");
    check(std::string(yyjson_get_str(yyjson_obj_get(item, "thermal_margin_unit"))) ==
          "relative_delta_c", "API margin unit");
    check(yyjson_get_num(yyjson_obj_get(item, "energy_active_joules")) == 300000.0,
          "API active energy");
    check(yyjson_get_num(yyjson_obj_get(item, "energy_inactive_joules")) == 60000.0,
          "API inactive energy");
    check(yyjson_get_bool(yyjson_obj_get(item, "power_throttle")) == 1, "API throttle flag");
    check(std::string(yyjson_get_str(yyjson_obj_get(item, "energy_source"))) == "hardware_counter",
          "API energy source");
    check(std::string(yyjson_get_str(yyjson_obj_get(
        yyjson_obj_get(root, "boards"), "energy_source"))) == "measured",
        "API board energy source measured for hardware counter");
    check(yyjson_is_null(yyjson_obj_get(yyjson_obj_get(root, "boards"), "energy_estimated_joules")) &&
          yyjson_is_null(yyjson_obj_get(yyjson_obj_get(root, "boards"), "energy_integrated_joules")),
          "API board estimated/integrated fields null when hardware counter only");
    check(yyjson_is_null(yyjson_obj_get(item, "energy_integrated_joules")) &&
          yyjson_is_null(yyjson_obj_get(item, "energy_estimated_joules")),
          "API device estimated/integrated fields null when hardware counter only");
    auto* sensor = yyjson_obj_get(yyjson_obj_get(item, "sensor_status"), "hotspot_temperature");
    check(std::string(yyjson_get_str(yyjson_obj_get(sensor, "qualification"))) == "experimental",
          "API sensor qualification");
    auto* power_sensor = yyjson_obj_get(yyjson_obj_get(item, "sensor_status"), "power_driver_average");
    check(std::string(yyjson_get_str(yyjson_obj_get(power_sensor, "freshness"))) == "fresh" &&
          yyjson_get_num(yyjson_obj_get(power_sensor, "latency_us")) == 120.0 &&
          yyjson_get_bool(yyjson_obj_get(power_sensor, "timestamp_known")) == 1,
          "API field freshness/latency metadata");
    check(yyjson_get_num(yyjson_obj_get(item, "energy_coverage_pct")) == 100.0, "API coverage");
    check(std::string(yyjson_get_str(yyjson_obj_get(item, "energy_coverage_label"))) == "complete",
          "API device coverage label complete");
    check(std::string(yyjson_get_str(yyjson_obj_get(
        yyjson_obj_get(root, "boards"), "energy_coverage_label"))) == "complete",
        "API board coverage label complete");
    near(yyjson_get_num(yyjson_obj_get(item, "energy_active_joules")) +
         yyjson_get_num(yyjson_obj_get(item, "energy_inactive_joules")),
         yyjson_get_num(yyjson_obj_get(item, "board_energy_joules")),
         1e-9, "active plus inactive partitions board energy");
    check(yyjson_get_num(yyjson_obj_get(item, "fan_speed_percent")) == 75.0 &&
          yyjson_get_num(yyjson_obj_get(item, "fan_count")) == 2 &&
          yyjson_get_sint(yyjson_obj_get(item, "fan_sampled_unix_ms")) == 1700000000000LL &&
          std::string(yyjson_get_str(yyjson_obj_get(item, "fan_speed_semantics"))) == "intended",
          "API device fan summary fields");
    auto* board_item = yyjson_obj_get(root, "boards");
    check(yyjson_get_num(yyjson_obj_get(board_item, "fan_speed_percent")) == 75.0 &&
          yyjson_get_num(yyjson_obj_get(board_item, "fan_count")) == 2 &&
          std::string(yyjson_get_str(yyjson_obj_get(board_item, "fan_speed_semantics"))) == "intended" &&
          yyjson_obj_get(board_item, "fans") == nullptr,
          "API single-device board fan fields without aggregate RPM");
    auto* fans = yyjson_obj_get(item, "fans");
    check(yyjson_is_arr(fans) && yyjson_arr_size(fans) == 2, "API fans array");
    auto* fan_item0 = yyjson_arr_get(fans, 0);
    auto* fan_item1 = yyjson_arr_get(fans, 1);
    check(yyjson_get_uint(yyjson_obj_get(fan_item0, "fan_index")) == 0 &&
          yyjson_get_num(yyjson_obj_get(fan_item0, "speed_percent")) == 75.0 &&
          yyjson_get_num(yyjson_obj_get(fan_item0, "speed_rpm")) == 2140.0 &&
          yyjson_get_num(yyjson_obj_get(fan_item0, "target_percent")) == 80.0 &&
          std::string(yyjson_get_str(yyjson_obj_get(fan_item0, "control_policy"))) == "automatic" &&
          std::string(yyjson_get_str(yyjson_obj_get(fan_item0, "validity"))) == "valid" &&
          std::string(yyjson_get_str(yyjson_obj_get(fan_item0, "speed_semantics"))) == "intended",
          "API fan 0 independent fields");
    check(yyjson_get_uint(yyjson_obj_get(fan_item1, "fan_index")) == 1 &&
          yyjson_get_num(yyjson_obj_get(fan_item1, "speed_percent")) == 72.0 &&
          yyjson_get_num(yyjson_obj_get(fan_item1, "speed_rpm")) == 2105.0 &&
          std::string(yyjson_get_str(yyjson_obj_get(fan_item1, "control_policy"))) == "manual",
          "API fan 1 independent fields");
    auto* provenance = yyjson_obj_get(fan_item0, "provenance");
    check(std::string(yyjson_get_str(yyjson_obj_get(provenance, "speed_percent"))) ==
          "nvmlDeviceGetFanSpeed_v2" &&
          std::string(yyjson_get_str(yyjson_obj_get(provenance, "speed_rpm"))) ==
          "nvmlDeviceGetFanSpeedRPM" &&
          std::string(yyjson_get_str(yyjson_obj_get(provenance, "target_percent"))) ==
          "nvmlDeviceGetTargetFanSpeed" &&
          std::string(yyjson_get_str(yyjson_obj_get(provenance, "control_policy"))) ==
          "nvmlDeviceGetFanControlPolicy_v2",
          "API fan provenance");
    auto* fan_status0 = yyjson_obj_get(fan_item0, "sensor_status");
    check(std::string(yyjson_get_str(yyjson_obj_get(
              yyjson_obj_get(fan_status0, "speed_percent"), "source"))) == "nvmlDeviceGetFanSpeed_v2" &&
          yyjson_get_bool(yyjson_obj_get(
              yyjson_obj_get(fan_status0, "speed_percent"), "display_only")) == 1,
          "API fan sensor status display-only");
    check(std::string(yyjson_get_str(yyjson_obj_get(
              yyjson_obj_get(yyjson_obj_get(item, "sensor_status"), "fan_speed"), "source"))) ==
          "nvmlDeviceGetFanSpeed",
          "API device fan sensor status");
    check(std::string(yyjson_get_str(yyjson_obj_get(
              yyjson_obj_get(yyjson_obj_get(item, "sensor_status"), "fan_count"), "validity"))) == "valid",
          "API device fan count sensor status");

    // Fan null semantics: unsupported fields stay null, genuine zero and >100
    // values survive, and per-device attribution is preserved for multiple GPUs.
    auto missing_fan = s;
    missing_fan.devices[0].board.fan_speed_percent.reset();
    missing_fan.devices[0].board.fan_count.reset();
    missing_fan.devices[0].board.fans.clear();
    missing_fan.devices[0].board.fan_speed_sensor = fan_sensor("nvmlDeviceGetFanSpeed", "unsupported");
    missing_fan.devices[0].board.fan_count_sensor = fan_sensor("nvmlDeviceGetNumFans", "unsupported");
    const auto missing_fan_raw = tst::observatory::json(missing_fan);
    const auto missing_fan_doc = parse(missing_fan_raw);
    auto* missing_fan_root = yyjson_doc_get_root(missing_fan_doc.get());
    auto* missing_fan_item = yyjson_arr_get(yyjson_obj_get(missing_fan_root, "devices"), 0);
    check(yyjson_is_null(yyjson_obj_get(missing_fan_item, "fan_speed_percent")) &&
          yyjson_is_null(yyjson_obj_get(missing_fan_item, "fan_count")) &&
          yyjson_is_null(yyjson_obj_get(missing_fan_item, "fans")) &&
          yyjson_get_sint(yyjson_obj_get(missing_fan_item, "fan_sampled_unix_ms")) == 1700000000000LL,
          "API unavailable fan fields remain null");
    check(yyjson_is_null(yyjson_obj_get(missing_fan_root, "boards") ?
              yyjson_obj_get(yyjson_obj_get(missing_fan_root, "boards"), "fan_speed_percent") : nullptr),
          "API unavailable board fan field null");

    auto partial_fan = s;
    tst::console::FanSample partial;
    partial.index = 0;
    partial.speed_sensor = fan_sensor("nvmlDeviceGetFanSpeed_v2", "unsupported");
    partial.rpm_sensor = fan_sensor("nvmlDeviceGetFanSpeedRPM", "missing_symbol");
    partial.target_sensor = fan_sensor("nvmlDeviceGetTargetFanSpeed", "unsupported");
    partial.policy_sensor = fan_sensor("nvmlDeviceGetFanControlPolicy_v2", "missing_symbol");
    partial_fan.devices[0].board.fan_count = 1;
    partial_fan.devices[0].board.fans = {partial};
    const auto partial_fan_doc = parse(tst::observatory::json(partial_fan));
    auto* partial_fan_item = yyjson_arr_get(yyjson_obj_get(
        yyjson_arr_get(yyjson_obj_get(yyjson_doc_get_root(partial_fan_doc.get()), "devices"), 0),
        "fans"), 0);
    check(yyjson_is_null(yyjson_obj_get(partial_fan_item, "speed_percent")) &&
          yyjson_is_null(yyjson_obj_get(partial_fan_item, "speed_rpm")) &&
          yyjson_is_null(yyjson_obj_get(partial_fan_item, "target_percent")) &&
          yyjson_is_null(yyjson_obj_get(partial_fan_item, "control_policy")) &&
          std::string(yyjson_get_str(yyjson_obj_get(partial_fan_item, "validity"))) == "unavailable",
          "API partial/unsupported fan values null");

    auto zero_fan = s;
    zero_fan.devices[0].board.fan_speed_percent = 0.0;
    zero_fan.devices[0].board.fans[0].speed_percent = 0.0;
    zero_fan.devices[0].board.fans[0].speed_rpm = 0.0;
    zero_fan.devices[0].board.fans[0].target_percent = 0.0;
    const auto zero_fan_doc = parse(tst::observatory::json(zero_fan));
    auto* zero_fan_item = yyjson_arr_get(yyjson_obj_get(
        yyjson_arr_get(yyjson_obj_get(yyjson_doc_get_root(zero_fan_doc.get()), "devices"), 0),
        "fans"), 0);
    check(yyjson_get_num(yyjson_obj_get(zero_fan_item, "speed_percent")) == 0.0 &&
          yyjson_get_num(yyjson_obj_get(zero_fan_item, "speed_rpm")) == 0.0 &&
          yyjson_get_num(yyjson_obj_get(zero_fan_item, "target_percent")) == 0.0,
          "API genuine zero fan values not null");
    auto over_fan = s;
    over_fan.devices[0].board.fan_speed_percent = 105.0;
    over_fan.devices[0].board.fans[0].speed_percent = 112.0;
    const auto over_fan_doc = parse(tst::observatory::json(over_fan));
    auto* over_fan_item = yyjson_arr_get(yyjson_obj_get(
        yyjson_arr_get(yyjson_obj_get(yyjson_doc_get_root(over_fan_doc.get()), "devices"), 0),
        "fans"), 0);
    check(yyjson_get_num(yyjson_obj_get(over_fan_item, "speed_percent")) == 112.0,
          "API >100% fan values preserved");

    auto multi = s;
    tst::observatory::DeviceSample second = device;
    second.identity.id = "gpu-1";
    second.identity.uuid = "GPU-UUID-0002";
    second.identity.pci = "0000:02:00.0";
    second.board.fan_speed_percent = 66.0;
    second.board.fan_count = 1;
    tst::console::FanSample second_fan = fan1;
    second_fan.index = 0;
    second_fan.speed_percent = 66.0;
    second_fan.speed_rpm = 1900.0;
    second_fan.target_percent = 66.0;
    second_fan.control_policy = "automatic";
    second.board.fans = {second_fan};
    multi.devices.push_back(second);
    const auto multi_fan_doc = parse(tst::observatory::json(multi));
    auto* multi_fan_root = yyjson_doc_get_root(multi_fan_doc.get());
    auto* multi_fan_devices = yyjson_obj_get(multi_fan_root, "devices");
    auto* multi_item0 = yyjson_arr_get(multi_fan_devices, 0);
    auto* multi_item1 = yyjson_arr_get(multi_fan_devices, 1);
    auto* multi_fan0 = yyjson_arr_get(yyjson_obj_get(multi_item0, "fans"), 0);
    auto* multi_fan1 = yyjson_arr_get(yyjson_obj_get(multi_item1, "fans"), 0);
    check(std::string(yyjson_get_str(yyjson_obj_get(multi_item0, "uuid"))) == "GPU-UUID-0001" &&
          std::string(yyjson_get_str(yyjson_obj_get(multi_item1, "uuid"))) == "GPU-UUID-0002" &&
          yyjson_get_num(yyjson_obj_get(multi_fan0, "speed_rpm")) == 2140.0 &&
          yyjson_get_num(yyjson_obj_get(multi_fan1, "speed_rpm")) == 1900.0 &&
          yyjson_get_num(yyjson_obj_get(multi_item1, "fan_speed_percent")) == 66.0,
          "API multi-GPU fan attribution by device identity");
    auto* multi_boards = yyjson_obj_get(multi_fan_root, "boards");
    check(yyjson_is_null(yyjson_obj_get(multi_boards, "fan_speed_percent")) &&
          yyjson_is_null(yyjson_obj_get(multi_boards, "fan_count")) &&
          yyjson_obj_get(multi_boards, "speed_rpm") == nullptr,
          "API multi-GPU board fan fields not misleadingly aggregated");

    // Duplicate-key regression across the entire document (root, boards,
    // devices and nested sensor objects), not just one device object.
    auto check_unique_keys = [&](auto&& self, yyjson_val* value, const std::string& path) -> void {
        if (yyjson_is_obj(value)) {
            std::vector<std::string> keys;
            std::size_t idx, max;
            yyjson_val* key;
            yyjson_val* child;
            yyjson_obj_foreach(value, idx, max, key, child) {
                keys.emplace_back(yyjson_get_str(key));
                self(self, child, path + "." + yyjson_get_str(key));
            }
            std::sort(keys.begin(), keys.end());
            for (std::size_t i = 1; i < keys.size(); ++i) {
                check(keys[i] != keys[i - 1],
                      ("duplicate JSON key at " + path + ": " + keys[i]).c_str());
            }
        } else if (yyjson_is_arr(value)) {
            std::size_t idx, max;
            yyjson_val* child;
            yyjson_arr_foreach(value, idx, max, child)
                self(self, child, path + "[]");
        }
    };
    check_unique_keys(check_unique_keys, root, "$");
    check_unique_keys(check_unique_keys, multi_fan_root, "multi-fan");
    check(yyjson_obj_get(item, "energy_active_joules") && yyjson_obj_get(item, "energy_inactive_joules"),
          "active/inactive energy keys present once");
    check(std::string(raw).find("wall") == std::string::npos &&
          std::string(raw).find("system_energy") == std::string::npos,
          "board-only energy attribution has no wall or system energy labels");

    // Store aggregate computes matching-window session efficiency only when complete.
    tst::observatory::Store store(true, true);
    store.worker_started(0);
    store.worker(raw);
    const auto response = store.response();
    const auto response_doc = parse(response);
    auto* response_root = yyjson_doc_get_root(response_doc.get());
    auto* aggregate = yyjson_obj_get(yyjson_obj_get(response_root, "session"), "aggregate");
    check(std::abs(yyjson_get_num(yyjson_obj_get(aggregate, "energy_average_power_w")) - 360.0) < 1e-6,
          "session average board power");
    check(std::string(yyjson_get_str(yyjson_obj_get(aggregate, "energy_average_power_source"))) ==
          "complete_session_energy", "session average power source");
    check(std::abs(yyjson_get_num(yyjson_obj_get(aggregate, "session_joules_per_graph")) - 6000.0) < 1e-6,
          "session J/graph");
    check(std::abs(yyjson_get_num(yyjson_obj_get(aggregate, "energy_daily_projection_kwh")) - 8.64) < 1e-6,
          "session daily projection");
    check(yyjson_get_num(yyjson_obj_get(aggregate, "energy_active_joules")) == 300000.0 &&
          yyjson_get_num(yyjson_obj_get(aggregate, "energy_inactive_joules")) == 60000.0,
          "session active/inactive energy");
    check(std::string(yyjson_get_str(yyjson_obj_get(aggregate, "session_efficiency_scope"))) ==
          "complete_session", "session efficiency scope");
    check(yyjson_get_bool(yyjson_obj_get(aggregate, "energy_complete")) == 1, "session complete");
    check_unique_keys(check_unique_keys, response_root, "response");
    check(std::string(yyjson_get_str(yyjson_obj_get(aggregate, "energy_coverage"))) == "complete",
          "session aggregate explicit coverage label");

    // Partial coverage prevents complete efficiency.
    device.board.energy_coverage = 0.5;
    device.board.energy_unknown_intervals = 2;
    device.board.power_session_average_source = "sampled_power_partial_coverage";
    s.devices[0] = device;
    const auto partial_raw = tst::observatory::json(s);
    tst::observatory::Store partial_store(true, true);
    partial_store.worker_started(0);
    partial_store.worker(partial_raw);
    const auto partial_doc = parse(partial_store.response());
    auto* partial_aggregate = yyjson_obj_get(
        yyjson_obj_get(yyjson_doc_get_root(partial_doc.get()), "session"), "aggregate");
    check(yyjson_get_bool(yyjson_obj_get(partial_aggregate, "energy_complete")) == 0,
          "partial coverage not complete");
    check(yyjson_is_null(yyjson_obj_get(partial_aggregate, "session_graphs_per_joule")),
          "partial coverage efficiency null");
    check(yyjson_is_null(yyjson_obj_get(partial_aggregate, "energy_joules")),
          "partial all-or-nothing energy null");
    check(std::string(yyjson_get_str(yyjson_obj_get(partial_aggregate, "energy_average_power_source"))) ==
          "sampled_power_partial_coverage", "partial average power labelled");
    check(std::string(yyjson_get_str(yyjson_obj_get(partial_aggregate, "energy_coverage"))) == "partial",
          "partial session aggregate explicit coverage label");
    check_unique_keys(check_unique_keys, yyjson_doc_get_root(partial_doc.get()), "partial-response");
    auto* partial_root = yyjson_doc_get_root(partial_doc.get());
    auto* partial_device = yyjson_arr_get(yyjson_obj_get(
        yyjson_obj_get(partial_root, "worker"), "devices"), 0);
    check(std::string(yyjson_get_str(yyjson_obj_get(partial_device, "energy_coverage_label"))) == "partial",
          "partial device coverage label");
    check(std::string(yyjson_get_str(yyjson_obj_get(
        yyjson_obj_get(yyjson_obj_get(partial_root, "worker"), "boards"),
        "energy_coverage_label"))) == "partial", "partial board coverage label");

    // Unavailable energy fields are consistently null (not fabricated zero).
    auto no_energy_device = device;
    no_energy_device.board.joules.reset();
    no_energy_device.board.energy_counter_j.reset();
    no_energy_device.board.energy_integrated_j.reset();
    no_energy_device.board.energy_estimated_j.reset();
    no_energy_device.board.energy_active_j.reset();
    no_energy_device.board.energy_inactive_j.reset();
    no_energy_device.board.energy_source.clear();
    no_energy_device.board.energy_coverage = 0.0;
    no_energy_device.board.energy_active_coverage = 0.0;
    auto no_energy_snapshot = s;
    no_energy_snapshot.devices[0] = no_energy_device;
    const auto no_energy_raw = tst::observatory::json(no_energy_snapshot);
    const auto no_energy_doc = parse(no_energy_raw);
    auto* no_energy_root = yyjson_doc_get_root(no_energy_doc.get());
    auto* no_energy_item = yyjson_arr_get(yyjson_obj_get(no_energy_root, "devices"), 0);
    for (const char* key : {"energy_active_joules", "energy_inactive_joules",
                            "energy_measured_joules", "energy_integrated_joules",
                            "energy_estimated_joules", "energy_coverage_pct",
                            "energy_active_coverage_pct", "board_energy_joules"}) {
        check(yyjson_is_null(yyjson_obj_get(no_energy_item, key)),
              (std::string(key) + " null when unavailable").c_str());
    }
    check(std::string(yyjson_get_str(yyjson_obj_get(no_energy_item, "energy_coverage_label"))) ==
          "unavailable", "device unavailable coverage label");
    auto* no_energy_board = yyjson_obj_get(no_energy_root, "boards");
    check(yyjson_is_null(yyjson_obj_get(no_energy_board, "energy_joules")) &&
          yyjson_is_null(yyjson_obj_get(no_energy_board, "energy_active_joules")) &&
          yyjson_is_null(yyjson_obj_get(no_energy_board, "energy_inactive_joules")) &&
          std::string(yyjson_get_str(yyjson_obj_get(no_energy_board, "energy_coverage_label"))) ==
          "unavailable",
          "aggregate unavailable energy consistently null with explicit label");
    check(yyjson_get_num(yyjson_obj_get(no_energy_item, "power_watts")) == 340.0 &&
          yyjson_obj_get(no_energy_item, "throughput") != nullptr,
          "backward-compatible device fields preserved");
    check_unique_keys(check_unique_keys, no_energy_root, "no-energy");

    // Mocha panels show additive hardware/energy data and keep width constraints.
    tst::console::PanelContext context;
    context.engine = "sch1";
    context.profile = "test";
    context.electricity_rate_per_kwh = 0.25;
    context.currency = "USD";
    tst::console::Options options;
    options.output = "human";
    options.color = "never";
    options.unicode = "never";
    for (const unsigned width : {40u, 60u, 80u}) {
        context.width = width;
        context.unicode = false;
        const auto gpu = tst::console::render_panel_text('G', response, context, options);
        for (const auto* field : {"Core", "Hotspot", "Memory temp", "Board power", "Graph rate",
                                  "Throttling", "Thermals and cooling", "Performance", "Thermal margin",
                                  "Efficiency", "Fan 1", "Fan 2", "75%", "2140 RPM", "Fan 1 target",
                                  "Fan 1 policy", "Automatic"}) {
            if (gpu.find(field) == std::string::npos) std::cerr << gpu;
            check(gpu.find(field) != std::string::npos, field);
        }
        check(gpu.find("-- Hardware") == std::string::npos, "empty hardware section omitted");
        // TST-UI-001R3 (AUDIT-001 H-1): this binary links the shared overview renderer
        // (console_panels.cpp -> pool_display.cpp); H must render the dashboard.
        const auto overview = tst::console::render_panel_text('H', response, context, options);
        check(overview.find("Session") != std::string::npos &&
              overview.find("Performance") != std::string::npos &&
              overview.find("Current rate") != std::string::npos &&
              overview.find("Shares") != std::string::npos, "H overview dashboard renders in telemetry tests");
        const auto energy = tst::console::render_panel_text('E', response, context, options);
        check(energy.find("Board energy") != std::string::npos &&
              energy.find("Instantaneous") != std::string::npos &&
              energy.find("Driver avg") != std::string::npos &&
              energy.find("Session avg") != std::string::npos &&
              energy.find("Observed peak") != std::string::npos &&
              energy.find("P95") != std::string::npos &&
              energy.find("Power limit") != std::string::npos &&
              energy.find("Avg GPU power") != std::string::npos &&
              energy.find("Active energy") != std::string::npos &&
              energy.find("Inactive GPU") != std::string::npos &&
              energy.find("Graphs/kJ") != std::string::npos &&
              energy.find("J/Graph") != std::string::npos &&
              energy.find("Daily GPU est") != std::string::npos &&
              energy.find("Energy source") != std::string::npos &&
              energy.find("Driver counter") != std::string::npos &&
              energy.find("$0.03") != std::string::npos &&
              energy.find("$0.25/kWh") != std::string::npos &&
              energy.find("board energy only") != std::string::npos,
              "E panel hardware fields");
        for (const auto& text : {gpu, energy}) {
            std::size_t line_width = 0;
            for (const char c : text) {
                if (c == '\n') line_width = 0;
                else if (static_cast<unsigned char>(c) < 128 && ++line_width > width)
                    throw std::runtime_error("panel exceeds width");
            }
        }
    }
    // Unsupported sensor is displayed explicitly rather than silently omitted.
    device.board.hotspot_c.reset();
    device.board.hotspot_sensor.validity = "unsupported";
    s.devices[0] = device;
    const auto unsupported_raw = tst::observatory::json(s);
    context.width = 80;
    const auto unsupported_gpu = tst::console::render_panel_text('G', unsupported_raw, context, options);
    check(unsupported_gpu.find("N/A (unsupported)") != std::string::npos,
          "unsupported hotspot labelled");
    device.board.hotspot_c = 72.0;
    device.board.hotspot_sensor.validity = "valid";
    s.devices[0] = device;
    s.devices[0].sampled_unix_ms = 1;
    const auto stale_raw = tst::observatory::json(s);
    tst::console::PanelContext stale_context = context;
    stale_context.width = 80;
    const auto stale_gpu = tst::console::render_panel_text('G', stale_raw, stale_context, options);
    check(stale_gpu.find("Telemetry is stale.") != std::string::npos,
          "stale reading identified in hardware panel");
}

void legacy_driver_scenario() {
    const auto summary = tst::console::probe_nvml();
    check(summary.available, "old driver runtime available");
    tst::console::BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
    const auto sample = wait_sample(monitor);
    check(sample.temperature && *sample.temperature == 58.0, "legacy core temperature");
    check(sample.hotspot_c && *sample.hotspot_c == 72.0, "legacy hotspot fallback");
    check(sample.memory_c == std::nullopt, "missing field/thermal APIs leave memory null");
    check(sample.memory_sensor.validity == "missing_symbol" ||
          sample.memory_sensor.validity == "unsupported", "missing memory symbol degraded");
    check(sample.watts && *sample.watts == 340.0, "legacy power usable");
    check(sample.power_integration_source == "nvmlDeviceGetPowerUsage",
          "legacy power integration source");
    check(sample.power_instantaneous_w == std::nullopt &&
          sample.power_driver_average_w == std::nullopt,
          "legacy driver lacks power fields");
    check(sample.energy_sensor.validity == "valid", "legacy energy usable");
}

void missing_fan_symbols_scenario() {
    const auto summary = tst::console::probe_nvml();
    check(summary.available && summary.devices.size() == 1 && summary.devices[0].core_temp,
          "core telemetry available without optional fan symbols");
    check(summary.devices[0].fan_status == "missing_symbol" &&
          !summary.devices[0].fan_speed && !summary.devices[0].fan_count &&
          !summary.devices[0].fan_individual_speed,
          "fan summary degradation without symbols");
    tst::console::BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
    const auto sample = wait_sample(monitor);
    check(sample.temperature && *sample.temperature == 58.0 && sample.watts,
          "legacy telemetry survives missing optional fan symbols");
    check(!sample.fan_speed_percent && !sample.fan_count && sample.fans.empty(),
          "missing fan symbols leave values null");
    check(sample.fan_speed_sensor.validity == "missing_symbol" &&
          sample.fan_count_sensor.validity == "missing_symbol",
          "missing fan symbols explicit validity");
}

void missing_library_scenario(bool missing_symbol = false) {
    if (!std::getenv("TST_NVML_LIBRARY"))
        setenv("TST_NVML_LIBRARY", "/tmp/tst-definitely-missing-nvml.so", 1);
    const auto summary = tst::console::probe_nvml();
    check(!summary.available, "missing NVML runtime reported unavailable");
    tst::console::BoardMonitor monitor("0000:01:00.0", false, std::chrono::milliseconds(30));
    const auto sample = wait_sample(monitor, 120);
    check(!sample.temperature && !sample.device_lost, "missing runtime leaves telemetry empty");
    check(sample.availability == (missing_symbol ? "runtime_unsupported" : "runtime_unavailable") &&
          sample.telemetry_stale,
          "missing runtime/symbol distinguished from temporary device unavailability");
}

} // namespace

int main(int argc, char** argv) {
    try {
        abi_values();
        energy_units();
        energy_counter_and_discontinuity();
        energy_source_switching_and_gaps();
        energy_continuity_and_provenance();
        energy_monotonic_high_water();
        efficiency_math();
        concurrency_and_multi_gpu();
        mocha_and_api();
        if (argc >= 2 && std::string_view(argv[1]) == "--missing-runtime") {
            missing_library_scenario();
        } else if (argc >= 2 && std::string_view(argv[1]) == "--missing-symbol") {
            missing_library_scenario(true);
        } else if (argc >= 2 && std::string_view(argv[1]) == "--legacy-driver") {
            legacy_driver_scenario();
        } else if (argc >= 2 && std::string_view(argv[1]) == "--missing-fan-symbols") {
            missing_fan_symbols_scenario();
        } else if (argc >= 2) {
            runtime_scenarios(argv[1]);
            fan_runtime_scenarios(argv[1]);
        }
        std::cout << "PASS: " << checks << " telemetry ABI, energy, runtime, API and Mocha assertions\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << "\n";
        return 1;
    }
}
