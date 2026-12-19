// SPDX-License-Identifier: GPL-3.0-or-later
#include "selftest_fixtures.hpp"
#include "tst/cuckaroo29s.hpp"
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
unsigned checks = 0;
void check(bool ok, const char* why) { ++checks; if (!ok) throw std::runtime_error(why); }
std::vector<std::string> lines(const std::string& text) {
    std::vector<std::string> out;
    std::istringstream input(text);
    for (std::string line; std::getline(input, line);) out.push_back(line);
    return out;
}
}
int main(int argc, char** argv) {
    try {
        check(argc == 4, "expected three mainnet fixture paths");
        for (std::size_t index = 0; index < tst::selftest::fixture_texts.size(); ++index) {
            std::ifstream file(argv[1 + index]);
            std::stringstream buffer;
            buffer << file.rdbuf();
            check(buffer.str() == tst::selftest::fixture_texts[index],
                  "embedded fixture differs from the tracked file");
            const auto fields = lines(std::string(tst::selftest::fixture_texts[index]));
            check(fields.size() == 7, "fixture line count");
            const auto bytes = tst::c29s::parse_hex(fields[0]);
            const auto nonce = tst::c29s::parse_u32(fields[1]);
            const auto proof = tst::c29s::parse_proof(fields[2]);
            const auto difficulty = tst::c29s::parse_difficulty(fields[3]);
            tst::c29s::Proof fixed{};
            check(proof.size() == fixed.size(), "fixture proof size");
            std::copy(proof.begin(), proof.end(), fixed.begin());
            const auto result = tst::c29s::verify(bytes, nonce, fixed, difficulty);
            check(bool(result), "embedded mainnet fixture failed verification");
            check(tst::c29s::hex(tst::c29s::node_hash(result.cycle_digest)) == fields[4],
                  "embedded fixture PoW hash mismatch");
            check(tst::c29s::parse_hex(fields[5]).size() > 128, "fixture serialized header missing");
            check(tst::c29s::parse_hex(fields[6]).size() == 32, "fixture miner transaction hash size");
            auto mutated_nonce = fixed;
            check(!tst::c29s::verify(bytes, nonce ^ 1u, mutated_nonce, difficulty),
                  "mutated nonce accepted");
            mutated_nonce = fixed;
            mutated_nonce[0] ^= 1u;
            check(!tst::c29s::verify(bytes, nonce, mutated_nonce, difficulty),
                  "mutated edge accepted");
        }
        std::cout << "PASS: " << checks << " embedded mainnet fixture assertions\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
