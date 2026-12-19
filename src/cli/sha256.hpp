// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace tst::crypto {

// Small, dependency-free SHA-256 used only for local package-integrity checks.
class Sha256 {
public:
    Sha256();
    void update(const void* data, std::size_t size);
    void update(std::string_view text) { update(text.data(), text.size()); }
    std::array<std::uint8_t, 32> finish();
    std::string finish_hex();

private:
    void block(const std::uint8_t* data);
    std::array<std::uint32_t, 8> state_{};
    std::array<std::uint8_t, 64> buffer_{};
    std::size_t buffered_ = 0;
    std::uint64_t length_ = 0;
    bool finished_ = false;
};

// Computes the SHA-256 of a regular file. Returns an empty string on failure.
std::string file_sha256(const std::filesystem::path& path, std::string& error);

} // namespace tst::crypto
