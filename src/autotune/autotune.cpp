// SPDX-License-Identifier: GPL-3.0-or-later
#include "tst/autotune.hpp"

#include "profile_store.hpp"
#include "tst/coin_registry.hpp"
#include "tst/memory_admission.hpp"
#include "tst/solution_limit.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace tst::autotune {
namespace {

constexpr auto maximum_budget = std::chrono::seconds(110);
constexpr unsigned fixture_graphs = 16;
constexpr unsigned solution_limit = 64;
constexpr unsigned worker_limit = 3;
constexpr std::string_view release_variant = "sch1-64k";
constexpr double minimum_gain = 0.005;
constexpr std::array release_sass{86u, 89u, 120u};
constexpr auto settle_gap = std::chrono::seconds(5);
constexpr auto confirm_settling = 7 * settle_gap;

Decision fallback(Reason reason) {
    return {Source::default_path, reason, {}, {}, false};
}

bool sha256(std::string_view digest) {
    return digest.size() == 64 && digest.find_first_not_of("0123456789abcdef") == digest.npos;
}

bool supported(const Hardware& hardware) {
    if (hardware.devices.size() != 1 || hardware.cpu_model.empty() ||
        hardware.cpu_topology.empty() || hardware.available_cpus == 0) return false;
    const auto& device = hardware.devices.front();
    const auto& target = device.target;
    return device.exclusive && !device.uuid.empty() && !target.os_arch.empty() &&
        !target.gpu_model.empty() && !target.pci_id.empty() &&
        std::ranges::find(release_sass, target.compute_capability) != release_sass.end() &&
        target.total_vram_mib && !target.driver.empty() && !target.runtime.empty();
}

std::size_t usable_vram_mib(const Device& device) {
    const auto budget = memory::from_mib(device.target.total_vram_mib, device.free_vram_mib,
                                         default_coin.algo.memory);
    return static_cast<std::size_t>(budget.usable_mib.value_or(0));
}

std::optional<Profile> admit(const Device& device, const Package& package, Layout layout,
                             unsigned workers) {
    const auto& memory = default_coin.algo.memory;
    if (layout != Layout::compact && layout != Layout::standard) return {};
    if (usable_vram_mib(device) <
        (layout == Layout::standard ? memory.min_12g_usable_mib : memory.min_8g_usable_mib))
        return {};

    const Artifact* found = nullptr;
    for (const auto& artifact : package.artifacts) {
        if (artifact.variant != release_variant || artifact.layout != layout) continue;
        if (found) return {}; // Ambiguous release artifact for this layout.
        found = &artifact;
    }
    if (!found || !sha256(found->binary_sha256) || !sha256(found->kernel_sha256) ||
        std::ranges::find(found->qualified_targets, device.target) == found->qualified_targets.end())
        return {};

    return Profile{workers, {{device.uuid, found->layout, found->variant,
                               found->binary_sha256, found->kernel_sha256}}};
}

std::vector<Profile> candidates_for(const Device& device, const Package& package,
                                    const Profile& baseline) {
    std::vector<Profile> candidates{baseline};
    const auto layout = baseline.devices.front().layout;
    for (auto workers = baseline.workers; workers > 1; --workers) {
        auto profile = baseline;
        profile.workers = workers - 1;
        candidates.push_back(std::move(profile));
    }
    if (layout == Layout::standard) {
        if (auto compact = admit(device, package, Layout::compact, baseline.workers)) {
            for (auto workers = baseline.workers; workers > 0; --workers) {
                compact->workers = workers;
                candidates.push_back(*compact);
            }
        }
    }
    return candidates;
}

bool valid_solutions(const FixtureGraph& graph, std::vector<c29s::Proof>& solutions) {
    if (solver::exceeds_solution_limit(solutions.size(), solution_limit)) return false;
    std::ranges::sort(solutions);
    if (std::ranges::adjacent_find(solutions) != solutions.end()) return false;
    return std::ranges::all_of(solutions, [&](const auto& proof) {
        return static_cast<bool>(c29s::verify(graph.pre_pow, graph.nonce, proof));
    });
}

bool valid_fixture(const Fixture& fixture, const Package& package) {
    if (fixture.graphs.size() != fixture_graphs) return false;
    unsigned positive_graphs = 0;
    for (std::size_t i = 0; i < fixture.graphs.size(); ++i) {
        const auto& graph = fixture.graphs[i];
        if (graph.pre_pow.empty() || graph.pre_pow.size() > c29s::max_pre_pow_bytes ||
            solver::exceeds_solution_limit(graph.solutions.size(), solution_limit)) return false;
        for (const auto& previous : std::span(fixture.graphs).first(i)) {
            if (previous.pre_pow == graph.pre_pow && previous.nonce == graph.nonce) return false;
        }
        auto sorted = graph.solutions;
        if (!valid_solutions(graph, sorted) || sorted != graph.solutions) return false;
        if (!sorted.empty()) ++positive_graphs;
    }
    return positive_graphs >= 2 && fixture_digest(fixture) == package.fixture_digest;
}

bool clean(const Health& health) {
    return health.stable && health.solution_limit == solution_limit && !health.faults &&
        !health.retries && !health.fallbacks && !health.truncations && !health.duplicates;
}

bool check(BenchmarkProvider& provider, const Profile& profile, const Fixture& fixture, Deadline deadline) {
    if (Clock::now() >= deadline) return false;
    auto observed = provider.check(profile, fixture, deadline);
    if (Clock::now() >= deadline || !observed || !clean(observed->health) ||
        observed->graphs.size() != fixture.graphs.size()) return false;
    for (std::size_t i = 0; i < fixture.graphs.size(); ++i) {
        const auto& expected = fixture.graphs[i];
        auto& actual = observed->graphs[i];
        if (actual.nonce != expected.nonce || !valid_solutions(expected, actual.solutions) ||
            actual.solutions != expected.solutions) return false;
    }
    return Clock::now() < deadline;
}

template<class Samples>
double median(Samples samples) {
    std::ranges::sort(samples);
    const auto mid = samples.size() / 2;
    return samples.size() % 2 ? samples[mid] : std::midpoint(samples[mid - 1], samples[mid]);
}

std::optional<double> timing(BenchmarkProvider& provider, const Profile& profile,
                             TimingRequest request, Deadline deadline) {
    if (Clock::now() >= deadline || deadline - Clock::now() <= request.settle_before) return {};
    const auto result = provider.measure(profile, request, deadline);
    if (Clock::now() >= deadline || !result || !clean(result->health) ||
        result->steady_ms.size() != request.graphs) return {};
    const auto& samples = result->steady_ms;
    if (!std::ranges::all_of(samples, [](double ms) {
        return std::isfinite(ms) && ms > 0 && ms <= 110000;
    })) return {};
    const double mean = std::accumulate(samples.begin(), samples.end(), 0.0) /
                        static_cast<double>(samples.size());
    double squares = 0;
    for (double ms : samples) {
        const auto relative = (ms - mean) / mean;
        squares += relative * relative;
    }
    if (std::sqrt(squares / static_cast<double>(samples.size())) > 0.03) return {};
    return median(samples);
}

// Exact bootstrap over four paired block effects. This avoids random seeds and
// treating graphs within a single block as independent paired trials.
double lower_bootstrap_bound(const std::array<double, 4>& gains) {
    std::array<double, 256> medians{};
    std::size_t i = 0;
    for (double a : gains)
        for (double b : gains)
            for (double c : gains)
                for (double d : gains)
                    medians[i++] = median(std::array{a, b, c, d});
    std::ranges::sort(medians);
    return medians[6]; // Lower 2.5th percentile of the exact resampling distribution.
}

struct Confirmation {
    Reason reason;
    double gain_percent = 0;
};

Confirmation confirm(BenchmarkProvider& provider, const Profile& baseline,
                     const Profile& candidate, unsigned graphs, Deadline deadline) {
    if (deadline - Clock::now() <= confirm_settling) return {Reason::budget};
    const std::array order{false, true, true, false, true, false, false, true};
    std::array<double, 4> gains{};
    const auto failure = [&] {
        return Confirmation{Clock::now() >= deadline ? Reason::budget : Reason::measurement_failed};
    };
    for (std::size_t pair = 0; pair < gains.size(); ++pair) {
        const auto candidate_first = order[pair * 2];
        const auto settle = pair == 0 ? std::chrono::seconds::zero() : settle_gap;
        if (deadline - Clock::now() <= settle) return {Reason::budget};
        const auto first = timing(provider, candidate_first ? candidate : baseline,
                                  {graphs, 8, settle}, deadline);
        if (!first) return failure();
        if (deadline - Clock::now() <= settle_gap) return {Reason::budget};
        const auto second = timing(provider, candidate_first ? baseline : candidate,
                                   {graphs, 8, settle_gap}, deadline);
        if (!second) return failure();
        const auto reference = candidate_first ? *second : *first;
        const auto contender = candidate_first ? *first : *second;
        gains[pair] = (reference - contender) / reference;
        if (gains[pair] < -minimum_gain) return {Reason::no_clear_gain};
    }
    const auto gain = median(gains);
    auto deviations = gains;
    for (auto& value : deviations) value = std::abs(value - gain);
    if (gain <= std::max(minimum_gain, 2 * median(deviations)) || lower_bootstrap_bound(gains) <= 0)
        return {Reason::no_clear_gain};
    return {Reason::confirmed, gain * 100};
}

Decision tune(const Options& options, const Package& package, const Fixture& fixture,
              const Hardware& hardware, const Profile& baseline, BenchmarkProvider& provider,
              Deadline deadline) {
    if (!valid_fixture(fixture, package)) return fallback(Reason::invalid_fixture);
    const auto candidates = candidates_for(hardware.devices.front(), package, baseline);
    const auto key = detail::fingerprint(hardware, baseline, candidates, package);
    const auto& cache = options.cache_directory;
    if (options.mode != Mode::retune) {
        if (const auto hit = detail::load_profile(cache, key, candidates.size())) {
            if (check(provider, candidates[*hit], fixture, deadline)) {
                if (*hit == 0) return {Source::cache, Reason::cache_hit, {}, {}, false};
                return {Source::cache, Reason::cache_hit, candidates[*hit], {}, false};
            }
            return fallback(Clock::now() >= deadline ? Reason::budget : Reason::correctness_failed);
        }
    }

    const auto warmup = timing(provider, baseline, {16, 0, {}}, deadline);
    if (!warmup || !check(provider, baseline, fixture, deadline))
        return fallback(Clock::now() >= deadline ? Reason::budget : Reason::baseline_failed);
    const auto graphs = static_cast<unsigned>(std::round(std::clamp(3000.0 / *warmup, 16.0, 32.0)));
    const TimingRequest screen{graphs, 8, {}};
    const auto baseline_time = timing(provider, baseline, screen, deadline);
    if (!baseline_time) return fallback(Clock::now() >= deadline ? Reason::budget : Reason::baseline_failed);

    double best_time = *baseline_time;
    std::size_t best_worker = 0;
    std::size_t best = 0;
    bool compact_wins = false;
    auto screen_status = Reason::no_clear_gain;
    const auto trial = [&](std::size_t index) -> std::optional<double> {
        if (Clock::now() >= deadline) return {};
        if (!check(provider, candidates[index], fixture, deadline)) {
            screen_status = Reason::correctness_failed;
            return {};
        }
        const auto result = timing(provider, candidates[index], screen, deadline);
        if (!result && screen_status == Reason::no_clear_gain) screen_status = Reason::measurement_failed;
        if (result && *result < best_time) {
            best_time = *result;
            best = index;
        }
        return result;
    };
    for (std::size_t i = 1; i < candidates.size(); ++i) {
        if (candidates[i].devices == baseline.devices) {
            if (trial(i) && best == i) best_worker = i;
        } else if (candidates[i].workers == baseline.workers) {
            const auto compact_time = trial(i);
            compact_wins = compact_time && *compact_time < *baseline_time;
        }
    }
    if (best_worker && compact_wins && deadline - Clock::now() > confirm_settling) {
        for (std::size_t i = 1; i < candidates.size(); ++i) {
            if (candidates[i].devices != baseline.devices &&
                candidates[i].workers == candidates[best_worker].workers) {
                trial(i);
                break;
            }
        }
    }
    if (Clock::now() >= deadline) return fallback(Reason::budget);

    if (!best) {
        auto decision = fallback(screen_status);
        if (screen_status == Reason::no_clear_gain) decision.persisted = detail::save_profile(cache, key, 0);
        return decision;
    }
    if (!check(provider, candidates[best], fixture, deadline))
        return fallback(Clock::now() >= deadline ? Reason::budget : Reason::correctness_failed);
    const auto result = confirm(provider, baseline, candidates[best], graphs, deadline);
    if (Clock::now() >= deadline) return fallback(Reason::budget);
    if (result.reason != Reason::confirmed) {
        auto decision = fallback(result.reason);
        if (result.reason == Reason::no_clear_gain && screen_status == Reason::no_clear_gain)
            decision.persisted = detail::save_profile(cache, key, 0);
        return decision;
    }
    const auto persisted = detail::save_profile(cache, key, best);
    return {Source::tuned, Reason::confirmed, candidates[best], result.gain_percent, persisted};
}

} // namespace

Decision select(const Options& options, const Package& package, const Fixture& fixture,
                HardwareProvider& hardware, BenchmarkProvider& benchmark) {
    const bool manual = options.workers || options.layout;
    const Decision invalid{Source::invalid_override, Reason::unsafe_override, {}, {}, false};
    if (manual && options.workers && (*options.workers == 0 || *options.workers > worker_limit))
        return invalid;
    if (!manual && options.mode == Mode::off) return fallback(Reason::disabled);

    const auto budget = std::min(options.budget, std::chrono::milliseconds(maximum_budget));
    if (budget <= std::chrono::milliseconds::zero()) return manual ? invalid : fallback(Reason::budget);
    const auto deadline = Clock::now() + budget;
    try {
        const auto snapshot = hardware.probe(deadline);
        if (Clock::now() >= deadline) return manual ? invalid : fallback(Reason::budget);
        if (!snapshot || !supported(*snapshot)) return manual ? invalid : fallback(Reason::unsupported);
        const auto workers = std::min(worker_limit, snapshot->available_cpus);
        const auto& device = snapshot->devices.front();
        const auto budget = memory::from_mib(device.target.total_vram_mib,
            device.free_vram_mib, default_coin.algo.memory);
        const auto decision = memory::admit(default_coin.algo.memory,
            memory::LayoutPreference::auto_select, budget);
        const auto layout = decision.admitted && decision.selected == memory::LayoutPreference::layout_12g
            ? Layout::standard : Layout::compact;
        if (manual) {
            const auto requested_workers = options.workers.value_or(workers);
            if (requested_workers > workers) return invalid;
            const auto profile = admit(device, package, options.layout.value_or(layout), requested_workers);
            return profile ? Decision{Source::manual, Reason::manual, profile, {}, false} : invalid;
        }
        const auto baseline = admit(device, package, layout, workers);
        if (!baseline) return fallback(Reason::unsupported);
        return tune(options, package, fixture, *snapshot, *baseline, benchmark, deadline);
    } catch (const std::exception&) {
        return manual ? invalid : fallback(Reason::provider_failure);
    }
}

} // namespace tst::autotune
