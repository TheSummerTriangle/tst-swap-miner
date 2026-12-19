// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once

#include "tst/cuckaroo29s.hpp"

namespace tst {

// The host interface retains the existing value and error representation.
// The relay and device code keep their native Cuckaroo29s entry points.
struct Coin {
    using HeaderView = std::span<const std::uint8_t>;
    using ProofView = std::span<const std::uint32_t>;
    using Keys = c29s::Keys;
    using Difficulty = c29s::Difficulty;
    using Verification = c29s::Result;
    using Error = c29s::Error;
    using Hash = c29s::Hash;

    std::size_t max_pre_pow_bytes;
    Keys (*derive_keys)(HeaderView, std::uint32_t nonce);
    Error (*verify_cycle)(const Keys&, ProofView);
    Difficulty (*parse_difficulty)(std::string_view);
    Verification (*verify_share)(HeaderView, std::uint32_t nonce, ProofView, const Difficulty&);
    Hash (*node_proof_hash)(ProofView);
};

const Coin& xwp_coin() noexcept;

} // namespace tst
