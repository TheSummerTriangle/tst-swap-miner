// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
// Cuckaroo block/leaf-peeling foundation: (c) 2013-2020 John Tromp;
// CUDA mean solver: (c) 2018-2020 Jiri Vadura (photon) and John Tromp.
// GPL-2.0-or-later alternative selected; see third_party/README.md.
#pragma once
#include <cstdint>
#ifdef __CUDACC__
#define TST_HD __host__ __device__
#else
#define TST_HD
#endif
namespace tst::cuda::algorithm {
struct Keys { std::uint64_t s[4]; };
struct Edge { std::uint32_t u, v; };
struct Survivor { std::uint32_t u, v, id; };
static_assert(sizeof(Edge) == 8 && sizeof(Survivor) == 12);
TST_HD inline std::uint64_t rotate(std::uint64_t x, unsigned bits) {
    return (x << bits) | (x >> (64 - bits));
}
TST_HD inline void round(Keys& s) {
    s.s[0] += s.s[1]; s.s[2] += s.s[3];
    s.s[1] = rotate(s.s[1], 13); s.s[3] = rotate(s.s[3], 16);
    s.s[1] ^= s.s[0]; s.s[3] ^= s.s[2]; s.s[0] = rotate(s.s[0], 32);
    s.s[2] += s.s[1]; s.s[0] += s.s[3];
    s.s[1] = rotate(s.s[1], 17); s.s[3] = rotate(s.s[3], 21); // Swap, NOT GGM3's 25
    s.s[1] ^= s.s[2]; s.s[3] ^= s.s[0]; s.s[2] = rotate(s.s[2], 32);
}
TST_HD inline std::uint64_t advance(Keys& state, std::uint64_t edge) {
    state.s[3] ^= edge; round(state); round(state);
    state.s[0] ^= edge; state.s[2] ^= 255;
    round(state); round(state); round(state); round(state);
    return state.s[0] ^ state.s[1] ^ state.s[2] ^ state.s[3];
}
// Caller provides 64 output slots, aligned first edge, and mask=(1<<bits)-1.
// State is chained across all 64 inputs. Output 63 is NOT XORed with itself.
TST_HD inline void generate_block(Keys state, std::uint32_t first, std::uint32_t mask, Edge* output) {
    std::uint64_t last = 0;
    for (unsigned i = 0; i < 64; ++i) {
        last = advance(state, std::uint64_t{first} + i);
        output[i] = {static_cast<std::uint32_t>(last), static_cast<std::uint32_t>(last >> 32)};
    }
    for (unsigned i = 0; i < 63; ++i) {
        output[i].u ^= static_cast<std::uint32_t>(last);
        output[i].v ^= static_cast<std::uint32_t>(last >> 32);
    }
    for (unsigned i = 0; i < 64; ++i) { output[i].u &= mask; output[i].v &= mask; }
}
TST_HD inline std::uint32_t endpoint(Edge edge, unsigned side) { return side ? edge.v : edge.u; }
TST_HD inline bool retain(std::uint32_t degree) { return degree >= 2; }
} // namespace tst::cuda::algorithm
#undef TST_HD
