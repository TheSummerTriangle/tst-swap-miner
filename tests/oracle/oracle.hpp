// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "tst/cuckaroo29s.hpp"
namespace oracle {
using namespace tst::c29s;
Keys keys(const Bytes& pre_pow, std::uint32_t nonce);
std::uint64_t edge(const Keys& keys, std::uint32_t index);
int verify(const Bytes& pre_pow, std::uint32_t nonce, Proof proof, Hash& node_hash);
bool difficulty64(const Hash& digest, std::uint64_t difficulty);
Bytes hashing_blob(const Header& header, const Hash& root, std::uint64_t count);
}
