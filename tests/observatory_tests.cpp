// SPDX-License-Identifier: GPL-3.0-or-later
#include "observatory.hpp"
#include "yyjson.h"
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <stdexcept>

using namespace tst::observatory;
namespace {
using namespace std::chrono_literals;

void check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

using Parsed = std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)>;
Parsed parse(const std::string& text) {
    Parsed doc(yyjson_read(text.data(), text.size(), 0), yyjson_doc_free);
    check(bool(doc), "invalid Observatory JSON");
    return doc;
}

void feed_model() {
    std::mutex mutex;
    std::condition_variable changed;
    std::optional<Snapshot> last;
    Feed feed(1000, [&](const Snapshot& value, bool) {
        std::lock_guard lock(mutex);
        last = value;
        changed.notify_one();
    });
    feed.device({"Fixture board", "fixture", {}, "fixture", "fixture"});
    feed.guardian("armed", "thermal_ok");
    auto submit = [&](std::uint64_t elapsed, std::uint64_t solver, std::uint64_t useful) {
        tst::stratum::TelemetrySample sample;
        sample.elapsed_ms = elapsed;
        sample.statistics.solver_graphs_completed = solver;
        sample.statistics.useful_graphs_completed = useful;
        sample.statistics.switched_graphs_completed = solver - useful;
        sample.statistics.share_latency_ms = 42;
        feed.submit(sample);
        std::unique_lock lock(mutex);
        check(changed.wait_for(lock, 2s, [&] { return last && last->mining.elapsed_ms == elapsed; }),
              "telemetry consumer did not receive snapshot");
        return *last;
    };
    const auto first = submit(1000, 100, 80);
    check(!first.solver.rolling && first.solver.cumulative == 100 && first.useful.cumulative == 80,
          "unobserved rolling rates were fabricated");
    check(first.guardian_state == "armed" && first.guardian_reason == "thermal_ok" &&
          first.devices.size() == 1 && first.devices.front().guardian_state == "armed",
          "guardian state is carried by snapshots and devices");
    const auto second = submit(5000, 300, 200);
    check(second.solver.rolling == 50 && second.useful.rolling == 30 &&
          second.useful.cumulative == 40 && second.rolling_seconds == 4,
          "useful and solver rates did not use independent counters");

    const auto doc = parse(json(second));
    auto* root = yyjson_doc_get_root(doc.get());
    auto* job = yyjson_obj_get(root, "job_switch");
    check(yyjson_get_uint(yyjson_obj_get(job, "superseded_completed_graphs")) == 100 &&
          yyjson_is_null(yyjson_obj_get(job, "trim_seconds")), "job-switch loss or unavailable timing was serialized incorrectly");
    auto* pool = yyjson_obj_get(root, "pool");
    check(yyjson_get_num(yyjson_obj_get(pool, "last_share_round_trip_ms")) == 42,
          "measured share latency was not carried into the model");
    auto* board = yyjson_obj_get(root, "boards");
    check(yyjson_is_null(yyjson_obj_get(board, "energy_joules")) &&
          yyjson_is_null(yyjson_obj_get(board, "rolling_useful_graphs_per_kwh")),
          "unavailable board measurements must remain null");

    Snapshot supported = second;
    supported.devices.front().board.joules = 4000;
    supported.devices.front().useful_graphs_per_joule = 0.125;
    const auto supported_doc = parse(json(supported));
    board = yyjson_obj_get(yyjson_doc_get_root(supported_doc.get()), "boards");
    check(yyjson_get_num(yyjson_obj_get(board, "rolling_useful_graphs_per_kwh")) == 450000,
          "graphs per joule were incorrectly converted to graphs per kWh");
    check(yyjson_get_num(yyjson_obj_get(board, "energy_measured_joules")) == 4000 &&
          std::string(yyjson_get_str(yyjson_obj_get(board, "energy_source"))) == "measured",
          "board energy source is labelled on the wire");
    Snapshot estimated = supported;
    estimated.devices.front().board.estimated_energy = true;
    const auto estimated_doc = parse(json(estimated));
    board = yyjson_obj_get(yyjson_doc_get_root(estimated_doc.get()), "boards");
    check(yyjson_get_num(yyjson_obj_get(board, "energy_estimated_joules")) == 4000 &&
          std::string(yyjson_get_str(yyjson_obj_get(board, "energy_source"))) == "estimated",
          "estimated board energy is distinguished from measured energy");

    Store store(true, true);
    store.worker_started(0);
    supported.mining.statistics.accepted = 5;
    store.worker(json(supported));
    store.worker_stopped();
    store.worker_stopped();
    store.worker_started(1);
    supported.mining.statistics.accepted = 2;
    store.worker(json(supported));
    const auto aggregate_doc = parse(store.response());
    auto* session = yyjson_obj_get(yyjson_doc_get_root(aggregate_doc.get()), "session");
    auto* aggregate = yyjson_obj_get(session, "aggregate");
    check(yyjson_get_uint(yyjson_obj_get(aggregate, "accepted")) == 7,
          "supervisor counts did not survive a worker replacement exactly once");

    Store attempt_store(true, false);
    attempt_store.worker_started(0);
    attempt_store.worker(json(supported));
    attempt_store.worker_stopped();
    attempt_store.worker_stopped();
    auto attempt = attempt_store.take_last_attempt();
    check(attempt && attempt->accepted == 2 && attempt->graphs_completed == 200 && attempt->energy_complete &&
          attempt->energy_joules, "worker attempt totals parsed once");
    check(!attempt_store.take_last_attempt(), "worker attempt totals cannot be double counted");

    Snapshot multi;
    multi.sampled_unix_ms = 20000;
    multi.useful.rolling = 0.0;
    multi.guardian_state = "armed";
    for (unsigned i = 0; i < 2; ++i) {
        DeviceSample device;
        device.identity.id = "gpu-" + std::to_string(i);
        device.identity.name = "Board " + std::to_string(i);
        device.identity.architecture = "sm_86";
        device.identity.engine = "sch1-64k";
        device.state = i == 0 ? "active" : "quarantined";
        device.guardian_state = i == 0 ? "armed" : "paused";
        device.sampled_unix_ms = i == 0 ? 20000 : 1000;
        device.board.watts = 200.0;
        device.board.joules = 3600.0;
        device.board.fan_speed_percent = 60.0 + static_cast<double>(i);
        device.board.fan_count = 1;
        tst::console::FanSample fan;
        fan.index = 0;
        fan.speed_percent = 60.0 + static_cast<double>(i);
        fan.speed_rpm = 1800.0 + static_cast<double>(i) * 10.0;
        fan.target_percent = fan.speed_percent;
        fan.control_policy = "automatic";
        auto valid_sensor = [](std::string source) {
            tst::console::SensorInfo info;
            info.source = std::move(source);
            info.validity = "valid";
            info.qualification = "vendor_reported";
            info.freshness = "collection_time_only";
            info.display_only = true;
            return info;
        };
        fan.speed_sensor = valid_sensor("nvmlDeviceGetFanSpeed_v2");
        fan.rpm_sensor = valid_sensor("nvmlDeviceGetFanSpeedRPM");
        fan.target_sensor = valid_sensor("nvmlDeviceGetTargetFanSpeed");
        fan.policy_sensor = valid_sensor("nvmlDeviceGetFanControlPolicy_v2");
        device.board.fans = {fan};
        device.useful.rolling = 50.0;
        device.useful.cumulative = 25.0;
        device.useful_graphs_per_joule = 0.125;
        device.solver_completed = 50;
        device.useful_completed = 50;
        device.accepted = 4;
        multi.devices.push_back(device);
    }
    const auto multi_doc = parse(json(multi));
    auto* multi_root = yyjson_doc_get_root(multi_doc.get());
    auto* multi_board = yyjson_obj_get(multi_root, "boards");
    check(yyjson_get_num(yyjson_obj_get(multi_board, "rolling_useful_graphs_per_joule")) == 0.25,
          "aggregate multi-device efficiency attribution");
    check(yyjson_is_null(yyjson_obj_get(multi_board, "fan_speed_percent")) &&
          yyjson_is_null(yyjson_obj_get(multi_board, "fan_count")),
          "multi-device boards do not aggregate fan values");
    auto* multi_devices = yyjson_obj_get(multi_root, "devices");
    check(yyjson_arr_size(multi_devices) == 2, "multi-device serialization");
    auto* item0 = yyjson_arr_get(multi_devices, 0);
    check(std::string_view(yyjson_get_str(yyjson_obj_get(item0, "engine"))) == "sch1-64k" &&
          std::string_view(yyjson_get_str(yyjson_obj_get(item0, "state"))) == "active" &&
          std::string_view(yyjson_get_str(yyjson_obj_get(item0, "guardian_state"))) == "armed" &&
          yyjson_get_uint(yyjson_obj_get(yyjson_obj_get(yyjson_obj_get(item0, "throughput"), "useful"), "completed")) == 50,
          "device identity, state, guardian and throughput serialized");
    auto* item1 = yyjson_arr_get(multi_devices, 1);
    check(std::string_view(yyjson_get_str(yyjson_obj_get(item1, "state"))) == "quarantined" &&
          yyjson_get_sint(yyjson_obj_get(item1, "sampled_unix_ms")) == 1000 &&
          yyjson_get_uint(yyjson_obj_get(yyjson_obj_get(item1, "shares"), "accepted")) == 4,
          "stale device and per-device shares serialized");
    auto* multi_fans0 = yyjson_obj_get(item0, "fans");
    auto* multi_fans1 = yyjson_obj_get(item1, "fans");
    check(yyjson_is_arr(multi_fans0) && yyjson_is_arr(multi_fans1) &&
          yyjson_get_num(yyjson_obj_get(yyjson_arr_get(multi_fans0, 0), "speed_rpm")) == 1800.0 &&
          yyjson_get_num(yyjson_obj_get(yyjson_arr_get(multi_fans1, 0), "speed_rpm")) == 1810.0 &&
          yyjson_get_num(yyjson_obj_get(item1, "fan_speed_percent")) == 61.0,
          "multi-device fans attributed per device");
    auto missing = multi;
    missing.devices[1].board.watts.reset();
    const auto missing_doc = parse(json(missing));
    auto* missing_board = yyjson_obj_get(yyjson_doc_get_root(missing_doc.get()), "boards");
    check(yyjson_is_null(yyjson_obj_get(missing_board, "power_watts")) &&
          yyjson_is_null(yyjson_obj_get(missing_board, "rolling_useful_graphs_per_joule")),
          "missing multi-device measurement remains null");

    // Aggregate efficiency is total useful rate / total watts, never an
    // average of per-device efficiency values.
    auto weighted = multi;
    weighted.devices[0].board.watts = 100.0;
    weighted.devices[0].useful.rolling = 80.0;
    weighted.devices[0].useful_graphs_per_joule = 0.8;
    weighted.devices[1].board.watts = 300.0;
    weighted.devices[1].useful.rolling = 20.0;
    weighted.devices[1].useful_graphs_per_joule = 0.0666666666667;
    const auto weighted_doc = parse(json(weighted));
    auto* weighted_board = yyjson_obj_get(yyjson_doc_get_root(weighted_doc.get()), "boards");
    check(std::abs(yyjson_get_num(yyjson_obj_get(weighted_board,
              "rolling_useful_graphs_per_joule")) - 0.25) < 1e-9,
          "aggregate efficiency averaged device efficiencies instead of summing measurements");

    // Partial energy availability must not turn missing consumption into zero
    // or present a partial active/inactive sum as an aggregate measurement.
    auto partial_energy = multi;
    partial_energy.devices[0].board.joules = 3600.0;
    partial_energy.devices[0].board.energy_source = "hardware_counter";
    partial_energy.devices[0].board.energy_coverage = 1.0;
    partial_energy.devices[0].board.energy_active_j = 3000.0;
    partial_energy.devices[0].board.energy_inactive_j = 600.0;
    partial_energy.devices[1].board.joules.reset();
    partial_energy.devices[1].board.energy_source.clear();
    partial_energy.devices[1].board.energy_active_j.reset();
    partial_energy.devices[1].board.energy_inactive_j.reset();
    const auto partial_energy_doc = parse(json(partial_energy));
    auto* partial_energy_board = yyjson_obj_get(yyjson_doc_get_root(partial_energy_doc.get()), "boards");
    check(yyjson_is_null(yyjson_obj_get(partial_energy_board, "energy_joules")) &&
          yyjson_is_null(yyjson_obj_get(partial_energy_board, "energy_active_joules")) &&
          yyjson_is_null(yyjson_obj_get(partial_energy_board, "energy_inactive_joules")) &&
          std::string_view(yyjson_get_str(yyjson_obj_get(partial_energy_board,
              "energy_coverage_label"))) == "partial",
          "partial multi-device energy fabricated aggregate values");
    partial_energy.devices[1].board.joules = 1800.0;
    partial_energy.devices[1].board.energy_source = "hardware_counter";
    partial_energy.devices[1].board.energy_coverage = 1.0;
    partial_energy.devices[1].board.energy_active_j = 1500.0;
    partial_energy.devices[1].board.energy_inactive_j = 300.0;
    const auto complete_energy_doc = parse(json(partial_energy));
    auto* complete_energy_board = yyjson_obj_get(yyjson_doc_get_root(complete_energy_doc.get()), "boards");
    check(yyjson_get_num(yyjson_obj_get(complete_energy_board, "energy_active_joules")) == 4500.0 &&
          yyjson_get_num(yyjson_obj_get(complete_energy_board, "energy_inactive_joules")) == 900.0,
          "complete multi-device active/inactive energy sum wrong");
    auto no_energy = attempt_totals(R"({"uptime_seconds":1.5,"throughput":{"useful":{"completed":2},"solver":{"completed":3}},"shares":{"accepted":1,"rejected":0,"stale":0,"lost":0,"submitted":1},"boards":{"energy_joules":null}})");
    check(no_energy && no_energy->elapsed_ms == 1500 && !no_energy->energy_complete &&
          !no_energy->energy_joules, "missing attempt energy remains unavailable");

    // Feed accepts N device identities, sorts stably, and does not attribute
    // global counters to individual devices when N > 1.
    std::mutex multi_mutex;
    std::condition_variable multi_changed;
    std::optional<Snapshot> multi_last;
    Feed multi_feed(1000, [&](const Snapshot& value, bool report) {
        if (!report) return;
        std::lock_guard lock(multi_mutex);
        multi_last = value;
        multi_changed.notify_one();
    });
    multi_feed.devices({
        {"Board B", "sm_86", "0000:02:00.0", "12G", "cuda", "gpu-b", "sch1-64k", "active"},
        {"Board A", "sm_86", "0000:01:00.0", "12G", "cuda", "gpu-a", "sch1-64k", "active"}
    });
    tst::stratum::TelemetrySample multi_sample;
    multi_sample.elapsed_ms = 1000;
    multi_sample.statistics.useful_graphs_completed = 10;
    multi_sample.statistics.solver_graphs_completed = 10;
    multi_feed.submit(multi_sample);
    std::unique_lock multi_lock(multi_mutex);
    check(multi_changed.wait_for(multi_lock, 2s, [&] {
        return multi_last && multi_last->devices.size() == 2;
    }), "multi-device feed did not publish");
    check(multi_last->devices[0].identity.id == "gpu-a" &&
          multi_last->devices[0].identity.name == "Board A", "feed device ordering is not stable");
    check(!multi_last->devices[0].useful.rolling && !multi_last->devices[0].useful_graphs_per_joule,
          "global counters were unattributed to multi-device telemetry");

    // Per-device graph counters, discarded graphs, and attributed shares.
    std::mutex progress_mutex;
    std::condition_variable progress_changed;
    std::optional<Snapshot> progress_last;
    Feed progress_feed(1000, [&](const Snapshot& value, bool report) {
        if (!report) return;
        std::lock_guard lock(progress_mutex);
        progress_last = value;
        progress_changed.notify_one();
    }, false);
    progress_feed.devices({
        {"Board B", "sm_86", "0000:02:00.0", "12G", "cuda", "gpu-b", "sch1-64k", "active"},
        {"Board A", "sm_86", "0000:01:00.0", "12G", "cuda", "gpu-a", "sch1-64k", "paused"},
    });
    Feed::DeviceProgress progress_a;
    progress_a.graphs_completed = 10;
    progress_a.useful_graphs_completed = 4;
    progress_a.discarded_graphs = 3;
    progress_a.candidates = 2;
    progress_a.verified_solutions = 1;
    progress_a.submitted = 1;
    progress_a.accepted = 1;
    progress_a.shares_known = true;
    progress_feed.device_progress("gpu-a", progress_a);
    Feed::DeviceProgress progress_b;
    progress_b.graphs_completed = 7;
    progress_b.useful_graphs_completed = 7;
    progress_b.shares_known = true;
    progress_feed.device_progress("gpu-b", progress_b);
    tst::stratum::TelemetrySample progress_sample;
    progress_sample.elapsed_ms = 1000;
    progress_sample.statistics.graphs_completed = 17;
    progress_sample.statistics.graphs_started = 20;
    progress_sample.statistics.solver_graphs_completed = 17;
    progress_sample.statistics.useful_graphs_completed = 11;
    progress_sample.statistics.switched_graphs_dropped = 3;
    progress_feed.submit(progress_sample);
    std::unique_lock progress_lock(progress_mutex);
    check(progress_changed.wait_for(progress_lock, 2s, [&] {
        return progress_last && progress_last->devices.size() == 2 &&
            progress_last->devices[0].solver_completed.has_value();
    }), "per-device progress feed did not publish");
    const auto& device_a = progress_last->devices[0];
    const auto& device_b = progress_last->devices[1];
    check(device_a.identity.id == "gpu-a" && device_a.solver_completed == 10 &&
          device_a.useful_completed == 4 && device_a.discarded_graphs == 3,
          "per-device completed/useful/discarded graph counters wrong");
    check(device_a.shares_known && device_a.accepted == 1 &&
          device_a.verified_solutions == 1 && device_a.submitted == 1,
          "per-device share attribution missing");
    check(device_b.identity.id == "gpu-b" && device_b.solver_completed == 7 &&
          device_b.useful_completed == 7 && device_b.shares_known &&
          device_b.accepted == 0 && device_b.submitted == 0,
          "independent device progress or shares polluted");
    const auto progress_doc = parse(json(*progress_last));
    auto* progress_root = yyjson_doc_get_root(progress_doc.get());
    auto* graph_counts = yyjson_obj_get(progress_root, "graph_counts");
    check(yyjson_get_uint(yyjson_obj_get(graph_counts, "completed")) == 17 &&
          yyjson_get_uint(yyjson_obj_get(graph_counts, "useful_current_job")) == 11 &&
          yyjson_get_uint(yyjson_obj_get(graph_counts, "discarded")) == 3,
          "aggregate graph count distinction missing");
}

void vram_protection_reporting() {
    const auto parse_vram = [](const std::string& text) {
        auto doc = parse(text);
        auto* root = yyjson_doc_get_root(doc.get());
        auto* guardian = yyjson_obj_get(root, "guardian");
        auto* vram = yyjson_obj_get(guardian, "vram_protection");
        return std::pair{Parsed(std::move(doc)), vram};
    };
    {
        Store disabled(false, false);
        const auto doc = parse(disabled.response());
        auto* vram = yyjson_obj_get(yyjson_obj_get(yyjson_doc_get_root(doc.get()), "guardian"),
                                    "vram_protection");
        check(vram &&
                  std::string_view(yyjson_get_str(yyjson_obj_get(vram, "state"))) == "disabled" &&
                  std::string_view(yyjson_get_str(yyjson_obj_get(vram, "reason"))) ==
                      "guardian_disabled",
              "disabled Guardian does not report a stuck checking VRAM state");
    }
    Store store(false, true);
    const auto send = [&](const char* device_id, const char* pci, const char* uuid,
                          const char* state, const char* mode, unsigned limit,
                          const char* sensor, const char* qualification, const char* reason) {
        std::string frame = std::string("{\"event\":\"guardian\",\"action\":\"vram_protection\"");
        frame += ",\"device_id\":\"" + std::string(device_id) + "\"";
        frame += ",\"pci\":\"" + std::string(pci) + "\"";
        frame += ",\"uuid\":\"" + std::string(uuid) + "\"";
        frame += ",\"state\":\"" + std::string(state) + "\"";
        frame += ",\"mode\":\"" + std::string(mode) + "\"";
        frame += ",\"limit_c\":" + std::to_string(limit);
        frame += ",\"sensor\":\"" + std::string(sensor) + "\"";
        frame += ",\"qualification\":\"" + std::string(qualification) + "\"";
        frame += ",\"reason\":\"" + std::string(reason) + "\"}";
        store.event(frame);
    };
    send("cuda:gpu-a", "0000:01:00.0", "GPU-A", "unsupported", "auto", 0,
         "aurel_thermal", "reference_physically_correlated_unqualified_driver",
         "reference_physically_correlated_unqualified_driver");
    send("cuda:gpu-b", "0000:02:00.0", "GPU-B", "armed", "auto", 95,
         "nvapi:GetThermalSensors[ch9]", "reference_physically_correlated", "auto_armed");
    {
        const auto [doc, vram] = parse_vram(store.response());
        (void)doc;
        check(vram &&
                  std::string_view(yyjson_get_str(yyjson_obj_get(vram, "state"))) == "unsupported" &&
                  std::string_view(yyjson_get_str(yyjson_obj_get(vram, "reason"))) ==
                      "reference_physically_correlated_unqualified_driver",
              "multi-device VRAM aggregate did not conservatively report unsupported device");
        auto* devices = yyjson_obj_get(vram, "devices");
        check(devices && yyjson_arr_size(devices) == 2,
              "multi-device VRAM attribution entries missing");
        auto* first = yyjson_arr_get(devices, 0);
        auto* second = yyjson_arr_get(devices, 1);
        check(std::string_view(yyjson_get_str(yyjson_obj_get(first, "device_id"))) == "cuda:gpu-a" &&
              std::string_view(yyjson_get_str(yyjson_obj_get(first, "pci"))) == "0000:01:00.0" &&
              std::string_view(yyjson_get_str(yyjson_obj_get(first, "uuid"))) == "GPU-A" &&
              std::string_view(yyjson_get_str(yyjson_obj_get(second, "state"))) == "armed" &&
              yyjson_get_uint(yyjson_obj_get(second, "limit_c")) == 95,
              "multi-device VRAM PCI/UUID attribution or state mismatch");
    }
    // Mixed rig: active VRAM cooling on one GPU must not be hidden behind an
    // unsupported GPU in the aggregate (AUDIT-002 T-1).
    send("cuda:gpu-b", "0000:02:00.0", "GPU-B", "cooling", "auto", 95,
         "nvapi:GetThermalSensors[ch9]", "reference_physically_correlated", "memory_junction_hot");
    {
        const auto [doc, vram] = parse_vram(store.response());
        (void)doc;
        check(vram &&
                  std::string_view(yyjson_get_str(yyjson_obj_get(vram, "state"))) == "cooling" &&
                  std::string_view(yyjson_get_str(yyjson_obj_get(vram, "reason"))) ==
                      "memory_junction_hot",
              "mixed-rig VRAM aggregate hid active cooling behind an unsupported device");
    }
    send("cuda:gpu-a", "0000:01:00.0", "GPU-A", "cooling", "auto", 95,
         "nvapi:GetThermalSensors[ch9]", "reference_physically_correlated",
         "memory_junction_hot");
    send("cuda:gpu-b", "0000:02:00.0", "GPU-B", "cooling", "auto", 95,
         "nvapi:GetThermalSensors[ch9]", "reference_physically_correlated", "cooling");
    {
        const auto [doc, vram] = parse_vram(store.response());
        (void)doc;
        check(vram &&
                  std::string_view(yyjson_get_str(yyjson_obj_get(vram, "state"))) == "cooling",
              "multi-device VRAM aggregate did not report cooling");
    }
    send("cuda:gpu-a", "0000:01:00.0", "GPU-A", "fault", "auto", 95,
         "nvapi:GetThermalSensors[ch9]", "reference_physically_correlated",
         "thermal_sensors_persistently_failed");
    {
        const auto [doc, vram] = parse_vram(store.response());
        (void)doc;
        check(vram &&
                  std::string_view(yyjson_get_str(yyjson_obj_get(vram, "state"))) == "fault" &&
                  std::string_view(yyjson_get_str(yyjson_obj_get(vram, "reason"))) ==
                      "thermal_sensors_persistently_failed",
              "multi-device VRAM aggregate did not report fault");
    }
    // Single-GPU/global events keep working without a device_id.
    Store single(false, true);
    single.event(R"({"event":"guardian","action":"vram_protection","state":"armed","mode":"auto","limit_c":95,"sensor":"nvapi:GetThermalSensors[ch9]","qualification":"reference_physically_correlated","reason":"auto_armed"})");
    const auto single_doc = parse(single.response());
    auto* single_vram = yyjson_obj_get(
        yyjson_obj_get(yyjson_doc_get_root(single_doc.get()), "guardian"),
        "vram_protection");
    check(single_vram &&
              std::string_view(yyjson_get_str(yyjson_obj_get(single_vram, "state"))) == "armed" &&
              yyjson_get_uint(yyjson_obj_get(single_vram, "limit_c")) == 95,
          "single-GPU global VRAM event regression");

    // Per-device VRAM protection serializes in Observatory device entries.
    Snapshot snapshot;
    DeviceSample device;
    device.identity.id = "cuda:gpu-a";
    device.identity.pci = "0000:01:00.0";
    device.identity.uuid = "GPU-A";
    device.identity.vram_protection_state = "cooling";
    device.identity.vram_protection_mode = "auto";
    device.identity.vram_protection_limit_c = 95;
    device.identity.vram_protection_sensor = "nvapi:GetThermalSensors[ch9]";
    device.identity.vram_protection_qualification = "reference_physically_correlated";
    device.identity.vram_protection_reason = "memory_junction_hot";
    snapshot.devices.push_back(device);
    const auto device_doc = parse(json(snapshot));
    auto* item = yyjson_arr_get(yyjson_obj_get(yyjson_doc_get_root(device_doc.get()), "devices"), 0);
    auto* vram = yyjson_obj_get(item, "vram_protection");
    check(vram &&
              std::string_view(yyjson_get_str(yyjson_obj_get(vram, "state"))) == "cooling" &&
              std::string_view(yyjson_get_str(yyjson_obj_get(vram, "reason"))) ==
                  "memory_junction_hot" &&
              std::string_view(yyjson_get_str(yyjson_obj_get(vram, "sensor"))) ==
                  "nvapi:GetThermalSensors[ch9]",
          "per-device Observatory VRAM protection object missing");
}
}

int main() {
    try {
        feed_model();
        vram_protection_reporting();
        std::cout << "PASS: Observatory rates, counters, units and missing values\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
