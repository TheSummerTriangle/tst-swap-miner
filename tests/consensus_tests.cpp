// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "tst/cuckaroo29s.hpp"
#include "oracle.hpp"
#include "cycle.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <numeric>
#include <stdexcept>

using namespace tst::c29s;
namespace {
unsigned checks = 0;
void check(bool condition, const char* message) {
    ++checks;
    if (!condition) throw std::runtime_error(message);
}
template<class F> void rejects(F f) {
    bool threw = false;
    try { f(); } catch (const std::invalid_argument&) { threw = true; }
    check(threw, "malformed input accepted");
}
Error translated(int code) {
    switch (code) {
    case 0: return Error::ok;
    case 2: return Error::edge_range;
    case 3: return Error::edge_order;
    case 4: return Error::endpoints;
    case 5: return Error::branch;
    case 6: return Error::dead_end;
    case 7: return Error::short_cycle;
    default: throw std::runtime_error("unexpected oracle result");
    }
}
void compare(const Bytes& pre_pow, std::uint32_t nonce, const Proof& proof) {
    Hash upstream{};
    const auto status = oracle::verify(pre_pow, nonce, proof, upstream);
    const auto ours = verify(pre_pow, nonce, proof);
    check(ours.error == translated(status), "official cycle verifier mismatch");
    if (status == 0) check(node_hash(ours.cycle_digest) == upstream, "official cycle hash mismatch");
    else check(std::all_of(upstream.begin(), upstream.end(), [](auto b) { return b == 255; }), "official invalid sentinel changed");
}
void primitives() {
    check(hex(blake2b256({})) == "0e5751c026e543b2e8ab2eb06099daa1d1e5df47778f7787faab45cdf12fe3a8", "empty BLAKE2b KAT");
    const auto abc = parse_hex("616263");
    check(hex(blake2b256(abc)) == "bddd813c634239723171ef3fee98579b94964e3bb1cb3e427262c8c068d52319", "abc BLAKE2b KAT");
    Proof ascending{}; std::iota(ascending.begin(), ascending.end(), 0u);
    for (std::size_t size : {0u, 1u, 75u, 83u, 251u}) {
        Bytes pre_pow(size);
        for (std::size_t i = 0; i < size; ++i) pre_pow[i] = static_cast<std::uint8_t>(i);
        for (std::uint32_t nonce : {0u, 1u, 0x01020304u, 0xffffffffu}) {
            const auto keys = derive_keys(pre_pow, nonce);
            check(keys == oracle::keys(pre_pow, nonce), "official header/key derivation mismatch");
            for (auto edge : {0u, 1u, 62u, 63u, 64u, 65u, 127u, 128u, edge_mask})
                check(sipblock(keys, edge) == oracle::edge(keys, edge), "official block64 edge mismatch");
            compare(pre_pow, nonce, ascending);
            auto duplicate = ascending; duplicate[1] = duplicate[0]; compare(pre_pow, nonce, duplicate);
            auto reversed = ascending; std::reverse(reversed.begin(), reversed.end()); compare(pre_pow, nonce, reversed);
            auto range = ascending; range[31] = edge_mask + 1; compare(pre_pow, nonce, range);
        }
    }
    rejects([] { derive_keys(Bytes(252), 0); });
    check(verify(Bytes(252), 0, ascending).error == Error::header_length, "header length guard");
    for (std::size_t size : {0u, 1u, 31u, 33u, 42u})
        check(verify({}, 0, std::vector<std::uint32_t>(size)).error == Error::proof_size, "cycle size accepted");
}
void encodings() {
    Proof p{};
    for (unsigned i = 0; i < 32; ++i) p[i] = i * 1234567;
    p[31] = edge_mask;
    check(unpack_proof(pack_proof(p)) == p, "packed proof roundtrip");
    check(decode_proof(encode_proof(p)) == p, "serialized proof roundtrip");
    p.fill(edge_mask); const auto allbits = pack_proof(p);
    check(std::all_of(allbits.begin(), allbits.end(), [](auto b) { return b == 255; }), "29-bit packing boundary");
    p.fill(0); p[0] = 1; p[1] = 1;
    const auto packed = pack_proof(p);
    check(packed[0] == 1 && packed[3] == 32, "proof bit order");
    check(encode_proof(p)[4] == 1, "raw proof endian");
    rejects([] { decode_proof(Bytes(127)); });
    rejects([] { pack_proof(std::vector<std::uint32_t>(42)); });
    p[0] = edge_mask + 1; rejects([&] { pack_proof(p); });
    Header h{}; Hash root{};
    for (unsigned i = 0; i < 32; ++i) { h.previous[i] = static_cast<std::uint8_t>(i); root[i] = static_cast<std::uint8_t>(255 - i); }
    h.timestamp = 0x0102030405060708ULL; h.nonce8 = 0x8877665544332211ULL;
    for (auto version : {10, 11}) {
        h.major = static_cast<std::uint8_t>(version);
        for (auto count : {1ULL, 127ULL, 128ULL, 0xffffffffffffffffULL})
            check(hashing_blob(h, root, count) == oracle::hashing_blob(h, root, count), "official hashing serialization mismatch");
    }
    h.major = 11; h.minor = 128; h.timestamp = 128;
    p.fill(0);
    const auto raw = serialize_block_header(h, 0x01020304, p);
    check(hex(std::span(raw).first(5)) == "0b80018001", "block header varints");
    check(hex(std::span(raw).subspan(37, 12)) == "112233445566778804030201", "block header nonce encoding");
    h.major = 10; check(serialize_block_header(h, 0, p).size() == raw.size() - 8, "v10 nonce8 exclusion");
    rejects([&] { hashing_blob(h, root, 0); });
    h.major = 9; rejects([&] { hashing_blob(h, root, 1); });
}
void topology() {
    // Synthetic endpoint graphs exercise topology only; NOT Cuckaroo29s proof fixtures.
    std::array<std::uint32_t, 64> e{};
    for (unsigned i = 0; i < 16; ++i) {
        e[4 * i] = i; e[4 * i + 1] = i;
        e[4 * i + 2] = (i + 1) % 16; e[4 * i + 3] = i;
    }
    check(detail::validate_endpoints(e) == Error::ok, "synthetic full cycle");
    auto shorter = e;
    for (unsigned i = 0; i < 8; ++i) shorter[4 * i + 2] = (i + 1) % 8;
    shorter[62] = 8;
    check(detail::validate_endpoints(shorter) == Error::short_cycle, "synthetic disconnected cycles");
    auto branch = e; branch.fill(0);
    check(detail::validate_endpoints(branch) == Error::branch, "synthetic branch");
    auto dead = e; dead[0] = 32; dead[2] ^= 32;
    check(detail::validate_endpoints(dead) == Error::dead_end, "synthetic dead end with cancelling XOR");
    e[0] ^= 1; check(detail::validate_endpoints(e) == Error::endpoints, "endpoint XOR mismatch");
}
void arithmetic() {
    Hash digest{};
    for (std::uint64_t d : {1ULL, 2ULL, 3ULL, 0xffffffffULL, 0x100000000ULL, 0xffffffffffffffffULL}) {
        const Difficulty difficulty{{static_cast<std::uint32_t>(d), static_cast<std::uint32_t>(d >> 32), 0, 0}};
        for (unsigned n = 0; n < 32; ++n) {
            for (unsigned i = 0; i < 32; ++i) digest[i] = static_cast<std::uint8_t>(i * 71 + n * 37);
            digest[0] >>= n % 8;
            check(meets_difficulty(digest, difficulty) == oracle::difficulty64(digest, d), "official 64-bit target mismatch");
        }
    }
    digest.fill(255); check(!meets_difficulty(digest, {}), "invalid-proof sentinel accepted");
    check(!oracle::difficulty64(digest, 1), "official sentinel behavior changed");
    digest.fill(0); check(meets_difficulty(digest, parse_difficulty("340282366920938463463374607431768211455")), "zero hash target arithmetic");
    check(!meets_difficulty(digest, Difficulty{{0, 0, 0, 0}}), "zero difficulty accepted");
    rejects([] { parse_difficulty("340282366920938463463374607431768211456"); });
    for (auto input : {"", "0", "-1", "+1", "1.0", "1x"}) rejects([&] { parse_difficulty(input); });
    for (auto input : {"", "-1", "4294967296", "1x", " 1"}) rejects([&] { parse_u32(input); });
    for (auto input : {"f", "0x", " 00"}) rejects([&] { parse_hex(input); });
    rejects([] { parse_proof("1,"); });
    rejects([] { parse_proof("1,,2"); });
}
void positive_fixture(const char* filename, bool mainnet) {
    std::ifstream in(filename);
    if (!in) throw std::runtime_error(std::string("cannot open proof fixture ") + filename);
    std::string pre_pow, nonce, edges, difficulty;
    if (!std::getline(in, pre_pow) || !std::getline(in, nonce) || !std::getline(in, edges) || !std::getline(in, difficulty))
        throw std::runtime_error("positive fixture needs pre_pow, nonce, proof, difficulty on four lines");
    const auto bytes = parse_hex(pre_pow); const auto proof = parse_proof(edges); const auto n = parse_u32(nonce);
    check(proof.size() == 32, "positive fixture wrong length");
    Proof fixed{}; std::copy(proof.begin(), proof.end(), fixed.begin());
    compare(bytes, n, fixed);
    const auto result = verify(bytes, n, fixed, parse_difficulty(difficulty));
    check(bool(result), "positive fixture not valid");
    if (mainnet) {
        std::string pow_hash, serialized, miner_tx_hash;
        if (!std::getline(in, pow_hash) || !std::getline(in, serialized) || !std::getline(in, miner_tx_hash))
            throw std::runtime_error("mainnet fixture needs PoW hash, serialized header and miner transaction hash");
        check(hex(node_hash(result.cycle_digest)) == pow_hash, "mainnet node PoW hash mismatch");

        check(bytes.size() == 83 && bytes[0] == 11, "expected version 11 coinbase-only hashing blob");
        auto read_le64 = [&](std::size_t offset) {
            std::uint64_t value = 0;
            for (unsigned i = 0; i < 8; ++i) value |= std::uint64_t{bytes[offset + i]} << (8 * i);
            return value;
        };
        Header header{bytes[0], bytes[1], read_le64(2), {}, read_le64(75)};
        std::copy_n(bytes.begin() + 10, header.previous.size(), header.previous.begin());
        const auto tx_hash = parse_hex(miner_tx_hash);
        Hash root{};
        check(tx_hash.size() == root.size(), "wrong miner transaction hash size");
        std::copy(tx_hash.begin(), tx_hash.end(), root.begin());
        check(serialize_block_header(header, n, fixed) == parse_hex(serialized), "serialized mainnet header mismatch");
        check(hashing_blob(header, root, 1) == bytes, "mainnet hashing blob mismatch");
        check(oracle::hashing_blob(header, root, 1) == bytes, "official mainnet hashing blob mismatch");

        const auto keys = derive_keys(bytes, n);
        check(keys == oracle::keys(bytes, n), "mainnet graph key mismatch");
        for (const auto edge : fixed) {
            const auto outputs = sipblock64(keys, edge & ~63u);
            check(outputs[edge & 63u] == oracle::edge(keys, edge), "mainnet solver graph edge mismatch");
        }
        check(validate_cycle(keys, fixed) == Error::ok, "mainnet graph does not contain the exact cycle");
    }
    check(!verify(bytes, n ^ 1u, fixed), "wrong nonce accepted");
    auto bad = fixed; bad[0] ^= 1; check(!verify(bytes, n, bad), "mutated cycle accepted");
    check(verify(bytes, n, fixed, parse_difficulty("340282366920938463463374607431768211455")).error == Error::insufficient_difficulty,
          "impossible target accepted");
}
}
int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string_view(argv[1]) == "--hash") {
            std::cout << hex(blake2b256(parse_hex(argv[2]))) << '\n'; return 0;
        }
        if (argc == 4 && std::string_view(argv[1]) == "--difficulty") {
            const auto bytes = parse_hex(argv[2]);
            if (bytes.size() != 32) throw std::invalid_argument("hash must be 32 bytes");
            Hash digest{}; std::copy(bytes.begin(), bytes.end(), digest.begin());
            std::cout << meets_difficulty(digest, parse_difficulty(argv[3])) << '\n'; return 0;
        }
        if (argc == 3 && std::string_view(argv[1]) == "--synthetic-proof") {
            positive_fixture(argv[2], false);
            std::cout << "Synthetic full-size proof verified against official Swap code\n";
            return 0;
        }
        if (argc > 2 && std::string_view(argv[1]) == "--mainnet-fixtures") {
            for (int i = 2; i < argc; ++i) positive_fixture(argv[i], true);
            std::cout << "PASS: " << argc - 2 << " Swap mainnet blocks, " << checks << " assertions\n";
            return 0;
        }
        primitives(); encodings(); topology(); arithmetic();
        std::cout << "PASS: " << checks << " assertions; positive proof gate is a separate test\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
