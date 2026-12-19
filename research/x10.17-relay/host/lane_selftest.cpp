// SPDX-License-Identifier: GPL-3.0-or-later
// K' host self-test (no GPU): runs keystone::Lane on recorded K20 hand-off dumps and
// checks the exact K50 result with the relay's own rp044 survivor digest (the digest
// D prints under X10_SURVIVOR_DIGEST), single-lane and with concurrent lanes.
//
// usage: lane_selftest DUMP0 DUMP128 [threads_per_lane] [pins0] [pins1] [pins2] [rounds]
//   pins default cpus:0-7 / cpus:8-15 / cpus:16-23 (the E2f contexts)
#include "keystone_engine.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using u32 = uint32_t;
using u64 = uint64_t;

static u64 mix64(u64 x) {
    x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ULL; x ^= x >> 33;
    return x;
}
// Identical to rp044_survivor_digest in swap_sm86.relay.cu.
static void rp044_digest(const u32* uv, u32 n, u64& s1, u64& s2) {
    s1 = s2 = 0;
    for (u32 i = 0; i < n; ++i) {
        const u64 m = mix64(((u64)uv[2 * (size_t)i] << 32) | uv[2 * (size_t)i + 1]);
        s1 += m;
        s2 ^= mix64(m + 0x9e3779b97f4a7c15ULL);
    }
}

struct Ref { u32 nonce, survivors; u64 s1, s2; };
// D (control_trc40_relay) traced survivor-digest lines, S3 block (PR #101).
static const Ref kRefs[2] = {
    {0, 765940, 0x487f92bdf1608111ULL, 0xba00e9e5b812b0a6ULL},
    {128, 761102, 0x09d4eba9db9878b6ULL, 0xbd8db4672f5d4029ULL},
};

static bool load(const char* path, std::vector<u32>& uv) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamsize n = f.tellg();
    if (n <= 0 || n % 8) return false;
    uv.resize((size_t)n / 4);
    f.seekg(0);
    return (bool)f.read((char*)uv.data(), n);
}

int main(int argc, char** argv) {
    if (argc < 3) { std::fprintf(stderr, "usage: lane_selftest DUMP0 DUMP128 [threads] [pins0] [pins1] [pins2] [rounds]\n"); return 2; }
    const int threads = argc > 3 ? std::atoi(argv[3]) : 8;
    const char* pins[3] = {argc > 4 ? argv[4] : "cpus:0-7", argc > 5 ? argv[5] : "cpus:8-15",
                           argc > 6 ? argv[6] : "cpus:16-23"};
    const int rounds = argc > 7 ? std::atoi(argv[7]) : 2;
    std::vector<u32> cut[2];
    for (int i = 0; i < 2; ++i)
        if (!load(argv[1 + i], cut[i])) { std::fprintf(stderr, "cannot read %s\n", argv[1 + i]); return 2; }
    int failures = 0;
    std::printf("ticks_per_ms %.1f\n", keystone::ticks_per_ms());
    if (const char* host = std::getenv("LANE_SELFTEST_HOST_CPUS"))
        std::printf("pin_current_thread(%s) %s\n", host, keystone::pin_current_thread(host) ? "ok" : "FAILED");

    // 1. single lane, both nonces
    {
        keystone::Lane lane(pins[0], threads, 20, 50);
        lane.reserve((u32)(cut[0].size() / 2));
        for (int i = 0; i < 2; ++i) {
            const u32 E = (u32)(cut[i].size() / 2);
            std::vector<u32> out((size_t)E * 2);
            u32 n = 0; keystone::LaneStats st; char err[256] = {0};
            const bool ok = lane.complete(cut[i].data(), E, out.data(), E, &n, &st, err, sizeof(err));
            u64 s1 = 0, s2 = 0;
            if (ok) rp044_digest(out.data(), n, s1, s2);
            const bool match = ok && n == kRefs[i].survivors && s1 == kRefs[i].s1 && s2 == kRefs[i].s2;
            failures += !match;
            std::printf("single nonce=%u E=%u ok=%d survivors=%u digest=%016llx %016llx %s wall_ms=%.1f core_ms=%.1f\n",
                        kRefs[i].nonce, E, ok, n, (unsigned long long)s1, (unsigned long long)s2,
                        match ? "MATCH" : "MISMATCH", st.wall_ms, st.core_ms);
        }
        // capacity guard: an output buffer one edge too small must fail loudly
        const u32 E = (u32)(cut[0].size() / 2);
        // One edge too small; a sentinel tail must stay untouched (nothing written past capacity).
        const u32 cap = kRefs[0].survivors - 1;
        std::vector<u32> small((size_t)cap * 2 + 64, 0xA5A5A5A5u);
        u32 n = 0; char err[256] = {0}; keystone::LaneStats st;
        const bool ok = lane.complete(cut[0].data(), E, small.data(), cap, &n, &st, err, sizeof(err));
        bool tail_intact = true;
        for (size_t k = (size_t)cap * 2; k < small.size(); ++k) tail_intact &= small[k] == 0xA5A5A5A5u;
        const bool pass = !ok && st.capacity_fault && tail_intact && n == 0;
        failures += !pass;
        std::printf("capacity-guard ok=%d capacity_fault=%d tail_intact=%d err=\"%s\" %s\n", ok,
                    st.capacity_fault, tail_intact, err, pass ? "PASS" : "FAIL");
        // Invalid cut: an endpoint outside the 29-bit node range must fail loudly.
        std::vector<u32> bad(cut[1].begin(), cut[1].begin() + 2 * 1000);
        bad[0] = 0xFFFFFFFFu;
        std::vector<u32> out2(2 * 1000);
        u32 n2 = 0; char err2[256] = {0};
        const bool ok2 = lane.complete(bad.data(), 1000, out2.data(), 1000, &n2, nullptr, err2, sizeof(err2));
        const bool pass2 = !ok2 && n2 == 0;
        failures += !pass2;
        std::printf("invalid-cut ok=%d survivors=%u err=\"%s\" %s\n", ok2, n2, err2, pass2 ? "PASS" : "FAIL");
    }

    // 2. three concurrent lanes (independent engines, disjoint pin sets)
    std::vector<int> fails(3, 0);
    std::vector<std::thread> ts;
    for (int l = 0; l < 3; ++l) {
        ts.emplace_back([&, l] {
            keystone::Lane lane(pins[l], threads, 20, 50);
            for (int r = 0; r < rounds; ++r) {
                const int i = (l + r) & 1;
                const u32 E = (u32)(cut[i].size() / 2);
                std::vector<u32> out((size_t)E * 2);
                u32 n = 0; keystone::LaneStats st; char err[256] = {0};
                const bool ok = lane.complete(cut[i].data(), E, out.data(), E, &n, &st, err, sizeof(err));
                u64 s1 = 0, s2 = 0;
                if (ok) rp044_digest(out.data(), n, s1, s2);
                const bool match = ok && n == kRefs[i].survivors && s1 == kRefs[i].s1 && s2 == kRefs[i].s2;
                fails[l] += !match;
                std::printf("lane=%d round=%d nonce=%u survivors=%u %s wall_ms=%.1f core_ms=%.1f\n", l, r,
                            kRefs[i].nonce, n, match ? "MATCH" : "MISMATCH", st.wall_ms, st.core_ms);
            }
        });
    }
    for (auto& t : ts) t.join();
    for (int f : fails) failures += f;
    std::printf("lane_selftest %s (%d failures)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
