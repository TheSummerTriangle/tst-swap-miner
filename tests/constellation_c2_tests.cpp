// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/constellation_c2.hpp"
#include "constellation_session.hpp"
#include "../src/cli/observatory.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <process.h>
#endif

namespace {

using namespace tst::constellation;
using namespace tst::constellation::c2;

int g_assertions = 0;

void check(bool cond, const char* msg) {
    ++g_assertions;
    if (!cond) {
        std::cerr << "FAIL: " << msg << '\n';
        std::exit(1);
    }
}

class FakeDriver final : public tst::cuda::Driver {
public:
    std::vector<tst::cuda::DeviceInfo> devices;
    void initialize() override {}
    int device_count() override { return static_cast<int>(devices.size()); }
    tst::cuda::DeviceInfo device_info(int ordinal) override {
        if (ordinal < 0 || ordinal >= static_cast<int>(devices.size()))
            throw tst::cuda::Error(tst::cuda::ErrorCode::invalid_device, "bad ordinal");
        return devices[static_cast<std::size_t>(ordinal)];
    }
    tst::cuda::Context retain_primary(int) override { return 1; }
    int release_primary(int) noexcept override { return 0; }
    void push_context(tst::cuda::Context) override {}
    int pop_context() noexcept override { return 0; }
    tst::cuda::MemoryInfo memory_info() override { return {1024, 2048}; }
    tst::cuda::Address allocate(std::uint64_t) override { return 1; }
    int free(tst::cuda::Address) noexcept override { return 0; }
};

DeviceRecord make_template(std::string id, std::string pci) {
    DeviceRecord d;
    d.id = std::move(id);
    d.backend = Backend::cuda;
    d.pci = std::move(pci);
    d.model = "RTX 3080";
    d.architecture = "sm_86";
    d.compute_capability = 86;
    d.total_vram_mib = 12288;
    d.usable_vram_mib = 11500;
    d.layout = Layout::standard;
    d.qualified = true;
    return d;
}

std::vector<std::uint8_t> load_fixture_pre_pow(const std::string& path) {
    std::ifstream f(path);
    std::string line;
    std::getline(f, line);
    return tst::c29s::parse_hex(line);
}

std::string pre_pow_header_hash(const std::vector<std::uint8_t>& pre_pow) {
    return tst::c29s::hex(tst::c29s::blake2b256(pre_pow));
}

void poll_until(RuntimeSupervisor& rt, const std::function<bool()>& pred, unsigned timeout_ms = 5000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        rt.poll_once();
        if (pred()) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
}

void test_c1_snapshot_enum_audit() {
    Supervisor sup;
    DeviceRecord d = make_template("gpu-a", "0000:01:00.0");
    d.uuid = "GPU-11111111-1111-1111-1111-111111111111";
    check(sup.add_device(d) == AddStatus::added, "c1 add device");
    check(sup.begin_header("hdr-1") == BeginStatus::started, "c1 begin header");
    const auto snap = sup.snapshot();

    // Corrupt backend enum (0 -> 99)
    auto corrupt = snap;
    const auto pos = corrupt.find("\"gpu-a\" 0 ");
    check(pos != std::string::npos, "c1 snapshot contains worker row");
    corrupt.replace(pos, 10, "\"gpu-a\" 99 ");
    Supervisor restored;
    std::string err;
    check(Supervisor::restore(corrupt, restored, err) == RecoverStatus::invalid_snapshot,
          "c1 restore rejects out-of-range backend enum");
}

void test_uuid_selection() {
    FakeDriver drv;
    drv.devices = {
        {0, "RTX 3080", "0000:01:00.0", 8, 6, 68, 32, 1024, 12ULL << 30, "GPU-aaaa"},
        {1, "RTX 3070", "0000:02:00.0", 8, 6, 46, 32, 1024, 8ULL << 30, "GPU-bbbb"},
    };
    const auto sel = tst::cuda::select_by_uuid(drv, "GPU-bbbb");
    check(sel.ordinal == 1 && sel.pci_bus_id == "0000:02:00.0", "select_by_uuid finds ordinal 1");

    // Reorder ordinals: UUID still resolves stably.
    std::swap(drv.devices[0], drv.devices[1]);
    drv.devices[0].ordinal = 0;
    drv.devices[1].ordinal = 1;
    const auto sel2 = tst::cuda::select_by_uuid(drv, "GPU-bbbb");
    check(sel2.ordinal == 0 && sel2.pci_bus_id == "0000:02:00.0", "select_by_uuid survives ordinal shift");

    bool threw_missing = false;
    try { (void)tst::cuda::select_by_uuid(drv, "GPU-missing"); }
    catch (const tst::cuda::Error&) { threw_missing = true; }
    check(threw_missing, "select_by_uuid fails closed on missing UUID");

    drv.devices[1].uuid = "GPU-bbbb";
    bool threw_dup = false;
    try { (void)tst::cuda::select_by_uuid(drv, "GPU-bbbb"); }
    catch (const tst::cuda::Error&) { threw_dup = true; }
    check(threw_dup, "select_by_uuid fails closed on duplicate UUID");
}

void test_ipc_and_atomic_persistence(const std::filesystem::path& tmp_dir) {
    IpcMessage m;
    m.kind = IpcKind::candidate;
    m.device_id = "gpu-0";
    m.header_hash = "hdr-abc";
    m.epoch = 3;
    m.job_generation = 3;
    m.attempt = 1;
    m.nonce = 42;
    m.edges.assign(32, 7);
    m.proof_hash = 999;

    const auto wire = encode_ipc(m);
    IpcMessage decoded;
    std::string err;
    check(decode_ipc(wire, decoded, err), "decode_ipc succeeds");
    check(decoded.kind == IpcKind::candidate && decoded.device_id == "gpu-0" &&
          decoded.nonce == 42 && decoded.edges.size() == 32, "decode_ipc preserves fields");

    check(!decode_ipc("{bad json", decoded, err), "decode_ipc rejects invalid json");

    const auto state_path = tmp_dir / "c2.state";
    PersistedState ps;
    ps.c1_snapshot = Supervisor().snapshot();
    ps.processes.push_back({"gpu-0", 12345, 777, 0, "tok-1", "worker"});
    check(save_state_atomic(state_path, ps, err), "save_state_atomic succeeds");

    PersistedState loaded;
    check(load_state_verified(state_path, loaded, err), "load_state_verified succeeds");
    check(loaded.processes.size() == 1 && loaded.processes[0].pid == 12345, "loaded process matches");

    // Tamper with file and verify rejection
    {
        std::ofstream f(state_path, std::ios::app);
        f << "tamper\n";
    }
    check(!load_state_verified(state_path, loaded, err), "load_state_verified rejects tampered file");
}

void test_real_worker_and_cpu_proof_verification(const std::string& mock_worker,
                                                 const std::string& fixture_path,
                                                 const std::filesystem::path& tmp_dir) {
    RuntimeConfig cfg;
    cfg.ownership.class_capacity = 4; // 3490656537 % 4 == 1
    cfg.worker_executable = mock_worker;
    cfg.worker_base_args = {"--mode", "normal", "--proof-file", fixture_path};
    cfg.state_path = tmp_dir / "real_worker.state";
    cfg.verify_proofs = true;

    RuntimeSupervisor rt(cfg);
    int accepted_count = 0;
    std::uint64_t accepted_nonce = 0;
    rt.on_accepted([&](const AcceptedProof& p) {
        ++accepted_count;
        accepted_nonce = p.candidate.nonce;
    });

    auto d = make_template("gpu-0", "0000:01:00.0");
    d.uuid = "GPU-11111111-1111-1111-1111-111111111111";
    check(rt.admit_device(d) == AddStatus::added, "admit_device");

    const auto pre_pow = load_fixture_pre_pow(fixture_path);
    check(rt.start_epoch(pre_pow_header_hash(pre_pow), pre_pow) == BeginStatus::started, "start_epoch");

    poll_until(rt, [&] { return accepted_count == 1; });
    check(accepted_count == 1, "real OS worker submitted valid Swap proof verified on CPU");
    check(accepted_nonce == 3490656537ULL, "accepted nonce matches mainnet fixture");
    const auto st = rt.worker_status("gpu-0");
    check(st && st->process_running && st->handshake_complete && st->pid > 0, "worker status active");

    rt.shutdown();
    check(rt.running_workers() == 0, "all workers stopped cleanly on shutdown");
}

void test_adversarial_worker_modes(const std::string& mock_worker,
                                   const std::string& fixture_path,
                                   const std::filesystem::path& tmp_dir) {
    // 1. Spoofed device_id
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 4;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "spoof-device", "--proof-file", fixture_path};
        cfg.verify_proofs = true;
        cfg.state_path = tmp_dir / "spoof_device.state";

        RuntimeSupervisor rt(cfg);
        int rejected = 0;
        rt.on_rejected([&](const Candidate&, CandidateStatus status, std::string_view) {
            if (status == CandidateStatus::invalid_identity) ++rejected;
        });
        auto d = make_template("gpu-0", "0000:01:00.0");
        d.uuid = "GPU-2222";
        const auto pre_pow = load_fixture_pre_pow(fixture_path);
        rt.admit_device(d);
        rt.start_epoch(pre_pow_header_hash(pre_pow), pre_pow);
        poll_until(rt, [&] { return rejected == 1; });
        check(rejected == 1, "spoofed device_id rejected");
        rt.shutdown();
    }

    // 2. Out-of-class nonce
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 4;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "out-of-class"};
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;

        RuntimeSupervisor rt(cfg);
        int rejected = 0;
        rt.on_rejected([&](const Candidate&, CandidateStatus status, std::string_view) {
            if (status == CandidateStatus::out_of_class) ++rejected;
        });
        auto d = make_template("gpu-0", "0000:01:00.0");
        d.uuid = "GPU-3333";
        rt.admit_device(d);
        rt.start_epoch("hdr-ooc");
        poll_until(rt, [&] { return rejected == 1; });
        check(rejected == 1, "out-of-class nonce rejected");
        rt.shutdown();
    }

    // 3. Duplicate proof rejected
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 4;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "duplicate", "--proof-file", fixture_path};
        cfg.verify_proofs = true;
        cfg.state_path = tmp_dir / "duplicate_proof.state";

        RuntimeSupervisor rt(cfg);
        int accepted = 0, dup = 0;
        rt.on_accepted([&](const AcceptedProof&) { ++accepted; });
        rt.on_rejected([&](const Candidate&, CandidateStatus status, std::string_view) {
            if (status == CandidateStatus::duplicate) ++dup;
        });
        auto d = make_template("gpu-0", "0000:01:00.0");
        d.uuid = "GPU-4444";
        const auto pre_pow = load_fixture_pre_pow(fixture_path);
        rt.admit_device(d);
        rt.start_epoch(pre_pow_header_hash(pre_pow), pre_pow);
        poll_until(rt, [&] { return accepted == 1 && dup == 1; });
        check(accepted == 1 && dup == 1, "duplicate proof rejected while first accepted");
        rt.shutdown();
    }
}

void test_restart_crash_recovery_and_orphans(const std::string& mock_worker,
                                              const std::filesystem::path& tmp_dir) {
    RuntimeConfig cfg;
    cfg.ownership.class_capacity = 64;
    cfg.worker_executable = mock_worker;
    cfg.worker_base_args = {"--mode", "crash"};
    cfg.state_path = tmp_dir / "crash_recovery.state";
    cfg.verify_proofs = false;
    cfg.allow_unverified_mock = true;

    RuntimeSupervisor rt(cfg);
    int accepted = 0;
    rt.on_accepted([&](const AcceptedProof&) { ++accepted; });

    auto d = make_template("gpu-0", "0000:01:00.0");
    d.uuid = "GPU-5555";
    rt.admit_device(d);
    rt.start_epoch("hdr-crash");

    // Attempt 0 crashes (exit 42); supervisor should auto-restart attempt 1 which succeeds!
    poll_until(rt, [&] { return accepted == 1; });
    check(accepted == 1, "crashed worker restarted to attempt 1 and succeeded");
    const auto st = rt.worker_status("gpu-0");
    check(st && st->attempt == 1 && st->process_running, "attempt incremented after crash restart");

    std::string err;
    check(rt.persist(err), "persist running state");
    const auto live_pid = st->pid;

    // Recover with live_pid dead -> worker marked orphaned
    std::unique_ptr<RuntimeSupervisor> recovered;
    std::size_t orphaned = 0;
    check(RuntimeSupervisor::recover(
              cfg, recovered, orphaned, err,
              [live_pid](std::int64_t pid) {
                  return ProcessIdentity{pid, 0, pid != live_pid};
              }),
          "recover succeeds");
    check(orphaned == 1, "dead worker marked orphaned on recovery");
    check(recovered->telemetry().orphaned == 1, "telemetry reports 1 orphaned worker");

    rt.shutdown();
}

void test_guardian_observatory_and_passthrough(const std::string& mock_worker,
                                              const std::string& fixture_path,
                                              const std::filesystem::path& tmp_dir) {
    FakeDriver drv;
    drv.devices = {
        {0, "RTX 3080", "0000:01:00.0", 8, 6, 68, 32, 1024, 12ULL << 30, "GPU-single-uuid"},
        {1, "RTX 3080", "0000:02:00.0", 8, 6, 68, 32, 1024, 12ULL << 30, "GPU-other-uuid"},
    };

    RuntimeConfig cfg;
    cfg.ownership.class_capacity = 4;
    cfg.worker_executable = mock_worker;
    cfg.worker_base_args = {"--mode", "normal", "--proof-file", fixture_path};
    cfg.verify_proofs = true;
    cfg.state_path = tmp_dir / "guardian_passthrough.state";

    SingleGpuPassthrough pt(cfg, drv, "GPU-single-uuid", make_template("gpu-single", {}));
    check(pt.device().uuid == "GPU-single-uuid" && pt.device().pci == "0000:01:00.0",
          "SingleGpuPassthrough selected device by UUID");

    int accepted = 0;
    pt.runtime().on_accepted([&](const AcceptedProof&) { ++accepted; });
    const auto pre_pow = load_fixture_pre_pow(fixture_path);
    pt.runtime().start_epoch(pre_pow_header_hash(pre_pow), pre_pow);
    poll_until(pt.runtime(), [&] { return accepted == 1; });
    check(accepted == 1, "SingleGpuPassthrough accepted proof");

    // Guardian pause -> paused state -> resume -> mining state
    check(pt.runtime().apply_guardian_gate("gpu-single", {tst::supervisor::Action::pause, "thermal", 5}),
          "Guardian pause applied");
    check(pt.runtime().telemetry().paused == 1, "telemetry shows paused");
    check(pt.runtime().apply_guardian_gate("gpu-single", {tst::supervisor::Action::run, "cooled", 0}),
          "Guardian resume applied");
    check(pt.runtime().telemetry().active == 1, "telemetry shows active");

    // Observatory Store compatibility
    tst::observatory::Store store(true, true);
    tst::observatory::Snapshot obs;
    const auto tel = pt.runtime().telemetry();
    obs.mining.statistics.graphs_completed = tel.aggregate_graphs;
    obs.mining.statistics.accepted = tel.aggregate_shares;
    obs.devices.push_back({{"RTX 3080", "sm_86", pt.device().pci, "standard", "cuda"}, {}, std::nullopt});
    store.worker(tst::observatory::json(obs));
    const auto resp = store.response();
    check(resp.find("\"schema_version\":1") != std::string::npos &&
          resp.find("\"accepted\":1") != std::string::npos,
          "Observatory Store accepts Constellation telemetry");

    pt.runtime().shutdown();
}

} // namespace

void test_windows_env_and_quoting() {
    const std::vector<std::pair<std::string, std::string>> base{
        {"PATH", "C:\\Windows\\System32"},
        {"cuda_visible_devices", "0"},
    };
    const std::map<std::string, std::string> overrides{
        {"CUDA_VISIBLE_DEVICES", "GPU-1234"},
        {"TST_WORKER", "1"},
    };
    const auto merged = WorkerProcess::merge_env(base, overrides);
    check(merged.size() == 3, "merge_env merges case-insensitively");
    bool saw_cuda = false, saw_path = false;
    for (const auto& [k, v] : merged) {
        if (k == "CUDA_VISIBLE_DEVICES" && v == "GPU-1234") saw_cuda = true;
        if (k == "PATH" && v == "C:\\Windows\\System32") saw_path = true;
    }
    check(saw_cuda && saw_path, "merge_env preserves base and overrides CUDA_VISIBLE_DEVICES");

    check(WorkerProcess::quote_windows_arg("simple") == "simple", "quote_windows_arg plain");
    check(WorkerProcess::quote_windows_arg("a b") == "\"a b\"", "quote_windows_arg space");
    check(WorkerProcess::quote_windows_arg("a\\\"b\\") == "\"a\\\\\\\"b\\\\\"",
          "quote_windows_arg escapes embedded quotes and trailing backslashes");
}

void test_strict_ipc_validation() {
    IpcMessage out;
    std::string err;
    check(!decode_ipc(R"({"schema_version":1,"type":"hello","device_id":"g0"})", out, err),
          "hello without worker_token rejected");
    check(!decode_ipc(R"({"schema_version":1,"type":"candidate","header_hash":"h","epoch":1,"edges":[1,2,3]})",
                      out, err),
          "candidate with != 32 edges rejected");
    std::string big_edge = R"({"schema_version":1,"type":"candidate","header_hash":"h","epoch":1,"edges":[)";
    for (int i = 0; i < 32; ++i) {
        if (i) big_edge += ",";
        big_edge += (i == 0) ? "536870912" : "1"; // 2^29 > edge_mask
    }
    big_edge += "]}";
    check(!decode_ipc(big_edge, out, err), "candidate with edge > 29-bit mask rejected");
    check(!decode_ipc(R"({"schema_version":1,"type":"heartbeat","epoch":1,"attempt":4294967296})", out, err),
          "attempt > UINT32_MAX rejected");
}

void test_multi_epoch_idempotent_and_cursor(const std::string& mock_worker) {
    // 1. Multi-epoch after restart + idempotent begin_header + end_epoch
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 64;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "crash"};
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;

        RuntimeSupervisor rt(cfg);
        int accepted = 0;
        std::uint64_t last_epoch = 0;
        std::uint32_t last_attempt = 99;
        rt.on_accepted([&](const AcceptedProof& p) {
            ++accepted;
            last_epoch = p.candidate.epoch;
            last_attempt = p.candidate.attempt;
        });

        auto d = make_template("gpu-0", "0000:01:00.0");
        d.uuid = "GPU-multi";
        rt.admit_device(d);

        check(rt.start_epoch("hdr-e1") == BeginStatus::started, "epoch 1 started");
        poll_until(rt, [&] { return accepted == 1; });
        check(accepted == 1 && last_epoch == 1 && last_attempt == 1, "epoch 1 restarted to attempt 1");

        const auto pid_before = rt.worker_status("gpu-0")->pid;
        check(rt.start_epoch("hdr-e1") == BeginStatus::existing, "repeated hdr-e1 is idempotent");
        check(rt.worker_status("gpu-0")->pid == pid_before, "idempotent start_epoch does not respawn");

        check(rt.start_epoch("hdr-e2") == BeginStatus::started, "epoch 2 started");
        poll_until(rt, [&] { return accepted == 2; });
        check(accepted == 2 && last_epoch == 2 && last_attempt == 0,
              "epoch 2 reset attempt to 0 on running worker");

        rt.end_epoch();
        check(rt.supervisor().header().empty(), "end_epoch clears active header");
        rt.shutdown();
    }

    // 2. Authoritative cursor progression & regression rejection
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 64;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "cursor-step"};
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;

        RuntimeSupervisor rt(cfg);
        auto d = make_template("gpu-c", "0000:01:00.0");
        d.uuid = "GPU-cursor";
        rt.admit_device(d);
        rt.start_epoch("hdr-cursor");
        poll_until(rt, [&] {
            const auto tel = rt.telemetry();
            return !tel.devices.empty() && tel.devices[0].next > 1;
        });
        const auto tel = rt.telemetry();
        check(tel.devices[0].next == 65 && tel.devices[0].graphs == 1,
              "C1 cursor and graph counter updated from heartbeat");
        rt.shutdown();
    }
}

void test_coalescing_hung_ipc_descendant_and_pid_reuse(const std::string& mock_worker,
                                                       const std::filesystem::path& tmp_dir) {
    // 1. Overlapping restart coalescing
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 64;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "normal"};
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;

        RuntimeSupervisor rt(cfg);
        auto d = make_template("gpu-r", "0000:01:00.0");
        d.uuid = "GPU-restart";
        rt.admit_device(d);
        rt.start_epoch("hdr-coal");
        poll_until(rt, [&] { return rt.worker_status("gpu-r") && rt.worker_status("gpu-r")->handshake_complete; });

        check(rt.request_restart("gpu-r", Authority::guardian, "thermal") == RestartStatus::accepted,
              "first restart accepted");
        const auto replacement_pid = rt.worker_status("gpu-r")->pid;
        check(replacement_pid > 0, "replacement worker spawned");
        check(rt.request_restart("gpu-r", Authority::watchdog, "hang") == RestartStatus::coalesced,
              "overlapping restart coalesced");
        check(rt.worker_status("gpu-r")->pid == replacement_pid && rt.worker_status("gpu-r")->process_running,
              "coalesced restart did not kill replacement worker");
        rt.shutdown();
    }

    // 2. Hung IPC reader (bounded write failure, no SIGPIPE crash) + descendant cleanup
    {
        WorkerProcess wp;
        std::string err;
        ProcessLaunch launch;
        launch.executable = mock_worker;
        launch.args = {"--device-id", "g0", "--device-uuid", "u0", "--worker-token", "t0", "--mode", "hung-reader"};
        check(WorkerProcess::spawn(launch, wp, err), "spawn hung-reader");
        std::vector<std::string> lines;
        bool eof = false;
        for (int i = 0; i < 20 && lines.empty(); ++i) {
            wp.read_lines(lines, eof);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        const bool wrote = wp.write_line(R"({"schema_version":1,"type":"pause"})");
        (void)wrote; // Either false (EPIPE/broken) or bounded; must not crash or hang!
        wp.terminate(200);
        check(!wp.running(), "hung-reader terminated cleanly");

        launch.args = {"--device-id", "g1", "--device-uuid", "u1", "--worker-token", "t1", "--mode", "descendant"};
        check(WorkerProcess::spawn(launch, wp, err), "spawn descendant");
        wp.terminate(200);
        check(!wp.running(), "descendant group terminated cleanly");
    }

    // 3. Recovery PID-reuse protection vs confirmed survivor termination
    {
        const auto state_path = tmp_dir / "pid_reuse.state";
        Supervisor c1;
        auto d = make_template("gpu-p", "0000:01:00.0");
        d.uuid = "GPU-pid";
        c1.add_device(d);
        c1.begin_header("hdr-pid");
        PersistedState ps;
        ps.c1_snapshot = c1.snapshot();
        ps.processes.push_back({"gpu-p", 55555, 99999, 0, "tok", mock_worker});
        std::string err;
        check(save_state_atomic(state_path, ps, err), "save pid_reuse state");

        RuntimeConfig cfg;
        cfg.state_path = state_path;

        // Case A: PID 55555 reused with different start_time_ticks -> must NOT terminate!
        bool term_called = false;
        std::unique_ptr<RuntimeSupervisor> rec1;
        std::size_t orphaned1 = 0;
        check(RuntimeSupervisor::recover(
                  cfg, rec1, orphaned1, err,
                  [](std::int64_t pid) { return ProcessIdentity{pid, 11111, true}; },
                  [&](std::int64_t, std::uint64_t) { term_called = true; return true; }),
              "recover with reused PID succeeds");
        check(!term_called && orphaned1 == 1, "reused PID was not terminated and worker marked orphaned");

        // Recovery durably records cleanup, so re-arm the receipt for Case B.
        check(save_state_atomic(state_path, ps, err), "re-save pid_reuse state for confirmed survivor");

        // Case B: PID 55555 matches start_time_ticks -> confirmed survivor IS terminated!
        bool term_confirmed = false;
        std::unique_ptr<RuntimeSupervisor> rec2;
        std::size_t orphaned2 = 0;
        int confirmed_probe_calls = 0;
        check(RuntimeSupervisor::recover(
                  cfg, rec2, orphaned2, err,
                  [&](std::int64_t pid) {
                      ++confirmed_probe_calls;
                      return confirmed_probe_calls == 1 ? ProcessIdentity{pid, 99999, true}
                                                       : ProcessIdentity{pid, 0, false};
                  },
                  [&](std::int64_t, std::uint64_t) { term_confirmed = true; return true; }),
              "recover with confirmed survivor succeeds");
        check(term_confirmed && orphaned2 == 1, "confirmed survivor terminated and retired");
    }
}

void test_two_worker_guardian_isolation(const std::string& mock_worker) {
    RuntimeConfig cfg;
    cfg.ownership.class_capacity = 64;
    cfg.worker_executable = mock_worker;
    cfg.worker_base_args = {"--mode", "normal"};
    cfg.verify_proofs = false;
    cfg.allow_unverified_mock = true;

    RuntimeSupervisor rt(cfg);
    auto d0 = make_template("gpu-0", "0000:01:00.0");
    d0.uuid = "GPU-0000";
    auto d1 = make_template("gpu-1", "0000:02:00.0");
    d1.uuid = "GPU-1111";
    check(rt.admit_device(d0) == AddStatus::added, "admit gpu-0");
    check(rt.admit_device(d1) == AddStatus::added, "admit gpu-1");
    check(rt.start_epoch("hdr-2gpu") == BeginStatus::started, "start 2gpu epoch");

    poll_until(rt, [&] {
        const auto s0 = rt.worker_status("gpu-0");
        const auto s1 = rt.worker_status("gpu-1");
        return s0 && s1 && s0->handshake_complete && s1->handshake_complete;
    });
    check(rt.running_workers() == 2, "both workers running");

    // Guardian STOP on gpu-0 must only quarantine/stop gpu-0, leaving gpu-1 active!
    check(rt.apply_guardian_gate("gpu-0", {tst::supervisor::Action::stop, "gpu_lost", 5}),
          "Guardian stop on gpu-0");
    check(rt.running_workers() == 1, "gpu-1 still running after gpu-0 Guardian stop");
    const auto tel = rt.telemetry();
    check(tel.quarantined == 1 && tel.active == 1, "telemetry shows 1 quarantined and 1 active");
    rt.shutdown();
}

void test_follow_up_recovery_failures(const std::string& mock_worker,
                                      const std::filesystem::path& tmp_dir) {
    const auto state_path = tmp_dir / "rec_fail.state";
    Supervisor c1;
    auto d = make_template("gpu-f", "0000:01:00.0");
    d.uuid = "GPU-recfail";
    c1.add_device(d);
    c1.begin_header("hdr-rf");
    PersistedState ps;
    ps.c1_snapshot = c1.snapshot();
    ps.processes.push_back({"gpu-f", 77777, 12345, 0, "tok", mock_worker});
    std::string err;
    check(save_state_atomic(state_path, ps, err), "save rec_fail state");

    RuntimeConfig cfg;
    cfg.state_path = state_path;

    const auto state_intact = [&] {
        PersistedState loaded;
        std::string load_err;
        return load_state_verified(state_path, loaded, load_err) && loaded.processes.size() == 1;
    };

    // 1. Failed terminator must fail closed and must not clobber the receipt.
    std::unique_ptr<RuntimeSupervisor> out1;
    std::size_t orph1 = 0;
    check(!RuntimeSupervisor::recover(
              cfg, out1, orph1, err,
              [](std::int64_t pid) { return ProcessIdentity{pid, 12345, true}; },
              [](std::int64_t, std::uint64_t) { return false; }),
          "recover fails closed when terminator fails");
    check(state_intact(), "failed recovery preserves the persisted recovery receipt");

    // 2. Unknown start identity (start_time_ticks == 0) while alive must fail closed.
    std::unique_ptr<RuntimeSupervisor> out2;
    std::size_t orph2 = 0;
    check(!RuntimeSupervisor::recover(
              cfg, out2, orph2, err,
              [](std::int64_t pid) { return ProcessIdentity{pid, 0, true}; },
              [](std::int64_t, std::uint64_t) { return true; }),
          "recover fails closed when surviving process has unknown start identity");
    check(state_intact(), "unknown identity failure preserves the persisted receipt");

    // 3. A terminator that reports success while the worker is still alive must
    // not unlock reuse.
    std::unique_ptr<RuntimeSupervisor> out3;
    std::size_t orph3 = 0;
    check(!RuntimeSupervisor::recover(
              cfg, out3, orph3, err,
              [](std::int64_t pid) { return ProcessIdentity{pid, 12345, true}; },
              [](std::int64_t, std::uint64_t) { return true; }),
          "recover fails closed when termination is not confirmed");
    check(state_intact(), "unconfirmed termination preserves the persisted receipt");

    // 4. Confirmed death (PID reused with different start ticks) is safe: never
    // signal the reused PID, orphan the prior device, and persist the cleanup.
    bool term_called = false;
    std::unique_ptr<RuntimeSupervisor> rec;
    std::size_t orphaned = 0;
    check(RuntimeSupervisor::recover(
              cfg, rec, orphaned, err,
              [](std::int64_t pid) { return ProcessIdentity{pid, 424242, true}; },
              [&](std::int64_t, std::uint64_t) { term_called = true; return true; }),
          "recover succeeds when the recorded worker is confirmed dead");
    check(!term_called && orphaned == 1, "reused PID is not signalled and prior device is orphaned");
    PersistedState cleaned;
    check(load_state_verified(state_path, cleaned, err) && cleaned.processes.empty(),
          "successful recovery durably records terminal cleanup");
}

void test_follow_up_spawn_intent_recovery(const std::string& mock_worker,
                                          const std::filesystem::path& tmp_dir) {
    // A crash between spawn intent and the post-spawn process record must not
    // let a fresh epoch reuse the device while an untracked worker may exist.
    const auto state_path = tmp_dir / "spawn_intent.state";
    Supervisor c1;
    auto d = make_template("gpu-intent", "0000:01:00.0");
    d.uuid = "GPU-intent";
    c1.add_device(d);
    c1.begin_header("hdr-intent");
    PersistedState ps;
    ps.c1_snapshot = c1.snapshot();
    ps.processes.push_back({"gpu-intent", 0, 0, 0, "tok", mock_worker});
    std::string err;
    check(save_state_atomic(state_path, ps, err), "save spawn intent state");

    RuntimeConfig cfg;
    cfg.state_path = state_path;
    std::unique_ptr<RuntimeSupervisor> out;
    std::size_t orphaned = 0;
    check(!RuntimeSupervisor::recover(
              cfg, out, orphaned, err,
              [](std::int64_t) { return ProcessIdentity{}; },
              [](std::int64_t, std::uint64_t) { return true; }),
          "recover fails closed on an unverifiable spawn intent");
    check(err.find("spawn intent") != std::string::npos, "recovery reports the spawn-intent gap");
    PersistedState loaded;
    check(load_state_verified(state_path, loaded, err) && loaded.processes.size() == 1,
          "spawn-intent receipt remains for operator reconciliation");
}

void test_follow_up_persistence_fail_closed(const std::string& mock_worker,
                                            const std::filesystem::path& tmp_dir) {
    // Point state_path at an existing directory so open/rename fails!
    const auto bad_path = tmp_dir / "unwritable_dir";
    std::filesystem::create_directories(bad_path);

    RuntimeConfig cfg;
    cfg.state_path = bad_path;
    cfg.worker_executable = mock_worker;
    cfg.worker_base_args = {"--mode", "normal"};
    cfg.verify_proofs = false;
    cfg.allow_unverified_mock = true;

    RuntimeSupervisor rt(cfg);
    auto d = make_template("gpu-pfail", "0000:01:00.0");
    d.uuid = "GPU-pfail";
    check(rt.admit_device(d) == AddStatus::invalid, "admit_device fails closed on persistence error");

    // Now test start_epoch fail-closed by admitting first with valid path, then breaking state_path.
    const auto good_path = tmp_dir / "good_then_bad.state";
    RuntimeConfig cfg2 = cfg;
    cfg2.state_path = good_path;
    RuntimeSupervisor rt2(cfg2);
    check(rt2.admit_device(d) == AddStatus::added, "admit_device succeeds with valid path");
    std::filesystem::remove(good_path);
    std::filesystem::create_directories(good_path); // Now state_path is a directory -> persist fails!
    check(rt2.start_epoch("hdr-pfail") == BeginStatus::invalid, "start_epoch fails closed on persistence error");
    check(rt2.running_workers() == 0, "no worker spawned when start_epoch persistence fails");

    // A running worker must be terminated and quarantined if the ownership
    // transition cannot be persisted.
    const auto pause_path = tmp_dir / "pause_fail.state";
    RuntimeConfig cfg3 = cfg;
    cfg3.state_path = pause_path;
    RuntimeSupervisor rt3(cfg3);
    check(rt3.admit_device(d) == AddStatus::added, "pause-fail admit");
    check(rt3.start_epoch("hdr-pause") == BeginStatus::started, "pause-fail epoch");
    poll_until(rt3, [&] { return rt3.worker_status("gpu-pfail") &&
                                 rt3.worker_status("gpu-pfail")->handshake_complete; });
    std::filesystem::remove(pause_path);
    std::filesystem::create_directories(pause_path);
    check(!rt3.pause_device("gpu-pfail"), "pause fails closed when the transition cannot be persisted");
    check(rt3.running_workers() == 0, "failed pause persistence terminates the worker");
    check(rt3.telemetry().quarantined == 1, "failed pause persistence quarantines the device");
    rt3.shutdown();

    // Epoch retirement must also quiesce workers if its durable record fails.
    const auto epoch_path = tmp_dir / "epoch_fail.state";
    RuntimeConfig cfg4 = cfg;
    cfg4.state_path = epoch_path;
    RuntimeSupervisor rt4(cfg4);
    check(rt4.admit_device(d) == AddStatus::added, "epoch-fail admit");
    check(rt4.start_epoch("hdr-epoch") == BeginStatus::started, "epoch-fail epoch");
    poll_until(rt4, [&] { return rt4.worker_status("gpu-pfail") &&
                                 rt4.worker_status("gpu-pfail")->handshake_complete; });
    std::filesystem::remove(epoch_path);
    std::filesystem::create_directories(epoch_path);
    rt4.end_epoch();
    check(rt4.running_workers() == 0, "failed end_epoch persistence quiesces all workers");

    // A new epoch that cannot persist must also stop workers left running by
    // the previous active epoch before returning invalid.
    const auto existing_path = tmp_dir / "start_epoch_existing.state";
    RuntimeConfig cfg5 = cfg;
    cfg5.state_path = existing_path;
    cfg5.worker_base_args = {"--mode", "normal"};
    RuntimeSupervisor rt5(cfg5);
    check(rt5.admit_device(d) == AddStatus::added, "start-fail admit");
    check(rt5.start_epoch("hdr-existing-1") == BeginStatus::started, "start-fail epoch 1");
    poll_until(rt5, [&] { return rt5.worker_status("gpu-pfail") &&
                                rt5.worker_status("gpu-pfail")->handshake_complete; });
    check(rt5.running_workers() == 1, "prior epoch worker is running");
    std::filesystem::remove(existing_path);
    std::filesystem::create_directories(existing_path);
    check(rt5.start_epoch("hdr-existing-2") == BeginStatus::invalid,
          "start_epoch fails closed when the new epoch cannot be persisted");
    check(rt5.running_workers() == 0, "start_epoch persistence failure stops prior-epoch workers");
    check(rt5.telemetry().active == 0, "no device remains active after start_epoch persistence failure");
}

void test_follow_up_candidate_acceptance_persistence(const std::string& mock_worker,
                                                     const std::string& fixture_path,
                                                     const std::filesystem::path& tmp_dir) {
    const auto state_path = tmp_dir / "candidate_fail.state";
    RuntimeConfig cfg;
    cfg.ownership.class_capacity = 4; // 3490656537 % 4 == 1
    cfg.state_path = state_path;
    cfg.worker_executable = mock_worker;
    cfg.worker_base_args = {"--mode", "delay-candidate", "--proof-file", fixture_path};
    cfg.verify_proofs = true;
    cfg.heartbeat_timeout_ms = 5000;

    RuntimeSupervisor rt(cfg);
    int accepted = 0;
    int persist_rejected = 0;
    rt.on_accepted([&](const AcceptedProof&) { ++accepted; });
    rt.on_rejected([&](const Candidate&, CandidateStatus status, std::string_view reason) {
        if (status == CandidateStatus::not_active && reason == "persist_failed") ++persist_rejected;
    });

    auto d = make_template("gpu-cand", "0000:01:00.0");
    d.uuid = "GPU-cand";
    check(rt.admit_device(d) == AddStatus::added, "candidate-persist admit");
    const auto pre_pow = load_fixture_pre_pow(fixture_path);
    check(rt.start_epoch(pre_pow_header_hash(pre_pow), pre_pow) == BeginStatus::started,
          "candidate-persist epoch");
    poll_until(rt, [&] {
        const auto st = rt.worker_status("gpu-cand");
        return st && st->handshake_complete && st->last_next_nonce != 0;
    });

    // Break the durable store while the delayed valid candidate is in flight.
    std::filesystem::remove(state_path);
    std::filesystem::create_directories(state_path);
    poll_until(rt, [&] { return persist_rejected == 1; }, 5000);
    check(accepted == 0, "candidate is not reported accepted when the ledger cannot be persisted");
    check(persist_rejected == 1, "candidate persistence failure is reported as a rejection");
    check(rt.running_workers() == 0, "candidate persistence failure terminates the worker");
    check(rt.telemetry().quarantined == 1, "candidate persistence failure quarantines the device");
}

void test_follow_up_canonical_cross_nonce_and_ledger_persistence(const std::filesystem::path& tmp_dir) {
    // Identical edge vector at two different nonces must produce distinct canonical IDs!
    const std::vector<std::uint32_t> edges_a(32, 42);
    const std::vector<std::uint32_t> edges_b(32, 77);
    const auto id1 = compute_canonical_proof_id(1, edges_a);
    const auto id2 = compute_canonical_proof_id(65, edges_a);
    check(id1 != id2, "identical edges at different nonces have distinct canonical proof IDs");
    check(compute_canonical_proof_id(1, edges_a) != compute_canonical_proof_id(1, edges_b),
          "distinct proofs at the same nonce have distinct canonical IDs");

    // C1 is the authoritative ledger. It must accept one proof at two nonces,
    // accept two proofs at one nonce, and reject only the exact tuple.
    OwnershipConfig oc;
    oc.class_capacity = 64;
    Supervisor c1(oc);
    auto d = make_template("gpu-ledger", "0000:01:00.0");
    d.uuid = "GPU-ledger";
    check(c1.add_device(d) == AddStatus::added, "ledger add device");
    check(c1.begin_header("hdr-ledger") == BeginStatus::started, "ledger begin header");
    const auto make_candidate = [&](std::uint64_t nonce, const std::vector<std::uint32_t>& edges) {
        Candidate c;
        c.device_id = "gpu-ledger";
        c.header_hash = "hdr-ledger";
        c.epoch = c1.epoch();
        c.job_generation = c1.epoch();
        c.attempt = 0;
        c.nonce = nonce;
        c.proof_hash = compute_canonical_proof_id(nonce, edges);
        return c;
    };
    check(c1.submit(make_candidate(1, edges_a)).status == CandidateStatus::accepted,
          "canonical proof accepted at first nonce");
    check(c1.submit(make_candidate(65, edges_a)).status == CandidateStatus::accepted,
          "identical edge vector accepted at a different nonce");
    check(c1.submit(make_candidate(1, edges_b)).status == CandidateStatus::accepted,
          "second canonical proof accepted at the same nonce");
    check(c1.submit(make_candidate(1, edges_a)).status == CandidateStatus::duplicate,
          "exact canonical tuple is rejected as a duplicate");

    Supervisor restarted;
    std::string err;
    check(Supervisor::restore(c1.snapshot(), restarted, err) == RecoverStatus::recovered,
          "canonical ledger snapshot restores");
    check(restarted.submit(make_candidate(1, edges_a)).status == CandidateStatus::duplicate,
          "canonical duplicate identity survives snapshot restore");

    // Persist the C2 canonical proof table and verify restore retains it.
    const auto state_path = tmp_dir / "canonical_ledger.state";
    PersistedState ps;
    ps.c1_snapshot = c1.snapshot();
    ps.canonical_proofs.push_back({"hdr-ledger", 1, tst::c29s::hex(compute_canonical_proof_digest(1, edges_a))});
    ps.canonical_proofs.push_back({"hdr-ledger", 1, tst::c29s::hex(compute_canonical_proof_digest(1, edges_b))});
    check(save_state_atomic(state_path, ps, err), "save canonical ledger state");

    PersistedState loaded;
    check(load_state_verified(state_path, loaded, err), "load canonical ledger state");
    check(loaded.canonical_proofs.size() == 2 &&
              loaded.canonical_proofs[0].nonce == 1 &&
              loaded.canonical_proofs[0].digest_hex != loaded.canonical_proofs[1].digest_hex,
          "multiple canonical proofs at one nonce persist as distinct full digests");
}

void test_follow_up_header_binding_and_bypass_gate(const std::string& mock_worker,
                                                   const std::string& fixture_path,
                                                   const std::filesystem::path& tmp_dir) {
    const auto pre_pow = load_fixture_pre_pow(fixture_path);
    const auto header_hash = pre_pow_header_hash(pre_pow);

    RuntimeConfig cfg;
    cfg.ownership.class_capacity = 64;
    cfg.state_path = tmp_dir / "header_binding.state";
    cfg.worker_executable = mock_worker;
    cfg.worker_base_args = {"--mode", "normal"};
    cfg.verify_proofs = true;

    RuntimeSupervisor rt(cfg);
    auto d = make_template("gpu-hdr", "0000:01:00.0");
    d.uuid = "GPU-hdr";
    check(rt.admit_device(d) == AddStatus::added, "header-binding admit");
    check(rt.start_epoch("not-the-pre-pow-hash", pre_pow) == BeginStatus::invalid,
          "verified mode rejects a header hash that does not bind to pre_pow");
    check(rt.start_epoch(header_hash, {}) == BeginStatus::invalid,
          "verified mode rejects an empty pre_pow");
    check(rt.running_workers() == 0, "rejected epoch does not dispatch a worker");

    RuntimeConfig bypass;
    bypass.ownership.class_capacity = 64;
    bypass.state_path = tmp_dir / "bypass_gate.state";
    bypass.worker_executable = mock_worker;
    bypass.worker_base_args = {"--mode", "normal"};
    bypass.verify_proofs = false;
    bypass.allow_unverified_mock = false;
    RuntimeSupervisor rt_bypass(bypass);
    check(rt_bypass.admit_device(d) == AddStatus::added, "bypass-gate admit");
    check(rt_bypass.start_epoch("hdr-bypass") == BeginStatus::invalid,
          "proof-verification bypass requires an explicit mock opt-in");
    check(rt_bypass.running_workers() == 0, "bypass-disabled epoch dispatches nothing");
}

void test_follow_up_state_directory_sync(const std::filesystem::path& tmp_dir) {
    PersistedState ps;
    std::string err;
#ifndef _WIN32
    // Rename needs write+execute but not read, so a 0333 directory lets the
    // rename succeed and then fails the parent open/fsync. The previous state
    // file may already be replaced in this case: never promise rollback.
    const auto parent = tmp_dir / "state_dir_no_read";
    std::filesystem::create_directories(parent);
    std::filesystem::permissions(parent,
        std::filesystem::perms::owner_write | std::filesystem::perms::owner_exec |
            std::filesystem::perms::group_write | std::filesystem::perms::group_exec |
            std::filesystem::perms::others_write | std::filesystem::perms::others_exec,
        std::filesystem::perm_options::replace);

    const auto state_path = parent / "state.dat";
    check(!save_state_atomic(state_path, ps, err),
          "save_state_atomic fails when the parent directory cannot be opened/fsynced");
    check(err.find("state directory") != std::string::npos,
          "parent directory sync failure is propagated");
    check(std::filesystem::exists(state_path),
          "directory sync failure may occur after the rename has already happened");

    std::filesystem::permissions(parent, std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::replace);
#endif

    // A relative leaf path has parent "." and must still be directory-synced.
    const auto relative = std::filesystem::path("tst-c2-relative-state.dat");
    check(save_state_atomic(relative, ps, err), "save_state_atomic resolves a relative leaf parent");
    PersistedState loaded;
    check(load_state_verified(relative, loaded, err), "load_state_verified reads a relative leaf path");
    std::filesystem::remove(relative);
}

void test_follow_up_verified_state_path_gate(const std::string& mock_worker,
                                             const std::string& fixture_path) {
    RuntimeConfig cfg;
    cfg.ownership.class_capacity = 64;
    cfg.worker_executable = mock_worker;
    cfg.worker_base_args = {"--mode", "normal"};
    cfg.verify_proofs = true;
    // No state_path: verified execution must not silently go ephemeral.

    RuntimeSupervisor rt(cfg);
    auto d = make_template("gpu-eph", "0000:01:00.0");
    d.uuid = "GPU-eph";
    check(rt.admit_device(d) == AddStatus::added, "ephemeral-gate admit");
    const auto pre_pow = load_fixture_pre_pow(fixture_path);
    check(rt.start_epoch(pre_pow_header_hash(pre_pow), pre_pow) == BeginStatus::invalid,
          "verified execution rejects a missing durable state path");
    check(rt.running_workers() == 0, "verified execution does not spawn without a durable state path");
}

#ifdef _WIN32
std::vector<std::int64_t> read_pid_lines(const std::filesystem::path& path) {
    std::vector<std::int64_t> pids;
    std::ifstream file(path);
    std::string line;
    while (std::getline(file, line)) {
        try {
            if (!line.empty()) pids.push_back(std::stoll(line));
        } catch (...) {
        }
    }
    return pids;
}

std::vector<std::int64_t> wait_for_pid_lines(const std::filesystem::path& path,
                                             std::size_t minimum, unsigned timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() +
        std::chrono::milliseconds(timeout_ms);
    for (;;) {
        auto pids = read_pid_lines(path);
        if (pids.size() >= minimum) return pids;
        if (std::chrono::steady_clock::now() >= deadline) return pids;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

bool wait_until_dead(const std::vector<std::int64_t>& pids, unsigned timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() +
        std::chrono::milliseconds(timeout_ms);
    for (;;) {
        bool all_dead = true;
        for (const auto pid : pids)
            if (pid > 0 && WorkerProcess::process_alive(pid)) all_dead = false;
        if (all_dead) return true;
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

void write_pid_file_value(const std::filesystem::path& path, std::int64_t pid) {
    std::ofstream file(path, std::ios::trunc);
    file << pid << '\n';
}

int run_crash_supervisor_helper(const std::string& mock_worker,
                                const std::string& child_file,
                                const std::string& worker_file) {
    WorkerProcess process;
    ProcessLaunch launch;
    launch.executable = mock_worker;
    launch.args = {
        "--device-id", "g0", "--device-uuid", "u0", "--worker-token", "t0",
        "--mode", "descendant", "--child-pid-file", child_file
    };
    std::string error;
    if (!WorkerProcess::spawn(launch, process, error)) return 20;
    const auto pids = wait_for_pid_lines(path_from_utf8(child_file), 2, 5000);
    if (pids.size() < 2) return 21;
    write_pid_file_value(path_from_utf8(worker_file), process.pid());
    // Simulate an abrupt supervisor death: no C++ destructors or cleanup run.
    // Closing the process handles with the Job Object must terminate the tree.
    TerminateProcess(GetCurrentProcess(), 9);
    return 22;
}

void test_windows_native_process_management(const std::string& mock_worker,
                                            const std::string& fixture_path,
                                            const std::filesystem::path& tmp_dir) {
    // Missing executable and directory paths fail closed before any spawn.
    {
        WorkerProcess process;
        ProcessLaunch launch;
        launch.executable = path_to_utf8(tmp_dir / "missing-worker.exe");
        std::string error;
        check(!WorkerProcess::spawn(launch, process, error),
              "missing Windows executable must fail closed");
        check(error.find("not found") != std::string::npos,
              "missing Windows executable reports a bounded error");
        check(!process.running(), "failed spawn leaves no running process");
        launch.executable = path_to_utf8(tmp_dir);
        error.clear();
        check(!WorkerProcess::spawn(launch, process, error),
              "directory as executable must fail closed");
        const auto invalid_exe = tmp_dir / "not-an-executable.exe";
        {
            std::ofstream invalid(invalid_exe, std::ios::binary | std::ios::trunc);
            invalid << "not a PE image";
        }
        launch.executable = path_to_utf8(invalid_exe);
        error.clear();
        check(!WorkerProcess::spawn(launch, process, error),
              "invalid PE executable fails closed after partial startup setup");
        check(!process.running(), "partial startup failure leaves no running process");
        check(error.find("CreateProcessW") != std::string::npos,
              "partial startup failure reports CreateProcessW error");
    }

    // Unicode executable path, argument and durable state path.
    {
        const auto unicode_dir = tmp_dir / path_from_utf8("unicode-\xC3\xA9-\xE4\xB8\xAD\xE6\x96\x87");
        std::filesystem::create_directories(unicode_dir);
        const auto unicode_exe = unicode_dir / path_from_utf8("mock-worker-\xC3\xA9.exe");
        const auto unicode_fixture = unicode_dir / path_from_utf8("fixture-\xE4\xB8\xAD.txt");
        std::filesystem::copy_file(path_from_utf8(mock_worker), unicode_exe,
                                   std::filesystem::copy_options::overwrite_existing);
        std::filesystem::copy_file(path_from_utf8(fixture_path), unicode_fixture,
                                   std::filesystem::copy_options::overwrite_existing);
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 4;
        cfg.worker_executable = path_to_utf8(unicode_exe);
        cfg.worker_base_args = {"--mode", "normal", "--proof-file", path_to_utf8(unicode_fixture)};
        cfg.state_path = tmp_dir / path_from_utf8("state-\xC3\xA9-\xE4\xB8\xAD\xE6\x96\x87") / "c2.state";
        cfg.verify_proofs = true;
        RuntimeSupervisor rt(cfg);
        int accepted = 0;
        std::uint64_t accepted_nonce = 0;
        rt.on_accepted([&](const AcceptedProof& proof) {
            ++accepted;
            accepted_nonce = proof.candidate.nonce;
        });
        auto device = make_template("gpu-unicode", "0000:01:00.0");
        device.uuid = "GPU-11111111-1111-1111-1111-111111111111";
        check(rt.admit_device(device) == AddStatus::added, "unicode path admit");
        const auto pre_pow = load_fixture_pre_pow(fixture_path);
        check(rt.start_epoch(pre_pow_header_hash(pre_pow), pre_pow) == BeginStatus::started,
              "unicode path start_epoch");
        poll_until(rt, [&] { return accepted == 1; }, 8000);
        check(accepted == 1 && accepted_nonce == 3490656537ULL,
              "unicode executable and argument worker accepted proof");
        check(std::filesystem::exists(cfg.state_path),
              "unicode durable state path written");
        rt.shutdown();
    }

    // Child and grandchild process containment and breakaway rejection.
    {
        const auto child_file = tmp_dir / "descendant-pids.txt";
        std::filesystem::remove(child_file);
        WorkerProcess process;
        ProcessLaunch launch;
        launch.executable = mock_worker;
        launch.args = {
            "--device-id", "g0", "--device-uuid", "u0", "--worker-token", "t0",
            "--mode", "descendant", "--child-pid-file", path_to_utf8(child_file)
        };
        std::string error;
        check(WorkerProcess::spawn(launch, process, error), "spawn descendant worker");
        const auto pids = wait_for_pid_lines(child_file, 2, 5000);
        check(pids.size() >= 2, "descendant child tree started");
        for (const auto pid : pids)
            check(WorkerProcess::process_alive(pid), "descendant process alive before termination");
        process.terminate(500);
        check(!process.running(), "descendant worker terminated");
        check(wait_until_dead(pids, 3000), "Job Object terminated complete descendant tree");
        process.terminate(100);
        process.terminate(100);
        check(!process.running(), "repeated shutdown is safe");

        const auto breakaway_file = tmp_dir / "breakaway.txt";
        std::filesystem::remove(breakaway_file);
        ProcessLaunch breakaway;
        breakaway.executable = mock_worker;
        breakaway.args = {
            "--mode", "breakaway", "--child-pid-file", path_to_utf8(breakaway_file)
        };
        WorkerProcess breakaway_process;
        check(WorkerProcess::spawn(breakaway, breakaway_process, error),
              "spawn breakaway probe");
        for (int i = 0; i < 300 && !breakaway_process.poll_exit(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        breakaway_process.terminate(200);
        std::ifstream breakaway_log(breakaway_file);
        std::string breakaway_line;
        std::getline(breakaway_log, breakaway_line);
        check(breakaway_line == "breakaway=denied",
              "worker child cannot break away from Job Object");
    }

    // Supervisor crash (abrupt process termination) must kill the worker tree
    // because the Job Object handle closes with the supervisor.
    {
        const auto child_file = tmp_dir / "crash-child-pids.txt";
        const auto worker_file = tmp_dir / "crash-worker-pid.txt";
        std::filesystem::remove(child_file);
        std::filesystem::remove(worker_file);
        wchar_t self_buffer[32768]{};
        const DWORD self_len = GetModuleFileNameW(nullptr, self_buffer,
            static_cast<DWORD>(std::size(self_buffer)));
        check(self_len > 0 && self_len < std::size(self_buffer), "locate test executable");
        std::wstring self(self_buffer, self_len);
        std::wstring flag = L"--crash-supervisor-helper";
        std::wstring worker_wide = path_from_utf8(mock_worker).wstring();
        std::wstring child_wide = path_from_utf8(path_to_utf8(child_file)).wstring();
        std::wstring worker_file_wide = path_from_utf8(path_to_utf8(worker_file)).wstring();
        const wchar_t* arguments[] = {
            self.c_str(), flag.c_str(), worker_wide.c_str(), child_wide.c_str(),
            worker_file_wide.c_str(), nullptr
        };
        const auto rc = _wspawnv(_P_WAIT, self.c_str(), arguments);
        check(rc != -1, "supervisor crash helper launched");
        auto pids = read_pid_lines(child_file);
        const auto worker_pids = read_pid_lines(worker_file);
        check(!pids.empty() && !worker_pids.empty(),
              "supervisor crash helper recorded live worker tree");
        pids.insert(pids.end(), worker_pids.begin(), worker_pids.end());
        check(wait_until_dead(pids, 3000),
              "supervisor crash left no orphan worker or descendant running");
    }

    // Stream framing: partial frames, multiple frames per read, malformed
    // frames, and bounded rejection of oversized frames from the worker.
    {
        WorkerProcess process;
        ProcessLaunch launch;
        launch.executable = mock_worker;
        launch.args = {
            "--device-id", "g0", "--device-uuid", "u0", "--worker-token", "t0",
            "--mode", "fragment-frames"
        };
        std::string error;
        check(WorkerProcess::spawn(launch, process, error), "spawn fragment-frames worker");
        std::vector<IpcMessage> decoded;
        bool eof = false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline && decoded.size() < 3) {
            std::vector<std::string> lines;
            if (!process.read_lines(lines, eof)) break;
            for (const auto& line : lines) {
                IpcMessage message;
                std::string decode_error;
                if (decode_ipc(line, message, decode_error)) decoded.push_back(std::move(message));
            }
            if (eof) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        check(decoded.size() >= 3, "partial and coalesced frames decoded");
        check(decoded[0].kind == IpcKind::hello, "fragment stream starts with hello");
        check(decoded[1].kind == IpcKind::liveness && decoded[1].message == "fragment-one",
              "first partial frame reassembled");
        check(decoded[2].kind == IpcKind::liveness && decoded[2].message == "fragment-two",
              "second coalesced frame reassembled");
        process.terminate(200);
    }
    {
        WorkerProcess process;
        ProcessLaunch launch;
        launch.executable = mock_worker;
        launch.args = {
            "--device-id", "g0", "--device-uuid", "u0", "--worker-token", "t0",
            "--mode", "malformed-frame"
        };
        std::string error;
        check(WorkerProcess::spawn(launch, process, error), "spawn malformed-frame worker");
        bool saw_malformed = false, saw_valid = false, eof = false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline && !saw_valid) {
            std::vector<std::string> lines;
            if (!process.read_lines(lines, eof)) break;
            for (const auto& line : lines) {
                IpcMessage message;
                std::string decode_error;
                if (decode_ipc(line, message, decode_error)) {
                    if (message.kind == IpcKind::liveness &&
                        message.message == "after-malformed") saw_valid = true;
                } else {
                    saw_malformed = true;
                }
            }
            if (eof) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        check(saw_malformed && saw_valid,
              "malformed frame rejected without corrupting later valid frame");
        process.terminate(200);
    }
    {
        WorkerProcess process;
        ProcessLaunch launch;
        launch.executable = mock_worker;
        launch.args = {
            "--device-id", "g0", "--device-uuid", "u0", "--worker-token", "t0",
            "--mode", "oversized-frame"
        };
        std::string error;
        check(WorkerProcess::spawn(launch, process, error), "spawn oversized-frame worker");
        bool read_error = false, eof = false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline && !read_error && !eof) {
            std::vector<std::string> lines;
            if (!process.read_lines(lines, eof)) {
                read_error = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        check(read_error, "oversized worker frame rejected at bounded buffer limit");
        process.terminate(200);
    }

    // Blocked reader: bounded write deadline/backpressure and cancellation.
    {
        WorkerProcess process;
        ProcessLaunch launch;
        launch.executable = mock_worker;
        launch.args = {
            "--device-id", "g0", "--device-uuid", "u0", "--worker-token", "t0",
            "--mode", "stall-reader"
        };
        std::string error;
        check(WorkerProcess::spawn(launch, process, error), "spawn stalled reader");
        std::vector<std::string> lines;
        bool eof = false;
        for (int i = 0; i < 200 && lines.empty(); ++i) {
            process.read_lines(lines, eof);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        check(!lines.empty(), "stalled reader hello received");
        const std::string large(kMaxIpcFrameBytes - 1, 'x');
        const auto start = std::chrono::steady_clock::now();
        bool write_failed = false;
        for (int i = 0; i < 20; ++i) {
            if (!process.write_line(large, 100)) {
                write_failed = true;
                break;
            }
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();
        check(write_failed, "blocked writer failed at a bounded deadline");
        check(elapsed < 3000, "blocked writer deadline was bounded");
        const auto read_start = std::chrono::steady_clock::now();
        lines.clear();
        (void)process.read_lines(lines, eof);
        const auto read_elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - read_start).count();
        check(read_elapsed < 500, "supervisor read is nonblocking");

        // Fill the pipe, then cancel a pending write from another thread.
        for (int i = 0; i < 20; ++i)
            if (!process.write_line(large, 50)) break;
        bool thread_result = true;
        const auto cancel_start = std::chrono::steady_clock::now();
        std::thread writer([&] {
            thread_result = process.write_line(large, 5000);
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        process.cancel_io();
        writer.join();
        const auto cancel_elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - cancel_start).count();
        check(!thread_result, "cancellation aborted blocked write");
        check(cancel_elapsed < 2000, "cancellation completed promptly");
        process.terminate(200);
        check(!process.running(), "stalled reader terminated");
    }

    // Blocked worker writer (supervisor not reading) is bounded and exits.
    {
        WorkerProcess process;
        ProcessLaunch launch;
        launch.executable = mock_worker;
        launch.args = {
            "--device-id", "g0", "--device-uuid", "u0", "--worker-token", "t0",
            "--mode", "flood-output"
        };
        std::string error;
        check(WorkerProcess::spawn(launch, process, error), "spawn flood-output worker");
        std::vector<std::string> lines;
        bool eof = false;
        for (int i = 0; i < 200 && lines.empty(); ++i) {
            process.read_lines(lines, eof);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        check(!lines.empty(), "flood-output hello received");
        int exit_code = -1;
        for (int i = 0; i < 400 && exit_code < 0; ++i) {
            if (const auto code = process.poll_exit()) exit_code = *code;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        check(exit_code == 0, "blocked worker writer exited within bounded time");
        process.terminate(200);
    }

    // Process identity and verified termination reject a mismatched start
    // identity and terminate only the verified process.
    {
        WorkerProcess process;
        ProcessLaunch launch;
        launch.executable = mock_worker;
        launch.args = {
            "--device-id", "g0", "--device-uuid", "u0", "--worker-token", "t0",
            "--mode", "hang"
        };
        std::string error;
        check(WorkerProcess::spawn(launch, process, error), "spawn hang worker");
        const auto pid = process.pid();
        const auto identity = WorkerProcess::process_identity(pid);
        check(identity.alive && identity.pid == pid && identity.start_time_ticks != 0,
              "Windows process identity includes start time ticks");
        check(!WorkerProcess::terminate_verified(pid, identity.start_time_ticks + 1, 500),
              "verified termination rejects mismatched start time ticks");
        check(WorkerProcess::process_alive(pid),
              "mismatched start identity did not terminate the process");
        check(WorkerProcess::terminate_verified(pid, identity.start_time_ticks, 1000),
              "verified termination terminates matching start identity");
        check(!WorkerProcess::process_alive(pid), "verified termination confirmed death");
        process.terminate(200);
        check(!process.running(), "verified termination cleanup");
    }

    // Nested Job Object environment: the test process itself is already in a
    // job; worker containment must still be established or fail closed.
    {
        HANDLE parent_job = CreateJobObjectW(nullptr, nullptr);
        check(parent_job != nullptr, "create outer job");
        const BOOL assigned = AssignProcessToJobObject(parent_job, GetCurrentProcess());
        if (assigned) {
            const auto child_file = tmp_dir / "nested-job-pids.txt";
            std::filesystem::remove(child_file);
            WorkerProcess process;
            ProcessLaunch launch;
            launch.executable = mock_worker;
            launch.args = {
                "--device-id", "g0", "--device-uuid", "u0", "--worker-token", "t0",
                "--mode", "descendant", "--child-pid-file", path_to_utf8(child_file)
            };
            std::string error;
            check(WorkerProcess::spawn(launch, process, error),
                  "spawn worker from nested Job Object environment");
            const auto pids = wait_for_pid_lines(child_file, 2, 5000);
            check(pids.size() >= 2, "nested job descendant started");
            process.terminate(500);
            check(wait_until_dead(pids, 3000),
                  "nested Job Object containment terminated worker tree");
        }
        CloseHandle(parent_job);
    }

    // Outer Job Object restrictions: an environment that already imposes a
    // restrictive active-process job limit must fail closed without leaving an
    // unmanaged child behind.
    {
        HANDLE limited_job = CreateJobObjectW(nullptr, nullptr);
        check(limited_job != nullptr, "create restrictive outer job");
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
        limits.BasicLimitInformation.ActiveProcessLimit = 1;
        check(SetInformationJobObject(limited_job, JobObjectExtendedLimitInformation,
                                      &limits, sizeof(limits)) != 0,
              "configure restrictive outer job");
        if (AssignProcessToJobObject(limited_job, GetCurrentProcess())) {
            WorkerProcess process;
            ProcessLaunch launch;
            launch.executable = mock_worker;
            launch.args = {
                "--device-id", "g0", "--device-uuid", "u0", "--worker-token", "t0",
                "--mode", "normal"
            };
            std::string error;
            check(!WorkerProcess::spawn(launch, process, error),
                  "restrictive outer Job Object limit fails closed");
            check(!process.running(), "restrictive outer job left no running child");
            check(!error.empty(), "restrictive outer job reports an error");
        }
        CloseHandle(limited_job);
    }

    // Locked destination file: atomic replacement fails closed and preserves
    // the previous verified state.
    {
        const auto state_path = tmp_dir / "locked-state.dat";
        PersistedState original;
        original.c1_snapshot = Supervisor().snapshot();
        original.processes.push_back({"gpu-lock", 111, 222, 0, "tok", "worker"});
        std::string error;
        check(save_state_atomic(state_path, original, error), "write locked-state baseline");
        HANDLE lock = CreateFileW(state_path.wstring().c_str(), GENERIC_READ | GENERIC_WRITE,
                                  0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        check(lock != INVALID_HANDLE_VALUE, "lock state file exclusively");
        PersistedState changed = original;
        changed.processes.push_back({"gpu-lock-2", 333, 444, 0, "tok2", "worker2"});
        check(!save_state_atomic(state_path, changed, error),
              "save_state_atomic fails closed when destination is locked");
        check(!error.empty(), "locked state failure reports an error");
        CloseHandle(lock);
        PersistedState loaded;
        check(load_state_verified(state_path, loaded, error),
              "original state remains readable after failed replacement");
        check(loaded.processes.size() == 1 && loaded.processes[0].device_id == "gpu-lock",
              "failed replacement preserved original state");
    }
}
#endif


void test_follow_up_legacy_state_v1(const std::filesystem::path& tmp_dir) {
    const auto state_path = tmp_dir / "legacy-v1.state";
    Supervisor c1;
    auto d = make_template("gpu-legacy", "0000:0b:00.0");
    d.uuid = "GPU-legacy";
    check(c1.add_device(d) == AddStatus::added, "legacy v1 add device");
    const std::string payload = "procs 0\nc1_begin\n" + c1.snapshot() + "c1_end\n";
    const auto digest = tst::c29s::blake2b256(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size()));
    {
        std::ofstream file(state_path, std::ios::binary | std::ios::trunc);
        file << "TST-CONSTELLATION-C2-STATE 1 " << tst::c29s::hex(digest) << '\n' << payload;
    }
    PersistedState loaded;
    std::string error;
    check(load_state_verified(state_path, loaded, error),
          "legacy v1 state snapshot loads");
    check(loaded.pre_pow_hex.empty() && loaded.difficulty_words == std::array<std::uint32_t, 4>{1, 0, 0, 0},
          "legacy v1 state uses safe default epoch identity");
    check(loaded.processes.empty() && loaded.canonical_proofs.empty(),
          "legacy v1 state has empty process/proof tables");
    Supervisor restored;
    check(Supervisor::restore(loaded.c1_snapshot, restored, error) == RecoverStatus::recovered,
          "legacy v1 C1 snapshot restores");
}

void test_follow_up_failed_pause_and_epoch_resume(const std::string& mock_worker) {
    // 1. Failed pause on hung-reader terminates the worker for quiescence
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 64;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "close-stdin-after-assign"};
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;

        RuntimeSupervisor rt(cfg);
        auto d = make_template("gpu-h", "0000:01:00.0");
        d.uuid = "GPU-hung";
        rt.admit_device(d);
        rt.start_epoch("hdr-hung");
        poll_until(rt, [&] {
            const auto st = rt.worker_status("gpu-h");
            return st && st->handshake_complete && st->last_next_nonce != 0;
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        check(rt.pause_device("gpu-h"), "pause write failure is contained without killing ownership");
        check(rt.running_workers() == 0, "failed pause write terminates worker for quiescence");
        rt.shutdown();
    }

    // 2. New epoch after end_epoch resumes active worker, keeps operator-paused worker paused
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 64;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "normal"};
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;

        RuntimeSupervisor rt(cfg);
        int accepted = 0;
        std::string last_hdr;
        rt.on_accepted([&](const AcceptedProof& p) {
            ++accepted;
            last_hdr = p.candidate.header_hash;
        });

        auto d0 = make_template("gpu-a", "0000:01:00.0");
        d0.uuid = "GPU-aaa";
        auto d1 = make_template("gpu-b", "0000:02:00.0");
        d1.uuid = "GPU-bbb";
        rt.admit_device(d0);
        rt.admit_device(d1);

        check(rt.start_epoch("hdr-e1") == BeginStatus::started, "epoch 1");
        poll_until(rt, [&] { return accepted == 2; });
        check(accepted == 2, "both workers submitted in epoch 1");

        check(rt.pause_device("gpu-b"), "operator pause gpu-b");
        rt.end_epoch();

        check(rt.start_epoch("hdr-e2") == BeginStatus::started, "epoch 2 after end_epoch");
        poll_until(rt, [&] { return accepted == 3; });
        check(accepted == 3 && last_hdr == "hdr-e2", "active worker resumed and submitted in epoch 2");
        check(rt.telemetry().paused == 1 && rt.telemetry().active == 1,
              "operator-paused worker remained paused in epoch 2");
        rt.shutdown();
    }
}


bool contains_event(const std::vector<std::string>& events, std::string_view needle) {
    for (const auto& event : events)
        if (event.find(needle) != std::string::npos) return true;
    return false;
}

void test_composable_restriction_authorities_c2(const std::string& mock_worker,
                                                 const std::filesystem::path& tmp_dir) {
    const DeviceRecord d = [] {
        auto record = make_template("gpu-r", "0000:01:00.0");
        record.uuid = "GPU-restrict";
        return record;
    }();
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 64;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "normal"};
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;
        cfg.heartbeat_timeout_ms = 400;
        cfg.progress_timeout_ms = 30000;
        cfg.state_path = tmp_dir / "restriction_pairs.state";

        RuntimeSupervisor rt(cfg);
        check(rt.admit_device(d) == AddStatus::added, "restriction-pair admit");
        check(rt.start_epoch("hdr-pairs") == BeginStatus::started, "restriction-pair epoch");
        poll_until(rt, [&] {
            const auto st = rt.worker_status("gpu-r");
            return st && st->handshake_complete;
        });
        const auto pid = rt.worker_status("gpu-r")->pid;
        check(pid > 0 && rt.supervisor().execution_permitted("gpu-r"),
              "restriction-pair worker active");

        const std::vector<Restriction> authorities{
            Restriction::operator_pause, Restriction::guardian_thermal,
            Restriction::pool_disconnect, Restriction::epoch_transition,
            Restriction::watchdog_recovery
        };
        for (std::size_t i = 0; i < authorities.size(); ++i) {
            for (std::size_t j = i + 1; j < authorities.size(); ++j) {
                const auto a = authorities[i];
                const auto b = authorities[j];
                for (int order = 0; order < 2; ++order) {
                    const auto first = order == 0 ? a : b;
                    const auto second = order == 0 ? b : a;
                    check(rt.restrict_device("gpu-r", first), "restriction pair apply first");
                    check(!rt.supervisor().execution_permitted("gpu-r"),
                          "restriction pair permitted after first authority");
                    check(rt.restrict_device("gpu-r", second), "restriction pair apply second");
                    check(!rt.supervisor().execution_permitted("gpu-r"),
                          "restriction pair permitted after second authority");
                    check(rt.release_restriction("gpu-r", first), "restriction pair release first");
                    check(!rt.supervisor().execution_permitted("gpu-r"),
                          "restriction pair permitted after one release");
                    check(rt.release_restriction("gpu-r", second), "restriction pair release second");
                    check(rt.supervisor().execution_permitted("gpu-r"),
                          "restriction pair allowed after both releases");
                    check(rt.worker_status("gpu-r")->pid == pid,
                          "restriction pair unnecessarily restarted worker");
                }
            }
        }

        // Multiple simultaneous authorities in several release orders.
        const std::vector<std::vector<std::size_t>> release_orders{
            {0, 1, 2, 3, 4}, {4, 3, 2, 1, 0}, {2, 0, 4, 1, 3}, {1, 4, 0, 3, 2}
        };
        for (const auto& order : release_orders) {
            for (const auto authority : authorities)
                check(rt.restrict_device("gpu-r", authority), "multi-authority apply");
            check(!rt.supervisor().execution_permitted("gpu-r"),
                  "multi-authority permitted execution");
            for (std::size_t k = 0; k < order.size(); ++k) {
                check(rt.release_restriction("gpu-r", authorities[order[k]]),
                      "multi-authority release");
                check(rt.supervisor().execution_permitted("gpu-r") == (k + 1 == order.size()),
                      "multi-authority release order exposed execution early");
            }
            check(rt.worker_status("gpu-r")->pid == pid,
                  "multi-authority release order restarted healthy worker");
        }
        rt.shutdown();
    }

    // A thermal/operator/pool restriction applied before a new epoch prevents
    // the worker from receiving an assignment until every authority releases.
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 64;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "normal"};
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;
        cfg.heartbeat_timeout_ms = 150;
        cfg.progress_timeout_ms = 5000;
        cfg.state_path = tmp_dir / "paused_before_epoch.state";

        RuntimeSupervisor rt(cfg);
        std::vector<std::string> events;
        int accepted = 0;
        rt.on_event([&](std::string_view e) { events.emplace_back(e); });
        rt.on_accepted([&](const AcceptedProof&) { ++accepted; });
        check(rt.admit_device(d) == AddStatus::added, "paused-epoch admit");
        check(rt.restrict_device("gpu-r", Restriction::guardian_thermal), "paused-epoch guard");
        check(rt.restrict_device("gpu-r", Restriction::operator_pause), "paused-epoch operator");
        check(rt.restrict_device("gpu-r", Restriction::pool_disconnect), "paused-epoch pool");
        check(rt.start_epoch("hdr-paused") == BeginStatus::started, "paused-epoch start");
        poll_until(rt, [&] {
            const auto st = rt.worker_status("gpu-r");
            return st && st->handshake_complete;
        });
        const auto pid = rt.worker_status("gpu-r")->pid;
        poll_until(rt, [] { return false; }, 450);
        check(accepted == 0, "paused device published candidate before authority release");
        const auto tel = rt.telemetry();
        check(tel.paused == 1 && tel.active == 0,
              "paused-before-epoch device was not paused");
        check(rt.worker_status("gpu-r")->pid == pid &&
              rt.worker_status("gpu-r")->attempt == 0,
              "healthy paused worker restarted while waiting for assignment");
        check(!contains_event(events, "worker_liveness_timeout") &&
              !contains_event(events, "worker_progress_timeout"),
              "paused-before-epoch worker hit an active/liveness timeout");
        check(rt.release_restriction("gpu-r", Restriction::guardian_thermal) &&
              !rt.supervisor().execution_permitted("gpu-r"),
              "guardian release unblocked operator/pool restrictions");
        check(rt.release_restriction("gpu-r", Restriction::operator_pause) &&
              !rt.supervisor().execution_permitted("gpu-r"),
              "operator release unblocked pool restriction");
        check(rt.release_restriction("gpu-r", Restriction::pool_disconnect),
              "pool release failed");
        poll_until(rt, [&] { return accepted == 1; });
        check(accepted == 1, "worker did not execute after all restrictions released");
        check(rt.worker_status("gpu-r")->pid == pid &&
              rt.worker_status("gpu-r")->attempt == 0,
              "resumed healthy paused worker was restarted unconditionally");
        rt.shutdown();
    }
}

void test_heartbeat_and_progress_separation_c2(const std::string& mock_worker,
                                                const std::filesystem::path& tmp_dir) {
    const DeviceRecord d = [] {
        auto record = make_template("gpu-s2", "0000:02:00.0");
        record.uuid = "GPU-s2";
        return record;
    }();
    // Healthy prolonged pause: liveness continues, active-progress timeout is disarmed.
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 64;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "normal"};
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;
        cfg.heartbeat_timeout_ms = 120;
        cfg.progress_timeout_ms = 200;
        cfg.liveness_interval_ms = 30;
        cfg.state_path = tmp_dir / "s2_prolonged_pause.state";
        RuntimeSupervisor rt(cfg);
        std::vector<std::string> events;
        int accepted = 0;
        rt.on_event([&](std::string_view e) { events.emplace_back(e); });
        rt.on_accepted([&](const AcceptedProof&) { ++accepted; });
        check(rt.admit_device(d) == AddStatus::added, "prolonged-pause admit");
        check(rt.start_epoch("hdr-pause") == BeginStatus::started, "prolonged-pause epoch");
        poll_until(rt, [&] {
            const auto st = rt.worker_status("gpu-s2");
            return st && st->handshake_complete;
        });
        poll_until(rt, [&] { return accepted == 1; });
        check(rt.pause_device("gpu-s2"), "prolonged-pause operator pause");
        const auto pid = rt.worker_status("gpu-s2")->pid;
        const auto accepted_before = accepted;
        poll_until(rt, [] { return false; }, 450);
        const auto st = rt.worker_status("gpu-s2");
        check(st && st->process_running && st->handshake_complete && st->pid == pid &&
              st->attempt == 0 && !st->progress_monitoring,
              "healthy paused worker was restarted or progress monitoring stayed armed");
        const auto tel = rt.telemetry();
        check(tel.paused == 1 && tel.active == 0, "healthy paused telemetry wrong");
        check(accepted == accepted_before, "paused worker published a candidate");
        check(!contains_event(events, "worker_liveness_timeout") &&
              !contains_event(events, "worker_progress_timeout") &&
              !contains_event(events, "worker_exited"),
              "healthy prolonged pause triggered a timeout/restart");
        check(rt.resume_device("gpu-s2"), "prolonged-pause resume");
        const auto resumed_at = std::chrono::steady_clock::now();
        poll_until(rt, [] { return false; }, 90);
        check(std::chrono::steady_clock::now() - resumed_at >= std::chrono::milliseconds(70),
              "resume baseline poll returned early");
        check(rt.worker_status("gpu-s2")->pid == pid &&
              rt.worker_status("gpu-s2")->attempt == 0,
              "resume baseline triggered an immediate restart");
        check(!contains_event(events, "worker_progress_timeout"),
              "paused duration counted against active progress after resume");
        rt.shutdown();
    }

    // Healthy prolonged job wait (epoch quiesce) must not be treated as failure.
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 64;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "normal"};
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;
        cfg.heartbeat_timeout_ms = 120;
        cfg.progress_timeout_ms = 200;
        cfg.liveness_interval_ms = 30;
        cfg.state_path = tmp_dir / "s2_job_wait.state";
        RuntimeSupervisor rt(cfg);
        std::vector<std::string> events;
        int accepted = 0;
        std::string last_header;
        rt.on_event([&](std::string_view e) { events.emplace_back(e); });
        rt.on_accepted([&](const AcceptedProof& p) {
            ++accepted;
            last_header = p.candidate.header_hash;
        });
        check(rt.admit_device(d) == AddStatus::added, "job-wait admit");
        check(rt.start_epoch("hdr-wait-1") == BeginStatus::started, "job-wait epoch 1");
        poll_until(rt, [&] { return accepted == 1; });
        const auto pid = rt.worker_status("gpu-s2")->pid;
        rt.end_epoch();
        poll_until(rt, [] { return false; }, 420);
        check(rt.worker_status("gpu-s2")->pid == pid &&
              rt.worker_status("gpu-s2")->attempt == 0 &&
              rt.worker_status("gpu-s2")->process_running,
              "healthy worker waiting for a job was restarted");
        check(rt.telemetry().active == 0, "device active while waiting for jobs");
        check(!contains_event(events, "worker_liveness_timeout") &&
              !contains_event(events, "worker_progress_timeout"),
              "healthy job wait triggered a timeout");
        check(rt.start_epoch("hdr-wait-2") == BeginStatus::started, "job-wait epoch 2");
        poll_until(rt, [&] { return accepted == 2 && last_header == "hdr-wait-2"; });
        check(accepted == 2 && last_header == "hdr-wait-2",
              "worker did not resume new job after waiting");
        check(rt.worker_status("gpu-s2")->pid == pid,
              "job wait/restart unnecessarily replaced healthy worker");
        rt.shutdown();
    }

    // Genuine liveness heartbeat loss is detected.
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 64;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "silent"};
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;
        cfg.heartbeat_timeout_ms = 100;
        cfg.progress_timeout_ms = 300;
        cfg.liveness_interval_ms = 25;
        cfg.state_path = tmp_dir / "s2_liveness_loss.state";
        RuntimeSupervisor rt(cfg);
        std::vector<std::string> events;
        int accepted = 0;
        rt.on_event([&](std::string_view e) { events.emplace_back(e); });
        rt.on_accepted([&](const AcceptedProof&) { ++accepted; });
        check(rt.admit_device(d) == AddStatus::added, "liveness-loss admit");
        check(rt.start_epoch("hdr-loss") == BeginStatus::started, "liveness-loss epoch");
        poll_until(rt, [&] {
            const auto st = rt.worker_status("gpu-s2");
            return st && st->attempt >= 1 && st->process_running;
        }, 3000);
        check(rt.worker_status("gpu-s2") && rt.worker_status("gpu-s2")->attempt >= 1,
              "silent worker was not restarted after liveness loss");
        check(contains_event(events, "worker_liveness_timeout") ||
              contains_event(events, "worker_exited") ||
              contains_event(events, "worker_ipc_eof"),
              "liveness loss produced no diagnostic");
        check(accepted == 0, "silent worker produced candidate");
        rt.shutdown();
    }

    // Active solver stall with healthy liveness heartbeats is still detected.
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 64;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "stalled"};
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;
        cfg.heartbeat_timeout_ms = 120;
        cfg.progress_timeout_ms = 150;
        cfg.liveness_interval_ms = 30;
        cfg.state_path = tmp_dir / "s2_progress_stall.state";
        RuntimeSupervisor rt(cfg);
        std::vector<std::string> events;
        rt.on_event([&](std::string_view e) { events.emplace_back(e); });
        check(rt.admit_device(d) == AddStatus::added, "progress-stall admit");
        check(rt.start_epoch("hdr-stall") == BeginStatus::started, "progress-stall epoch");
        poll_until(rt, [&] {
            const auto st = rt.worker_status("gpu-s2");
            return st && st->attempt >= 1;
        }, 3000);
        check(rt.worker_status("gpu-s2") && rt.worker_status("gpu-s2")->attempt >= 1,
              "stalled active worker was not restarted");
        check(contains_event(events, "worker_progress_timeout"),
              "stalled active worker produced no progress timeout");
        check(!contains_event(events, "worker_liveness_timeout"),
              "healthy liveness channel was misclassified as liveness loss");
        rt.shutdown();
    }

    // Repeated valid heartbeat activity with no graph advancement must not
    // conceal a stalled solver.
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 64;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "repeat-progress"};
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;
        cfg.heartbeat_timeout_ms = 120;
        cfg.progress_timeout_ms = 150;
        cfg.liveness_interval_ms = 30;
        cfg.state_path = tmp_dir / "s2_repeat_progress.state";
        RuntimeSupervisor rt(cfg);
        std::vector<std::string> events;
        rt.on_event([&](std::string_view e) { events.emplace_back(e); });
        check(rt.admit_device(d) == AddStatus::added, "repeat-progress admit");
        check(rt.start_epoch("hdr-repeat") == BeginStatus::started, "repeat-progress epoch");
        poll_until(rt, [&] {
            const auto st = rt.worker_status("gpu-s2");
            return st && st->attempt >= 1;
        }, 3000);
        check(rt.worker_status("gpu-s2") && rt.worker_status("gpu-s2")->attempt >= 1,
              "repeated non-advancing heartbeat concealed a stalled worker");
        check(contains_event(events, "worker_progress_timeout"),
              "repeated non-advancing heartbeat did not produce progress timeout");
        check(!contains_event(events, "worker_liveness_timeout"),
              "repeated heartbeat triggered liveness timeout instead of progress timeout");
        rt.shutdown();
    }

    // Delayed/stale-token heartbeat and candidate messages cannot reset progress
    // or revive a retired worker.
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 64;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "stale-progress"};
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;
        cfg.heartbeat_timeout_ms = 120;
        cfg.progress_timeout_ms = 150;
        cfg.liveness_interval_ms = 30;
        cfg.state_path = tmp_dir / "s2_stale_messages.state";
        RuntimeSupervisor rt(cfg);
        std::vector<std::string> events;
        int rejected = 0;
        rt.on_event([&](std::string_view e) { events.emplace_back(e); });
        rt.on_rejected([&](const Candidate&, CandidateStatus status, std::string_view) {
            if (status == CandidateStatus::invalid_identity) ++rejected;
        });
        check(rt.admit_device(d) == AddStatus::added, "stale-message admit");
        check(rt.start_epoch("hdr-stale") == BeginStatus::started, "stale-message epoch");
        poll_until(rt, [&] { return rejected >= 1; });
        check(rejected >= 1, "stale candidate was not rejected");
        check(contains_event(events, "heartbeat_stale_rejected:gpu-s2:token"),
              "genuine token mismatch was not classified as a stale identity failure");
        check(!contains_event(events, "heartbeat_late_epoch_ignored"),
              "token mismatch was confused with expected late-epoch telemetry");
        poll_until(rt, [&] {
            const auto st = rt.worker_status("gpu-s2");
            return st && st->attempt >= 1;
        }, 3000);
        check(contains_event(events, "worker_progress_timeout"),
              "stale heartbeat reset active progress or stalled worker was missed");
        check(!contains_event(events, "worker_liveness_timeout"),
              "valid liveness stream did not keep worker live");
        rt.shutdown();
    }
}

void test_late_epoch_and_rapid_transitions_c2(const std::string& mock_worker,
                                               const std::string& fixture_path,
                                               const std::filesystem::path& tmp_dir) {
    const auto fixture_pre_pow = load_fixture_pre_pow(fixture_path);
    const auto variant = [&](std::uint8_t tag) {
        auto out = fixture_pre_pow;
        out[0] ^= tag;
        return out;
    };
    const DeviceRecord d = [] {
        auto record = make_template("gpu-late", "0000:08:00.0");
        record.uuid = "GPU-late";
        return record;
    }();
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 4;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "previous-epoch-candidate", "--proof-file", fixture_path};
        cfg.verify_proofs = true;
        cfg.state_path = tmp_dir / "late_epoch_proof.state";
        cfg.heartbeat_timeout_ms = 5000;
        cfg.progress_timeout_ms = 5000;
        RuntimeSupervisor rt(cfg);
        std::vector<std::string> events;
        std::vector<std::pair<CandidateStatus, std::string>> rejections;
        int accepted = 0;
        rt.on_event([&](std::string_view e) { events.emplace_back(e); });
        rt.on_accepted([&](const AcceptedProof&) { ++accepted; });
        rt.on_rejected([&](const Candidate&, CandidateStatus status, std::string_view reason) {
            rejections.emplace_back(status, std::string(reason));
        });
        check(rt.admit_device(d) == AddStatus::added, "late-epoch proof admit");
        check(rt.start_epoch(pre_pow_header_hash(fixture_pre_pow), fixture_pre_pow) ==
                  BeginStatus::started, "late-epoch proof epoch 1");
        poll_until(rt, [&] {
            const auto st = rt.worker_status("gpu-late");
            return st && st->handshake_complete;
        });
        const auto pre2 = variant(0x5a);
        check(rt.start_epoch(pre_pow_header_hash(pre2), pre2) == BeginStatus::started,
              "late-epoch proof epoch 2");
        poll_until(rt, [&] { return !rejections.empty(); });
        check(!rejections.empty(), "old-epoch candidate was not rejected");
        bool late = false;
        for (const auto& [status, reason] : rejections) {
            if (reason == "late_epoch") {
                check(status == CandidateStatus::stale, "late-epoch candidate status is not stale");
                late = true;
            }
        }
        check(late, "old-epoch candidate was not classified as late_epoch");
        check(accepted == 0, "old-epoch candidate was accepted under the new epoch");
        check(!contains_event(events, "endpoints do not match"),
              "old-epoch proof was reported as an endpoint mismatch");
        check(!contains_event(events, "missing_proof_or_pre_pow"),
              "old-epoch proof reached proof-material validation");
        check(contains_event(events, "heartbeat_late_epoch_ignored:gpu-late"),
              "old-epoch heartbeat was not classified as expected late telemetry");
        check(!contains_event(events, "heartbeat_stale_rejected:gpu-late"),
              "old-epoch heartbeat was classified as a stale identity failure");
        check(rt.running_workers() == 1, "late-epoch proof test lost the worker");
        rt.shutdown();
    }
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 4;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "previous-epoch-candidate", "--proof-file", fixture_path};
        cfg.verify_proofs = true;
        cfg.state_path = tmp_dir / "rapid_transitions.state";
        cfg.heartbeat_timeout_ms = 5000;
        cfg.progress_timeout_ms = 5000;
        RuntimeSupervisor rt(cfg);
        std::vector<std::string> events;
        std::vector<std::pair<CandidateStatus, std::string>> rejections;
        int accepted = 0;
        rt.on_event([&](std::string_view e) { events.emplace_back(e); });
        rt.on_accepted([&](const AcceptedProof&) { ++accepted; });
        rt.on_rejected([&](const Candidate&, CandidateStatus status, std::string_view reason) {
            rejections.emplace_back(status, std::string(reason));
        });
        check(rt.admit_device(d) == AddStatus::added, "rapid-transition admit");
        check(rt.start_epoch(pre_pow_header_hash(fixture_pre_pow), fixture_pre_pow) ==
                  BeginStatus::started, "rapid-transition epoch 1");
        poll_until(rt, [&] {
            const auto st = rt.worker_status("gpu-late");
            return st && st->handshake_complete;
        });
        const auto pre2 = variant(1);
        const auto pre3 = variant(2);
        const auto pre4 = variant(3);
        check(rt.start_epoch(pre_pow_header_hash(pre2), pre2) == BeginStatus::started,
              "rapid-transition epoch 2");
        check(rt.start_epoch(pre_pow_header_hash(pre3), pre3) == BeginStatus::started,
              "rapid-transition epoch 3");
        check(rt.start_epoch(pre_pow_header_hash(pre4), pre4) == BeginStatus::started,
              "rapid-transition epoch 4");
        poll_until(rt, [&] { return rejections.size() >= 3; });
        check(rejections.size() >= 3, "rapid transitions did not queue three old-epoch candidates");
        for (const auto& [status, reason] : rejections) {
            check(status == CandidateStatus::stale && reason == "late_epoch",
                  "rapid-transition candidate was not classified late_epoch/stale");
        }
        check(accepted == 0, "rapid-transition old-epoch candidate was accepted");
        check(contains_event(events, "heartbeat_late_epoch_ignored:gpu-late"),
              "rapid transitions did not classify old-epoch heartbeats as late");
        check(!contains_event(events, "heartbeat_stale_rejected:gpu-late"),
              "rapid transitions emitted genuine stale-identity heartbeats");
        check(!contains_event(events, "endpoints do not match") &&
              !contains_event(events, "missing_proof_or_pre_pow"),
              "rapid-transition stale candidates reached proof verification");
        check(!contains_event(events, "worker_liveness_timeout") &&
              !contains_event(events, "worker_progress_timeout"),
              "rapid transitions triggered a watchdog timeout");
        check(rt.running_workers() == 1, "rapid transitions lost the worker");
        rt.shutdown();
    }
}

void test_stale_candidate_fields_before_verification_c2(const std::string& mock_worker,
                                                        const std::string& fixture_path,
                                                        const std::filesystem::path& tmp_dir) {
    const auto pre_pow = load_fixture_pre_pow(fixture_path);
    const DeviceRecord d = [] {
        auto record = make_template("gpu-fields", "0000:08:00.1");
        record.uuid = "GPU-fields";
        return record;
    }();
    RuntimeConfig cfg;
    cfg.ownership.class_capacity = 4;
    cfg.worker_executable = mock_worker;
    cfg.worker_base_args = {"--mode", "stale-candidate-fields"};
    cfg.verify_proofs = true;
    cfg.state_path = tmp_dir / "stale_candidate_fields.state";
    cfg.heartbeat_timeout_ms = 5000;
    cfg.progress_timeout_ms = 5000;
    RuntimeSupervisor rt(cfg);
    std::vector<std::string> events;
    std::vector<std::pair<CandidateStatus, std::string>> rejections;
    int accepted = 0;
    rt.on_event([&](std::string_view e) { events.emplace_back(e); });
    rt.on_accepted([&](const AcceptedProof&) { ++accepted; });
    rt.on_rejected([&](const Candidate&, CandidateStatus status, std::string_view reason) {
        rejections.emplace_back(status, std::string(reason));
    });
    check(rt.admit_device(d) == AddStatus::added, "stale-field admit");
    check(rt.start_epoch(pre_pow_header_hash(pre_pow), pre_pow) == BeginStatus::started,
          "stale-field epoch");
    poll_until(rt, [&] { return rejections.size() >= 4; });
    check(rejections.size() >= 4, "stale candidate field matrix was not rejected");
    std::set<std::string> reasons;
    for (const auto& [status, reason] : rejections) {
        check(status == CandidateStatus::stale, "stale-field candidate status is not stale");
        reasons.insert(reason);
    }
    for (const auto& expected : {"epoch_mismatch", "stale_header", "stale_job_generation", "stale_attempt"}) {
        check(reasons.contains(expected), "stale-field reason missing");
        check(contains_event(events, std::string("candidate_stale_rejected:gpu-fields:") + expected),
              "stale-field diagnostic missing reason suffix");
    }
    check(accepted == 0, "stale-field candidate bypassed stale checks");
    check(!contains_event(events, "endpoints do not match") &&
          !contains_event(events, "missing_proof_or_pre_pow"),
          "stale-field candidate reached proof verification");
    check(rt.running_workers() == 1, "stale-field test lost the worker");
    rt.shutdown();
}

void test_heartbeat_mismatch_and_late_progress_c2(const std::string& mock_worker,
                                                   const std::filesystem::path& tmp_dir) {
    const DeviceRecord d = [] {
        auto record = make_template("gpu-hb", "0000:08:00.2");
        record.uuid = "GPU-hb";
        return record;
    }();
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 64;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "mismatch-telemetry"};
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;
        cfg.state_path = tmp_dir / "heartbeat_mismatch.state";
        cfg.heartbeat_timeout_ms = 5000;
        cfg.progress_timeout_ms = 5000;
        RuntimeSupervisor rt(cfg);
        std::vector<std::string> events;
        int accepted = 0;
        rt.on_event([&](std::string_view e) { events.emplace_back(e); });
        rt.on_accepted([&](const AcceptedProof&) { ++accepted; });
        check(rt.admit_device(d) == AddStatus::added, "heartbeat-mismatch admit");
        check(rt.start_epoch("hdr-hb") == BeginStatus::started, "heartbeat-mismatch epoch");
        poll_until(rt, [&] {
            return contains_event(events, "heartbeat_stale_rejected:gpu-hb:identity") &&
                   contains_event(events, "heartbeat_stale_rejected:gpu-hb:token") &&
                   contains_event(events, "heartbeat_stale_rejected:gpu-hb:attempt");
        });
        check(contains_event(events, "heartbeat_stale_rejected:gpu-hb:identity"),
              "genuine device identity mismatch was not classified");
        check(contains_event(events, "heartbeat_stale_rejected:gpu-hb:token"),
              "genuine token mismatch was not classified");
        check(contains_event(events, "heartbeat_stale_rejected:gpu-hb:attempt"),
              "genuine attempt mismatch was not classified");
        check(!contains_event(events, "heartbeat_late_epoch_ignored:gpu-hb"),
              "genuine heartbeat mismatches were classified as late epoch");
        check(accepted == 0, "mismatched heartbeat produced a candidate");
        check(rt.request_restart("gpu-hb", Authority::watchdog, "test") == RestartStatus::accepted,
              "heartbeat-mismatch restart request rejected");
        poll_until(rt, [&] {
            const auto st = rt.worker_status("gpu-hb");
            return st && st->attempt == 1 && st->handshake_complete && st->process_running;
        }, 3000);
        check(rt.worker_status("gpu-hb") && rt.worker_status("gpu-hb")->attempt == 1,
              "worker restart did not advance attempt");
        check(!contains_event(events, "worker_liveness_timeout") &&
              !contains_event(events, "worker_progress_timeout"),
              "heartbeat mismatch or restart triggered a watchdog timeout");
        rt.shutdown();
    }
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 64;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "pre-hello-heartbeat"};
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;
        cfg.state_path = tmp_dir / "pre_hello_heartbeat.state";
        cfg.heartbeat_timeout_ms = 5000;
        cfg.progress_timeout_ms = 5000;
        RuntimeSupervisor rt(cfg);
        std::vector<std::string> events;
        rt.on_event([&](std::string_view e) { events.emplace_back(e); });
        check(rt.admit_device(d) == AddStatus::added, "pre-hello admit");
        check(rt.start_epoch("hdr-prehello") == BeginStatus::started, "pre-hello epoch");
        poll_until(rt, [&] {
            return contains_event(events, "heartbeat_stale_rejected:gpu-hb:handshake");
        });
        check(contains_event(events, "heartbeat_stale_rejected:gpu-hb:handshake"),
              "pre-handshake heartbeat was not classified as a handshake failure");
        check(!contains_event(events, "heartbeat_late_epoch_ignored:gpu-hb"),
              "pre-handshake heartbeat was classified as late epoch");
        const auto st = rt.worker_status("gpu-hb");
        check(st && st->handshake_complete, "pre-hello worker did not complete handshake");
        rt.shutdown();
    }
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 64;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "late-epoch-stall"};
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;
        cfg.state_path = tmp_dir / "late_epoch_stall.state";
        cfg.heartbeat_timeout_ms = 150;
        cfg.progress_timeout_ms = 150;
        cfg.liveness_interval_ms = 30;
        RuntimeSupervisor rt(cfg);
        std::vector<std::string> events;
        rt.on_event([&](std::string_view e) { events.emplace_back(e); });
        check(rt.admit_device(d) == AddStatus::added, "late-epoch-stall admit");
        check(rt.start_epoch("hdr-stall-1") == BeginStatus::started, "late-epoch-stall epoch 1");
        poll_until(rt, [&] {
            const auto st = rt.worker_status("gpu-hb");
            return st && st->handshake_complete;
        });
        check(rt.start_epoch("hdr-stall-2") == BeginStatus::started, "late-epoch-stall epoch 2");
        poll_until(rt, [&] {
            const auto st = rt.worker_status("gpu-hb");
            return st && st->attempt >= 1;
        }, 3000);
        check(contains_event(events, "heartbeat_late_epoch_ignored:gpu-hb"),
              "late-epoch progress was not classified as expected late telemetry");
        check(contains_event(events, "worker_progress_timeout:gpu-hb"),
              "late-epoch heartbeats concealed a productive-health stall");
        check(!contains_event(events, "worker_liveness_timeout:gpu-hb"),
              "healthy liveness was misclassified during late-epoch stall");
        check(!contains_event(events, "heartbeat_stale_rejected:gpu-hb"),
              "expected late-epoch telemetry was classified as a genuine mismatch");
        rt.shutdown();
    }
}

void test_restart_restriction_lifecycle_c2(const std::string& mock_worker,
                                            const std::filesystem::path& tmp_dir) {
    const DeviceRecord d = [] {
        auto record = make_template("gpu-rl", "0000:03:00.0");
        record.uuid = "GPU-restart-life";
        return record;
    }();
    // Restart under multiple restrictions: coalesce, preserve and later release.
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 64;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "normal"};
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;
        cfg.heartbeat_timeout_ms = 160;
        cfg.progress_timeout_ms = 5000;
        cfg.liveness_interval_ms = 30;
        cfg.state_path = tmp_dir / "restart_restrictions.state";
        RuntimeSupervisor rt(cfg);
        std::vector<std::string> events;
        int accepted = 0;
        rt.on_event([&](std::string_view e) { events.emplace_back(e); });
        rt.on_accepted([&](const AcceptedProof&) { ++accepted; });
        check(rt.admit_device(d) == AddStatus::added, "restart-restriction admit");
        check(rt.start_epoch("hdr-rl") == BeginStatus::started, "restart-restriction epoch");
        poll_until(rt, [&] {
            const auto st = rt.worker_status("gpu-rl");
            return st && st->handshake_complete;
        });
        const auto old_pid = rt.worker_status("gpu-rl")->pid;
        check(rt.restrict_device("gpu-rl", Restriction::guardian_thermal), "restart guard apply");
        check(rt.restrict_device("gpu-rl", Restriction::operator_pause), "restart op apply");
        check(rt.restrict_device("gpu-rl", Restriction::pool_disconnect), "restart pool apply");
        check(rt.request_restart("gpu-rl", Authority::guardian, "thermal") == RestartStatus::accepted,
              "restart with restrictions rejected");
        check(rt.request_restart("gpu-rl", Authority::watchdog, "competing") == RestartStatus::coalesced,
              "restart authorities did not coalesce");
        const auto replacement_pid = rt.worker_status("gpu-rl")->pid;
        check(replacement_pid > 0 && replacement_pid != old_pid,
              "replacement worker missing after coalesced restart");
        poll_until(rt, [&] {
            const auto st = rt.worker_status("gpu-rl");
            return st && st->handshake_complete && st->pid == replacement_pid;
        });
        const auto accepted_at_restart = accepted;
        poll_until(rt, [] { return false; }, 360);
        const auto st = rt.worker_status("gpu-rl");
        check(st && st->process_running && st->pid == replacement_pid && st->attempt == 1 &&
              st->handshake_complete,
              "restarted paused worker was not healthy or was restarted again");
        check(rt.telemetry().paused == 1 && rt.telemetry().active == 0 &&
              !rt.supervisor().execution_permitted("gpu-rl"),
              "restart released an execution restriction");
        check(accepted == accepted_at_restart, "restarted paused worker published candidate");
        check(!contains_event(events, "worker_liveness_timeout") &&
              !contains_event(events, "worker_progress_timeout"),
              "healthy restarted/paused worker timed out");
        check(rt.release_restriction("gpu-rl", Restriction::guardian_thermal) &&
              !rt.supervisor().execution_permitted("gpu-rl"),
              "restart guardian release cleared operator/pool");
        check(rt.release_restriction("gpu-rl", Restriction::operator_pause) &&
              !rt.supervisor().execution_permitted("gpu-rl"),
              "restart operator release cleared pool");
        check(rt.release_restriction("gpu-rl", Restriction::pool_disconnect),
              "restart pool release failed");
        poll_until(rt, [&] { return accepted > accepted_at_restart; });
        check(accepted > accepted_at_restart, "restarted worker did not execute after releases");
        check(rt.worker_status("gpu-rl")->pid == replacement_pid &&
              rt.worker_status("gpu-rl")->attempt == 1,
              "worker restarted again after restriction release");
        rt.shutdown();
    }

    // Guardian recovery / operator resume must only release their own authority.
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 64;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "normal"};
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;
        cfg.heartbeat_timeout_ms = 300;
        cfg.progress_timeout_ms = 5000;
        cfg.state_path = tmp_dir / "authority_recovery.state";
        RuntimeSupervisor rt(cfg);
        check(rt.admit_device(d) == AddStatus::added, "authority-recovery admit");
        check(rt.start_epoch("hdr-rec") == BeginStatus::started, "authority-recovery epoch");
        poll_until(rt, [&] {
            const auto st = rt.worker_status("gpu-rl");
            return st && st->handshake_complete;
        });
        const auto pid = rt.worker_status("gpu-rl")->pid;
        check(rt.apply_guardian_gate("gpu-rl", {tst::supervisor::Action::pause, "thermal", 5}),
              "guardian pause");
        check(rt.pause_device("gpu-rl"), "operator pause");
        check(rt.apply_guardian_gate("gpu-rl", {tst::supervisor::Action::run, "cooled", 0}),
              "guardian recovery while operator paused");
        check(!rt.supervisor().execution_permitted("gpu-rl") &&
              rt.telemetry().paused == 1,
              "guardian recovery released operator pause");
        check(rt.resume_device("gpu-rl"), "operator resume");
        check(rt.supervisor().execution_permitted("gpu-rl") &&
              rt.worker_status("gpu-rl")->pid == pid,
              "guardian recovery + operator resume failed to restore execution");
        check(rt.pause_device("gpu-rl") && rt.apply_guardian_gate(
                  "gpu-rl", {tst::supervisor::Action::pause, "thermal2", 5}),
              "operator then guardian pause");
        check(rt.resume_device("gpu-rl") && !rt.supervisor().execution_permitted("gpu-rl"),
              "operator resume cleared guardian pause");
        check(rt.apply_guardian_gate("gpu-rl", {tst::supervisor::Action::run, "cooled2", 0}) &&
              rt.supervisor().execution_permitted("gpu-rl"),
              "guardian release did not restore execution after operator resume");
        rt.shutdown();
    }

    // A replacement attempt that dies before its hello must not wedge the
    // device in restart_pending; watchdog retry advances to the next attempt.
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 64;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "crash-once-before-hello"};
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;
        cfg.heartbeat_timeout_ms = 200;
        cfg.progress_timeout_ms = 5000;
        cfg.state_path = tmp_dir / "restart_before_hello.state";
        RuntimeSupervisor rt(cfg);
        int accepted = 0;
        rt.on_accepted([&](const AcceptedProof&) { ++accepted; });
        check(rt.admit_device(d) == AddStatus::added, "restart-before-hello admit");
        check(rt.start_epoch("hdr-bh") == BeginStatus::started, "restart-before-hello epoch");
        poll_until(rt, [&] {
            const auto st = rt.worker_status("gpu-rl");
            return st && st->handshake_complete;
        });
        poll_until(rt, [&] { return accepted >= 1; });
        const auto before = accepted;
        check(rt.request_restart("gpu-rl", Authority::watchdog, "test") == RestartStatus::accepted,
              "restart-before-hello initial restart");
        poll_until(rt, [&] {
            const auto st = rt.worker_status("gpu-rl");
            return st && st->attempt == 2 && st->handshake_complete && st->process_running;
        }, 3000);
        check(rt.worker_status("gpu-rl") && rt.worker_status("gpu-rl")->attempt == 2 &&
              rt.supervisor().execution_permitted("gpu-rl"),
              "failed replacement attempt wedged restart lifecycle");
        poll_until(rt, [&] { return accepted > before; });
        check(accepted > before, "retried replacement attempt did not execute");
        rt.shutdown();
    }

    // Disconnect/reconnect during restart, in both orderings.
    for (int order = 0; order < 2; ++order) {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 64;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "normal"};
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;
        cfg.heartbeat_timeout_ms = 150;
        cfg.progress_timeout_ms = 5000;
        cfg.state_path = tmp_dir / ("disconnect_restart_" + std::to_string(order) + ".state");
        RuntimeSupervisor rt(cfg);
        int accepted = 0;
        std::string last_header;
        rt.on_accepted([&](const AcceptedProof& p) {
            ++accepted;
            last_header = p.candidate.header_hash;
        });
        check(rt.admit_device(d) == AddStatus::added, "disconnect-restart admit");
        check(rt.start_epoch("hdr-dr") == BeginStatus::started, "disconnect-restart epoch");
        poll_until(rt, [&] {
            const auto st = rt.worker_status("gpu-rl");
            return st && st->handshake_complete;
        });
        const auto before = accepted;
        check(rt.restrict_device("gpu-rl", Restriction::pool_disconnect),
              "disconnect-restart pool apply");
        check(rt.request_restart("gpu-rl", Authority::watchdog, "restart") == RestartStatus::accepted,
              "disconnect-restart request");
        if (order == 0) {
            check(rt.release_restriction("gpu-rl", Restriction::pool_disconnect),
                  "disconnect-restart early reconnect");
            poll_until(rt, [&] { return accepted > before; });
            check(accepted > before && rt.supervisor().execution_permitted("gpu-rl"),
                  "reconnect before restart handshake did not restore execution");
        } else {
            poll_until(rt, [&] {
                const auto st = rt.worker_status("gpu-rl");
                return st && st->handshake_complete && st->attempt == 1;
            });
            check(!rt.supervisor().execution_permitted("gpu-rl"),
                  "restarted worker executed while pool disconnected");
            check(rt.release_restriction("gpu-rl", Restriction::pool_disconnect),
                  "disconnect-restart late reconnect");
            poll_until(rt, [&] { return accepted > before; });
            check(accepted > before && last_header == "hdr-dr",
                  "reconnect after restart handshake did not restore execution");
        }
        rt.shutdown();
    }
}

void test_quarantine_isolation_and_bounded_shutdown_c2(const std::string& mock_worker,
                                                        const std::filesystem::path& tmp_dir) {
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 64;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "normal"};
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;
        cfg.heartbeat_timeout_ms = 150;
        cfg.progress_timeout_ms = 5000;
        cfg.liveness_interval_ms = 30;
        cfg.state_path = tmp_dir / "quarantine_isolation.state";
        RuntimeSupervisor rt(cfg);
        auto d0 = make_template("gpu-q0", "0000:04:00.0");
        d0.uuid = "GPU-q0";
        auto d1 = make_template("gpu-q1", "0000:04:00.1");
        d1.uuid = "GPU-q1";
        int accepted0 = 0;
        rt.on_accepted([&](const AcceptedProof& p) {
            if (p.candidate.device_id == "gpu-q0") ++accepted0;
        });
        check(rt.admit_device(d0) == AddStatus::added && rt.admit_device(d1) == AddStatus::added,
              "quarantine isolation admit");
        check(rt.start_epoch("hdr-q1") == BeginStatus::started, "quarantine isolation epoch");
        poll_until(rt, [&] {
            const auto s0 = rt.worker_status("gpu-q0");
            const auto s1 = rt.worker_status("gpu-q1");
            return s0 && s1 && s0->handshake_complete && s1->handshake_complete;
        });
        const auto pid1 = rt.worker_status("gpu-q1")->pid;
        check(rt.quarantine_device("gpu-q0", "gpu_lost"), "quarantine gpu0");
        check(rt.running_workers() == 1 && rt.telemetry().quarantined == 1 &&
              rt.telemetry().active == 1,
              "quarantine interrupted healthy gpu1");
        check(!rt.supervisor().execution_permitted("gpu-q0") &&
              rt.supervisor().execution_permitted("gpu-q1"),
              "quarantine dominance/per-device permission wrong");
        check(!rt.release_restriction("gpu-q0", Restriction::guardian_thermal) &&
              !rt.release_restriction("gpu-q0", Restriction::operator_pause) &&
              !rt.release_restriction("gpu-q0", Restriction::pool_disconnect) &&
              !rt.release_restriction("gpu-q0", Restriction::quarantine),
              "quarantined device restriction could be released");
        check(rt.request_restart("gpu-q0", Authority::watchdog, "retry") == RestartStatus::not_active,
              "quarantined device restarted");
        check(rt.restrict_all(Restriction::pool_disconnect), "quarantine pool restrict all");
        check(!rt.supervisor().execution_permitted("gpu-q1"),
              "healthy gpu1 not paused by pool disconnect");
        check(rt.release_all(Restriction::pool_disconnect), "quarantine pool release all");
        check(rt.supervisor().execution_permitted("gpu-q1") &&
              rt.worker_status("gpu-q1")->pid == pid1,
              "reconnect resumed quarantined gpu0 or restarted healthy gpu1");
        check(!rt.supervisor().execution_permitted("gpu-q0"),
              "reconnect resumed quarantined gpu0");
        // New epoch must skip the quarantined device and preserve gpu1 ownership.
        check(rt.start_epoch("hdr-q2") == BeginStatus::started, "quarantine isolation epoch 2");
        poll_until(rt, [&] {
            const auto tel = rt.telemetry();
            return tel.epoch == 2 && tel.active == 1;
        });
        check(rt.telemetry().quarantined == 1 && rt.telemetry().active == 1,
              "new epoch silently resumed quarantined device");
        check(rt.running_workers() == 1 && rt.worker_status("gpu-q1")->pid == pid1,
              "new epoch created duplicate/unexpected workers");
        rt.shutdown();
        check(rt.running_workers() == 0, "shutdown left workers running");
    }

    // Graceful shutdown from relevant lifecycle states is bounded and dominant.
    const DeviceRecord ds = [] {
        auto record = make_template("gpu-sd", "0000:05:00.0");
        record.uuid = "GPU-shutdown";
        return record;
    }();
    for (int state = 0; state < 7; ++state) {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 64;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", state == 4 ? "hang" : "normal"};
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;
        cfg.grace_shutdown_ms = 120;
        cfg.heartbeat_timeout_ms = 300;
        cfg.progress_timeout_ms = 5000;
        cfg.state_path = tmp_dir / ("shutdown_state_" + std::to_string(state) + ".state");
        RuntimeSupervisor rt(cfg);
        check(rt.admit_device(ds) == AddStatus::added, "shutdown-state admit");
        if (state != 0) {
            check(rt.start_epoch("hdr-shutdown") == BeginStatus::started,
                  "shutdown-state epoch");
            poll_until(rt, [&] {
                const auto st = rt.worker_status("gpu-sd");
                return st && st->handshake_complete;
            });
        }
        if (state == 1) check(rt.pause_device("gpu-sd"), "shutdown-state pause");
        if (state == 2) {
            check(rt.pause_device("gpu-sd"), "shutdown-state pre-pause");
            check(rt.request_restart("gpu-sd", Authority::watchdog, "test") == RestartStatus::accepted,
                  "shutdown-state restart request");
        }
        if (state == 3) {
            check(rt.quarantine_device("gpu-sd", "test"), "shutdown-state quarantine");
        }
        if (state == 5) rt.end_epoch();
        if (state == 6) {
            check(rt.apply_guardian_gate("gpu-sd", {tst::supervisor::Action::pause, "thermal", 5}),
                  "shutdown-state guardian pause");
        }
        const auto start = std::chrono::steady_clock::now();
        rt.shutdown();
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();
        check(elapsed < 3000, "worker shutdown exceeded bounded budget");
        check(rt.running_workers() == 0, "graceful shutdown left worker process running");
        check(!rt.supervisor().execution_permitted("gpu-sd"),
              "shutdown left device permitted to execute");
        check(!rt.release_restriction("gpu-sd", Restriction::operator_pause) &&
              !rt.release_restriction("gpu-sd", Restriction::guardian_thermal) &&
              !rt.release_restriction("gpu-sd", Restriction::pool_disconnect) &&
              !rt.release_restriction("gpu-sd", Restriction::quarantine),
              "post-shutdown authority release succeeded");
        check(rt.request_restart("gpu-sd", Authority::watchdog, "after") == RestartStatus::not_active,
              "restart after shutdown was not rejected");
        check(rt.start_epoch("hdr-after-shutdown") == BeginStatus::invalid,
              "epoch start after shutdown was not rejected");
        rt.shutdown();
        check(rt.running_workers() == 0, "idempotent shutdown created workers");
    }
}

void test_recovery_persisted_restrictions_c2(const std::string& mock_worker,
                                             const std::filesystem::path& tmp_dir) {
    const DeviceRecord d = [] {
        auto record = make_template("gpu-rec", "0000:06:00.0");
        record.uuid = "GPU-recover";
        return record;
    }();
    const auto state_path = tmp_dir / "recover_restrictions.state";
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 64;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "normal"};
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;
        cfg.heartbeat_timeout_ms = 150;
        cfg.progress_timeout_ms = 5000;
        cfg.liveness_interval_ms = 30;
        cfg.state_path = state_path;
        RuntimeSupervisor rt(cfg);
        check(rt.admit_device(d) == AddStatus::added, "recover-restriction admit");
        check(rt.start_epoch("hdr-recover") == BeginStatus::started, "recover-restriction epoch");
        poll_until(rt, [&] {
            const auto st = rt.worker_status("gpu-rec");
            return st && st->handshake_complete;
        });
        check(rt.restrict_device("gpu-rec", Restriction::guardian_thermal), "recover guard");
        check(rt.restrict_device("gpu-rec", Restriction::operator_pause), "recover op");
        check(rt.restrict_device("gpu-rec", Restriction::pool_disconnect), "recover pool");
        rt.shutdown();
    }
    RuntimeConfig cfg;
    cfg.ownership.class_capacity = 64;
    cfg.worker_executable = mock_worker;
    cfg.worker_base_args = {"--mode", "normal"};
    cfg.verify_proofs = false;
    cfg.allow_unverified_mock = true;
    cfg.heartbeat_timeout_ms = 150;
    cfg.progress_timeout_ms = 5000;
    cfg.liveness_interval_ms = 30;
    cfg.state_path = state_path;
    std::unique_ptr<RuntimeSupervisor> recovered;
    std::size_t orphaned = 0;
    std::string err;
    check(RuntimeSupervisor::recover(cfg, recovered, orphaned, err),
          "recover with persisted restrictions failed");
    const RestrictionMask expected = restriction_bit(Restriction::guardian_thermal) |
        restriction_bit(Restriction::operator_pause) | restriction_bit(Restriction::pool_disconnect);
    check(recovered->supervisor().restrictions("gpu-rec") == expected,
          "recovery lost or changed persisted restrictions");
    check(!recovered->supervisor().execution_permitted("gpu-rec"),
          "recovered restricted device permitted execution");
    check(orphaned == 1 && recovered->telemetry().orphaned == 1,
          "recovered worker not marked orphaned");
    check(recovered->readmit_recovered_device(d) == AddStatus::added,
          "recovered restricted device readmission failed");
    check(recovered->supervisor().restrictions("gpu-rec") == expected,
          "readmission dropped persisted restrictions");
    check(!recovered->supervisor().execution_permitted("gpu-rec"),
          "readmitted restricted device permitted execution");
    int accepted = 0;
    recovered->on_accepted([&](const AcceptedProof&) { ++accepted; });
    poll_until(*recovered, [&] {
        const auto st = recovered->worker_status("gpu-rec");
        return st && st->handshake_complete;
    });
    const auto pid = recovered->worker_status("gpu-rec")->pid;
    poll_until(*recovered, [] { return false; }, 350);
    check(recovered->worker_status("gpu-rec")->pid == pid &&
          recovered->worker_status("gpu-rec")->attempt == 0,
          "recovered paused worker restarted during pause");
    check(recovered->running_workers() == 1 && accepted == 0,
          "recovered restricted worker ran or duplicated GPU worker");
    check(recovered->release_restriction("gpu-rec", Restriction::guardian_thermal) &&
          !recovered->supervisor().execution_permitted("gpu-rec"),
          "recovered guardian release cleared operator/pool");
    check(recovered->release_restriction("gpu-rec", Restriction::operator_pause) &&
          !recovered->supervisor().execution_permitted("gpu-rec"),
          "recovered operator release cleared pool");
    check(recovered->release_restriction("gpu-rec", Restriction::pool_disconnect),
          "recovered pool release failed");
    poll_until(*recovered, [&] { return accepted >= 1; });
    check(accepted >= 1 && recovered->running_workers() == 1,
          "recovered worker did not execute after restrictions released");
    recovered->shutdown();

    // Persisted quarantine remains dominant and prevents readmission.
    const auto qpath = tmp_dir / "recover_quarantine.state";
    RuntimeConfig qcfg = cfg;
    qcfg.state_path = qpath;
    {
        RuntimeSupervisor rt(qcfg);
        check(rt.admit_device(d) == AddStatus::added, "recover-quarantine admit");
        check(rt.quarantine_device("gpu-rec", "persisted"), "recover-quarantine quarantine");
        rt.shutdown();
    }
    std::unique_ptr<RuntimeSupervisor> qrec;
    orphaned = 0;
    check(RuntimeSupervisor::recover(qcfg, qrec, orphaned, err),
          "recover of quarantined state failed");
    check(qrec->telemetry().quarantined == 1 &&
          has_restriction(qrec->supervisor().restrictions("gpu-rec"), Restriction::quarantine),
          "persisted quarantine lost on recovery");
    check(qrec->readmit_recovered_device(d) == AddStatus::invalid,
          "quarantined device was silently readmitted");
    check(qrec->running_workers() == 0 &&
          !qrec->supervisor().execution_permitted("gpu-rec"),
          "recovered quarantined device executed");
    qrec->shutdown();
}

void test_graph_counters_identity_and_spawn_failure(
    const std::string& mock_worker, const std::string& fixture_path,
    const std::filesystem::path& tmp_dir) {
    // Graph counters accumulate per assignment without double-counting or
    // losing counts across worker restart.
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 64;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "normal"};
        cfg.state_path = tmp_dir / "restart_graphs.state";
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;
        RuntimeSupervisor rt(cfg);
        auto d = make_template("gpu-graphs", "0000:07:00.0");
        d.uuid = "GPU-graphs";
        check(rt.admit_device(d) == AddStatus::added, "graph restart admit");
        check(rt.start_epoch("hdr-graph") == BeginStatus::started, "graph restart epoch");
        poll_until(rt, [&] {
            const auto st = rt.worker_status("gpu-graphs");
            const auto tel = rt.telemetry();
            return st && st->handshake_complete && !tel.devices.empty() &&
                tel.devices[0].graphs >= 1;
        });
        auto tel = rt.telemetry();
        check(tel.aggregate_graphs == 1 && tel.aggregate_useful_graphs == 1,
              "first worker graphs not counted once");
        check(rt.request_restart("gpu-graphs", Authority::watchdog, "test") ==
                  RestartStatus::accepted, "graph restart request");
        poll_until(rt, [&] {
            const auto st = rt.worker_status("gpu-graphs");
            const auto current = rt.telemetry();
            return st && st->attempt >= 1 && st->handshake_complete &&
                !current.devices.empty() && current.devices[0].graphs >= 2;
        });
        tel = rt.telemetry();
        check(tel.aggregate_graphs == 2 && tel.aggregate_useful_graphs == 2 &&
              !tel.devices.empty() && tel.devices[0].graphs == 2 &&
              tel.devices[0].useful_graphs == 2,
              "restarted worker graph counter lost or double-counted");
        rt.shutdown();
    }

    // Same-header start_epoch must reject changed difficulty and persist the
    // exact pre_pow/difficulty for verified recovery.
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 4;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "normal", "--proof-file", fixture_path};
        cfg.state_path = tmp_dir / "epoch_identity.state";
        cfg.verify_proofs = true;
        RuntimeSupervisor rt(cfg);
        auto d = make_template("gpu-epoch", "0000:08:00.0");
        d.uuid = "GPU-epoch";
        check(rt.admit_device(d) == AddStatus::added, "epoch identity admit");
        const auto pre_pow = load_fixture_pre_pow(fixture_path);
        const auto hash = pre_pow_header_hash(pre_pow);
        const tst::c29s::Difficulty difficulty = tst::c29s::parse_difficulty("1");
        const tst::c29s::Difficulty changed = tst::c29s::parse_difficulty("2");
        check(rt.start_epoch(hash, pre_pow, difficulty) == BeginStatus::started,
              "epoch identity start");
        check(rt.start_epoch(hash, pre_pow, changed) == BeginStatus::invalid,
              "same-header changed difficulty accepted");
        check(rt.start_epoch(hash, pre_pow, difficulty) == BeginStatus::existing,
              "same-header identical identity rejected");
        rt.shutdown();

        RuntimeConfig recovered_cfg = cfg;
        std::unique_ptr<RuntimeSupervisor> recovered;
        std::size_t orphaned = 0;
        std::string error;
        const bool recovered_ok = RuntimeSupervisor::recover(
            recovered_cfg, recovered, orphaned, error);
        if (!recovered_ok) std::cerr << "recover error: " << error << '\n';
        check(recovered_ok, "epoch identity recovery failed");
        check(orphaned == 1, "epoch identity recovery orphan count");
        check(recovered->start_epoch(hash, pre_pow, difficulty) == BeginStatus::existing,
              "recovered epoch identity not restored");
        check(recovered->start_epoch(hash, pre_pow, changed) == BeginStatus::invalid,
              "recovered epoch accepted changed difficulty");
    }

    // A failed GPU spawn is isolated and quarantined; healthy sibling remains
    // admitted and supervised instead of silently inheriting the bad identity.
    {
        RuntimeConfig cfg;
        cfg.ownership.class_capacity = 8;
        cfg.worker_executable = mock_worker;
        cfg.worker_base_args = {"--mode", "normal"};
        cfg.state_path = tmp_dir / "spawn_failure.state";
        cfg.verify_proofs = false;
        cfg.allow_unverified_mock = true;
        RuntimeSupervisor rt(cfg);
        auto good = make_template("gpu-good", "0000:09:00.0");
        good.uuid = "GPU-good";
        auto unstable = make_template("gpu-unstable", "0000:0a:00.0");
        unstable.uuid.clear();
        check(rt.admit_device(good) == AddStatus::added, "spawn failure good admit");
        check(rt.admit_device(unstable) == AddStatus::added, "spawn failure unstable admit");
        check(rt.start_epoch("hdr-spawn-fail") == BeginStatus::started,
              "spawn failure epoch");
        const auto tel = rt.telemetry();
        check(tel.active == 1 && tel.quarantined == 1 && rt.running_workers() == 1,
              "spawn failure did not quarantine only the failed GPU");
        check(rt.supervisor().device_state("gpu-unstable") == DeviceState::quarantined,
              "unstable-identity GPU was not quarantined");
        const auto status = rt.worker_status("gpu-unstable");
        check(!status || !status->process_running,
              "unstable-identity GPU worker process running");
        rt.shutdown();
        check(rt.running_workers() == 0, "spawn failure shutdown leaked workers");
    }
}

// AUDIT-002 R-2: after a watchdog restart (attempt 1) the next epoch restarts
// assignments at attempt 0. Late heartbeats from the previous epoch carry the
// old attempt and must be classified as expected late telemetry, never as a
// genuine attempt mismatch, while liveness/progress semantics are unchanged.
void test_late_heartbeat_after_restart_c2(const std::string& mock_worker,
                                          const std::string& fixture_path,
                                          const std::filesystem::path& tmp_dir) {
    const auto pre1 = load_fixture_pre_pow(fixture_path);
    auto pre2 = pre1;
    pre2[0] ^= 0x77;
    auto d = make_template("gpu-rst", "0000:09:00.0");
    d.uuid = "GPU-rst";
    RuntimeConfig cfg;
    cfg.ownership.class_capacity = 4;
    cfg.worker_executable = mock_worker;
    cfg.worker_base_args = {"--mode", "previous-epoch-candidate", "--proof-file", fixture_path};
    cfg.verify_proofs = true;
    cfg.state_path = tmp_dir / "late_heartbeat_after_restart.state";
    cfg.heartbeat_timeout_ms = 5000;
    cfg.progress_timeout_ms = 5000;
    RuntimeSupervisor rt(cfg);
    std::vector<std::string> events;
    std::vector<std::pair<CandidateStatus, std::string>> rejections;
    int accepted = 0;
    rt.on_event([&](std::string_view e) { events.emplace_back(e); });
    rt.on_accepted([&](const AcceptedProof&) { ++accepted; });
    rt.on_rejected([&](const Candidate&, CandidateStatus status, std::string_view reason) {
        rejections.emplace_back(status, std::string(reason));
    });
    check(rt.admit_device(d) == AddStatus::added, "restart-late admit");
    check(rt.start_epoch(pre_pow_header_hash(pre1), pre1) == BeginStatus::started,
          "restart-late epoch 1");
    poll_until(rt, [&] {
        const auto st = rt.worker_status("gpu-rst");
        return st && st->handshake_complete;
    });
    check(rt.request_restart("gpu-rst", Authority::watchdog, "test") == RestartStatus::accepted,
          "restart-late restart request rejected");
    poll_until(rt, [&] {
        const auto st = rt.worker_status("gpu-rst");
        return st && st->attempt == 1 && st->handshake_complete && st->process_running;
    }, 3000);
    check(rt.worker_status("gpu-rst") && rt.worker_status("gpu-rst")->attempt == 1,
          "restart-late worker did not reach attempt 1");
    check(rt.start_epoch(pre_pow_header_hash(pre2), pre2) == BeginStatus::started,
          "restart-late epoch 2");
    poll_until(rt, [&] {
        return !rejections.empty() && contains_event(events, "heartbeat_late_epoch_ignored:gpu-rst");
    }, 3000);
    check(rt.worker_status("gpu-rst") && rt.worker_status("gpu-rst")->attempt == 0,
          "new epoch did not restart the assignment at attempt 0");
    check(contains_event(events, "heartbeat_late_epoch_ignored:gpu-rst"),
          "late heartbeat after restart was not classified as expected late telemetry");
    check(!contains_event(events, "heartbeat_stale_rejected:gpu-rst:attempt"),
          "late heartbeat after restart was misreported as a genuine attempt mismatch");
    bool late = false;
    for (const auto& [status, reason] : rejections)
        if (reason == "late_epoch" && status == CandidateStatus::stale) late = true;
    check(late, "previous-epoch candidate after restart was not classified late_epoch");
    check(accepted == 0, "previous-epoch candidate after restart was accepted");
    check(!contains_event(events, "worker_liveness_timeout") &&
          !contains_event(events, "worker_progress_timeout"),
          "late telemetry after restart triggered a watchdog timeout");
    rt.shutdown();
}

// AUDIT-002R1: deterministic coverage of the session's best-effort IPC drain
// during a rapid burst of pool job transitions. Worker telemetry is queued in
// the supervisor pipe (proven by the worker's sent-marker file, without
// polling) before the burst; the drain must process it between the first and
// second transition. Classification and stale-work safety are asserted first
// and hold with or without the drain; only the ordering depends on it.
void test_job_transition_drain_c2(const std::string& mock_worker,
                                  const std::string& fixture_path,
                                  const std::filesystem::path& tmp_dir) {
    using tst::constellation::session::apply_job_transition;
    const auto pre1 = load_fixture_pre_pow(fixture_path);
    auto pre2 = pre1;
    pre2[0] ^= 0x31;
    auto pre3 = pre1;
    pre3[0] ^= 0x32;
    const auto marker = tmp_dir / "drain_sent_marker";
    std::filesystem::remove(marker.string() + ".1");
    auto d = make_template("gpu-drain", "0000:0b:00.0");
    d.uuid = "GPU-drain";
    RuntimeConfig cfg;
    cfg.ownership.class_capacity = 4;
    cfg.worker_executable = mock_worker;
    cfg.worker_base_args = {"--mode", "queued-telemetry", "--proof-file", fixture_path,
                            "--sent-marker-file", marker.string()};
    cfg.verify_proofs = true;
    cfg.state_path = tmp_dir / "job_transition_drain.state";
    cfg.heartbeat_timeout_ms = 5000;
    cfg.progress_timeout_ms = 5000;
    RuntimeSupervisor rt(cfg);
    std::vector<std::string> events;
    int accepted = 0;
    rt.on_event([&](std::string_view e) { events.emplace_back(e); });
    rt.on_accepted([&](const AcceptedProof&) { ++accepted; });
    check(rt.admit_device(d) == AddStatus::added, "drain admit");
    check(rt.start_epoch(pre_pow_header_hash(pre1), pre1) == BeginStatus::started, "drain epoch 1");
    poll_until(rt, [&] {
        const auto st = rt.worker_status("gpu-drain");
        return st && st->handshake_complete;
    });
    // The epoch-1 heartbeat is now flushed into the pipe; never poll here.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!std::filesystem::exists(marker.string() + ".1") &&
           std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    check(std::filesystem::exists(marker.string() + ".1"),
          "drain worker did not queue epoch-1 telemetry");
    check(!contains_event(events, "heartbeat_late_epoch_ignored:gpu-drain"),
          "queued telemetry was consumed before the transition burst");

    std::uint64_t last_generation = 1;
    const auto drain = [&] { rt.poll_once(); };
    const auto transition = [&](std::uint64_t generation, const std::vector<std::uint8_t>& pre) {
        return apply_job_transition(generation, last_generation, [&] {
            events.push_back("TEST:apply:" + std::to_string(generation));
            check(rt.start_epoch(pre_pow_header_hash(pre), pre) == BeginStatus::started,
                  "drain burst epoch rejected");
        }, drain);
    };
    check(transition(2, pre2), "drain burst transition 2 not applied");
    check(transition(3, pre3), "drain burst transition 3 not applied");
    check(!transition(3, pre3) && last_generation == 3,
          "unchanged job generation was re-applied");
    poll_until(rt, [&] { return contains_event(events, "heartbeat_late_epoch_ignored:gpu-drain"); });

    // Correctness: independent of the drain.
    check(contains_event(events, "heartbeat_late_epoch_ignored:gpu-drain"),
          "queued pre-transition telemetry was not classified as expected late telemetry");
    check(!contains_event(events, "heartbeat_stale_rejected:gpu-drain"),
          "queued pre-transition telemetry was misreported as a genuine failure");
    check(accepted == 0, "drain burst accepted a candidate");
    check(!contains_event(events, "worker_liveness_timeout") &&
          !contains_event(events, "worker_progress_timeout"),
          "drain burst triggered a watchdog timeout");
    check(rt.running_workers() == 1, "drain burst lost the worker");

    // Drain: the queued telemetry is handled between the two transitions.
    const auto index_of = [&](std::string_view needle) {
        for (std::size_t i = 0; i < events.size(); ++i)
            if (events[i].find(needle) != std::string::npos) return static_cast<long>(i);
        return -1L;
    };
    const auto apply2 = index_of("TEST:apply:2");
    const auto apply3 = index_of("TEST:apply:3");
    const auto late = index_of("heartbeat_late_epoch_ignored:gpu-drain");
    check(apply2 >= 0 && late > apply2 && late < apply3,
          "best-effort drain did not process queued telemetry between rapid job transitions");
    rt.shutdown();
}

int main(int argc, char** argv) {
#ifdef _WIN32
    if (argc >= 2 && std::string_view(argv[1]) == "--crash-supervisor-helper") {
        if (argc < 5) return 2;
        return run_crash_supervisor_helper(argv[2], argv[3], argv[4]);
    }
#endif
    if (argc < 3) {
        std::cerr << "usage: tst-constellation-c2-tests <mock-worker> <mainnet-fixture>\n";
        return 2;
    }
    const std::string mock_worker = argv[1];
    const std::string fixture = argv[2];
    const auto tmp_dir = std::filesystem::temp_directory_path() / "tst-constellation-c2-test";
    std::filesystem::remove_all(tmp_dir);
    std::filesystem::create_directories(tmp_dir);

    test_c1_snapshot_enum_audit();
    test_uuid_selection();
    test_windows_env_and_quoting();
    test_strict_ipc_validation();
    test_ipc_and_atomic_persistence(tmp_dir);
    test_follow_up_canonical_cross_nonce_and_ledger_persistence(tmp_dir);
    test_follow_up_legacy_state_v1(tmp_dir);
    test_follow_up_header_binding_and_bypass_gate(mock_worker, fixture, tmp_dir);
    test_follow_up_state_directory_sync(tmp_dir);
    test_follow_up_verified_state_path_gate(mock_worker, fixture);
    test_real_worker_and_cpu_proof_verification(mock_worker, fixture, tmp_dir);
    test_adversarial_worker_modes(mock_worker, fixture, tmp_dir);
    test_restart_crash_recovery_and_orphans(mock_worker, tmp_dir);
    test_multi_epoch_idempotent_and_cursor(mock_worker);
    test_coalescing_hung_ipc_descendant_and_pid_reuse(mock_worker, tmp_dir);
    test_two_worker_guardian_isolation(mock_worker);
    test_guardian_observatory_and_passthrough(mock_worker, fixture, tmp_dir);
    test_follow_up_recovery_failures(mock_worker, tmp_dir);
    test_follow_up_spawn_intent_recovery(mock_worker, tmp_dir);
    test_follow_up_persistence_fail_closed(mock_worker, tmp_dir);
    test_follow_up_candidate_acceptance_persistence(mock_worker, fixture, tmp_dir);
    test_follow_up_failed_pause_and_epoch_resume(mock_worker);
    test_composable_restriction_authorities_c2(mock_worker, tmp_dir);
    test_heartbeat_and_progress_separation_c2(mock_worker, tmp_dir);
    test_late_epoch_and_rapid_transitions_c2(mock_worker, fixture, tmp_dir);
    test_late_heartbeat_after_restart_c2(mock_worker, fixture, tmp_dir);
    test_job_transition_drain_c2(mock_worker, fixture, tmp_dir);
    test_stale_candidate_fields_before_verification_c2(mock_worker, fixture, tmp_dir);
    test_heartbeat_mismatch_and_late_progress_c2(mock_worker, tmp_dir);
    test_restart_restriction_lifecycle_c2(mock_worker, tmp_dir);
    test_quarantine_isolation_and_bounded_shutdown_c2(mock_worker, tmp_dir);
    test_recovery_persisted_restrictions_c2(mock_worker, tmp_dir);
    test_graph_counters_identity_and_spawn_failure(mock_worker, fixture, tmp_dir);
#ifdef _WIN32
    test_windows_native_process_management(mock_worker, fixture, tmp_dir);
#endif

    std::filesystem::remove_all(tmp_dir);
    std::cout << "constellation-c2: " << g_assertions << " assertions passed\n";
    return 0;
}
