// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/cuda.hpp"
#include "cuda_fake_driver.hpp"
#include <functional>
#include <iostream>
#include <map>
#include <utility>

using namespace tst::cuda;
using tst::cuda::testing::FakeDriver;
namespace {
unsigned checks = 0;
void check(bool value, const char* message) {
    ++checks; if (!value) throw std::runtime_error(message);
}
template<class F> void rejects(ErrorCode code, F operation) {
    try { operation(); } catch (const Error& error) {
        check(error.code() == code, "wrong CUDA error category"); return;
    }
    throw std::runtime_error("expected CUDA failure missing");
}
void detection() {
    FakeDriver fake;
    const auto devices = detect(fake);
    check(devices.size() == 2 && devices[1].ordinal == 1, "device enumeration");
    check(devices[0].compute_major == 8 && devices[0].compute_minor == 6 &&
          devices[0].total_memory_bytes == 2048 && devices[0].warp_size == 32 &&
          devices[0].max_threads_per_block == 1024 && devices[0].multiprocessors == 4 &&
          devices[0].name == "synthetic-device", "capabilities lost");
    check(fake.retained == 0 && fake.allocations == 0, "detection acquired resources");
    fake.count = 0; check(detect(fake).empty(), "no-device discovery");
    fake.count = -1; rejects(ErrorCode::driver, [&] { detect(fake); });
    fake.init_error = true;
    rejects(ErrorCode::driver, [&] { detect(fake); });
    std::stop_source stop; stop.request_stop();
    const auto before = fake.initialized;
    rejects(ErrorCode::cancelled, [&] { detect(fake, stop.get_token()); });
    check(before == fake.initialized, "cancelled discovery initialized driver");
    if (!native_built()) rejects(ErrorCode::not_built, [] { native_driver(); });
}
void resources() {
    auto fake = std::make_shared<FakeDriver>();
    auto cleanup = std::make_shared<CleanupStatus>();
    Buffer surviving;
    {
        Session session(fake, 1, {512, 256}, {}, cleanup);
        check(session.device().ordinal == 1 && fake->current == 77, "session device/current context");
        check(session.memory().free_bytes == 1024 && fake->current == 77, "VRAM query/context restore");
        auto a = session.allocate(256);
        check(a && a.size() == 256 && fake->blocks.size() == 1, "allocation ownership");
        auto b = session.allocate(128);
        const auto address = a.address();
        b = std::move(a);
        check(!a && a.size() == 0 && b.address() == address && fake->blocks.size() == 1,
              "move assignment leaked/double-owned resource");
        surviving = std::move(b);
        check(!b && surviving.size() == 256, "move construction/assignment ownership");
        check(fake->current == 77 && fake->pushes == fake->pops && fake->released == 0, "context stack imbalance");
    }
    check(fake->released == 0 && surviving, "context released before last buffer");
    surviving = Buffer{};
    check(fake->blocks.empty() && fake->frees == 2 && fake->released == 1,
          "buffer/context teardown");
    check(cleanup->failures.load() == 0 && fake->current == 77, "healthy cleanup reported failure");
    {
        Session session(fake, 0, {512, 0});
        auto a = session.allocate(128);
        Buffer moved(std::move(a));
        check(!a && moved.size() == 128, "move constructor");
    }
    check(fake->blocks.empty() && fake->retained == fake->released, "repeat resource lifecycle");
}
void memory_limits() {
    auto fake = std::make_shared<FakeDriver>();
    Session session(fake, 0, {512, 256});
    rejects(ErrorCode::invalid_request, [&] { session.allocate(0); });
    rejects(ErrorCode::memory_limit, [&] { session.allocate(513); });
    check(fake->allocations == 0 && fake->queries == 0, "invalid request touched GPU memory");
    auto first = session.allocate(400);
    rejects(ErrorCode::memory_limit, [&] { session.allocate(113); });
    check(fake->allocations == 1, "outstanding allocation budget ignored");
    first = Buffer{};
    auto exact = session.allocate(512);
    check(exact.size() == 512, "exact budget boundary rejected");
    exact = Buffer{};
    fake->vram.free_bytes = 255;
    rejects(ErrorCode::memory_limit, [&] { session.allocate(1); });
    fake->vram.free_bytes = 256;
    rejects(ErrorCode::memory_limit, [&] { session.allocate(1); });
    fake->vram.free_bytes = 257;
    { auto edge = session.allocate(1); check(edge.size() == 1, "exact reserve boundary rejected"); }
    fake->vram.free_bytes = 4096;
    rejects(ErrorCode::driver, [&] { session.memory(); });
    fake->vram.free_bytes = 1024; fake->alloc_error = true;
    rejects(ErrorCode::memory_limit, [&] { session.allocate(128); });
    check(fake->blocks.empty() && fake->pushes == fake->pops, "allocation failure leaked scope");
    fake->alloc_error = false; fake->null_alloc = true;
    rejects(ErrorCode::driver, [&] { session.allocate(128); });
    fake->null_alloc = false;
    { auto a = session.allocate(512); check(a.size() == 512, "failed allocation consumed budget"); }
    fake->memory_error = true;
    rejects(ErrorCode::driver, [&] { session.memory(); });
    check(fake->current == 77 && fake->pushes == fake->pops, "query failure failed context restoration");
}
void failures_and_cancellation() {
    auto fake = std::make_shared<FakeDriver>();
    rejects(ErrorCode::invalid_request, [&] { Session s(nullptr, 0); });
    rejects(ErrorCode::invalid_device, [&] { Session s(fake, -1); });
    rejects(ErrorCode::invalid_device, [&] { Session s(fake, 2); });
    rejects(ErrorCode::invalid_request, [&] { Session s(fake, 0, {0, 0}); });
    rejects(ErrorCode::invalid_request, [&] { Session s(fake, 0, {}, {}, nullptr); });
    check(fake->retained == 0, "invalid session retained context");
    fake->retain_error = true;
    rejects(ErrorCode::driver, [&] { Session s(fake, 0); });
    check(fake->released == 0, "failed retain released an unowned context");
    fake->retain_error = false; fake->null_context = true;
    rejects(ErrorCode::driver, [&] { Session s(fake, 0); });
    fake->null_context = false;
    std::stop_source cancelled; cancelled.request_stop();
    rejects(ErrorCode::cancelled, [&] { Session s(fake, 0, {}, cancelled.get_token()); });
    check(fake->retained == 0, "pre-cancel retained resources");
    std::stop_source during_retain;
    fake->on_retain = [&] { during_retain.request_stop(); };
    rejects(ErrorCode::cancelled, [&] { Session s(fake, 0, {}, during_retain.get_token()); });
    check(fake->retained == fake->released, "cancelled retain leaked context");
    fake->on_retain = {};
    {
        Session session(fake, 0, {512, 256});
        rejects(ErrorCode::cancelled, [&] { session.memory(cancelled.get_token()); });
        rejects(ErrorCode::cancelled, [&] { session.allocate(128, cancelled.get_token()); });
        check(fake->queries == 0 && fake->allocations == 0, "pre-cancel did work");
        std::stop_source query;
        fake->on_query = [&] { query.request_stop(); };
        rejects(ErrorCode::cancelled, [&] { session.allocate(128, query.get_token()); });
        check(fake->allocations == 0, "cancel after query allocated");
        fake->on_query = {};
        std::stop_source allocation;
        fake->on_allocate = [&] { allocation.request_stop(); };
        rejects(ErrorCode::cancelled, [&] { session.allocate(128, allocation.get_token()); });
        check(fake->blocks.empty() && fake->frees == 1 && fake->current == 77, "cancel rollback leak");
        fake->on_allocate = {};
        { auto b = session.allocate(512); check(b.size() == 512, "cancel rollback charged budget"); }
        fake->push_error = true;
        const auto pops = fake->pops;
        rejects(ErrorCode::driver, [&] { session.memory(); });
        check(fake->pops == pops, "failed push popped somebody else's context");
        fake->push_error = false;
    }
    check(fake->retained == fake->released && fake->pushes == fake->pops, "failure/cancel teardown imbalance");
    auto cleanup = std::make_shared<CleanupStatus>();
    {
        Session session(fake, 0, {512, 0}, {}, cleanup);
        { auto b = session.allocate(512); fake->free_error = 700; }
        check(cleanup->failures.load() == 1 && cleanup->last_native_error.load() == 700,
              "free failure hidden");
        rejects(ErrorCode::driver, [&] { session.allocate(1); });
        rejects(ErrorCode::driver, [&] { session.memory(); });
        fake->release_error = 999;
    }
    check(cleanup->failures.load() == 2 && cleanup->last_native_error.load() == 999, "release failure hidden");
    fake = std::make_shared<FakeDriver>();
    cleanup = std::make_shared<CleanupStatus>();
    {
        Session session(fake, 0, {}, {}, cleanup);
        fake->pop_error = 201; session.memory();
        check(cleanup->failures.load() == 1, "pop failure hidden");
        rejects(ErrorCode::driver, [&] { session.memory(); });
    }
    check(fake->retained == fake->released, "pop failure prevented context release");
}
void skeleton() {
    CudaSolver concrete;
    tst::solver::Solver& solver = concrete;
    check(solver.name() == "cuda-dense-cuckaroo29s", "solver interface identity");
    check(solver.memory_required({29}, {}) > 6ULL*1024*1024*1024, "full-size plan understated");
    check(solver.memory_required({10}, {}) < 8*1024*1024, "reduced plan exceeds default budget");
    const auto job = tst::solver::synthetic_job(1, 2);
    if (!native_built()) rejects(ErrorCode::not_built, [&] { solver.solve(job); });
    std::stop_source stop; stop.request_stop();
    const auto result = solver.solve(job, {}, stop.get_token());
    check(result.status == tst::solver::Status::cancelled && result.candidates.empty() &&
          result.statistics.graphs_started == 0 && result.statistics.graphs_completed == 0 &&
          result.statistics.workspace_peak_bytes == 0, "skeleton fabricated work or ignored cancellation");
    const Error error(ErrorCode::driver, "synthetic failure", 700);
    check(error.native_code() == 700 && describe(error.code()) == "driver-error", "typed error detail");
    check(classify_cuda_status(2) == ErrorCode::memory_limit &&
          classify_cuda_status(35) == ErrorCode::kernels_unavailable &&
          classify_cuda_status(36) == ErrorCode::driver &&
          classify_cuda_status(46) == ErrorCode::driver &&
          classify_cuda_status(100) == ErrorCode::no_device &&
          classify_cuda_status(101) == ErrorCode::invalid_device &&
          classify_cuda_status(209) == ErrorCode::kernels_unavailable &&
          classify_cuda_status(218) == ErrorCode::kernels_unavailable &&
          classify_cuda_status(222) == ErrorCode::kernels_unavailable &&
          classify_cuda_status(223) == ErrorCode::kernels_unavailable &&
          classify_cuda_status(709) == ErrorCode::driver &&
          classify_cuda_status(719) == ErrorCode::driver &&
          classify_cuda_status(999) == ErrorCode::driver,
          "CUDA numeric status classification wrong");
    check(cuda_status_guidance(36).find("newer NVIDIA driver") != std::string_view::npos &&
          cuda_status_guidance(209).find("native cubin") != std::string_view::npos &&
          cuda_status_guidance(209).find("PTX") != std::string_view::npos &&
          cuda_status_guidance(222).find("PTX JIT") != std::string_view::npos &&
          cuda_status_guidance(709).find("context") != std::string_view::npos &&
          cuda_status_guidance(719).find("launch") != std::string_view::npos &&
          cuda_status_guidance(100).find("no CUDA device") != std::string_view::npos &&
          cuda_status_guidance(999).empty(),
          "CUDA status guidance missing or misleading");
}
}
int main() {
    try {
        detection(); resources(); memory_limits(); failures_and_cancellation(); skeleton();
        std::cout << checks << " CUDA interface assertions passed (fake driver only; no GPU validation)\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
