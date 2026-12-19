// SPDX-License-Identifier: GPL-3.0-or-later
// Test adapter only. The official verifier and included excerpts are unmodified.
#include "oracle.hpp"
#include <cstring>
#include <bit>
#include <limits>
#include <stdexcept>
#include "int-util.h"
#include "cuckaroo29s.h"

namespace official {
namespace crypto { struct alignas(8) hash { std::uint8_t data[32]; }; }
#include "difficulty64.inc"

using blobdata = std::string;
constexpr auto HF_VERSION_CUCKOO = 10;
constexpr auto HF_VERSION_NONCE8 = 11;
struct block_header {};
struct block : block_header {
    std::uint8_t major_version, minor_version;
    std::uint64_t timestamp;
    tst::c29s::Hash prev_id;
    std::uint64_t nonce8;
    // Test-supplied root and count stand in for get_tx_tree_hash and tx_hashes.
    crypto::hash supplied_root;
    struct { std::uint64_t count; std::uint64_t size() const { return count - 1; } } tx_hashes;
};
std::string t_serializable_object_to_blob(std::uint8_t v) { return {static_cast<char>(v)}; }
std::string t_serializable_object_to_blob(const block_header&) { throw std::logic_error("pre-Cuckaroo not tested"); }
crypto::hash get_tx_tree_hash(const block& b) { return b.supplied_root; }
namespace tools {
std::string get_varint_data(std::uint64_t count) {
    std::string out;
    while (count >= 128) { out.push_back(static_cast<char>((count & 127) | 128)); count >>= 7; }
    out.push_back(static_cast<char>(count)); return out;
}
}
#include "hashing_blob.inc"
} // namespace official

namespace oracle {
Keys keys(const Bytes& pre_pow, std::uint32_t nonce) {
    Bytes header = pre_pow;
    header.push_back(static_cast<std::uint8_t>(nonce >> 24));
    header.push_back(static_cast<std::uint8_t>(nonce >> 16));
    header.push_back(static_cast<std::uint8_t>(nonce >> 8));
    header.push_back(static_cast<std::uint8_t>(nonce));
    Cuckaroo29S ref;
    siphash_keys k{};
    ref.setheader(header.data(), static_cast<std::uint32_t>(header.size()), &k);
    return {k.k0, k.k1, k.k2, k.k3};
}
std::uint64_t edge(const Keys& keys, std::uint32_t index) {
    Cuckaroo29S ref;
    siphash_keys k{keys[0], keys[1], keys[2], keys[3]};
    std::uint64_t buffer[64]{};
    return ref.sipblock(&k, index, buffer);
}
int verify(const Bytes& pre_pow, std::uint32_t nonce, Proof proof, Hash& node_hash) {
    Cuckaroo29S ref;
    return ref.hash(pre_pow.data(), pre_pow.size(), nonce, proof.data(), node_hash.data());
}
bool difficulty64(const Hash& digest, std::uint64_t difficulty) {
    official::crypto::hash raw{};
    const auto reversed = tst::c29s::node_hash(digest);
    std::memcpy(raw.data, reversed.data(), 32);
    return official::check_hash_64(raw, difficulty);
}
Bytes hashing_blob(const Header& h, const Hash& root, std::uint64_t count) {
    // Upstream appends native integer bytes; this oracle is valid on little-endian hosts.
    static_assert(std::endian::native == std::endian::little);
    official::block b{};
    b.major_version = h.major; b.minor_version = h.minor; b.timestamp = h.timestamp;
    b.prev_id = h.previous; b.nonce8 = h.nonce8;
    std::memcpy(b.supplied_root.data, root.data(), 32); b.tx_hashes.count = count;
    const auto bytes = official::get_block_hashing_blob(b);
    return {bytes.begin(), bytes.end()};
}
} // namespace oracle
