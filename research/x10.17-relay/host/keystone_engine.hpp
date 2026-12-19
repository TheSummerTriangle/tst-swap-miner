// SPDX-License-Identifier: GPL-3.0-or-later
// K' (K20 hand-off) in-process Keystone completion: public API of keystone_engine.cpp.
// One Lane = one completion context (its own engine buffers and CPU pin set). Lanes
// are independent and may run concurrently on different threads; one Lane must not
// be used by two threads at once. The API passes no C++ library types across the
// boundary (the miner TU is compiled by nvcc, the engine TU by the host compiler).
#pragma once
#include <cstddef>
#include <cstdint>

namespace keystone {

struct LaneStats {
    uint32_t E = 0, survivors = 0, nU = 0, nV = 0;
    double wall_ms = 0, core_ms = 0;     // core: calling thread + every engine worker
    uint64_t core_ticks = 0;
    double rename_ms = 0, seed_ms = 0, peel_ms = 0, compact_ms = 0;
    bool capacity_fault = false;         // survivors would exceed out_cap
};

// Ticks-to-ms rate used for core_ms (Windows: calibrated TSC; elsewhere 1e6 ns/ms).
double ticks_per_ms();

// Sets the calling thread's affinity to a CPU list such as "24-30" or "cpus:24-30".
bool pin_current_thread(const char* cpus);

class Lane {
public:
    // pin: Keystone pin mode, e.g. "cpus:0-7" (or nullptr/"none"); threads: engine
    // threads (8 in E2f); K/T: half-round range (cut after K, exact result at T;
    // production schedule alternates U/V).
    Lane(const char* pin, int threads, uint32_t K, uint32_t T);
    ~Lane();
    Lane(const Lane&) = delete;
    Lane& operator=(const Lane&) = delete;
    // Sizes and pre-faults the per-run arrays for cuts of up to E edges.
    void reserve(uint32_t E);
    // uv: interleaved (u,v) cut of E edges. Writes the exact round-T survivors, in input
    // order, interleaved into out_uv (capacity out_cap edges). Returns false (with a
    // message in err) on an invalid cut or if the survivors would exceed out_cap; in
    // that case nothing is written past out_cap.
    bool complete(const uint32_t* uv, uint32_t E, uint32_t* out_uv, uint32_t out_cap,
                  uint32_t* survivors, LaneStats* st, char* err, size_t err_len);

private:
    struct Impl;
    Impl* impl_;
};

}  // namespace keystone
