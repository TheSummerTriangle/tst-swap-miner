// SPDX-License-Identifier: GPL-3.0-or-later
#include "stats_store.hpp"
#include <chrono>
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
        ("tst-stats-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
}
tst::observatory::AttemptTotals attempt(unsigned graphs, unsigned accepted, unsigned rejected,
                                        unsigned stale, unsigned elapsed_ms,
                                        std::optional<double> energy, bool complete) {
    tst::observatory::AttemptTotals out;
    out.graphs_completed = graphs;
    out.solver_completed = graphs + 1;
    out.accepted = accepted;
    out.rejected = rejected;
    out.stale = stale;
    out.submissions = accepted + rejected + stale;
    out.elapsed_ms = elapsed_ms;
    out.energy_joules = energy;
    out.energy_complete = complete;
    if (energy) {
        out.energy_source = "measured";
        if (complete) out.energy_measured_joules = energy;
    }
    return out;
}
}

int main() {
    const auto base = root();
    try {
        const auto path = base / "state" / "statistics.json";
        Store store(path, 3);
        check(!store.load(), "missing file is new state");
        check(store.begin_session(1000), "begin session");
        check(store.record_attempt(0, attempt(10, 1, 0, 0, 5000, 4000, true)), "record attempt 0");
        check(store.record_attempt(0, attempt(99, 99, 0, 0, 99, 99, true)), "duplicate same attempt serial ignored");
        check(store.record_attempt(1, attempt(5, 0, 1, 0, 3000, 1000, true)), "record attempt 1");
        check(store.open_session() && store.open_session()->attempts == 2 &&
              store.open_session()->graphs_completed == 15 && store.open_session()->accepted == 1 &&
              store.open_session()->rejected == 1 && *store.open_session()->energy_joules == 5000,
              "attempt accounting");
        check(store.save(), "save open session");
        const auto open_json = store.json();
        check(open_json.find("\"worker_attempt\"") != std::string::npos &&
              open_json.find("\"serial\":1") != std::string::npos,
              "current worker-attempt record distinguished from session and lifetime");
        Store before_finish(path, 3);
        check(before_finish.load() && before_finish.sessions().size() == 1 &&
              before_finish.lifetime().accepted == 1 && before_finish.lifetime().graphs_completed == 15 &&
              before_finish.lifetime().sessions == 1 && before_finish.open_session() == std::nullopt,
              "crashed open session recovered once on load");
        check(before_finish.load() && before_finish.sessions().size() == 1 &&
              before_finish.lifetime().accepted == 1 && before_finish.lifetime().sessions == 1,
              "recovered session not double counted on second load");

        const auto missing_energy_path = base / "state" / "missing-energy.json";
        Store missing(missing_energy_path, 3);
        missing.load();
        missing.begin_session(2000);
        missing.record_attempt(0, attempt(4, 1, 0, 0, 1000, 300, true));
        missing.record_attempt(1, attempt(2, 0, 0, 1, 1000, std::nullopt, false));
        check(missing.open_session() && !missing.open_session()->energy_complete &&
              !missing.open_session()->energy_joules.has_value() &&
              missing.open_session()->energy_covered_joules == 300 &&
              missing.open_session()->energy_measured_joules == 300 &&
              missing.open_session()->energy_source == "measured" &&
              missing.open_session()->energy_missing_attempts == 1,
              "partial session keeps valid covered energy without fabricating the missing attempt");
        check(missing.finish_session("duration_limit", 2500), "finish missing energy session");
        check(missing.json().find("\"worker_attempt\":null") != std::string::npos,
              "finished session clears current worker-attempt record");
        check(missing.lifetime().sessions == 1 && !missing.lifetime().energy_complete &&
              !missing.lifetime().energy_joules.has_value() &&
              missing.lifetime().energy_covered_joules == 300 &&
              missing.lifetime().energy_source == "measured" &&
              missing.lifetime().energy_missing_sessions == 1,
              "lifetime keeps covered measured energy while marking incomplete coverage");
        const auto missing_json = missing.json();
        check(missing_json.find("\"energy_coverage\":\"partial\"") != std::string::npos &&
              missing_json.find("\"energy_covered_joules\":300.0") != std::string::npos &&
              missing_json.find("\"energy_missing_sessions\":1") != std::string::npos,
              "partial energy coverage is serialized explicitly");
        check(missing.sessions().front().reason == "duration_limit" &&
              missing.sessions().front().ended_unix_ms == 2500, "session metadata");

        Store bounded(base / "state" / "bounded.json", 3);
        bounded.load();
        for (unsigned i = 0; i < 5; ++i) {
            check(bounded.begin_session(3000 + i), "bounded begin");
            check(bounded.record_attempt(0, attempt(1, 1, 0, 0, 100, 10, true)), "bounded attempt");
            check(bounded.finish_session("duration_limit", 3001 + i), "bounded finish");
        }
        check(bounded.sessions().size() == 3 && bounded.lifetime().sessions == 5 &&
              bounded.lifetime().accepted == 5, "bounded history retains lifetime totals");

        const auto corrupt_path = base / "state" / "corrupt.json";
        {
            std::ofstream file(corrupt_path);
            file << "{\"schema_version\": 1, \"lifetime\": ";
        }
        Store corrupt(corrupt_path, 3);
        check(!corrupt.load() && corrupt.recovered_corrupt() &&
              std::filesystem::exists(corrupt.corrupt_backup()) &&
              corrupt.lifetime().sessions == 0, "corrupt statistics backed up safely");
        check(corrupt.begin_session(9000), "fresh store after corruption");
        check(corrupt.record_attempt(0, attempt(2, 0, 0, 0, 200, 20, true)), "fresh attempt");
        check(corrupt.finish_session("cancelled", 9200), "fresh finish");
        Store reopen(corrupt_path, 3);
        check(reopen.load() && reopen.lifetime().accepted == 0 && reopen.lifetime().graphs_completed == 2 &&
              reopen.lifetime().sessions == 1, "fresh statistics file valid after recovery");

        const auto schema_path = base / "state" / "future.json";
        {
            std::ofstream file(schema_path);
            file << "{\"schema_version\": 99, \"lifetime\": {}, \"sessions\": []}";
        }
        Store future(schema_path, 3);
        check(!future.load() && future.recovered_corrupt(), "future statistics schema recovered safely");

        std::filesystem::remove_all(base);
        std::cout << "PASS: " << checks << " persistent statistics assertions\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        std::filesystem::remove_all(base);
        return 1;
    }
}
