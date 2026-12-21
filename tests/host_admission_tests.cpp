// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "hardware.hpp"
#include "tst/coin_registry.hpp"
#include "tst/memory_admission.hpp"
#include <array>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>

namespace {
int checks = 0;
void check(bool ok, const char* why) {
    ++checks;
    if (!ok) throw std::runtime_error(why);
}
void unset_cap() {
#ifdef _WIN32
    _putenv_s("TST_VRAM_CAP_MIB", "");
#else
    unsetenv("TST_VRAM_CAP_MIB");
#endif
}
}

int main() {
    using namespace tst::memory;
    try {
        unset_cap();
        const auto& plan = tst::default_coin.algo.memory;
        check(plan.reserve_mib == 512 && plan.min_8g_usable_mib == 7168 &&
              plan.min_12g_usable_mib == 9216, "qualified coin memory values changed");

        const std::array<std::pair<Mib, const char*>, 7> classes{{
            {6, "insufficient"}, {8, "8g"}, {10, "12g"}, {12, "12g"},
            {16, "12g"}, {24, "12g"}, {32, "12g"}}};
        for (const auto& [gb, expected] : classes) {
            const Mib total = gb * 1024;
            const auto budget = from_mib(total, total, plan);
            check(budget.total_mib == total && budget.free_mib == total &&
                  budget.reserve_mib == 512 && budget.usable_mib.has_value(),
                  "capacity class did not distinguish total/free/reserve/usable");
            const auto decision = admit(plan, LayoutPreference::auto_select, budget);
            if (decision.admitted)
                check(layout_name(decision.selected) == expected, "capacity class auto layout wrong");
            else
                check(std::string("insufficient") == expected, "capacity class unexpectedly rejected");
            tst::hardware::Probe probe;
            probe.driver_available = true;
            probe.status = tst::hardware::ProbeStatus::ready;
            tst::hardware::Gpu gpu;
            gpu.total_memory_measured = true;
            gpu.total_memory_bytes = total << 20;
            gpu.free_memory_measured = true;
            gpu.free_memory_bytes = total << 20;
            probe.gpus.push_back(gpu);
            check(tst::hardware::memory_layout_recommendation(probe) == expected,
                  "setup/diagnostics recommendation diverged from admission policy");
        }

        const auto boundary = [&](Mib total, std::optional<Mib> free, Mib usable,
                                  bool admitted, LayoutPreference selected) {
            const auto budget = from_mib(total, free, plan);
            check(budget.usable_mib == usable, "usable formula mismatch");
            const auto decision = admit(plan, LayoutPreference::auto_select, budget);
            check(decision.admitted == admitted, "boundary admission mismatch");
            if (admitted) check(decision.selected == selected, "boundary layout mismatch");
        };
        boundary(8192, 7168, 7168, true, LayoutPreference::layout_8g);
        boundary(8192, 7167, 7167, false, LayoutPreference::auto_select);
        boundary(10240, 9216, 9216, true, LayoutPreference::layout_12g);
        boundary(10240, 9215, 9215, true, LayoutPreference::layout_8g);
        boundary(12288, 9216, 9216, true, LayoutPreference::layout_12g);
        boundary(12288, 9215, 9215, true, LayoutPreference::layout_8g);
        boundary(12288, 7168, 7168, true, LayoutPreference::layout_8g);
        boundary(12288, 7167, 7167, false, LayoutPreference::auto_select);
        boundary(300, 300, 0, false, LayoutPreference::auto_select);

        const auto at = [&](Mib usable) {
            return from_mib(usable + 512, usable, plan);
        };
        for (const auto explicit_case : {
                 std::tuple<Mib, LayoutPreference, bool, LayoutPreference>{
                     7168, LayoutPreference::layout_8g, true, LayoutPreference::layout_8g},
                 {7168, LayoutPreference::layout_12g, false, LayoutPreference::layout_12g},
                 {9216, LayoutPreference::layout_12g, true, LayoutPreference::layout_12g},
                 {9216, LayoutPreference::layout_8g, true, LayoutPreference::layout_8g},
                 {7167, LayoutPreference::layout_8g, false, LayoutPreference::layout_8g},
                 {9215, LayoutPreference::layout_12g, false, LayoutPreference::layout_12g}}) {
            const auto [usable, requested, admitted, selected] = explicit_case;
            const auto decision = admit(plan, requested, at(usable));
            check(decision.admitted == admitted, "explicit layout override admission wrong");
            check(decision.selected == selected, "explicit layout override selected wrong");
            if (!admitted)
                check(decision.required_mib ==
                      (requested == LayoutPreference::layout_12g ? 9216u : 7168u),
                      "explicit layout error threshold wrong");
        }
        check(admit(plan, LayoutPreference::auto_select, at(7168)).required_mib == 7168,
              "auto insufficient threshold wrong");

        const auto capped = from_mib(12288, 12000, plan, 9216);
        check(capped.cap_mib == 9216 && capped.usable_mib == 9216 &&
              admit(plan, LayoutPreference::auto_select, capped).selected == LayoutPreference::layout_12g,
              "cap exact threshold wrong");
        const auto capped_below = from_mib(12288, 12000, plan, 9215);
        check(capped_below.usable_mib == 9215 &&
              admit(plan, LayoutPreference::auto_select, capped_below).selected == LayoutPreference::layout_8g,
              "cap below threshold wrong");
        check(parse_cap_mib("8000") == 8000, "valid cap rejected");
        for (const auto bad : {"", "0", "12x", "18446744073709551616"}) {
            bool threw = false;
            try { (void)parse_cap_mib(bad); }
            catch (const std::invalid_argument& error) {
                threw = std::string(error.what()).find("TST_VRAM_CAP_MIB") != std::string::npos;
            }
            check(threw, "invalid cap accepted");
        }
        bool bad_layout = false;
        try { (void)parse_layout("16g"); } catch (const std::invalid_argument&) { bad_layout = true; }
        check(bad_layout, "invalid layout accepted");

        const auto unknown_free = from_mib(12288, std::nullopt, plan);
        check(unknown_free.total_mib == 12288 && !unknown_free.free_mib && !unknown_free.usable_mib,
              "unknown free VRAM was not preserved as unknown");
        const auto unknown_decision = admit(plan, LayoutPreference::auto_select, unknown_free);
        check(!unknown_decision.admitted && unknown_decision.eligibility == Eligibility::free_unknown,
              "unknown free VRAM was treated as measured availability");
        check(recommended_layout(plan, unknown_free) == std::nullopt,
              "unknown free VRAM produced a measured recommendation");
        const auto unknown_total = from_mib(std::nullopt, 12000, plan);
        check(!unknown_total.usable_mib, "unknown total VRAM produced usable VRAM");
        tst::hardware::Probe unknown_probe;
        unknown_probe.driver_available = true;
        unknown_probe.status = tst::hardware::ProbeStatus::ready;
        tst::hardware::Gpu unknown_gpu;
        unknown_gpu.total_memory_measured = true;
        unknown_gpu.total_memory_bytes = 12288ULL << 20;
        unknown_probe.gpus.push_back(unknown_gpu);
        check(tst::hardware::memory_layout_recommendation(unknown_probe) == "auto",
              "unknown free memory did not prefer auto recommendation");
        check(tst::hardware::layout_eligibility_text(unknown_gpu, plan).find("not measured") != std::string::npos,
              "unknown free memory text claimed measurement");
        const auto measured_text = tst::hardware::memory_budget_text(unknown_gpu, plan);
        check(measured_text.find("free unknown (not measured)") != std::string::npos &&
              measured_text.find("usable unknown (not measured)") != std::string::npos,
              "unknown free memory budget text was not explicit");
        tst::hardware::Gpu measured_gpu = unknown_gpu;
        measured_gpu.free_memory_measured = true;
        measured_gpu.free_memory_bytes = 12000ULL << 20;
        const auto full_text = tst::hardware::memory_budget_text(measured_gpu, plan);
        check(full_text.find("total 12288 MiB") != std::string::npos &&
              full_text.find("free 12000 MiB") != std::string::npos &&
              full_text.find("reserved 512 MiB") != std::string::npos &&
              full_text.find("usable 11776 MiB") != std::string::npos,
              "memory budget text did not distinguish total/free/reserved/usable");

        tst::hardware::Probe absent;
        check(tst::hardware::memory_layout_recommendation(absent) == "auto",
              "driverless recommendation not auto");
        check(tst::hardware::describe_optional_mib(false, 0) == "unknown (not measured)",
              "unknown optional memory formatted as a measurement");
        check(tst::hardware::describe_mib(12288ULL << 20) == "12288 MiB", "MiB formatting wrong");
        check(tst::hardware::driver_api_version_name(13050) == "CUDA 13.5 (API 13050)",
              "driver API version formatting wrong");
        check(tst::hardware::driver_api_version_name(12040) == "CUDA 12.4 (API 12040)",
              "driver API version formatting wrong");
        check(tst::hardware::driver_api_version_name(0) == "unknown (not measured)",
              "unknown driver API version fabricated");
        check(tst::hardware::engine_compiled_for_arch(8, 6) &&
              tst::hardware::engine_compiled_for_arch(8, 9) &&
              tst::hardware::engine_compiled_for_arch(12, 0) &&
              !tst::hardware::engine_compiled_for_arch(8, 0) &&
              !tst::hardware::engine_compiled_for_arch(9, 0),
              "compiled architecture set wrong");
        check(tst::hardware::engine_compatibility_text(8, 6).find("not physical qualification") != std::string::npos,
              "sm_86 detection implied physical qualification");
        check(tst::hardware::engine_compatibility_text(8, 9).find("pending") != std::string::npos &&
              tst::hardware::engine_compatibility_text(12, 0).find("pending") != std::string::npos,
              "Ada/Blackwell qualification state misreported");
        check(tst::hardware::engine_compatibility_text(8, 0).find("not compiled") != std::string::npos,
              "unsupported architecture did not state compile boundary");

        check(tst::hardware::describe_optional_mib(true, 0) == "0 MiB",
              "measured zero free/total memory formatted as unknown");
        const auto zero_free = from_bytes(12288ULL << 20, std::uint64_t{0}, plan);
        check(!zero_free.malformed && zero_free.free_mib == 0 && zero_free.usable_mib == 0,
              "measured zero free memory not preserved as measured zero");
        const auto zero_decision = admit(plan, LayoutPreference::auto_select, zero_free);
        check(!zero_decision.admitted && zero_decision.eligibility == Eligibility::insufficient &&
              zero_decision.required_mib == 7168, "zero free memory admission wrong");
        tst::hardware::Gpu zero_gpu;
        zero_gpu.total_memory_measured = true;
        zero_gpu.total_memory_bytes = 12288ULL << 20;
        zero_gpu.free_memory_measured = true;
        zero_gpu.free_memory_bytes = 0;
        const auto zero_text = tst::hardware::memory_budget_text(zero_gpu, plan);
        check(zero_text.find("free 0 MiB") != std::string::npos &&
              zero_text.find("usable 0 MiB") != std::string::npos &&
              zero_text.find("unknown") == std::string::npos,
              "measured zero memory text conflated with unknown");
        check(tst::hardware::layout_eligibility_text(zero_gpu, plan).find("have 0 MiB") != std::string::npos,
              "zero usable VRAM eligibility text wrong");

        const auto malformed_gt = from_mib(12288, 12289, plan);
        check(malformed_gt.malformed && !malformed_gt.usable_mib,
              "free > total budget not marked malformed");
        const auto malformed_decision = admit(plan, LayoutPreference::auto_select, malformed_gt);
        check(!malformed_decision.admitted && malformed_decision.eligibility == Eligibility::malformed,
              "malformed memory budget was admitted");
        check(recommended_layout(plan, malformed_gt) == std::nullopt,
              "malformed memory budget produced a recommendation");
        check(from_mib(12288, 12000, plan, 0).malformed,
              "zero operator cap not marked malformed");
        check(from_mib(0, 0, plan).malformed, "zero total memory budget not marked malformed");
        tst::hardware::Gpu malformed_gpu;
        malformed_gpu.total_memory_measured = true;
        malformed_gpu.total_memory_bytes = 12288ULL << 20;
        malformed_gpu.free_memory_measured = true;
        malformed_gpu.free_memory_bytes = 12289ULL << 20;
        check(tst::hardware::layout_eligibility_text(malformed_gpu, plan).find("malformed") != std::string::npos,
              "malformed budget text not explicit");

        tst::hardware::Probe device_identity;
        device_identity.driver_available = true;
        device_identity.status = tst::hardware::ProbeStatus::ready;
        tst::hardware::Gpu ordinal_one = zero_gpu;
        ordinal_one.index = 1;
        device_identity.gpus.push_back(ordinal_one);
        check(tst::hardware::primary_gpu(device_identity) == nullptr,
              "missing GPU 0 fell back to another ordinal");
        check(tst::hardware::memory_layout_recommendation(device_identity) == "auto",
              "recommendation used non-zero GPU ordinal");
        tst::hardware::Gpu ordinal_zero = zero_gpu;
        ordinal_zero.index = 0;
        ordinal_zero.free_memory_bytes = 12000ULL << 20;
        device_identity.gpus.push_back(ordinal_zero);
        check(tst::hardware::primary_gpu(device_identity) == &device_identity.gpus[1],
              "primary_gpu did not select ordinal 0 independent of list order");

        check(tst::hardware::probe_status_text(tst::hardware::ProbeStatus::driver_unavailable).find("unavailable") != std::string::npos &&
              tst::hardware::probe_status_text(tst::hardware::ProbeStatus::unsupported_driver).find("symbol") != std::string::npos &&
              tst::hardware::probe_status_text(tst::hardware::ProbeStatus::driver_init_failed).find("initialization failed") != std::string::npos &&
              tst::hardware::probe_status_text(tst::hardware::ProbeStatus::device_query_failed).find("device query failed") != std::string::npos &&
              tst::hardware::probe_status_text(tst::hardware::ProbeStatus::ready).find("ready") != std::string::npos,
              "probe status categories not distinguished");
        check(tst::hardware::driver_api_version_valid(12080) &&
              tst::hardware::driver_api_version_valid(13000) &&
              tst::hardware::driver_api_version_valid(13010) &&
              tst::hardware::driver_api_version_valid(13050) &&
              tst::hardware::driver_api_version_valid(14000) &&
              !tst::hardware::driver_api_version_valid(13005) &&
              !tst::hardware::driver_api_version_valid(12085) &&
              !tst::hardware::driver_api_version_valid(999) &&
              !tst::hardware::driver_api_version_valid(0),
              "API version encoding validation wrong");
        check(tst::hardware::driver_api_version_name(13010) == "CUDA 13.1 (API 13010)" &&
              tst::hardware::driver_api_version_name(13020) == "CUDA 13.2 (API 13020)" &&
              tst::hardware::driver_api_version_name(12080) == "CUDA 12.8 (API 12080)" &&
              tst::hardware::driver_api_version_name(14000) == "CUDA 14.0 (API 14000)" &&
              tst::hardware::driver_api_version_name(13005).find("inconsistent") != std::string::npos,
              "driver API version formatting wrong");

        tst::hardware::Probe api_probe;
        api_probe.driver_available = true;
        api_probe.status = tst::hardware::ProbeStatus::ready;
        api_probe.api_version_measured = true;
        api_probe.driver_api_version = 13050;
        check(tst::hardware::driver_api_version_supported(api_probe) &&
              tst::hardware::driver_api_version_release_baseline(api_probe),
              "CUDA 13.5 API rejected");
        check(tst::hardware::driver_api_compatibility_text(api_probe).find("compatible") != std::string::npos &&
              tst::hardware::driver_api_compatibility_text(api_probe).find("not a physical qualification claim") != std::string::npos,
              "CUDA 13.5 compatibility text wrong");
        check(tst::hardware::driver_api_qualification_text(api_probe).find("pending") != std::string::npos &&
              tst::hardware::driver_api_qualification_text(api_probe).find("release API baseline only") != std::string::npos &&
              tst::hardware::driver_api_qualification_text(api_probe).find("compatible but not physically qualified") != std::string::npos &&
              tst::hardware::driver_api_qualification_text(api_probe).find(" is physically qualified") == std::string::npos,
              "CUDA 13.5 API automatically claimed physical qualification");
        for (const int compatible_api : {13000, 13010, 13020}) {
            api_probe.driver_api_version = compatible_api;
            check(tst::hardware::driver_api_version_supported(api_probe) &&
                  !tst::hardware::driver_api_version_release_baseline(api_probe),
                  "compatible CUDA 13.x API rejected or claimed release baseline");
            check(tst::hardware::driver_api_compatibility_text(api_probe).find("compatible") != std::string::npos &&
                  tst::hardware::driver_api_qualification_text(api_probe).find("pending") != std::string::npos &&
                  tst::hardware::driver_api_qualification_text(api_probe).find("compatibility-only") != std::string::npos &&
                  tst::hardware::driver_api_qualification_text(api_probe).find("not physically qualified") != std::string::npos,
                  "compatible older API not distinguished from physical qualification");
            check(tst::hardware::architecture_driver_compatible(api_probe, 8, 6) &&
                  tst::hardware::architecture_driver_compatible(api_probe, 8, 9) &&
                  tst::hardware::architecture_driver_compatible(api_probe, 12, 0),
                  "native cubin architecture rejected on compatible CUDA 13.x driver");
            check(!tst::hardware::architecture_driver_compatible(api_probe, 8, 7),
                  "PTX fallback admitted below toolkit/driver API 13050");
            check(tst::hardware::architecture_driver_compatibility_text(api_probe, 8, 7).find("PTX JIT requires CUDA 13.5 / API 13050") != std::string::npos,
                  "PTX fallback restriction not explained");
            check(tst::hardware::physical_qualification_text(api_probe, 8, 6).find("pending") != std::string::npos &&
                  tst::hardware::physical_qualification_text(api_probe, 8, 6).find("not physically qualified") != std::string::npos,
                  "older compatible native pairing not marked physically unqualified");
        }
        for (const int future_api : {13060, 14000}) {
            api_probe.driver_api_version = future_api;
            check(tst::hardware::driver_api_version_supported(api_probe) &&
                  !tst::hardware::driver_api_version_release_baseline(api_probe) &&
                  tst::hardware::driver_api_compatibility_text(api_probe).find("compatible") != std::string::npos &&
                  tst::hardware::driver_api_qualification_text(api_probe).find("newer than the release API baseline") != std::string::npos &&
                  tst::hardware::driver_api_qualification_text(api_probe).find("not physically qualified") != std::string::npos &&
                  tst::hardware::architecture_driver_compatible(api_probe, 8, 7),
                  "future API version not treated as compatible/unqualified");
        }
        api_probe.driver_api_version = 13050;
        check(tst::hardware::architecture_driver_compatible(api_probe, 8, 7) &&
              tst::hardware::architecture_driver_compatibility_text(api_probe, 8, 7).find("PTX JIT only") != std::string::npos &&
              tst::hardware::architecture_driver_compatibility_text(api_probe, 8, 7).find("unqualified") != std::string::npos,
              "PTX fallback on 13050 not marked unqualified");
        check(tst::hardware::architecture_driver_compatibility_text(api_probe, 8, 6).find("native compiled sm_86 cubin") != std::string::npos &&
              tst::hardware::architecture_driver_compatibility_text(api_probe, 8, 6).find("physical qualification pending") != std::string::npos &&
              tst::hardware::physical_qualification_text(api_probe, 8, 6).find("pending") != std::string::npos &&
              tst::hardware::physical_qualification_text(api_probe, 8, 6).find("not physically qualified") != std::string::npos &&
              tst::hardware::physical_qualification_text(api_probe, 12, 0).find("pending") != std::string::npos,
              "native compatibility/qualification text wrong");
        tst::hardware::Gpu atlas_gpu;
        atlas_gpu.name = "NVIDIA GeForce RTX 3080";
        atlas_gpu.compute_major = 8;
        atlas_gpu.compute_minor = 6;
        atlas_gpu.total_memory_measured = true;
        atlas_gpu.total_memory_bytes = 12288ULL << 20;
        check(tst::hardware::physical_qualification_text(api_probe, atlas_gpu)
                  .find("physically qualified (established RTX 3080 12 GB") != std::string::npos &&
              tst::hardware::physical_qualification_text(api_probe, atlas_gpu)
                  .find("pending") == std::string::npos,
              "established RTX 3080 12 GB pairing not reported qualified");
        check(tst::hardware::architecture_driver_compatibility_text(api_probe, atlas_gpu)
                  .find("established RTX 3080 12 GB qualification") != std::string::npos,
              "RTX 3080 compatibility detail retained pending qualification");
        const auto atlas_launch = tst::hardware::evaluate_launch_compatibility(api_probe, atlas_gpu);
        check(atlas_launch.compatible &&
              atlas_launch.detail.find("established RTX 3080 12 GB qualification") != std::string::npos,
              "RTX 3080 launch detail lost established qualification");
        auto ten_gig = atlas_gpu;
        ten_gig.total_memory_bytes = 10240ULL << 20;
        check(tst::hardware::physical_qualification_text(api_probe, ten_gig).find("pending") != std::string::npos,
              "RTX 3080 10 GB wrongly reported qualified");
        auto ti_gpu = atlas_gpu;
        ti_gpu.name = "NVIDIA GeForce RTX 3080 Ti";
        check(tst::hardware::physical_qualification_text(api_probe, ti_gpu).find("pending") != std::string::npos,
              "RTX 3080 Ti wrongly reported qualified");
        api_probe.driver_api_version = 13000;
        check(tst::hardware::physical_qualification_text(api_probe, atlas_gpu).find("pending") != std::string::npos,
              "non-baseline API RTX 3080 pairing wrongly reported qualified");
        api_probe.driver_api_version = 13050;
        api_probe.driver_api_version = 12080;
        check(!tst::hardware::driver_api_version_supported(api_probe) &&
              !tst::hardware::architecture_driver_compatible(api_probe, 8, 6) &&
              tst::hardware::driver_api_compatibility_text(api_probe).find("pre-R580 drivers are not supported") != std::string::npos &&
              tst::hardware::driver_api_qualification_text(api_probe).find("not applicable") != std::string::npos,
              "pre-R580 driver API not rejected or explained");
        check(tst::hardware::architecture_driver_compatibility_text(api_probe, 8, 7).find("R580+") != std::string::npos,
              "pre-R580 PTX fallback error not actionable");

        tst::hardware::Probe inconsistent;
        inconsistent.driver_available = true;
        inconsistent.status = tst::hardware::ProbeStatus::ready;
        inconsistent.api_version_inconsistent = true;
        inconsistent.driver_api_version = 13005;
        check(!tst::hardware::driver_api_version_supported(inconsistent) &&
              !tst::hardware::architecture_driver_compatible(inconsistent, 8, 6) &&
              tst::hardware::driver_api_version_text(inconsistent).find("inconsistent") != std::string::npos &&
              tst::hardware::driver_api_compatibility_text(inconsistent).find("inconsistent") != std::string::npos &&
              tst::hardware::driver_api_qualification_text(inconsistent).find("unknown") != std::string::npos,
              "inconsistent API reporting treated as measured or supported");

        auto readiness = api_probe;
        readiness.driver_api_version = 13020;
        tst::hardware::Gpu launch_gpu;
        launch_gpu.index = 0;
        launch_gpu.compute_major = 12;
        launch_gpu.compute_minor = 0;
        auto launch = tst::hardware::evaluate_launch_compatibility(readiness, launch_gpu);
        check(launch.compatible && launch.status == "Eligible" &&
              launch.kernel == "Native sm_120" &&
              launch.detail.find("native compiled sm_120 cubin") != std::string::npos &&
              launch.detail.find("compatibility-only") != std::string::npos &&
              tst::hardware::launch_admission_error(readiness, launch_gpu).empty(),
              "native sm_120 API 13020 launch assessment wrong");
        launch_gpu.compute_major = 8; launch_gpu.compute_minor = 7;
        readiness.driver_api_version = 13030;
        launch = tst::hardware::evaluate_launch_compatibility(readiness, launch_gpu);
        check(!launch.compatible && launch.status == "Blocked" &&
              launch.kernel.find("PTX fallback") != std::string::npos &&
              launch.detail.find("PTX JIT requires CUDA 13.5 / API 13050") != std::string::npos &&
              launch.action.find("13050") != std::string::npos &&
              tst::hardware::launch_admission_error(readiness, launch_gpu).find("PTX JIT requires") != std::string::npos,
              "PTX fallback below 13050 launch assessment wrong");
        readiness.driver_api_version = 13050;
        launch = tst::hardware::evaluate_launch_compatibility(readiness, launch_gpu);
        check(launch.compatible && launch.kernel.find("PTX fallback") != std::string::npos &&
              launch.detail.find("PTX JIT only") != std::string::npos &&
              tst::hardware::physical_qualification_text(readiness, 8, 7).find("unqualified") != std::string::npos,
              "PTX fallback API 13050 launch assessment wrong");
        launch_gpu.compute_major = 8; launch_gpu.compute_minor = 0;
        launch = tst::hardware::evaluate_launch_compatibility(readiness, launch_gpu);
        check(!launch.compatible &&
              launch.detail.find("requires compute capability >= 8.6") != std::string::npos &&
              tst::hardware::physical_qualification_text(readiness, 8, 0).find("not applicable") != std::string::npos,
              "unsupported architecture launch assessment wrong");
        launch_gpu.compute_major = 0; launch_gpu.compute_minor = 0;
        launch = tst::hardware::evaluate_launch_compatibility(readiness, launch_gpu);
        check(!launch.compatible && launch.detail.find("compute capability could not be measured") != std::string::npos,
              "unknown architecture launch assessment wrong");
        launch_gpu.compute_major = 8; launch_gpu.compute_minor = 6;
        auto failed_init = readiness;
        failed_init.driver_available = false;
        failed_init.status = tst::hardware::ProbeStatus::driver_init_failed;
        failed_init.detail = "driver initialization failed: synthetic; verify installation";
        launch = tst::hardware::evaluate_launch_compatibility(failed_init, launch_gpu);
        check(!launch.compatible && launch.status == "Blocked" &&
              launch.detail.find("driver initialization failed") != std::string::npos &&
              launch.action.find("Verify") != std::string::npos,
              "driver initialization failure misclassified");
        auto missing_symbol = readiness;
        missing_symbol.driver_available = false;
        missing_symbol.status = tst::hardware::ProbeStatus::unsupported_driver;
        missing_symbol.detail = "missing required symbol cuCtxGetCurrent";
        launch = tst::hardware::evaluate_launch_compatibility(missing_symbol, launch_gpu);
        check(!launch.compatible && launch.action.find("Update or reinstall") != std::string::npos,
              "missing required symbol misclassified");
        launch = tst::hardware::evaluate_launch_compatibility(inconsistent, launch_gpu);
        check(!launch.compatible && launch.detail.find("inconsistent") != std::string::npos &&
              launch.action.find("Install or update") != std::string::npos,
              "inconsistent API launch assessment wrong");

        api_probe.api_version_measured = false;
        api_probe.driver_api_version = 0;
        check(!tst::hardware::driver_api_version_supported(api_probe) &&
              !tst::hardware::architecture_driver_compatible(api_probe, 8, 6) &&
              tst::hardware::driver_api_qualification_text(api_probe).find("unknown") != std::string::npos,
              "unknown driver API treated as supported");

        using AC = tst::hardware::ArchitectureCompatibility;
        check(tst::hardware::classify_architecture(8, 6) == AC::native_compiled &&
              tst::hardware::classify_architecture(8, 9) == AC::native_compiled &&
              tst::hardware::classify_architecture(12, 0) == AC::native_compiled &&
              tst::hardware::classify_architecture(8, 7) == AC::ptx_fallback &&
              tst::hardware::classify_architecture(9, 0) == AC::ptx_fallback &&
              tst::hardware::classify_architecture(8, 0) == AC::unsupported &&
              tst::hardware::classify_architecture(7, 5) == AC::unsupported &&
              tst::hardware::classify_architecture(0, 0) == AC::unknown,
              "architecture compatibility classification wrong");
        check(tst::hardware::engine_compatibility_text(8, 7).find("PTX fallback only") != std::string::npos &&
              tst::hardware::engine_compatibility_text(8, 7).find("unqualified") != std::string::npos,
              "PTX fallback was confused with native qualification");

        std::cout << "PASS: " << checks << " shared VRAM admission and hardware-discovery assertions (synthetic inputs only)\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << "\n";
        return 1;
    }
}
