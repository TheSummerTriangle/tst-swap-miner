// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
// Independent portable implementation of the Swap v3.4.1 consensus contract.
// Cycle rules/edge algorithm: John Tromp, Cuckaroo Cycle (see third_party/README.md).
#include "tst/cuckaroo29s.hpp"
#include "blake2.h"
#include "cycle.hpp"

#include <algorithm>
#include <bit>
#include <stdexcept>

namespace tst::c29s {
namespace {
void append_le(Bytes& out, std::uint64_t value, unsigned width) {
    for (unsigned i = 0; i < width; ++i) out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}
void append_varint(Bytes& out, std::uint64_t value) {
    do {
        auto b = static_cast<std::uint8_t>(value & 127);
        value >>= 7;
        out.push_back(static_cast<std::uint8_t>(b | (value ? 128 : 0)));
    } while (value);
}
std::uint64_t load_le(std::span<const std::uint8_t> bytes) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < bytes.size(); ++i) value |= std::uint64_t{bytes[i]} << (8 * i);
    return value;
}
void sipround(Keys& s) {
    s[0] += s[1]; s[2] += s[3];
    s[1] = std::rotl(s[1], 13); s[3] = std::rotl(s[3], 16);
    s[1] ^= s[0]; s[3] ^= s[2]; s[0] = std::rotl(s[0], 32);
    s[2] += s[1]; s[0] += s[3];
    s[1] = std::rotl(s[1], 17); s[3] = std::rotl(s[3], 21);
    s[1] ^= s[2]; s[3] ^= s[0]; s[2] = std::rotl(s[2], 32);
}
void check_encodable(std::span<const std::uint32_t> edges) {
    if (edges.size() != 32) throw std::invalid_argument("proof must contain exactly 32 edges");
    for (auto edge : edges)
        if (edge > edge_mask) throw std::invalid_argument("edge exceeds 29 bits");
}
void check_header(const Header& h) {
    if (h.major != 10 && h.major != 11)
        throw std::invalid_argument("only Swap header versions 10 and 11 are supported");
}
bool zero(const Difficulty& d) { return std::all_of(d.words.begin(), d.words.end(), [](auto w) { return w == 0; }); }
} // namespace

Hash blake2b256(std::span<const std::uint8_t> bytes) {
    Hash digest{};
    if (blake2b_1(digest.data(), digest.size(), bytes.data(), bytes.size(), nullptr, 0) != 0)
        throw std::runtime_error("BLAKE2b-256 failed");
    return digest;
}
Keys derive_keys(std::span<const std::uint8_t> pre_pow, std::uint32_t nonce) {
    if (pre_pow.size() > max_pre_pow_bytes) throw std::invalid_argument("pre_pow exceeds upstream safe input length");
    Bytes input(pre_pow.begin(), pre_pow.end());
    for (int shift = 24; shift >= 0; shift -= 8) input.push_back(static_cast<std::uint8_t>(nonce >> shift));
    const auto digest = blake2b256(input);
    Keys keys{};
    for (std::size_t i = 0; i < 4; ++i) keys[i] = load_le(std::span(digest).subspan(8 * i, 8));
    return keys;
}
std::array<std::uint64_t, 64> sipblock64(const Keys& keys, std::uint32_t first_edge) {
    if (first_edge & 63u) throw std::invalid_argument("SipHash block must start at a multiple of 64");
    auto state = keys;
    std::array<std::uint64_t, 64> output{};
    for (unsigned i = 0; i < 64; ++i) {
        const auto index = std::uint64_t{first_edge} + i;
        state[3] ^= index;
        sipround(state); sipround(state);
        state[0] ^= index; state[2] ^= 255;
        for (int r = 0; r < 4; ++r) sipround(state);
        output[i] = state[0] ^ state[1] ^ state[2] ^ state[3];
    }
    for (unsigned i = 0; i < 63; ++i) output[i] ^= output[63];
    return output;
}
std::uint64_t sipblock(const Keys& keys, std::uint32_t edge) {
    return sipblock64(keys, edge & ~63u)[edge & 63u];
}

Error validate_cycle(const Keys& keys, std::span<const std::uint32_t> edges) {
    if (edges.size() != 32) return Error::proof_size;
    std::array<std::uint32_t, 64> endpoints{};
    for (std::size_t i = 0; i < edges.size(); ++i) {
        if (edges[i] > edge_mask) return Error::edge_range;
        if (i && edges[i] <= edges[i - 1]) return Error::edge_order;
        const auto s = sipblock(keys, edges[i]);
        endpoints[2 * i] = static_cast<std::uint32_t>(s) & edge_mask;
        endpoints[2 * i + 1] = static_cast<std::uint32_t>(s >> 32) & edge_mask;
    }
    return detail::validate_endpoints(endpoints);
}
PackedProof pack_proof(std::span<const std::uint32_t> edges) {
    check_encodable(edges);
    PackedProof out{};
    std::size_t position = 0;
    for (auto edge : edges)
        for (unsigned bit = 0; bit < 29; ++bit, ++position)
            out[position / 8] |= static_cast<std::uint8_t>(((edge >> bit) & 1u) << (position % 8));
    return out;
}
Proof unpack_proof(const PackedProof& bytes) {
    Proof edges{};
    std::size_t position = 0;
    for (auto& edge : edges)
        for (unsigned bit = 0; bit < 29; ++bit, ++position)
            edge |= std::uint32_t{(bytes[position / 8] >> (position % 8)) & 1u} << bit;
    return edges;
}
Bytes encode_proof(std::span<const std::uint32_t> edges) {
    check_encodable(edges);
    Bytes out;
    out.reserve(128);
    for (auto edge : edges) append_le(out, edge, 4);
    return out;
}
Proof decode_proof(std::span<const std::uint8_t> bytes) {
    if (bytes.size() != 128) throw std::invalid_argument("serialized proof must be 128 bytes");
    Proof out{};
    for (std::size_t i = 0; i < 32; ++i) out[i] = static_cast<std::uint32_t>(load_le(bytes.subspan(4 * i, 4)));
    check_encodable(out);
    return out;
}
Hash cycle_hash(std::span<const std::uint32_t> edges) { return blake2b256(pack_proof(edges)); }
Hash node_hash(const Hash& digest) { Hash out{}; std::reverse_copy(digest.begin(), digest.end(), out.begin()); return out; }
bool meets_difficulty(const Hash& digest, const Difficulty& difficulty) {
    if (zero(difficulty)) return false; // invalid network/share difficulty
    // Official check_hash_64 rejects the all-ones invalid-proof sentinel explicitly.
    if (difficulty.words[2] == 0 && difficulty.words[3] == 0 &&
        std::all_of(digest.begin(), digest.end(), [](auto b) { return b == 255; })) return false;
    std::array<std::uint32_t, 8> h{};
    for (std::size_t i = 0; i < 8; ++i) {
        const auto offset = 28 - 4 * i;
        for (unsigned j = 0; j < 4; ++j) h[i] = (h[i] << 8) | digest[offset + j];
    }
    std::array<std::uint32_t, 12> product{};
    for (std::size_t i = 0; i < 8; ++i) {
        std::uint64_t carry = 0;
        for (std::size_t j = 0; j < 4; ++j) {
            const auto value = std::uint64_t{h[i]} * difficulty.words[j] + product[i + j] + carry;
            product[i + j] = static_cast<std::uint32_t>(value);
            carry = value >> 32;
        }
        product[i + 4] = static_cast<std::uint32_t>(carry);
    }
    return std::all_of(product.begin() + 8, product.end(), [](auto w) { return w == 0; });
}
Result verify(std::span<const std::uint8_t> pre_pow, std::uint32_t nonce,
              std::span<const std::uint32_t> edges, const Difficulty& difficulty) {
    if (pre_pow.size() > max_pre_pow_bytes) return {Error::header_length, {}};
    if (zero(difficulty)) return {Error::zero_difficulty, {}};
    const auto error = validate_cycle(derive_keys(pre_pow, nonce), edges);
    if (error != Error::ok) return {error, {}};
    const auto digest = cycle_hash(edges);
    return {meets_difficulty(digest, difficulty) ? Error::ok : Error::insufficient_difficulty, digest};
}
Bytes hashing_blob(const Header& header, const Hash& root, std::uint64_t count) {
    check_header(header);
    if (count == 0) throw std::invalid_argument("transaction count must include coinbase");
    Bytes out{header.major, header.minor};
    append_le(out, header.timestamp, 8);
    out.insert(out.end(), header.previous.begin(), header.previous.end());
    out.insert(out.end(), root.begin(), root.end());
    append_varint(out, count);
    if (header.major >= 11) append_le(out, header.nonce8, 8);
    return out;
}
Bytes serialize_block_header(const Header& h, std::uint32_t nonce, std::span<const std::uint32_t> edges) {
    check_header(h);
    const auto proof = encode_proof(edges);
    Bytes out;
    append_varint(out, h.major); append_varint(out, h.minor); append_varint(out, h.timestamp);
    out.insert(out.end(), h.previous.begin(), h.previous.end());
    if (h.major >= 11) append_le(out, h.nonce8, 8);
    append_le(out, nonce, 4);
    out.insert(out.end(), proof.begin(), proof.end());
    return out;
}
std::string_view describe(Error e) noexcept {
    switch (e) {
    case Error::ok: return "valid";
    case Error::header_length: return "pre_pow too long";
    case Error::proof_size: return "proof must contain 32 edges";
    case Error::edge_range: return "edge exceeds 29 bits";
    case Error::edge_order: return "edges must be strictly ascending";
    case Error::endpoints: return "endpoints do not match";
    case Error::branch: return "branch in cycle";
    case Error::dead_end: return "cycle dead end";
    case Error::short_cycle: return "cycle does not contain all 32 edges";
    case Error::zero_difficulty: return "difficulty must be positive";
    case Error::insufficient_difficulty: return "proof does not meet difficulty";
    }
    return "unknown error";
}
} // namespace tst::c29s
