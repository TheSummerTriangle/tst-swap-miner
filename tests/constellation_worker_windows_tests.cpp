// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/constellation_c2.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace tst::constellation;
using namespace tst::constellation::c2;

int g_assertions = 0;

void check(bool condition, const char* message) {
    ++g_assertions;
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

struct WorkerHarness {
    WorkerProcess process;
    std::string device_id = "cuda:GPU-47505502-0000-0000-0000-000000000000";
    std::string uuid = "GPU-47505502-0000-0000-0000-000000000000";
    std::string pci = "0000:02:00.0";
    std::string token = "token-test";

    bool spawn(const std::string& executable, const std::string& pre_pow_hex,
               const std::string& expected_uuid, const std::string& expected_pci,
               const std::string& visible_devices) {
        ProcessLaunch launch;
        launch.executable = executable;
        launch.args = {
            "--constellation-worker", "--worker-layout", "standard",
            "--device-id", device_id, "--device-uuid", uuid,
            "--device-pci", pci, "--worker-token", token,
            "--attempt", "2", "--cpu-workers", "1",
            "--device-layout", "standard", "--liveness-interval-ms", "50"
        };
        launch.env["TST_FAKE_WORKER_EXPECT_UUID"] = expected_uuid;
        launch.env["TST_FAKE_WORKER_EXPECT_PCI"] = expected_pci;
        launch.env["CUDA_VISIBLE_DEVICES"] = visible_devices;
        std::string error;
        return WorkerProcess::spawn(launch, process, error);
    }

    std::vector<IpcMessage> read_frames(unsigned timeout_ms) {
        std::vector<IpcMessage> frames;
        const auto deadline = std::chrono::steady_clock::now() +
            std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            std::vector<std::string> lines;
            bool eof = false;
            if (!process.read_lines(lines, eof)) return frames;
            for (const auto& line : lines) {
                IpcMessage message;
                std::string error;
                if (decode_ipc(line, message, error)) frames.push_back(std::move(message));
            }
            if (eof) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return frames;
    }

    IpcMessage wait_for(IpcKind kind, unsigned timeout_ms) {
        const auto deadline = std::chrono::steady_clock::now() +
            std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            auto frames = read_frames(50);
            for (auto& frame : frames)
                if (frame.kind == kind) return frame;
        }
        return {};
    }

    int wait_exit(unsigned timeout_ms) {
        const auto deadline = std::chrono::steady_clock::now() +
            std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            if (const auto code = process.poll_exit()) return *code;
            std::vector<std::string> lines;
            bool eof = false;
            (void)process.read_lines(lines, eof);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return -1;
    }
};

IpcMessage make_assign(const WorkerHarness& h, const std::string& pre_pow_hex,
                       const std::string& token) {
    IpcMessage assign;
    assign.kind = IpcKind::assign;
    assign.device_id = h.device_id;
    assign.worker_token = token;
    assign.header_hash = "header-fixture";
    assign.pre_pow_hex = pre_pow_hex;
    assign.epoch = 1;
    assign.job_generation = 1;
    assign.attempt = 2;
    assign.first = 1;
    assign.stride = 5;
    assign.limit = 1000;
    assign.next_nonce = 1;
    return assign;
}

void test_positive_worker_ipc(const std::string& worker, const std::string& pre_pow_hex) {
    WorkerHarness h;
    check(h.spawn(worker, pre_pow_hex, h.uuid, h.pci, h.uuid), "spawn fake worker");
    const auto hello = h.wait_for(IpcKind::hello, 3000);
    check(hello.kind == IpcKind::hello && hello.device_id == h.device_id &&
          hello.uuid == h.uuid && hello.worker_token == h.token &&
          hello.attempt == 2 && hello.pid > 0, "worker hello frame");

    check(h.process.write_line(encode_ipc(make_assign(h, pre_pow_hex, h.token))),
          "send assign");
    IpcMessage heartbeat;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto frame = h.wait_for(IpcKind::heartbeat, 100);
        if (frame.kind == IpcKind::heartbeat) {
            heartbeat = frame;
            break;
        }
    }
    check(heartbeat.kind == IpcKind::heartbeat && heartbeat.worker_token == h.token &&
          heartbeat.epoch == 1 && heartbeat.attempt == 2 &&
          heartbeat.graphs_completed >= 1 && heartbeat.next_nonce == 6,
          "worker heartbeat and cursor progression");

    IpcMessage stale_pause;
    stale_pause.kind = IpcKind::pause;
    stale_pause.device_id = h.device_id;
    stale_pause.worker_token = "stale-token";
    check(h.process.write_line(encode_ipc(stale_pause)), "send stale pause");
    IpcMessage pause;
    pause.kind = IpcKind::pause;
    pause.device_id = h.device_id;
    pause.worker_token = h.token;
    check(h.process.write_line(encode_ipc(pause)), "send pause");
    // Drain frames queued before pause took effect, then verify only liveness.
    (void)h.read_frames(120);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    (void)h.read_frames(100);
    const auto paused_frames = h.read_frames(300);
    bool saw_liveness = false;
    for (const auto& frame : paused_frames) {
        check(frame.kind == IpcKind::liveness,
              "paused worker emitted progress or candidate frame");
        check(frame.device_id == h.device_id && frame.worker_token == h.token,
              "paused liveness identity");
        saw_liveness = true;
    }
    check(saw_liveness, "paused worker stopped liveness reporting");

    IpcMessage resume;
    resume.kind = IpcKind::resume;
    resume.device_id = h.device_id;
    resume.worker_token = h.token;
    check(h.process.write_line(encode_ipc(resume)), "send resume");
    IpcMessage resumed;
    const auto resume_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < resume_deadline) {
        const auto frame = h.wait_for(IpcKind::heartbeat, 100);
        if (frame.kind == IpcKind::heartbeat) {
            resumed = frame;
            break;
        }
    }
    check(resumed.kind == IpcKind::heartbeat && resumed.next_nonce >= 11,
          "worker resumed cursor progression");

    check(h.process.write_line("{bad json"), "send malformed frame");
    check(!h.process.write_line(std::string(kMaxIpcFrameBytes + 1, 'x')),
          "oversized frame rejected before write");

    IpcMessage stop;
    stop.kind = IpcKind::stop;
    stop.device_id = h.device_id;
    stop.worker_token = h.token;
    check(h.process.write_line(encode_ipc(stop)), "send stop");
    check(h.wait_exit(3000) == 0, "worker stopped cleanly");
    h.process.terminate(200);
    check(!h.process.running(), "terminated worker not running");
}

void test_worker_identity_and_token_failures(const std::string& worker,
                                             const std::string& pre_pow_hex) {
    {
        WorkerHarness h;
        check(h.spawn(worker, pre_pow_hex, "GPU-other", h.pci, h.uuid),
              "spawn UUID-mismatch worker");
        const auto fault = h.wait_for(IpcKind::fault, 3000);
        check(fault.kind == IpcKind::fault && fault.code == "device_identity_mismatch" &&
              fault.device_id == h.device_id && fault.worker_token == h.token,
              "worker UUID mismatch fault");
        check(h.wait_exit(3000) != 0, "worker UUID mismatch exit code");
    }
    {
        WorkerHarness h;
        check(h.spawn(worker, pre_pow_hex, h.uuid, "0000:01:00.0", h.uuid),
              "spawn PCI-mismatch worker");
        const auto fault = h.wait_for(IpcKind::fault, 3000);
        check(fault.kind == IpcKind::fault && fault.code == "device_identity_mismatch",
              "worker PCI mismatch fault");
        check(h.wait_exit(3000) != 0, "worker PCI mismatch exit code");
    }
    {
        WorkerHarness h;
        check(h.spawn(worker, pre_pow_hex, h.uuid, h.pci, "GPU-other"),
              "spawn visibility-mismatch worker");
        const auto fault = h.wait_for(IpcKind::fault, 3000);
        check(fault.kind == IpcKind::fault && fault.code == "device_identity_mismatch" &&
              fault.message.find("isolation") != std::string::npos,
              "worker CUDA_VISIBLE_DEVICES isolation fault");
        check(h.wait_exit(3000) != 0, "worker visibility mismatch exit code");
    }
    {
        WorkerHarness h;
        check(h.spawn(worker, pre_pow_hex, h.uuid, h.pci, h.uuid),
              "spawn assign-mismatch worker");
        const auto hello = h.wait_for(IpcKind::hello, 3000);
        check(hello.kind == IpcKind::hello, "assign-mismatch hello");
        check(h.process.write_line(encode_ipc(make_assign(h, pre_pow_hex, "wrong-token"))),
              "send mismatched assign");
        const auto fault = h.wait_for(IpcKind::fault, 3000);
        check(fault.kind == IpcKind::fault && fault.code == "assign_identity_mismatch",
              "assignment token mismatch fault");
        check(h.wait_exit(3000) != 0, "assignment token mismatch exit code");
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "usage: tst-constellation-worker-windows-tests <fake-worker> <fixture>\n";
        return 2;
    }
    std::ifstream fixture(tst::constellation::c2::path_from_utf8(argv[2]));
    std::string pre_pow_hex;
    if (!std::getline(fixture, pre_pow_hex) || pre_pow_hex.empty()) {
        std::cerr << "cannot read fixture pre_pow\n";
        return 2;
    }
    test_positive_worker_ipc(argv[1], pre_pow_hex);
    test_worker_identity_and_token_failures(argv[1], pre_pow_hex);
    std::cout << "constellation-worker-windows: " << g_assertions
              << " assertions passed\n";
    return 0;
}
