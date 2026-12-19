// SPDX-License-Identifier: GPL-3.0-or-later
// Internal graph-topology check; not a GPU proof submission interface.
#pragma once
#include "tst/cuckaroo29s.hpp"
namespace tst::c29s::detail {
inline Error validate_endpoints(const std::array<std::uint32_t, 64>& endpoints) {
    std::uint32_t xor_u = 0, xor_v = 0;
    for (unsigned i = 0; i < 32; ++i) { xor_u ^= endpoints[2 * i]; xor_v ^= endpoints[2 * i + 1]; }
    if (xor_u || xor_v) return Error::endpoints;
    unsigned cursor = 0, traversed = 0;
    do {
        unsigned match = cursor;
        for (unsigned k = (cursor + 2) % 64; k != cursor; k = (k + 2) % 64) {
            if (endpoints[k] == endpoints[cursor]) {
                if (match != cursor) return Error::branch;
                match = k;
            }
        }
        if (match == cursor) return Error::dead_end;
        cursor = match ^ 1u;
        ++traversed;
    } while (cursor != 0);
    return traversed == 32 ? Error::ok : Error::short_cycle;
}
}
