// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/coin.hpp"

namespace tst {

const Coin& xwp_coin() noexcept {
    static constexpr Coin coin{
        c29s::max_pre_pow_bytes,
        c29s::derive_keys,
        c29s::validate_cycle,
        c29s::parse_difficulty,
        c29s::verify,
        [](Coin::ProofView edges) { return c29s::node_hash(c29s::cycle_hash(edges)); },
    };
    return coin;
}

} // namespace tst
