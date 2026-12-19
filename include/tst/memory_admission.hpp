// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once
#include "tst/coin_registry.hpp"
#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string_view>

namespace tst::memory {

using Mib = std::uint64_t;

enum class LayoutPreference { auto_select, layout_8g, layout_12g };

inline constexpr std::string_view layout_name(LayoutPreference layout) noexcept {
    switch (layout) {
    case LayoutPreference::auto_select: return "auto";
    case LayoutPreference::layout_8g: return "8g";
    case LayoutPreference::layout_12g: return "12g";
    }
    return "auto";
}

inline LayoutPreference parse_layout(std::string_view text) {
    if (text == "auto") return LayoutPreference::auto_select;
    if (text == "12g") return LayoutPreference::layout_12g;
    if (text == "8g") return LayoutPreference::layout_8g;
    throw std::invalid_argument("--mem-mode must be auto, 12g or 8g");
}

inline Mib parse_cap_mib(std::string_view text) {
    if (text.empty() || text.find_first_not_of("0123456789") != std::string_view::npos)
        throw std::invalid_argument("TST_VRAM_CAP_MIB must be a positive MiB count");
    Mib value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() ||
        !value || value > (std::numeric_limits<std::size_t>::max() >> 20))
        throw std::invalid_argument("TST_VRAM_CAP_MIB is outside the supported range");
    return value;
}

struct MemoryBudget {
    std::optional<Mib> total_mib;
    std::optional<Mib> free_mib;
    std::optional<Mib> cap_mib;
    Mib reserve_mib = 0;
    std::optional<Mib> usable_mib;
    bool malformed = false;
};

inline MemoryBudget finish(MemoryBudget budget, const Algo::MemoryPlan& plan) {
    budget.reserve_mib = plan.reserve_mib;
    budget.usable_mib.reset();
    budget.malformed = false;
    if (budget.cap_mib && *budget.cap_mib == 0) {
        budget.malformed = true;
        return budget;
    }
    if (budget.total_mib && *budget.total_mib == 0) {
        budget.malformed = true;
        return budget;
    }
    if (!budget.total_mib || !budget.free_mib) return budget;
    if (*budget.free_mib > *budget.total_mib) {
        budget.malformed = true;
        return budget;
    }
    Mib effective_free = *budget.free_mib;
    if (budget.cap_mib) effective_free = std::min(effective_free, *budget.cap_mib);
    const Mib total_usable = *budget.total_mib > plan.reserve_mib
        ? *budget.total_mib - plan.reserve_mib : 0;
    budget.usable_mib = std::min(effective_free, total_usable);
    return budget;
}

inline MemoryBudget from_bytes(std::uint64_t total_bytes,
                               std::optional<std::uint64_t> free_bytes,
                               const Algo::MemoryPlan& plan,
                               std::optional<Mib> cap_mib = {}) {
    MemoryBudget budget;
    if (total_bytes) budget.total_mib = total_bytes >> 20;
    if (free_bytes) budget.free_mib = *free_bytes >> 20;
    budget.cap_mib = cap_mib;
    return finish(budget, plan);
}

inline MemoryBudget from_mib(std::optional<Mib> total_mib,
                             std::optional<Mib> free_mib,
                             const Algo::MemoryPlan& plan,
                             std::optional<Mib> cap_mib = {}) {
    MemoryBudget budget;
    budget.total_mib = total_mib;
    budget.free_mib = free_mib;
    budget.cap_mib = cap_mib;
    return finish(budget, plan);
}

enum class Eligibility { free_unknown, malformed, insufficient, eight_g, twelve_g };

inline std::string_view eligibility_name(Eligibility eligibility) noexcept {
    switch (eligibility) {
    case Eligibility::free_unknown: return "free-vram-unknown";
    case Eligibility::malformed: return "malformed-memory-budget";
    case Eligibility::insufficient: return "insufficient-usable-vram";
    case Eligibility::eight_g: return "8g-eligible";
    case Eligibility::twelve_g: return "12g-eligible";
    }
    return "free-vram-unknown";
}

struct AdmissionDecision {
    bool admitted = false;
    LayoutPreference requested = LayoutPreference::auto_select;
    LayoutPreference selected = LayoutPreference::auto_select;
    Eligibility eligibility = Eligibility::free_unknown;
    Mib required_mib = 0;
    MemoryBudget memory;
};

inline std::uint64_t required_mib(const Algo::MemoryPlan& plan, LayoutPreference requested) noexcept {
    return requested == LayoutPreference::layout_12g ? plan.min_12g_usable_mib : plan.min_8g_usable_mib;
}

inline AdmissionDecision admit(const Algo::MemoryPlan& plan, LayoutPreference requested,
                               const MemoryBudget& memory) {
    AdmissionDecision decision;
    decision.requested = requested;
    decision.memory = memory;
    decision.required_mib = required_mib(plan, requested);
    if (memory.malformed) {
        decision.eligibility = Eligibility::malformed;
        decision.selected = requested;
        return decision;
    }
    if (!memory.usable_mib) {
        decision.eligibility = Eligibility::free_unknown;
        decision.selected = requested;
        return decision;
    }
    const auto usable = *memory.usable_mib;
    if (requested == LayoutPreference::auto_select) {
        if (usable >= plan.min_12g_usable_mib) {
            decision.admitted = true;
            decision.selected = LayoutPreference::layout_12g;
            decision.eligibility = Eligibility::twelve_g;
            decision.required_mib = plan.min_12g_usable_mib;
        } else if (usable >= plan.min_8g_usable_mib) {
            decision.admitted = true;
            decision.selected = LayoutPreference::layout_8g;
            decision.eligibility = Eligibility::eight_g;
            decision.required_mib = plan.min_8g_usable_mib;
        } else {
            decision.eligibility = Eligibility::insufficient;
            decision.required_mib = plan.min_8g_usable_mib;
            decision.selected = requested;
        }
        return decision;
    }
    if (usable >= decision.required_mib) {
        decision.admitted = true;
        decision.selected = requested;
        decision.eligibility = requested == LayoutPreference::layout_12g
            ? Eligibility::twelve_g : Eligibility::eight_g;
    } else {
        decision.eligibility = Eligibility::insufficient;
        decision.selected = requested;
    }
    return decision;
}

inline std::optional<LayoutPreference> recommended_layout(const Algo::MemoryPlan& plan,
                                                          const MemoryBudget& memory) {
    if (memory.malformed || !memory.usable_mib) return {};
    if (*memory.usable_mib >= plan.min_12g_usable_mib) return LayoutPreference::layout_12g;
    if (*memory.usable_mib >= plan.min_8g_usable_mib) return LayoutPreference::layout_8g;
    return {};
}

} // namespace tst::memory
