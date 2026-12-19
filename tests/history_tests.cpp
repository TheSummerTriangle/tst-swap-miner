// SPDX-License-Identifier: GPL-3.0-or-later
#include "stats_store.hpp"
#include "yyjson.h"
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace tst::stats;
int checks = 0;
void check(bool ok, const char* why) { ++checks; if (!ok) throw std::runtime_error(why); }
std::filesystem::path root() {
    return std::filesystem::temp_directory_path() /
        ("tst-history-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
}
using Parsed = std::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)>;
Parsed parse(const std::string& text) {
    Parsed doc(yyjson_read(text.data(), text.size(), 0), yyjson_doc_free);
    check(bool(doc), "history JSON is not valid");
    return doc;
}
yyjson_val* object_field(yyjson_val* object, const char* key) {
    auto* value = yyjson_obj_get(object, key);
    check(yyjson_is_obj(value), key);
    return value;
}
HistorySample sample(std::int64_t t, double rate, std::optional<double> watts, std::optional<double> temp,
                     std::optional<double> efficiency, std::optional<double> energy, bool complete = true) {
    HistorySample s;
    s.t_unix_ms = t;
    s.telemetry_available = true;
    s.useful_gps = rate;
    s.solver_gps = rate + 1;
    s.power_watts = watts;
    s.core_temperature_c = temp;
    if (temp) s.hotspot_temperature_c = *temp + 5;
    if (temp) s.memory_temperature_c = *temp + 2;
    s.efficiency_g_per_joule = efficiency;
    s.energy_joules = energy;
    s.energy_source = energy ? "measured" : "";
    s.energy_complete = complete;
    s.accepted = 1;
    s.rejected = 0;
    s.stale = 0;
    s.lost = 0;
    s.submissions = 1;
    s.worker_active = true;
    s.worker_fresh = true;
    s.pool_state = "active";
    HistoryDevice device;
    device.id = "gpu-0";
    device.name = "Fixture GPU";
    device.state = "active";
    device.useful_gps = rate;
    device.power_watts = watts;
    device.core_temperature_c = temp;
    device.efficiency_g_per_joule = efficiency;
    device.fresh = true;
    s.devices.push_back(device);
    return s;
}
}

int main() {
    const auto base = root();
    try {
        // Parse an Observatory envelope, preserving null/stale/missing semantics.
        const std::string envelope = R"({
          "schema_version":1,
          "session":{"state":"running","uptime_seconds":12.5,"worker_active":true,"worker_fresh":false,
            "aggregate":{"useful_graphs_per_second":4.5,"solver_graphs_per_second":5.0,
              "accepted":2,"rejected":1,"stale":1,"lost":0,"submissions":4,
              "energy_joules":null,"energy_complete":false}},
          "worker":{"uptime_seconds":10,"sampled_unix_ms":1000,
            "throughput":{"rolling_seconds":8.0,"useful":{"rolling_graphs_per_second":4.5},"solver":{"rolling_graphs_per_second":5.0}},
            "shares":{"accepted":2,"rejected":1,"stale":1,"lost":0,"submitted":4,"verified_solutions":5},
            "pool":{"state":"active","last_share_round_trip_ms":37},
            "boards":{"power_watts":null,"energy_joules":null,"rolling_useful_graphs_per_joule":null},
            "devices":[
              {"id":"gpu-0","name":"Board 0","state":"active","sampled_unix_ms":19500,"power_watts":null,
               "core_temperature_c":null,"rolling_useful_graphs_per_joule":null,"throughput":{"useful":{"rolling_graphs_per_second":4.5}}},
              {"id":"gpu-1","name":"Board 1","state":"unavailable","sampled_unix_ms":500,"power_watts":null,
               "core_temperature_c":null,"rolling_useful_graphs_per_joule":null,"shares":null}
            ]}
        })";
        auto parsed = parse_history_sample(envelope, 20000, "session-test");
        check(parsed.telemetry_available && parsed.session_id == "session-test" && parsed.t_unix_ms == 20000,
              "envelope parse metadata");
        check(parsed.useful_gps && *parsed.useful_gps == 4.5 && parsed.solver_gps && *parsed.solver_gps == 5.0,
              "rolling rates parsed");
        check(parsed.accepted == 2 && parsed.rejected == 1 && parsed.stale == 1 && parsed.submissions == 4,
              "aggregate counters parsed");
        check(!parsed.worker_fresh && parsed.worker_active, "stale freshness preserved");
        check(!parsed.energy_complete && !parsed.energy_joules, "incomplete energy stays null");
        check(parsed.power_watts == std::nullopt && parsed.core_temperature_c == std::nullopt &&
              parsed.efficiency_g_per_joule == std::nullopt, "missing measurements remain null");
        check(parsed.devices.size() == 2 && parsed.devices[0].fresh == true && parsed.devices[1].fresh == false,
              "per-device freshness");
        auto worker_only = parse_history_sample(R"({"sampled_unix_ms":19990,"throughput":{"useful":{"rolling_graphs_per_second":2.0}},"boards":{"power_watts":120,"energy_joules":7200},"shares":{"accepted":1,"submitted":1}})",
                                                20000, "");
        check(worker_only.telemetry_available && worker_only.worker_fresh && worker_only.useful_gps == 2.0 &&
              worker_only.energy_complete && worker_only.energy_joules == 7200, "worker-only snapshot parsed");
        auto unavailable = parse_history_sample(R"({"session":{},"worker":null})", 20000, "s");
        check(!unavailable.telemetry_available, "missing worker not treated as telemetry");

        // Retention, max-sample downsampling, cumulative counters and coverage.
        const auto path = base / "history" / "statistics.json";
        Store store(path);
        check(!store.load(), "new history store");
        store.configure_history(1000, 4000, 4);
        store.set_electricity(0.25, "USD");
        store.set_history_enabled(true);
        check(store.begin_session(1000, "session-a"), "begin history session");
        for (int i = 1; i <= 10; ++i) {
            check(store.record_history_sample(sample(1000 + i * 1000, 10.0 + i, 200.0 + i, 60.0 + i,
                                                     0.1 + i * 0.001, i * 360000.0)), "record history sample");
        }
        check(store.history().size() <= 4, "history max samples enforced");
        check(store.history().front().downsampled || store.history().size() == 4, "old samples downsampled");
        check(store.history().back().accepted == 1, "latest counters retained");
        check(store.history().back().t_unix_ms == 11000, "newest sample retained");
        auto history_json = store.history_json();
        auto history_doc = parse(history_json);
        auto* history_root = yyjson_doc_get_root(history_doc.get());
        check(yyjson_get_uint(yyjson_obj_get(history_root, "schema_version")) == history_schema_version,
              "history schema version");
        check(yyjson_is_true(yyjson_obj_get(history_root, "enabled")), "history enabled flag");
        auto* coverage = object_field(history_root, "coverage");
        check(yyjson_get_uint(yyjson_obj_get(coverage, "samples")) == store.history().size(),
              "coverage sample count");
        auto* electricity = object_field(history_root, "electricity");
        check(yyjson_is_true(yyjson_obj_get(electricity, "rate_configured")) &&
              yyjson_is_true(yyjson_obj_get(electricity, "energy_complete")),
              "electricity coverage complete");
        const auto energy = yyjson_get_num(yyjson_obj_get(electricity, "energy_joules"));
        const auto cost = yyjson_get_num(yyjson_obj_get(electricity, "estimated_cost"));
        check(std::abs(energy - 3600000.0) < 1.0 && std::abs(cost - 0.25) < 1e-9,
              "electricity energy and cost calculation");
        check(yyjson_get_num(yyjson_obj_get(electricity, "board_energy_joules")) == 3600000.0 &&
              yyjson_get_num(yyjson_obj_get(electricity, "energy_measured_joules")) == 3600000.0 &&
              std::string(yyjson_get_str(yyjson_obj_get(electricity, "energy_source"))) == "measured" &&
              std::string(yyjson_get_str(yyjson_obj_get(electricity, "energy_coverage"))) == "complete",
              "complete board energy keeps source and measured coverage");
        const auto csv = store.history_csv();
        check(csv.find("t_unix_ms,session_id") == 0 && csv.find("session-a") != std::string::npos &&
              csv.find("energy_complete") != std::string::npos, "CSV export");

        // Persist and reload history across sessions without double counting.
        check(store.save(), "save history");
        Store reloaded(path);
        check(reloaded.load(), "reload history");
        reloaded.configure_history(1000, 60000, 64);
        reloaded.set_electricity(0.25, "USD");
        reloaded.set_history_enabled(true);
        check(reloaded.history().size() == store.history().size(), "history restored");
        check(reloaded.begin_session(50000, "session-b"), "begin second session");
        check(reloaded.record_history_sample(sample(51000, 3.0, 100.0, 55.0, 0.05, 180000.0)), "new session sample");
        const auto& first_b = reloaded.history().back();
        check(first_b.session_id == "session-b" && first_b.energy_delta_joules &&
              *first_b.energy_delta_joules == 180000.0, "new session energy delta starts from session energy");
        check(reloaded.history().size() >= 2 && reloaded.history()[reloaded.history().size() - 2].session_id == "session-a",
              "history retains previous session within retention");

        // Missing energy must not fabricate cost or complete coverage.
        const auto missing_path = base / "missing" / "statistics.json";
        Store missing(missing_path);
        missing.configure_history(1000, 60000, 16);
        missing.set_electricity(0.30, "EUR");
        missing.set_history_enabled(true);
        missing.begin_session(1000, "missing");
        check(missing.record_history_sample(sample(2000, 1.0, 100.0, 50.0, 0.01, 900.0, true)), "complete sample");
        check(missing.record_history_sample(sample(3000, 1.0, std::nullopt, std::nullopt, std::nullopt,
                                                   std::nullopt, false)), "missing sample");
        auto missing_doc = parse(missing.history_json());
        auto* missing_root = yyjson_doc_get_root(missing_doc.get());
        auto* missing_elec = object_field(missing_root, "electricity");
        check(yyjson_is_false(yyjson_obj_get(missing_elec, "energy_complete")) &&
              yyjson_is_null(yyjson_obj_get(missing_elec, "energy_joules")) &&
              std::string(yyjson_get_str(yyjson_obj_get(missing_elec, "energy_coverage"))) == "partial" &&
              yyjson_get_num(yyjson_obj_get(missing_elec, "board_energy_joules")) == 900.0 &&
              std::abs(yyjson_get_num(yyjson_obj_get(missing_elec, "estimated_cost")) - 0.000075) < 1e-9,
              "partial history keeps valid covered energy and labelled cost");
        check(yyjson_get_num(yyjson_obj_get(missing_elec, "energy_measured_joules")) == 900.0 &&
              yyjson_is_null(yyjson_obj_get(missing_elec, "energy_estimated_joules")) &&
              yyjson_get_uint(yyjson_obj_get(missing_elec, "covered_samples")) == 1 &&
              yyjson_get_uint(yyjson_obj_get(missing_elec, "total_samples")) == 2 &&
              yyjson_is_null(yyjson_obj_get(missing_elec, "system_energy_joules")),
              "partial history distinguishes measured board energy and unmeasured system energy");
        auto* missing_cov = object_field(missing_root, "coverage");
        check(yyjson_get_uint(yyjson_obj_get(missing_cov, "missing_energy_samples")) == 1 &&
              yyjson_get_uint(yyjson_obj_get(missing_cov, "missing_power_samples")) == 1 &&
              yyjson_get_uint(yyjson_obj_get(missing_cov, "missing_temperature_samples")) == 1 &&
              yyjson_get_uint(yyjson_obj_get(missing_cov, "missing_efficiency_samples")) == 1,
              "missing measurement coverage explicit");

        // A partial source-state sample still contributes its valid covered delta.
        const auto partial_path = base / "partial" / "statistics.json";
        Store partial(partial_path);
        partial.configure_history(1000, 60000, 16);
        partial.set_electricity(0.50, "USD");
        partial.set_history_enabled(true);
        partial.begin_session(1000, "partial");
        check(partial.record_history_sample(sample(2000, 1.0, 100.0, 50.0, 0.01, 900.0, true)),
              "partial complete sample");
        check(partial.record_history_sample(sample(3000, 1.0, 100.0, 50.0, 0.01, 1500.0, false)),
              "partial incomplete sample");
        auto partial_doc = parse(partial.history_json());
        auto* partial_elec = object_field(yyjson_doc_get_root(partial_doc.get()), "electricity");
        auto* partial_cov = object_field(yyjson_doc_get_root(partial_doc.get()), "coverage");
        check(yyjson_is_false(yyjson_obj_get(partial_elec, "energy_complete")) &&
              std::string(yyjson_get_str(yyjson_obj_get(partial_elec, "energy_coverage"))) == "partial" &&
              yyjson_get_uint(yyjson_obj_get(partial_cov, "incomplete_energy_samples")) == 1 &&
              yyjson_get_num(yyjson_obj_get(partial_elec, "board_energy_joules")) == 1500.0 &&
              yyjson_get_uint(yyjson_obj_get(partial_elec, "covered_samples")) == 2 &&
              std::abs(yyjson_get_num(yyjson_obj_get(partial_elec, "estimated_cost")) - 0.00020833333333333335) < 1e-12,
              "partial sample contributes valid covered energy and cost");

        // Corruption and newer history schema recover safely.
        const auto corrupt_path = base / "corrupt" / "statistics.json";
        std::filesystem::create_directories(corrupt_path.parent_path());
        {
            std::ofstream file(corrupt_path);
            file << "{\"schema_version\":1,\"history\":{\"schema_version\":1,\"samples\":[";
        }
        Store corrupt(corrupt_path);
        check(!corrupt.load() && corrupt.recovered_corrupt() &&
              std::filesystem::exists(corrupt.corrupt_backup()), "corrupt history backed up");
        const auto future_path = base / "future" / "statistics.json";
        std::filesystem::create_directories(future_path.parent_path());
        {
            std::ofstream file(future_path);
            file << "{\"schema_version\":1,\"lifetime\":{},\"sessions\":[],\"history\":{\"schema_version\":99,\"samples\":[]}}";
        }
        Store future(future_path);
        check(!future.load() && future.recovered_corrupt(), "newer history schema recovered");

        std::filesystem::remove_all(base);
        std::cout << "PASS: " << checks << " historical telemetry, retention, coverage and cost assertions\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        std::filesystem::remove_all(base);
        return 1;
    }
}
