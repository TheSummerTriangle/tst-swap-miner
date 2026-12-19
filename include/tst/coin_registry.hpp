// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace tst {

enum class CoinId { xwp };

struct Algo {
    enum class Kernels { swap_cuckaroo29s };

    struct MemoryPlan {
        std::size_t reserve_mib;
        std::size_t min_12g_usable_mib;
        std::size_t min_8g_usable_mib;
        std::uint64_t native_workspace_limit;
    };

    std::string_view variant;
    unsigned edge_bits;
    unsigned cycle_length;
    Kernels kernels;
    MemoryPlan memory;
};

struct CoinRegistration {
    CoinId id;
    std::string_view name;
    Algo algo;
};

// The launcher consumes the same catalog without linking consensus or Stratum.
inline constexpr std::array coin_registry{
    CoinRegistration{CoinId::xwp, "xwp",
        {"Cuckaroo29s", 29, 32, Algo::Kernels::swap_cuckaroo29s, {512, 9216, 7168, 10ULL << 30}}},
};
inline constexpr const auto& default_coin = coin_registry.front();

template<class Char>
constexpr const CoinRegistration* find_coin(std::basic_string_view<Char> name) noexcept {
    for (const auto& entry : coin_registry) {
        if (std::equal(name.begin(), name.end(), entry.name.begin(), entry.name.end())) return &entry;
    }
    return nullptr;
}

constexpr const CoinRegistration* find_coin(CoinId id) noexcept {
    for (const auto& entry : coin_registry) {
        if (entry.id == id) return &entry;
    }
    return nullptr;
}

} // namespace tst
