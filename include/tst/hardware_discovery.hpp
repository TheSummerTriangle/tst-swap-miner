// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#pragma once
#include "tst/coin_registry.hpp"
#include "tst/memory_admission.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tst::hardware {

enum class ProbeStatus {
    driver_unavailable,
    unsupported_driver,
    driver_init_failed,
    device_query_failed,
    ready
};

struct Gpu {
    int index = 0;
    std::string name;
    std::string pci;
    std::string uuid;
    int compute_major = 0;
    int compute_minor = 0;
    int multiprocessors = 0;
    bool total_memory_measured = false;
    std::uint64_t total_memory_bytes = 0;
    bool free_memory_measured = false;
    std::uint64_t free_memory_bytes = 0;
    std::vector<std::string> warnings;
};

struct Probe {
    ProbeStatus status = ProbeStatus::driver_unavailable;
    bool driver_available = false;
    bool partial = false;
    bool api_version_measured = false;
    bool api_version_inconsistent = false;
    int driver_api_version = 0;
    std::string library;
    std::string detail;
    std::vector<std::string> warnings;
    std::vector<Gpu> gpus;
};

// CUDA 13.x minor-version compatibility: native cubins require the R580+
// (CUDA 13.0 / API 13000) driver baseline. PTX JIT of the CUDA 13.5 toolkit
// image additionally requires driver API 13050 or newer. API 13050 is the
// release baseline, not an automatic physical-qualification claim.
inline constexpr int minimum_driver_api_version = 13000;
inline constexpr int minimum_ptx_jit_driver_api_version = 13050;
inline constexpr int release_qualified_driver_api_version = 13050;

enum class ArchitectureCompatibility { unknown, unsupported, ptx_fallback, native_compiled };

struct LaunchCompatibility {
    bool compatible = false;
    std::string kernel; // native image, PTX fallback, unsupported or unmeasured
    std::string status; // "Eligible" or "Blocked"
    std::string detail;
    std::string action;
};

Probe probe();
const Gpu* primary_gpu(const Probe& probe) noexcept;

std::string short_gpu_name(std::string_view name);
std::string architecture_name(int major, int minor);
std::string describe_mib(std::uint64_t bytes);
std::string describe_optional_mib(bool measured, std::uint64_t bytes);
std::string probe_status_text(ProbeStatus status);
std::string driver_api_version_name(int raw_version);
std::string driver_api_version_text(const Probe& probe);
bool driver_api_version_valid(int raw_version) noexcept;
bool driver_api_version_supported(const Probe& probe) noexcept;
bool driver_api_version_release_baseline(const Probe& probe) noexcept;
std::string driver_api_compatibility_text(const Probe& probe);
std::string driver_api_qualification_text(const Probe& probe);
std::string physical_qualification_text(const Probe& probe, int major, int minor);
std::string physical_qualification_text(const Probe& probe, const Gpu& gpu);
bool engine_compiled_for_arch(int major, int minor);
ArchitectureCompatibility classify_architecture(int major, int minor) noexcept;
std::string engine_compatibility_text(int major, int minor);
bool architecture_driver_compatible(const Probe& probe, int major, int minor) noexcept;
std::string architecture_driver_compatibility_text(const Probe& probe, int major, int minor);
std::string architecture_driver_compatibility_text(const Probe& probe, const Gpu& gpu);
std::string kernel_image_text(const Probe& probe, int major, int minor);
LaunchCompatibility evaluate_launch_compatibility(const Probe& probe, const Gpu& gpu);
std::string launch_admission_error(const Probe& probe, const Gpu& gpu);

std::optional<memory::Mib> vram_cap_mib();
memory::MemoryBudget budget_for(const Gpu& gpu, const Algo::MemoryPlan& plan,
                                std::optional<memory::Mib> cap = {});
memory::MemoryBudget admission_budget(const Gpu& gpu, const Algo::MemoryPlan& plan);
std::string memory_budget_text(const Gpu& gpu, const Algo::MemoryPlan& plan,
                               std::optional<memory::Mib> cap = {});
std::string layout_eligibility_text(const Gpu& gpu, const Algo::MemoryPlan& plan,
                                    std::optional<memory::Mib> cap = {});
std::string memory_layout_recommendation(const Probe& probe);
std::string render_device_list(const Probe& probe);

// Verify that this process sees exactly one CUDA device at process-local
// ordinal 0 and that its stable UUID/PCI identity matches the assigned worker.
bool verify_worker_device_identity(std::string_view uuid, std::string_view pci, std::string& error);

} // namespace tst::hardware
