// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tst::c29s {
using Bytes = std::vector<std::uint8_t>;
using Hash = std::array<std::uint8_t, 32>;
using Keys = std::array<std::uint64_t, 4>;
using Proof = std::array<std::uint32_t, 32>;
using PackedProof = std::array<std::uint8_t, 116>;
inline constexpr std::uint32_t edge_mask = (1u << 29) - 1;
inline constexpr std::size_t max_pre_pow_bytes = 251; // upstream's 255-byte scratch minus nonce

struct Difficulty {
    std::array<std::uint32_t, 4> words{1, 0, 0, 0}; // unsigned 128-bit, least significant first
};
enum class Error {
    ok, header_length, proof_size, edge_range, edge_order, endpoints,
    branch, dead_end, short_cycle, zero_difficulty, insufficient_difficulty
};
struct Result {
    Error error = Error::ok;
    Hash cycle_digest{}; // BLAKE2b-256 bytes (big-endian target integer)
    explicit operator bool() const noexcept { return error == Error::ok; }
};
struct Header {
    std::uint8_t major = 11;
    std::uint8_t minor = 11;
    std::uint64_t timestamp = 0;
    Hash previous{};
    std::uint64_t nonce8 = 0;
};

Hash blake2b256(std::span<const std::uint8_t> bytes);
Keys derive_keys(std::span<const std::uint8_t> pre_pow, std::uint32_t nonce);
// Compute all 64 outputs once for solver generation; first_edge must be aligned.
std::array<std::uint64_t, 64> sipblock64(const Keys& keys, std::uint32_t first_edge);
std::uint64_t sipblock(const Keys& keys, std::uint32_t edge);
Error validate_cycle(const Keys& keys, std::span<const std::uint32_t> edges);
PackedProof pack_proof(std::span<const std::uint32_t> edges);
Proof unpack_proof(const PackedProof& bytes);
Bytes encode_proof(std::span<const std::uint32_t> edges); // 128 bytes, u32 LE
Proof decode_proof(std::span<const std::uint8_t> bytes);
Hash cycle_hash(std::span<const std::uint32_t> edges);
Hash node_hash(const Hash& digest); // reversed bytes as returned by official hash()
bool meets_difficulty(const Hash& digest, const Difficulty& difficulty);
Result verify(std::span<const std::uint8_t> pre_pow, std::uint32_t nonce,
              std::span<const std::uint32_t> edges, const Difficulty& difficulty = {});

// These two encodings intentionally differ. root/count are supplied, not calculated.
Bytes hashing_blob(const Header& header, const Hash& transaction_tree_root,
                   std::uint64_t transaction_count);
Bytes serialize_block_header(const Header& header, std::uint32_t nonce,
                             std::span<const std::uint32_t> edges);

Bytes parse_hex(std::string_view text);
std::string hex(std::span<const std::uint8_t> bytes);
std::uint32_t parse_u32(std::string_view decimal);
Difficulty parse_difficulty(std::string_view decimal);
std::vector<std::uint32_t> parse_proof(std::string_view comma_separated);
std::string_view describe(Error error) noexcept;
} // namespace tst::c29s
