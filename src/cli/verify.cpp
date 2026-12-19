// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/coin.hpp"
#include <exception>
#include <iostream>
#include <map>
#include <stdexcept>

int main(int argc, char** argv) {
    using namespace tst::c29s;
    const auto& coin = tst::xwp_coin();
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << "Offline Swap Cuckaroo29s proof verifier\n"
                     "Usage: tst-verify --pre-pow HEX --nonce DEC --proof E0,E1,...,E31 [--difficulty DEC]\n"
                     "Difficulty defaults to 1. Exit: 0 valid, 1 invalid proof/target, 2 invalid input.\n"
                     "This verifies a supplied job/proof, not an entire block or chain.\n"
                     "Phase 1A: full-size authoritative positive fixture validation is pending.\n";
        return 0;
    }
    try {
        std::map<std::string_view, std::string_view> options;
        for (int i = 1; i < argc; i += 2) {
            const std::string_view key(argv[i]);
            if (key != "--pre-pow" && key != "--nonce" && key != "--proof" && key != "--difficulty")
                throw std::invalid_argument("unknown option");
            if (i + 1 == argc || !options.emplace(key, argv[i + 1]).second)
                throw std::invalid_argument("missing value or duplicate option");
        }
        for (auto key : {"--pre-pow", "--nonce", "--proof"})
            if (!options.contains(key)) throw std::invalid_argument("required option missing; use --help");
        if (options.at("--pre-pow").size() > 2 * coin.max_pre_pow_bytes)
            throw std::invalid_argument("pre_pow exceeds safe input length");
        if (options.at("--proof").size() > 32 * 11)
            throw std::invalid_argument("proof input too long");
        const auto pre_pow = parse_hex(options.at("--pre-pow"));
        const auto nonce = parse_u32(options.at("--nonce"));
        const auto edges = parse_proof(options.at("--proof"));
        const auto difficulty = options.contains("--difficulty") ? coin.parse_difficulty(options.at("--difficulty")) : tst::Coin::Difficulty{};
        const auto result = coin.verify_share(pre_pow, nonce, edges, difficulty);
        std::cout << describe(result.error) << '\n';
        if (result.error == Error::ok || result.error == Error::insufficient_difficulty)
            std::cout << "cycle_digest=" << hex(result.cycle_digest) << '\n';
        return result ? 0 : 1;
    } catch (const std::exception& e) {
        std::cerr << "input error: " << e.what() << '\n';
        return 2;
    }
}
