// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once

#include "tst/config.hpp"
#include "tst/hardware_discovery.hpp"
#include "tst/memory_admission.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace tst::deviceselect {

struct SelectedDevice {
    const hardware::Gpu* gpu = nullptr;
    int ordinal = 0;
    std::string id;
    memory::LayoutPreference layout = memory::LayoutPreference::layout_12g;
    bool compact = false;
};

struct ResolvedDevice {
    std::string uuid;
    memory::LayoutPreference layout = memory::LayoutPreference::auto_select;
};

struct Plan {
    bool constellation = false;
    bool multi_gpu = false;
    std::vector<SelectedDevice> devices;
    bool needs_compact_binary = false;
};

inline bool constellation_requested(const config::Settings& settings) {
    return settings.multi_gpu.enabled || !settings.multi_gpu.devices.empty() ||
        (settings.device.uuid.has_value() && !settings.device.uuid->empty()) ||
        settings.device.index > 0;
}

inline bool parse_decimal_index(std::string_view text, unsigned& out) {
    if (text.empty() || text.size() > 3) return false;
    unsigned value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return false;
        value = value * 10 + static_cast<unsigned>(c - '0');
    }
    if (value > 255) return false;
    out = value;
    return true;
}

inline bool plan_selection(const hardware::Probe& probe, const config::Settings& settings,
                           const std::string& cli_layout, Plan& result, std::string& error,
                           const std::vector<ResolvedDevice>& resolved = {}) {
    result = {};
    result.multi_gpu = settings.multi_gpu.enabled || !settings.multi_gpu.devices.empty();
    result.constellation = constellation_requested(settings);
    if (!result.constellation) return true;
    if (!probe.driver_available || probe.status != hardware::ProbeStatus::ready) {
        error = probe.detail.empty() ? "NVIDIA CUDA driver is not ready" : probe.detail;
        return false;
    }
    if (probe.gpus.empty()) {
        error = "no NVIDIA CUDA device detected";
        return false;
    }
    const bool single_uuid = settings.device.uuid.has_value() && !settings.device.uuid->empty();
    if (result.multi_gpu && (single_uuid || settings.device.index > 0)) {
        error = "multi_gpu selection cannot be combined with single device.uuid or device.index selection";
        return false;
    }
    std::vector<const hardware::Gpu*> chosen;
    std::vector<memory::LayoutPreference> resolved_layouts;
    auto by_index = [&](unsigned index) -> const hardware::Gpu* {
        for (const auto& gpu : probe.gpus)
            if (gpu.index == static_cast<int>(index)) return &gpu;
        return nullptr;
    };
    auto by_uuid = [&](const std::string& uuid) -> const hardware::Gpu* {
        const hardware::Gpu* found = nullptr;
        for (const auto& gpu : probe.gpus) {
            if (gpu.uuid != uuid) continue;
            if (found) return nullptr; // duplicate/ambiguous UUID
            found = &gpu;
        }
        return found;
    };
    if (!resolved.empty()) {
        const std::size_t expected = result.multi_gpu
            ? (settings.multi_gpu.devices.empty() ? probe.gpus.size() : settings.multi_gpu.devices.size())
            : 1;
        if (resolved.size() != expected) {
            error = "resolved device selection count does not match configuration";
            return false;
        }
        std::set<std::string> identities;
        for (const auto& entry : resolved) {
            if (entry.uuid.empty()) {
                error = "resolved device selection contains an empty UUID";
                return false;
            }
            if (!identities.insert(entry.uuid).second) {
                error = "resolved device selection contains a duplicate device";
                return false;
            }
            const auto* gpu = by_uuid(entry.uuid);
            if (!gpu) {
                error = "resolved device UUID " + entry.uuid + " is not present or is ambiguous";
                return false;
            }
            chosen.push_back(gpu);
            resolved_layouts.push_back(entry.layout);
        }
        if (!result.multi_gpu && single_uuid &&
            resolved.front().uuid != *settings.device.uuid) {
            error = "resolved device UUID conflicts with configured device.uuid";
            return false;
        }
    } else if (result.multi_gpu) {
        if (settings.multi_gpu.devices.empty()) {
            for (const auto& gpu : probe.gpus) chosen.push_back(&gpu);
        } else {
            for (const auto& spec : settings.multi_gpu.devices) {
                const hardware::Gpu* gpu = nullptr;
                unsigned ordinal = 0;
                if (parse_decimal_index(spec, ordinal)) {
                    gpu = by_index(ordinal);
                    if (!gpu) {
                        error = "multi_gpu device index " + spec + " is not present";
                        return false;
                    }
                } else {
                    gpu = by_uuid(spec);
                    if (!gpu) {
                        error = "multi_gpu device UUID " + spec + " is not present or is ambiguous";
                        return false;
                    }
                }
                chosen.push_back(gpu);
            }
            std::sort(chosen.begin(), chosen.end(), [](const hardware::Gpu* a, const hardware::Gpu* b) {
                const auto a_key = !a->uuid.empty() ? a->uuid : a->pci;
                const auto b_key = !b->uuid.empty() ? b->uuid : b->pci;
                if (a_key != b_key) return a_key < b_key;
                return a->index < b->index;
            });
        }
        std::set<std::string> identities;
        for (const auto* gpu : chosen) {
            if (!identities.insert(gpu->uuid.empty() ? gpu->pci : gpu->uuid).second) {
                error = "multi_gpu selection contains a duplicate device";
                return false;
            }
        }
    } else if (single_uuid) {
        const auto* gpu = by_uuid(*settings.device.uuid);
        if (!gpu) {
            error = "selected device.uuid " + *settings.device.uuid + " is not present or is ambiguous";
            return false;
        }
        chosen.push_back(gpu);
    } else {
        const auto* gpu = by_index(settings.device.index);
        if (!gpu) {
            error = "selected device.index " + std::to_string(settings.device.index) + " is not present";
            return false;
        }
        chosen.push_back(gpu);
    }
    memory::LayoutPreference requested = memory::LayoutPreference::auto_select;
    try {
        requested = memory::parse_layout(cli_layout.empty() ? settings.device.memory_layout : cli_layout);
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
    const auto& memory_plan = tst::default_coin.algo.memory;
    std::optional<memory::Mib> cap;
    try {
        cap = hardware::vram_cap_mib();
    } catch (const std::invalid_argument& exception) {
        error = exception.what();
        return false;
    }
    for (std::size_t selected_index = 0; selected_index < chosen.size(); ++selected_index) {
        const auto* gpu = chosen[selected_index];
        memory::LayoutPreference device_requested = requested;
        if (!resolved_layouts.empty() && resolved_layouts[selected_index] != memory::LayoutPreference::auto_select)
            device_requested = resolved_layouts[selected_index];
        if (gpu->uuid.empty() || gpu->pci.empty()) {
            error = "GPU " + std::to_string(gpu->index) +
                " lacks stable UUID/PCI identity; multi-device or explicit selection requires both";
            return false;
        }
        const auto architecture = hardware::classify_architecture(
            gpu->compute_major, gpu->compute_minor);
        if (architecture == hardware::ArchitectureCompatibility::unknown) {
            error = "GPU " + std::to_string(gpu->index) + " compute capability could not be measured";
            return false;
        }
        if (architecture == hardware::ArchitectureCompatibility::unsupported) {
            error = "GPU " + std::to_string(gpu->index) + " " +
                hardware::architecture_name(gpu->compute_major, gpu->compute_minor) +
                " is not supported: " + hardware::engine_compatibility_text(
                    gpu->compute_major, gpu->compute_minor);
            return false;
        }
        if (!hardware::driver_api_version_supported(probe)) {
            error = "GPU " + std::to_string(gpu->index) + " cannot execute with this driver: " +
                hardware::driver_api_compatibility_text(probe);
            return false;
        }
        if (!hardware::architecture_driver_compatible(probe, gpu->compute_major, gpu->compute_minor)) {
            error = "GPU " + std::to_string(gpu->index) + " cannot execute with this driver: " +
                hardware::architecture_driver_compatibility_text(
                    probe, gpu->compute_major, gpu->compute_minor);
            return false;
        }
        const auto budget = hardware::budget_for(*gpu, memory_plan, cap);
        if (budget.malformed) {
            error = "GPU " + std::to_string(gpu->index) +
                " memory budget is malformed (free VRAM exceeds total VRAM or invalid operator cap)";
            return false;
        }
        if (!gpu->total_memory_measured || !gpu->free_memory_measured) {
            error = "GPU " + std::to_string(gpu->index) + " VRAM could not be measured";
            return false;
        }
        const auto decision = memory::admit(memory_plan, device_requested, budget);
        if (!decision.admitted) {
            error = "GPU " + std::to_string(gpu->index) + " need " +
                std::to_string(decision.required_mib) + " MiB usable VRAM, have " +
                (budget.usable_mib ? std::to_string(*budget.usable_mib) : std::string("unknown")) +
                " MiB";
            return false;
        }
        SelectedDevice selected;
        selected.gpu = gpu;
        selected.ordinal = gpu->index;
        selected.id = "cuda:" + gpu->uuid;
        selected.layout = decision.selected;
        selected.compact = decision.selected == memory::LayoutPreference::layout_8g;
        if (selected.compact) result.needs_compact_binary = true;
        result.devices.push_back(std::move(selected));
    }
    if (result.devices.empty()) {
        error = "device selection produced no usable GPU";
        return false;
    }
    return true;
}

} // namespace tst::deviceselect
