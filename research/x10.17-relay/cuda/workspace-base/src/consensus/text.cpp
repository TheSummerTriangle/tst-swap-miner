// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/cuckaroo29s.hpp"
#include <charconv>
#include <stdexcept>

namespace tst::c29s {
Bytes parse_hex(std::string_view text) {
    if (text.size() % 2) throw std::invalid_argument("hex must have even length");
    auto digit = [](char c) -> unsigned {
        if (c >= '0' && c <= '9') return static_cast<unsigned>(c - '0');
        if (c >= 'a' && c <= 'f') return static_cast<unsigned>(c - 'a' + 10);
        if (c >= 'A' && c <= 'F') return static_cast<unsigned>(c - 'A' + 10);
        throw std::invalid_argument("invalid hexadecimal digit");
    };
    Bytes bytes;
    bytes.reserve(text.size() / 2);
    for (std::size_t i = 0; i < text.size(); i += 2)
        bytes.push_back(static_cast<std::uint8_t>((digit(text[i]) << 4) | digit(text[i + 1])));
    return bytes;
}
std::string hex(std::span<const std::uint8_t> bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (auto b : bytes) { out.push_back(digits[b >> 4]); out.push_back(digits[b & 15]); }
    return out;
}
std::uint32_t parse_u32(std::string_view text) {
    std::uint32_t value{};
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || ec != std::errc{} || end != text.data() + text.size())
        throw std::invalid_argument("expected an unsigned 32-bit decimal integer");
    return value;
}
Difficulty parse_difficulty(std::string_view text) {
    Difficulty d{{0, 0, 0, 0}};
    if (text.empty() || text.size() > 39) throw std::invalid_argument("expected a positive 128-bit decimal difficulty");
    for (char c : text) {
        if (c < '0' || c > '9') throw std::invalid_argument("invalid difficulty digit");
        std::uint64_t carry = static_cast<unsigned>(c - '0');
        for (auto& word : d.words) {
            const auto next = std::uint64_t{word} * 10 + carry;
            word = static_cast<std::uint32_t>(next); carry = next >> 32;
        }
        if (carry) throw std::invalid_argument("difficulty exceeds 128 bits");
    }
    if (d.words == std::array<std::uint32_t, 4>{}) throw std::invalid_argument("difficulty must be positive");
    return d;
}
std::vector<std::uint32_t> parse_proof(std::string_view text) {
    std::vector<std::uint32_t> proof;
    if (text.empty()) return proof;
    while (true) {
        const auto comma = text.find(',');
        proof.push_back(parse_u32(text.substr(0, comma)));
        if (proof.size() > 32) throw std::invalid_argument("proof has more than 32 edges");
        if (comma == std::string_view::npos) return proof;
        text.remove_prefix(comma + 1);
    }
}
} // namespace tst::c29s
