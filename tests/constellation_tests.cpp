// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/constellation.hpp"

#include <algorithm>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace tst::constellation;

namespace {

unsigned checks = 0;

void require(bool condition, const char* message) {
    ++checks;
    if (!condition) throw std::runtime_error(message);
}

template <class F>
void rejects_invalid(F operation, const char* message) {
    bool threw = false;
    try {
        operation();
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    require(threw, message);
}

OwnershipConfig small_config() {
    OwnershipConfig config;
    config.nonce_bits = 16;
    config.class_capacity = 64;
    config.max_attempts_per_device = 4;
    config.recent_header_capacity = 2;
    config.min_nonces_per_class = 1;
    return config;
}

DeviceRecord device(std::string id, std::uint64_t usable_mib = 12000,
                    Layout layout = Layout::standard) {
    DeviceRecord record;
    record.id = std::move(id);
    record.backend = Backend::simulated;
    record.uuid = "GPU-" + record.id;
    record.pci = "0000:0" + record.id + ":00.0";
    record.model = "Simulated GPU";
    record.architecture = "sim";
    record.compute_capability = 86;
    record.total_vram_mib = layout == Layout::standard ? 12288 : 8192;
    record.usable_vram_mib = usable_mib;
    record.layout = layout;
    record.qualified = true;
    record.cpu_workers = 2;
    record.affinity = "cpu-set-" + record.id;
    return record;
}

std::string rewrite_state_next_residue(const std::string& snapshot,
                                       std::uint64_t value) {
    std::istringstream in(snapshot);
    std::ostringstream out;
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream probe(line);
        std::string tag;
        if ((probe >> tag) && tag == "state") {
            std::istringstream row(line);
            std::uint64_t next_epoch = 0, epoch = 0, next_residue = 0;
            std::string header;
            if (!(row >> tag >> next_epoch >> epoch >> std::quoted(header) >> next_residue))
                throw std::runtime_error("test could not parse state line");
            out << "state " << next_epoch << ' ' << epoch << ' ' << std::quoted(header)
                << ' ' << value << '\n';
        } else {
            out << line << '\n';
        }
    }
    return out.str();
}

std::string rewrite_worker_fields(const std::string& snapshot,
                                 const std::string& device_id,
                                 const std::map<int, std::string>& fields) {
    std::istringstream in(snapshot);
    std::ostringstream out;
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream probe(line);
        std::string tag, id;
        if ((probe >> tag >> std::quoted(id)) && tag == "worker" && id == device_id) {
            std::istringstream row(line);
            std::vector<std::string> tokens;
            std::string value;
            row >> value;
            tokens.push_back(value);
            for (int index = 1; index <= 30; ++index) {
                value.clear();
                if (index == 1 || index == 3 || index == 4 || index == 5 ||
                    index == 6 || index == 14)
                    row >> std::quoted(value);
                else
                    row >> value;
                const auto replacement = fields.find(index);
                tokens.push_back(replacement == fields.end() ? value : replacement->second);
            }
            out << tokens[0];
            for (int index = 1; index <= 30; ++index) {
                out << ' ';
                if (index == 1 || index == 3 || index == 4 || index == 5 ||
                    index == 6 || index == 14)
                    out << std::quoted(tokens[index]);
                else
                    out << tokens[index];
            }
            out << '\n';
        } else {
            out << line << '\n';
        }
    }
    return out.str();
}

void nonce_and_arithmetic() {
    std::uint64_t value = 0;
    require(checked_add(std::numeric_limits<std::uint64_t>::max(), 1, value) == false,
            "checked_add overflow accepted");
    require(checked_mul(std::numeric_limits<std::uint64_t>::max(), 2, value) == false,
            "checked_mul overflow accepted");
    require(checked_add(2, 3, value) && value == 5, "checked_add failed");
    require(checked_mul(4, 5, value) && value == 20, "checked_mul failed");

    NonceClass cls(1, 64, 65536);
    require(cls.valid() && cls.first() == 1 && cls.stride() == 64 && cls.next() == 1,
            "nonce class initialization");
    require(cls.contains(1) && cls.contains(65) && !cls.contains(2), "nonce class membership");
    require(cls.remaining() == 1024, "nonce class remaining count");
    const auto a = cls.take();
    const auto b = cls.take();
    require(a && *a == 1 && b && *b == 65, "nonce class sequence");
    require(cls.exhausted() == false, "nonce class exhausted too early");

    NonceClass tiny(1, 3, 4);
    require(tiny.valid() && tiny.remaining() == 1, "tiny class valid/remaining");
    const auto one = tiny.take();
    require(one && *one == 1 && tiny.exhausted() && !tiny.take(), "tiny class did not exhaust exactly");
    require(!NonceClass(0, 1, 8).valid(), "zero first accepted");
    const NonceClass overlap_a(1, 64, 65536);
    const NonceClass overlap_b(65, 64, 65536);
    const NonceClass disjoint(2, 64, 65536);
    require(overlap_a.overlaps(overlap_b), "same-stride overlap was not detected");
    require(!overlap_a.overlaps(disjoint), "disjoint same-stride classes reported as overlapping");

    require(OwnershipConfig{}.class_capacity == 4096, "class capacity was unexpectedly capped at 21");
}

void config_validation() {
    auto config = small_config();
    config.nonce_bits = 0;
    rejects_invalid([&] { Supervisor rejected(config); }, "zero nonce bits accepted");
    config = small_config();
    config.nonce_bits = 33;
    rejects_invalid([&] { Supervisor rejected(config); }, "33-bit nonce domain accepted");
    config = small_config();
    config.class_capacity = 0;
    rejects_invalid([&] { Supervisor rejected(config); }, "zero class capacity accepted");
    config = small_config();
    config.class_capacity = (std::uint64_t{1} << config.nonce_bits);
    rejects_invalid([&] { Supervisor rejected(config); }, "class capacity equal to domain accepted");
    config = small_config();
    config.min_nonces_per_class = 4096;
    rejects_invalid([&] { Supervisor rejected(config); }, "impossible class minimum accepted");
}

void epoch_immutability_and_reappearance() {
    Supervisor supervisor(small_config());
    require(supervisor.add_device(device("dev0")) == AddStatus::added, "dev0 add");
    require(supervisor.add_device(device("dev1")) == AddStatus::added, "dev1 add");
    require(supervisor.begin_header("header-a") == BeginStatus::started, "header A start");
    const auto dev0 = supervisor.assignment("dev0");
    const auto dev1 = supervisor.assignment("dev1");
    require(dev0 && dev1 && dev0->residue == 1 && dev1->residue == 2 &&
            dev0->nonce.first() != dev1->nonce.first(), "initial immutable classes");
    const auto epoch = supervisor.epoch();
    require(supervisor.begin_header("header-a") == BeginStatus::existing, "same header not idempotent");
    require(supervisor.assignment("dev0")->residue == dev0->residue &&
            supervisor.epoch() == epoch, "existing header changed assignment");
    require(supervisor.begin_header("header-b") == BeginStatus::started, "header B start");
    require(supervisor.assignment("dev0")->residue == 1 &&
            supervisor.assignment("dev1")->residue == 2, "new epoch did not reset classes");
    require(supervisor.begin_header("header-a") == BeginStatus::reappeared_retired,
            "retired header reappeared without refusal");
    require(!supervisor.replay_allowed("header-a") && supervisor.replay_allowed("header-c"),
            "replay policy wrong");
    supervisor.end_header();
    require(supervisor.begin_header("header-d") == BeginStatus::started, "new header after end");
}

void device_lifecycle_and_class_reuse() {
    Supervisor supervisor(small_config());
    require(supervisor.add_device(device("dev0")) == AddStatus::added, "dev0 add");
    require(supervisor.add_device(device("dev1")) == AddStatus::added, "dev1 add");
    require(supervisor.begin_header("h") == BeginStatus::started, "begin");
    const auto old0 = supervisor.assignment("dev0")->residue;
    const auto old1 = supervisor.assignment("dev1")->residue;

    require(supervisor.add_device(device("dev2")) == AddStatus::added, "active-header device add");
    const auto old2 = supervisor.assignment("dev2")->residue;
    require(supervisor.assignment("dev0")->residue == old0 &&
            supervisor.assignment("dev1")->residue == old1, "add renumbered an existing class");
    require(old2 != old0 && old2 != old1, "new device reused a class");

    require(supervisor.pause_device("dev0"), "pause");
    const auto paused = supervisor.assignment("dev0");
    require(paused && paused->state == AttemptState::paused && !supervisor.simulate_graph("dev0"),
            "paused device mined");
    require(supervisor.resume_device("dev0"), "resume");
    require(supervisor.assignment("dev0")->nonce.first() == paused->nonce.first(),
            "pause/resume changed class");

    require(supervisor.request_restart("dev0", Authority::guardian, "thermal") == RestartStatus::accepted,
            "guardian restart rejected");
    const auto restarted = supervisor.assignment("dev0")->residue;
    require(restarted != old0 && restarted != old1 && restarted != old2, "restart reused a class");
    require(supervisor.request_restart("dev0", Authority::watchdog, "hang") == RestartStatus::coalesced,
            "competing restart authority was not coalesced");
    require(supervisor.assignment("dev0")->residue == restarted, "coalesced restart allocated another class");
    require(supervisor.complete_restart("dev0"), "restart completion failed");
    require(supervisor.simulate_graph("dev0"), "restarted device cannot mine");

    require(supervisor.remove_device("dev2"), "remove");
    require(supervisor.add_device(device("dev2")) == AddStatus::added, "re-add removed device");
    const auto readded = supervisor.assignment("dev2")->residue;
    require(readded != old2 && readded != old0 && readded != old1 && readded != restarted,
            "re-added device reused a class");
}

void restart_budget_and_capacity() {
    auto config = small_config();
    config.max_attempts_per_device = 2;
    Supervisor supervisor(config);
    require(supervisor.add_device(device("dev0")) == AddStatus::added, "dev0 add");
    require(supervisor.begin_header("h") == BeginStatus::started, "begin");
    require(supervisor.request_restart("dev0", Authority::supervisor, "test") == RestartStatus::accepted,
            "first restart");
    require(supervisor.complete_restart("dev0"), "first restart completion");
    require(supervisor.request_restart("dev0", Authority::supervisor, "test") == RestartStatus::exhausted,
            "restart budget did not exhaust");
    require(supervisor.request_restart("dev0", Authority::supervisor, "again") == RestartStatus::not_active,
            "quarantined device restarted");
    require(!supervisor.next_nonce("dev0"), "quarantined device retained a nonce");

    auto tight = small_config();
    tight.class_capacity = 2;
    Supervisor limited(tight);
    require(limited.add_device(device("a")) == AddStatus::added, "a add");
    require(limited.add_device(device("b")) == AddStatus::added, "b add");
    require(limited.begin_header("h") == BeginStatus::started, "limited begin");
    require(limited.add_device(device("c")) == AddStatus::capacity_exhausted,
            "class capacity did not refuse a third device");
    require(limited.request_restart("a", Authority::guardian, "test") == RestartStatus::exhausted,
            "class capacity did not stop restart allocation");
    require(limited.device("c") == nullptr, "refused device was admitted");
}

void crash_restart_and_orphans() {
    Supervisor original(small_config());
    require(original.add_device(device("dev0")) == AddStatus::added, "dev0 add");
    require(original.add_device(device("dev1")) == AddStatus::added, "dev1 add");
    require(original.begin_header("h") == BeginStatus::started, "begin");
    for (int i = 0; i < 5; ++i) require(original.simulate_graph("dev0"), "dev0 graph");
    for (int i = 0; i < 3; ++i) require(original.simulate_graph("dev1"), "dev1 graph");
    original.set_energy("dev0", 100, true);
    original.set_energy("dev1", 200, true);
    Candidate candidate;
    candidate.device_id = "dev0";
    candidate.header_hash = "h";
    candidate.epoch = original.epoch();
    candidate.attempt = original.assignment("dev0")->attempt;
    candidate.nonce = *original.next_nonce("dev0");
    candidate.job_generation = original.epoch();
    candidate.proof_hash = 77;
    require(original.submit(candidate).status == CandidateStatus::accepted, "candidate before snapshot");

    const auto snapshot = original.snapshot();
    Supervisor restored;
    std::string error;
    const auto restored_status = Supervisor::restore(snapshot, restored, error);
    if (restored_status != RecoverStatus::recovered) std::cerr << "restore error: " << error << '\n';
    require(restored_status == RecoverStatus::recovered, "snapshot did not restore");
    require(error.empty(), "restore error set on success");
    require(restored.epoch() == original.epoch() && restored.header() == original.header(),
            "restore lost epoch/header");
    require(restored.assignment("dev0")->nonce.next() == original.assignment("dev0")->nonce.next(),
            "restore lost nonce cursor");
    require(restored.submit(candidate).status == CandidateStatus::duplicate,
            "restore lost the duplicate ledger");
    require(restored.telemetry().aggregate_graphs == 8, "restore lost counters");
    require(restored.reconcile_survivors({"dev0", "dev1"}) == 0,
            "healthy surviving workers were not adopted");
    require(restored.simulate_graph("dev1"), "adopted worker cannot continue mining");

    require(restored.reconcile_survivors({"dev0"}) == 1, "orphan reconciliation count");
    require(restored.device("dev1") != nullptr && restored.telemetry().orphaned == 1,
            "orphaned worker missing from telemetry");
    Candidate orphaned = candidate;
    orphaned.device_id = "dev1";
    orphaned.nonce = 3;
    orphaned.proof_hash = 78;
    require(restored.submit(orphaned).status == CandidateStatus::orphaned,
            "orphaned worker submission was accepted");
    require(restored.reconcile_survivors({"dev0", "dev1"}) == 0, "adopted survivor was orphaned");

    std::string bad_error;
    Supervisor ignored;
    require(Supervisor::restore("not a snapshot", ignored, bad_error) == RecoverStatus::invalid_snapshot &&
            !bad_error.empty(), "invalid snapshot accepted");
}

void restart_pending_survives_snapshot() {
    Supervisor original(small_config());
    require(original.add_device(device("dev0")) == AddStatus::added, "dev0 add");
    require(original.begin_header("h") == BeginStatus::started, "begin");
    const auto before = original.assignment("dev0")->residue;
    require(original.request_restart("dev0", Authority::watchdog, "hang") == RestartStatus::accepted,
            "restart request");
    const auto after = original.assignment("dev0")->residue;
    require(after != before, "restart did not allocate a new class");
    Supervisor restored;
    std::string error;
    require(Supervisor::restore(original.snapshot(), restored, error) == RecoverStatus::recovered,
            "pending-restart snapshot failed");
    require(restored.assignment("dev0")->residue == after, "restore changed restart class");
    require(restored.complete_restart("dev0"), "restored pending restart did not complete");
    require(restored.simulate_graph("dev0"), "restored worker did not resume mining");
}

void process_isolation() {
    Supervisor supervisor(small_config());
    require(supervisor.add_device(device("dev0")) == AddStatus::added, "isolation dev0 add");
    require(supervisor.add_device(device("dev1")) == AddStatus::added, "isolation dev1 add");
    require(supervisor.begin_header("h") == BeginStatus::started, "isolation begin");
    const auto dev1_class = supervisor.assignment("dev1")->nonce.first();
    for (int i = 0; i < 3; ++i) require(supervisor.simulate_graph("dev1"), "isolation dev1 graph");
    const auto dev1_graphs = supervisor.telemetry().devices[1].graphs;

    require(supervisor.pause_device("dev0"), "isolation pause");
    require(supervisor.simulate_graph("dev1"), "paused dev0 stopped dev1");
    require(supervisor.request_restart("dev0", Authority::guardian, "thermal") == RestartStatus::accepted,
            "isolation restart");
    require(supervisor.complete_restart("dev0"), "isolation restart completion");
    require(supervisor.simulate_graph("dev1"), "restarting dev0 stopped dev1");
    require(supervisor.assignment("dev1")->nonce.first() == dev1_class,
            "dev0 restart changed dev1 class");
    require(supervisor.telemetry().devices[1].graphs == dev1_graphs + 2,
            "dev1 graph accounting changed during dev0 isolation");
    require(supervisor.remove_device("dev0"), "isolation remove");
    require(supervisor.simulate_graph("dev1"), "removing dev0 stopped dev1");
}

void candidate_attribution() {
    Supervisor supervisor(small_config());
    require(supervisor.add_device(device("dev0")) == AddStatus::added, "dev0 add");
    require(supervisor.add_device(device("dev1")) == AddStatus::added, "dev1 add");
    require(supervisor.begin_header("h") == BeginStatus::started, "begin");
    Candidate candidate;
    candidate.device_id = "dev0";
    candidate.header_hash = "h";
    candidate.epoch = supervisor.epoch();
    candidate.attempt = supervisor.assignment("dev0")->attempt;
    candidate.nonce = *supervisor.next_nonce("dev0");
    candidate.job_generation = supervisor.epoch();
    candidate.proof_hash = 101;
    require(supervisor.submit(candidate).status == CandidateStatus::accepted, "valid candidate rejected");
    require(supervisor.submit(candidate).status == CandidateStatus::duplicate, "duplicate nonce accepted");

    auto changed = candidate;
    changed.nonce = *supervisor.next_nonce("dev0");
    require(supervisor.submit(changed).status == CandidateStatus::duplicate, "duplicate proof accepted");

    changed = candidate;
    changed.nonce = candidate.nonce + 2;
    changed.proof_hash = 102;
    require(supervisor.submit(changed).status == CandidateStatus::out_of_class,
            "out-of-class nonce accepted");
    changed = candidate;
    changed.proof_hash = 103;
    changed.attempt = 1;
    require(supervisor.submit(changed).status == CandidateStatus::stale, "wrong attempt accepted");
    changed = candidate;
    changed.proof_hash = 104;
    changed.header_hash = "old";
    require(supervisor.submit(changed).status == CandidateStatus::stale, "stale header accepted");
    changed = candidate;
    changed.proof_hash = 105;
    changed.epoch = supervisor.epoch() + 1;
    require(supervisor.submit(changed).status == CandidateStatus::stale, "stale epoch accepted");
    changed = candidate;
    changed.proof_hash = 106;
    changed.device_id = "missing";
    require(supervisor.submit(changed).status == CandidateStatus::unknown_device,
            "unknown device accepted");

    require(supervisor.pause_device("dev0"), "pause");
    changed = candidate;
    changed.proof_hash = 107;
    changed.nonce = supervisor.assignment("dev0")->nonce.first();
    require(supervisor.submit(changed).status == CandidateStatus::paused, "paused candidate accepted");
    require(supervisor.resume_device("dev0"), "resume");
    require(supervisor.remove_device("dev0"), "remove");
    changed = candidate;
    changed.proof_hash = 108;
    require(supervisor.submit(changed).status == CandidateStatus::quarantined,
            "removed device candidate accepted");
}

void multiple_proofs_same_nonce() {
    auto config = small_config();
    config.class_capacity = 1;
    config.min_nonces_per_class = 1;
    Supervisor supervisor(config);
    require(supervisor.add_device(device("dev0")) == AddStatus::added, "proof nonce dev0 add");
    require(supervisor.begin_header("h") == BeginStatus::started, "proof nonce begin");
    while (*supervisor.next_nonce("dev0") < 217) {
        require(supervisor.simulate_graph("dev0"), "proof nonce graph advance");
    }
    require(*supervisor.next_nonce("dev0") == 217, "golden proof nonce was not reached");

    Candidate candidate;
    candidate.device_id = "dev0";
    candidate.header_hash = "h";
    candidate.epoch = supervisor.epoch();
    candidate.attempt = supervisor.assignment("dev0")->attempt;
    candidate.nonce = 217;
    candidate.job_generation = supervisor.epoch();

    candidate.proof_hash = 201;
    require(supervisor.submit(candidate).status == CandidateStatus::accepted,
            "first proof at nonce 217 rejected");
    candidate.proof_hash = 202;
    require(supervisor.submit(candidate).status == CandidateStatus::accepted,
            "second distinct proof at nonce 217 rejected");
    require(supervisor.submit(candidate).status == CandidateStatus::duplicate,
            "duplicate proof at nonce 217 accepted");
    candidate.proof_hash = 203;
    require(supervisor.submit(candidate).status == CandidateStatus::accepted,
            "third distinct proof at nonce 217 rejected");
    require(supervisor.telemetry().aggregate_candidates == 3,
            "multiple proofs were not counted independently");

    Supervisor restored;
    std::string error;
    require(Supervisor::restore(supervisor.snapshot(), restored, error) ==
                RecoverStatus::recovered,
            "snapshot with multiple proofs failed to restore");
    candidate.proof_hash = 202;
    require(restored.submit(candidate).status == CandidateStatus::duplicate,
            "restore lost a previously seen proof");
    candidate.proof_hash = 204;
    require(restored.submit(candidate).status == CandidateStatus::accepted,
            "restored supervisor rejected a new proof at nonce 217");
}

void restore_rejects_corrupt_ownership() {
    Supervisor original(small_config());
    require(original.add_device(device("dev0")) == AddStatus::added, "corrupt dev0 add");
    require(original.add_device(device("dev1")) == AddStatus::added, "corrupt dev1 add");
    require(original.begin_header("h") == BeginStatus::started, "corrupt begin");
    const auto snapshot = original.snapshot();

    auto expect_invalid = [&](const std::string& mutated, const char* message) {
        Supervisor restored;
        std::string error;
        require(Supervisor::restore(mutated, restored, error) ==
                    RecoverStatus::invalid_snapshot && !error.empty(),
                message);
    };

    expect_invalid(rewrite_state_next_residue(snapshot, 0),
                   "zero next-residue counter accepted");
    expect_invalid(rewrite_state_next_residue(snapshot, 2),
                   "next-residue counter at an already allocated residue accepted");
    expect_invalid(rewrite_state_next_residue(snapshot, 4),
                   "next-residue counter with a gap accepted");
    expect_invalid(rewrite_state_next_residue(snapshot, 66),
                   "next-residue counter beyond capacity accepted");

    expect_invalid(rewrite_worker_fields(snapshot, "dev1", {{3, "GPU-dev0"}}),
                   "duplicate UUID accepted during restore");
    expect_invalid(rewrite_worker_fields(snapshot, "dev1", {{4, device("dev0").pci}}),
                   "duplicate PCI identity accepted during restore");
    expect_invalid(rewrite_worker_fields(snapshot, "dev1", {{1, "dev0"}}),
                   "duplicate device id accepted during restore");
    expect_invalid(rewrite_worker_fields(snapshot, "dev1", {{18, "7"}}),
                   "assignment residue/class mismatch accepted during restore");

    auto overlapping = rewrite_worker_fields(snapshot, "dev1",
                                             {{18, "1"}, {19, "1"}, {21, "1"}});
    overlapping = rewrite_state_next_residue(overlapping, 2);
    expect_invalid(overlapping, "overlapping ownership residues accepted during restore");
}

void telemetry_aggregation() {
    Supervisor supervisor(small_config());
    require(supervisor.add_device(device("dev0")) == AddStatus::added, "dev0 add");
    require(supervisor.add_device(device("dev1")) == AddStatus::added, "dev1 add");
    require(supervisor.begin_header("h") == BeginStatus::started, "begin");
    for (int i = 0; i < 2; ++i) require(supervisor.simulate_graph("dev0"), "dev0 graph");
    for (int i = 0; i < 3; ++i) require(supervisor.simulate_graph("dev1"), "dev1 graph");
    supervisor.set_energy("dev0", 100, true);
    supervisor.set_energy("dev1", 200, false);
    auto telemetry = supervisor.telemetry();
    require(telemetry.active == 2 && telemetry.aggregate_graphs == 5 &&
            telemetry.aggregate_joules == 100 && !telemetry.energy_complete,
            "incomplete energy aggregate was reported complete");
    supervisor.set_energy("dev1", 200, true);
    telemetry = supervisor.telemetry();
    require(telemetry.aggregate_joules == 300 && telemetry.energy_complete,
            "complete energy aggregate wrong");
    require(supervisor.pause_device("dev1"), "pause");
    telemetry = supervisor.telemetry();
    require(telemetry.active == 1 && telemetry.paused == 1, "paused telemetry count wrong");
}

void mixed_layout_and_identity() {
    const auto twelve = device("twelve", 12000, Layout::standard);
    const auto eight = device("eight", 7168, Layout::compact);
    require(Supervisor::layout_for(twelve) == LayoutDecision::standard, "12G layout");
    require(Supervisor::layout_for(eight) == LayoutDecision::compact, "8G layout");
    auto small = eight;
    small.usable_vram_mib = 7167;
    require(Supervisor::layout_for(small) == LayoutDecision::refused, "below-minimum layout admitted");

    Supervisor supervisor(small_config());
    require(supervisor.add_device(twelve) == AddStatus::added, "12G add");
    require(supervisor.add_device(eight) == AddStatus::added, "8G add");
    auto duplicate = device("other", 12000, Layout::standard);
    duplicate.uuid = twelve.uuid;
    duplicate.pci = "0000:ff:00.0";
    require(supervisor.add_device(duplicate) == AddStatus::duplicate_identity, "duplicate UUID admitted");
    duplicate = device("other2", 12000, Layout::standard);
    duplicate.pci = twelve.pci;
    duplicate.uuid = "GPU-other2";
    require(supervisor.add_device(duplicate) == AddStatus::duplicate_identity, "duplicate PCI admitted");
    auto unqualified = device("unqualified", 12000, Layout::standard);
    unqualified.qualified = false;
    require(supervisor.add_device(unqualified) == AddStatus::invalid, "unqualified device admitted");
    auto mismatch = device("mismatch", 7168, Layout::standard);
    require(supervisor.add_device(mismatch) == AddStatus::invalid, "layout/VRAM mismatch admitted");
    auto compact_large = device("compact-large", 12000, Layout::compact);
    compact_large.total_vram_mib = 12288;
    require(supervisor.add_device(compact_large) == AddStatus::added,
            "explicit compact layout on 12 GB card rejected");
    auto no_identity = device("");
    no_identity.uuid.clear();
    no_identity.pci.clear();
    require(supervisor.add_device(no_identity) == AddStatus::invalid, "empty identity admitted");
}

void n_device_ownership() {
    for (unsigned count = 1; count <= 8; ++count) {
        Supervisor supervisor(small_config());
        for (unsigned i = 0; i < count; ++i) {
            require(supervisor.add_device(device("dev" + std::to_string(i))) == AddStatus::added,
                    "N-device add");
        }
        require(supervisor.begin_header("h") == BeginStatus::started, "N-device begin");
        std::set<std::uint64_t> firsts;
        std::vector<NonceClass> classes;
        for (unsigned i = 0; i < count; ++i) {
            const auto id = "dev" + std::to_string(i);
            const auto assignment = supervisor.assignment(id);
            require(assignment.has_value(), "N-device assignment missing");
            require(firsts.insert(assignment->nonce.first()).second, "N-device class overlap");
            for (const auto& prior : classes)
                require(!assignment->nonce.overlaps(prior), "N-device nonce classes overlap");
            classes.push_back(assignment->nonce);
            require(supervisor.simulate_graph(id), "N-device graph");
        }
        require(firsts.size() == count, "N-device class count");
        const auto telemetry = supervisor.telemetry();
        require(telemetry.active == count && telemetry.aggregate_graphs == count,
                "N-device telemetry mismatch");
    }
}

void class_exhaustion_does_not_wrap() {
    auto config = small_config();
    config.nonce_bits = 8;
    config.class_capacity = 64;
    config.min_nonces_per_class = 1;
    Supervisor supervisor(config);
    require(supervisor.add_device(device("dev0")) == AddStatus::added, "dev0 add");
    require(supervisor.begin_header("h") == BeginStatus::started, "begin");
    unsigned graphs = 0;
    while (supervisor.simulate_graph("dev0")) ++graphs;
    require(graphs == 4, "nonce class did not expose exactly four nonces");
    require(!supervisor.next_nonce("dev0"), "exhausted class returned a nonce");
    require(supervisor.telemetry().devices.front().exhausted, "exhaustion not shown in telemetry");
}


void execution_restriction_model() {
    const std::vector<Restriction> authorities{
        Restriction::operator_pause, Restriction::guardian_thermal,
        Restriction::pool_disconnect, Restriction::epoch_transition,
        Restriction::watchdog_recovery
    };
    const auto bit = restriction_bit;

    // Every pair of overlapping pause authorities in both release orders.
    for (std::size_t i = 0; i < authorities.size(); ++i) {
        for (std::size_t j = i + 1; j < authorities.size(); ++j) {
            const auto a = authorities[i];
            const auto b = authorities[j];
            for (int order = 0; order < 4; ++order) {
                Supervisor sup(small_config());
                require(sup.add_device(device("dev0")) == AddStatus::added, "restriction pair add");
                require(sup.begin_header("h") == BeginStatus::started, "restriction pair begin");
                require(sup.execution_permitted("dev0"), "fresh device not permitted");
                require(sup.apply_restriction("dev0", a), "apply first restriction");
                require(sup.apply_restriction("dev0", a), "idempotent restriction apply");
                require(!sup.execution_permitted("dev0"), "single restriction still permitted");
                require(sup.restrictions("dev0") == bit(a), "single restriction mask wrong");
                require(sup.apply_restriction("dev0", b), "apply second restriction");
                require(!sup.execution_permitted("dev0"), "overlapping restrictions permitted execution");
                require(sup.restrictions("dev0") == (bit(a) | bit(b)), "pair mask wrong");
                // Releasing an authority never releases the other authority's bit.
                const auto first_release = (order & 1) == 0 ? a : b;
                const auto second_release = (order & 1) == 0 ? b : a;
                require(sup.release_restriction("dev0", first_release), "release first authority");
                require(!sup.execution_permitted("dev0"), "one remaining restriction permitted execution");
                require(sup.restrictions("dev0") == bit(second_release), "authority release cleared wrong bit");
                require(!sup.release_restriction("dev0", first_release), "already-released authority reported success");
                if ((order & 2) != 0) {
                    require(sup.apply_restriction("dev0", first_release), "reapply first authority");
                    require(!sup.execution_permitted("dev0"), "reapplied authority permitted execution");
                    require(sup.release_restriction("dev0", first_release), "release reapplied authority");
                }
                require(sup.release_restriction("dev0", second_release), "release last authority");
                require(sup.execution_permitted("dev0"), "all authorities released but execution blocked");
                require(sup.restrictions("dev0") == 0, "restriction mask not empty");
                require(sup.release_restriction("dev0", Restriction::quarantine) == false,
                        "quarantine released by non-dominant API");
                require(sup.release_restriction("dev0", Restriction::shutdown) == false,
                        "shutdown released by non-dominant API");
            }
        }
    }

    // Multiple simultaneous authorities: every release permutation must keep
    // execution blocked until the final applicable authority releases.
    std::vector<std::size_t> order(authorities.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    do {
        Supervisor sup(small_config());
        require(sup.add_device(device("dev0")) == AddStatus::added, "permutation add");
        require(sup.begin_header("h") == BeginStatus::started, "permutation begin");
        RestrictionMask expected = 0;
        for (const auto restriction : authorities) {
            require(sup.apply_restriction("dev0", restriction), "permutation apply");
            expected |= bit(restriction);
        }
        require(sup.restrictions("dev0") == expected, "permutation full mask wrong");
        require(!sup.execution_permitted("dev0"), "multiple restrictions permitted execution");
        for (const auto index : order) {
            const auto restriction = authorities[index];
            require(sup.release_restriction("dev0", restriction), "permutation release");
            expected &= ~bit(restriction);
            require(sup.restrictions("dev0") == expected, "permutation mask drift");
            require(sup.execution_permitted("dev0") == (expected == 0),
                    "execution permission did not follow remaining authorities");
        }
    } while (std::next_permutation(order.begin(), order.end()));

    // Quarantine is dominant over releases, restarts, new epochs and snapshot restore.
    {
        Supervisor sup(small_config());
        require(sup.add_device(device("dev0")) == AddStatus::added, "quarantine add");
        require(sup.begin_header("h") == BeginStatus::started, "quarantine begin");
        require(sup.apply_restriction("dev0", Restriction::operator_pause), "quarantine op");
        require(sup.apply_restriction("dev0", Restriction::guardian_thermal), "quarantine guard");
        require(sup.quarantine_device("dev0"), "quarantine request");
        require(sup.device_state("dev0") == DeviceState::quarantined, "quarantine state missing");
        require(!sup.execution_permitted("dev0"), "quarantined device permitted execution");
        require(!sup.release_restriction("dev0", Restriction::operator_pause),
                "operator release cleared quarantine dominance");
        require(!sup.release_restriction("dev0", Restriction::guardian_thermal),
                "guardian release cleared quarantine dominance");
        require(!sup.release_restriction("dev0", Restriction::quarantine),
                "quarantine released through authority API");
        require(sup.request_restart("dev0", Authority::watchdog, "test") == RestartStatus::not_active,
                "quarantined device restarted");
        require(!sup.simulate_graph("dev0"), "quarantined device simulated execution");
        Candidate cand;
        cand.device_id = "dev0";
        cand.header_hash = "h";
        cand.epoch = sup.epoch();
        cand.job_generation = sup.epoch();
        cand.attempt = sup.assignment("dev0")->attempt;
        cand.nonce = sup.assignment("dev0")->nonce.first();
        cand.proof_hash = 901;
        require(sup.submit(cand).status == CandidateStatus::quarantined,
                "quarantined device submitted candidate");
        Supervisor restored;
        std::string err;
        require(Supervisor::restore(sup.snapshot(), restored, err) == RecoverStatus::recovered,
                "quarantine restriction snapshot restore failed");
        require(restored.device_state("dev0") == DeviceState::quarantined &&
                has_restriction(restored.restrictions("dev0"), Restriction::quarantine),
                "quarantine restriction lost in snapshot");
        require(!restored.execution_permitted("dev0") &&
                !restored.release_restriction("dev0", Restriction::quarantine),
                "restored quarantine not dominant");
    }

    // Shutdown is dominant while live; recovery may release only the terminated
    // process's shutdown authority after terminal cleanup.
    {
        Supervisor sup(small_config());
        require(sup.add_device(device("dev0")) == AddStatus::added, "shutdown add");
        require(sup.begin_header("h") == BeginStatus::started, "shutdown begin");
        require(sup.apply_restriction("dev0", Restriction::operator_pause), "shutdown op");
        require(sup.apply_restriction("dev0", Restriction::guardian_thermal), "shutdown guard");
        require(sup.apply_restriction("dev0", Restriction::pool_disconnect), "shutdown pool");
        sup.engage_shutdown();
        require(!sup.execution_permitted("dev0"), "shutdown permitted execution");
        require(!sup.release_restriction("dev0", Restriction::shutdown),
                "shutdown released through authority API");
        require(!sup.release_restriction("dev0", Restriction::quarantine),
                "quarantine released while shut down");
        require(sup.release_restriction("dev0", Restriction::operator_pause),
                "operator authority could not release its own pre-shutdown restriction");
        require(!sup.execution_permitted("dev0"), "releasing operator cleared shutdown dominance");
        require(sup.release_restriction("dev0", Restriction::guardian_thermal),
                "guardian authority could not release its own pre-shutdown restriction");
        require(!sup.execution_permitted("dev0"), "releasing guardian cleared shutdown dominance");
        require(sup.release_restriction("dev0", Restriction::pool_disconnect),
                "pool authority could not release its own pre-shutdown restriction");
        require(!sup.execution_permitted("dev0"), "releasing pool cleared shutdown dominance");
        require(!sup.simulate_graph("dev0"), "shut down device simulated execution");
        Supervisor restored;
        std::string err;
        require(Supervisor::restore(sup.snapshot(), restored, err) == RecoverStatus::recovered,
                "shutdown snapshot restore failed");
        require(has_restriction(restored.restrictions("dev0"), Restriction::shutdown) &&
                !restored.execution_permitted("dev0"),
                "persisted shutdown restriction was not dominant");
        restored.clear_shutdown_for_recovery();
        require(restored.execution_permitted("dev0"),
                "recovery did not release only the terminated shutdown authority");
    }

    // Epoch transition is an independent authority: a new job must not release
    // operator/guardian/pool restrictions.
    {
        Supervisor sup(small_config());
        require(sup.add_device(device("dev0")) == AddStatus::added, "epoch restriction add");
        require(sup.begin_header("h1") == BeginStatus::started, "epoch restriction begin 1");
        require(sup.apply_restriction("dev0", Restriction::guardian_thermal), "epoch guard");
        require(sup.apply_restriction("dev0", Restriction::operator_pause), "epoch op");
        const auto prior_epoch = sup.epoch();
        sup.end_header();
        require(has_restriction(sup.restrictions("dev0"), Restriction::epoch_transition),
                "end_header did not apply epoch transition restriction");
        require(!sup.execution_permitted("dev0"), "ended epoch permitted execution");
        require(sup.begin_header("h2") == BeginStatus::started, "epoch restriction begin 2");
        require(!has_restriction(sup.restrictions("dev0"), Restriction::epoch_transition),
                "begin_header did not release epoch restriction");
        require(has_restriction(sup.restrictions("dev0"), Restriction::guardian_thermal) &&
                has_restriction(sup.restrictions("dev0"), Restriction::operator_pause),
                "new epoch released another authority's restriction");
        require(sup.epoch() != prior_epoch && sup.assignment("dev0").has_value(),
                "new epoch did not allocate a fresh header-scoped assignment");
        require(!sup.execution_permitted("dev0"), "new job permitted execution while paused");
        require(sup.release_restriction("dev0", Restriction::guardian_thermal), "epoch release guard");
        require(!sup.execution_permitted("dev0"), "epoch guardian release cleared operator");
        require(sup.release_restriction("dev0", Restriction::operator_pause), "epoch release op");
        require(sup.execution_permitted("dev0") && sup.simulate_graph("dev0"),
                "new job did not resume after all restrictions released");
    }

    // Restart preserves all applicable restrictions and coalesces authorities.
    {
        Supervisor sup(small_config());
        require(sup.add_device(device("dev0")) == AddStatus::added, "restart restriction add");
        require(sup.begin_header("h") == BeginStatus::started, "restart restriction begin");
        require(sup.apply_restriction("dev0", Restriction::guardian_thermal), "restart guard");
        require(sup.apply_restriction("dev0", Restriction::operator_pause), "restart op");
        require(sup.apply_restriction("dev0", Restriction::pool_disconnect), "restart pool");
        const auto residue_before = sup.assignment("dev0")->residue;
        require(sup.request_restart("dev0", Authority::guardian, "thermal") == RestartStatus::accepted,
                "restart with active restrictions rejected");
        const auto attempt = sup.assignment("dev0")->attempt;
        const auto residue_after = sup.assignment("dev0")->residue;
        require(residue_after != residue_before, "restart reused nonce residue");
        require(has_restriction(sup.restrictions("dev0"), Restriction::watchdog_recovery) &&
                has_restriction(sup.restrictions("dev0"), Restriction::guardian_thermal) &&
                has_restriction(sup.restrictions("dev0"), Restriction::operator_pause) &&
                has_restriction(sup.restrictions("dev0"), Restriction::pool_disconnect),
                "restart dropped an applicable restriction");
        require(!sup.execution_permitted("dev0"), "restarting device permitted execution");
        require(sup.request_restart("dev0", Authority::watchdog, "hang") == RestartStatus::coalesced,
                "restart authority did not coalesce");
        require(sup.assignment("dev0")->attempt == attempt &&
                sup.assignment("dev0")->residue == residue_after,
                "coalesced restart allocated a new class");
        require(sup.complete_restart("dev0"), "restart completion rejected");
        require(!has_restriction(sup.restrictions("dev0"), Restriction::watchdog_recovery) &&
                has_restriction(sup.restrictions("dev0"), Restriction::guardian_thermal) &&
                has_restriction(sup.restrictions("dev0"), Restriction::operator_pause) &&
                has_restriction(sup.restrictions("dev0"), Restriction::pool_disconnect),
                "restart completion released another authority");
        require(!sup.execution_permitted("dev0"), "restarted paused device permitted execution");
        require(sup.release_restriction("dev0", Restriction::guardian_thermal) &&
                !sup.execution_permitted("dev0"), "guardian release left operator/pool unblocked");
        require(sup.release_restriction("dev0", Restriction::operator_pause) &&
                !sup.execution_permitted("dev0"), "operator release left pool unblocked");
        require(sup.release_restriction("dev0", Restriction::pool_disconnect) &&
                sup.execution_permitted("dev0") && sup.simulate_graph("dev0"),
                "restarted device did not execute after final authority release");
    }

    // Failed replacement attempts consume disjoint nonce classes and preserve
    // restrictions until the attempt budget quarantines the device.
    {
        auto cfg = small_config();
        cfg.max_attempts_per_device = 3;
        Supervisor sup(cfg);
        require(sup.add_device(device("dev0")) == AddStatus::added, "retry add");
        require(sup.begin_header("h") == BeginStatus::started, "retry begin");
        require(sup.apply_restriction("dev0", Restriction::guardian_thermal), "retry guard");
        require(sup.request_restart("dev0", Authority::watchdog, "first") == RestartStatus::accepted,
                "retry initial restart");
        const auto first_residue = sup.assignment("dev0")->residue;
        require(sup.retry_failed_restart("dev0", Authority::watchdog, "replacement failed") ==
                    RestartStatus::accepted, "failed replacement retry rejected");
        require(sup.assignment("dev0")->attempt == 2 &&
                sup.assignment("dev0")->residue != first_residue,
                "failed replacement retry reused attempt/residue");
        require(has_restriction(sup.restrictions("dev0"), Restriction::guardian_thermal) &&
                has_restriction(sup.restrictions("dev0"), Restriction::watchdog_recovery) &&
                !sup.execution_permitted("dev0"),
                "failed replacement retry dropped restrictions");
        require(sup.complete_restart("dev0"), "retry completion failed");
        require(has_restriction(sup.restrictions("dev0"), Restriction::guardian_thermal) &&
                !has_restriction(sup.restrictions("dev0"), Restriction::watchdog_recovery) &&
                !sup.execution_permitted("dev0"),
                "retry completion released another authority");
        require(sup.retry_failed_restart("dev0", Authority::watchdog, "exhaust") ==
                    RestartStatus::exhausted && sup.device_state("dev0") == DeviceState::quarantined,
                "retry budget did not quarantine device");
    }

    // Persisted restrictions survive snapshot/restore and release only their own bit.
    {
        Supervisor sup(small_config());
        require(sup.add_device(device("dev0")) == AddStatus::added, "persist restriction add");
        require(sup.begin_header("h") == BeginStatus::started, "persist restriction begin");
        require(sup.apply_restriction("dev0", Restriction::operator_pause), "persist op");
        require(sup.apply_restriction("dev0", Restriction::guardian_thermal), "persist guard");
        require(sup.apply_restriction("dev0", Restriction::pool_disconnect), "persist pool");
        Supervisor restored;
        std::string err;
        require(Supervisor::restore(sup.snapshot(), restored, err) == RecoverStatus::recovered,
                "restriction snapshot restore failed");
        require(restored.restrictions("dev0") == sup.restrictions("dev0"),
                "restored restriction mask changed");
        require(!restored.execution_permitted("dev0"), "restored restricted device permitted");
        require(restored.release_restriction("dev0", Restriction::guardian_thermal) &&
                !restored.execution_permitted("dev0"), "restored guardian release cleared others");
        require(restored.release_restriction("dev0", Restriction::operator_pause) &&
                !restored.execution_permitted("dev0"), "restored operator release cleared pool");
        require(restored.release_restriction("dev0", Restriction::pool_disconnect) &&
                restored.execution_permitted("dev0"), "restored device did not regain permission");
    }

    // Paused devices cannot publish candidates until every authority releases.
    {
        Supervisor sup(small_config());
        require(sup.add_device(device("dev0")) == AddStatus::added, "submit restriction add");
        require(sup.begin_header("h") == BeginStatus::started, "submit restriction begin");
        require(sup.apply_restriction("dev0", Restriction::guardian_thermal), "submit guard");
        Candidate cand;
        cand.device_id = "dev0";
        cand.header_hash = "h";
        cand.epoch = sup.epoch();
        cand.job_generation = sup.epoch();
        cand.attempt = sup.assignment("dev0")->attempt;
        cand.nonce = sup.assignment("dev0")->nonce.next();
        cand.proof_hash = 902;
        require(sup.submit(cand).status == CandidateStatus::paused,
                "restricted device candidate accepted");
        require(sup.release_restriction("dev0", Restriction::guardian_thermal), "submit release");
        require(sup.submit(cand).status == CandidateStatus::accepted,
                "released device candidate rejected");
    }
}

void graph_accounting_distinguishes_epoch_and_restarts() {
    Supervisor sup(small_config());
    require(sup.add_device(device("dev0")) == AddStatus::added, "graph accounting add");
    require(sup.begin_header("h1") == BeginStatus::started, "graph accounting begin");
    const auto epoch1 = sup.epoch();
    require(sup.sync_progress("dev0", epoch1, 0, 65, 1, 0),
            "initial graph progress rejected");
    auto tel = sup.telemetry();
    require(tel.aggregate_graphs == 1 && tel.aggregate_useful_graphs == 1 &&
            tel.aggregate_discarded_graphs == 0 &&
            tel.devices.front().graphs == 1 && tel.devices.front().useful_graphs == 1,
            "initial graph accounting wrong");
    require(sup.sync_progress("dev0", epoch1, 0, 65, 1, 0),
            "idempotent duplicate progress rejected");
    tel = sup.telemetry();
    require(tel.aggregate_graphs == 1 && tel.aggregate_useful_graphs == 1,
            "duplicate progress was double-counted");
    require(sup.sync_progress("dev0", epoch1, 0, 193, 3, 2),
            "graph/discard increment rejected");
    tel = sup.telemetry();
    require(tel.aggregate_graphs == 3 && tel.aggregate_useful_graphs == 3 &&
            tel.aggregate_discarded_graphs == 2,
            "graph delta or discarded count wrong");
    require(!sup.sync_progress("dev0", epoch1, 0, 257, 2, 2),
            "graph counter regression was accepted");
    require(sup.request_restart("dev0", Authority::watchdog, "test") == RestartStatus::accepted,
            "graph accounting restart rejected");
    require(sup.complete_restart("dev0"), "graph accounting restart completion");
    const auto assignment = sup.assignment("dev0");
    require(assignment && assignment->attempt == 1, "graph accounting attempt wrong");
    require(sup.sync_progress("dev0", epoch1, 1,
                              assignment->nonce.first() + assignment->nonce.stride(), 1, 0),
            "restarted attempt progress rejected");
    tel = sup.telemetry();
    require(tel.aggregate_graphs == 4 && tel.aggregate_useful_graphs == 4 &&
            tel.devices.front().graphs == 4 && tel.devices.front().useful_graphs == 4,
            "restarted attempt undercounted or reset lifetime graphs");
    require(sup.begin_header("h2") == BeginStatus::started, "graph accounting epoch 2");
    const auto epoch2 = sup.epoch();
    require(sup.sync_progress("dev0", epoch2, 0, 65, 2, 1),
            "epoch 2 progress rejected");
    tel = sup.telemetry();
    require(tel.aggregate_graphs == 6 && tel.aggregate_useful_graphs == 6 &&
            tel.aggregate_discarded_graphs == 3,
            "epoch 2 cumulative useful graph accounting wrong");
    // Old-assignment progress must be rejected; drops reported on the current
    // assignment remain separate from completed useful graphs.
    require(!sup.sync_progress("dev0", epoch1, 1, 130, 5, 0),
            "retired epoch progress unexpectedly accepted");
    sup.end_header();
    tel = sup.telemetry();
    require(tel.aggregate_graphs == 6 && tel.aggregate_useful_graphs == 6 &&
            tel.aggregate_discarded_graphs == 3, "end_header erased useful work");
    require(sup.begin_header("h3") == BeginStatus::started, "graph accounting epoch 3");
    const auto epoch3 = sup.epoch();
    require(!sup.sync_progress("dev0", epoch2, 0, 129, 3, 1),
            "late epoch 2 heartbeat accepted");
    require(sup.sync_progress("dev0", epoch3, 0, 65, 0, 1),
            "late completion discard rejected");
    require(sup.sync_progress("dev0", epoch3, 0, 129, 1, 1),
            "epoch 3 useful completion rejected");
    tel = sup.telemetry();
    require(tel.aggregate_graphs == 7 && tel.aggregate_useful_graphs == 7 &&
            tel.aggregate_discarded_graphs == 4 &&
            tel.devices.front().useful_graphs == 7,
            "late discard or third epoch corrupted cumulative counters");
    Supervisor restored;
    std::string error;
    require(Supervisor::restore(sup.snapshot(), restored, error) == RecoverStatus::recovered,
            "graph accounting snapshot restore failed");
    tel = restored.telemetry();
    require(tel.aggregate_graphs == 7 && tel.aggregate_useful_graphs == 7 &&
            tel.aggregate_discarded_graphs == 4,
            "graph accounting counters lost on restore");
    require(!restored.sync_progress("dev0", epoch3, 0, 193, 0, 1),
            "restored assignment accepted counter regression");
    // A pre-fix snapshot records only the final epoch's useful count; all
    // accepted completions are recoverable from its cumulative graph count.
    auto legacy = sup.snapshot();
    const std::string metric = "metric \"dev0\" 7 4 1 1";
    const auto position = legacy.find(metric);
    require(position != std::string::npos, "expected graph metric missing from snapshot");
    legacy.replace(position, metric.size(), "metric \"dev0\" 1 4 1 1");
    require(Supervisor::restore(legacy, restored, error) == RecoverStatus::recovered,
            "pre-fix graph snapshot restore failed");
    tel = restored.telemetry();
    require(tel.aggregate_graphs == 7 && tel.aggregate_useful_graphs == 7 &&
            tel.aggregate_discarded_graphs == 4,
            "pre-fix snapshot recovery misclassified useful or discarded work");
}

} // namespace

int main() {
    try {
        nonce_and_arithmetic();
        config_validation();
        epoch_immutability_and_reappearance();
        device_lifecycle_and_class_reuse();
        restart_budget_and_capacity();
        crash_restart_and_orphans();
        restart_pending_survives_snapshot();
        multiple_proofs_same_nonce();
        restore_rejects_corrupt_ownership();
        candidate_attribution();
        telemetry_aggregation();
        process_isolation();
        mixed_layout_and_identity();
        n_device_ownership();
        class_exhaustion_does_not_wrap();
        graph_accounting_distinguishes_epoch_and_restarts();
        execution_restriction_model();
        std::cout << "PASS: " << checks << " constellation ownership assertions\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
