// SPDX-License-Identifier: GPL-3.0-or-later
// Test-only adapter for an EXPLICITLY REDUCED official verifier build.
// Only EDGEBITS changes in the generated upstream .cpp; no mainnet acceptance claim.
#include "tst/cuckaroo29s.hpp"
#include "cuckaroo29s.h"
#include <algorithm>
extern "C" int TST_REDUCED_VERIFY(const std::uint8_t* pre_pow, std::size_t length,
                                 std::uint32_t nonce, const std::uint32_t* edges) {
    Cuckaroo29S reference;
    auto proof = tst::c29s::Proof{};
    std::copy_n(edges, 32, proof.begin());
    tst::c29s::Hash ignored_digest{}; // Upstream packing stays 29-bit; NOT a reduced target hash.
    return reference.hash(pre_pow, length, nonce, proof.data(), ignored_digest.data());
}
