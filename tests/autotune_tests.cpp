// SPDX-License-Identifier: GPL-3.0-or-later
#include "tst/autotune.hpp"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace tst::autotune;
using namespace std::chrono_literals;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

FixtureGraph read_positive(const std::filesystem::path& file) {
    std::ifstream input(file);
    std::string header;
    std::uint32_t nonce = 0;
    std::string edges;
    require(static_cast<bool>(input >> header >> nonce >> edges), "positive proof fixture is missing");
    const auto bytes = tst::c29s::parse_hex(header);
    const auto parsed = tst::c29s::parse_proof(edges);
    tst::c29s::Proof proof{};
    require(parsed.size() == proof.size(), "unexpected fixture cycle length");
    std::ranges::copy(parsed, proof.begin());
    return {bytes, nonce, {proof}};
}

Fixture read_fixture(const std::filesystem::path& synthetic, const std::filesystem::path& mainnet) {
    Fixture fixture{{read_positive(synthetic), read_positive(mainnet)}};
    const auto bytes = fixture.graphs.front().pre_pow;
    const auto nonce = fixture.graphs.front().nonce;
    // The mock supplies empty sets for the other synthetic fixture entries.
    for (unsigned i = 1; i <= 14; ++i) fixture.graphs.push_back({bytes, nonce + i, {}});
    return fixture;
}

class FakeHardware : public HardwareProvider {
public:
    Hardware state{"test CPU", "test topology", 8,
        {{{"test OS", "test GPU", "1234:5678", 89, 12288, "test driver", "test runtime"},
          "test UUID", 11000, true}}};
    unsigned probes = 0;

    std::optional<Hardware> probe(Deadline) override {
        ++probes;
        return state;
    }
};

class FakeBenchmark : public BenchmarkProvider {
public:
    enum class Fault {
        none, drop_proof, duplicate, invalid_proof, wrong_nonce, limit, fault,
        retry, fallback, truncation, unstable
    };
    struct Call {
        Profile profile;
        TimingRequest request;
    };

    std::vector<Call> timings;
    std::vector<Profile> fixtures;
    Fault fault = Fault::none;
    bool fail_baseline = false;
    bool expire = false;
    bool throws = false;
    bool confirmation_regression = false;
    bool bad_measurements = false;
    double worker_gain = 8;
    double compact_gain = 4;

    std::optional<FixtureResult> check(const Profile& profile, const Fixture& fixture, Deadline) override {
        fixtures.push_back(profile);
        FixtureResult result{{.stable = true, .solution_limit = 64}, {}};
        for (const auto& graph : fixture.graphs) result.graphs.push_back({graph.nonce, graph.solutions});
        if (!fail_baseline && profile.workers != 2) return result;
        auto& first = result.graphs.front();
        switch (fault) {
        case Fault::none: break;
        case Fault::drop_proof: first.solutions.clear(); break;
        case Fault::duplicate: first.solutions.push_back(first.solutions.front()); break;
        case Fault::invalid_proof: first.solutions.front().front() = 0; break;
        case Fault::wrong_nonce: ++first.nonce; break;
        case Fault::limit: result.health.solution_limit = 65; break;
        case Fault::fault: result.health.faults = 1; break;
        case Fault::retry: result.health.retries = 1; break;
        case Fault::fallback: result.health.fallbacks = 1; break;
        case Fault::truncation: result.health.truncations = 1; break;
        case Fault::unstable: result.health.stable = false; break;
        }
        return result;
    }

    std::optional<TimingResult> measure(const Profile& profile, TimingRequest request,
                                        Deadline deadline) override {
        timings.push_back({profile, request});
        if (throws) throw std::runtime_error("mock provider failed");
        if (expire) std::this_thread::sleep_until(deadline);
        double ms = 200;
        if (profile.workers == 1) ms += 5;
        if (profile.workers == 2) ms -= worker_gain;
        if (profile.devices.front().layout == Layout::compact) ms -= compact_gain;
        if (confirmation_regression && request.settle_before > 0s && profile.workers == 2) ms += 20;
        TimingResult result{{.stable = true, .solution_limit = 64}, std::vector<double>(request.graphs, ms)};
        if (bad_measurements && profile.workers == 2) result.steady_ms.front() = 0.0;
        return result;
    }
};

Package make_package(const Hardware& hardware, const Fixture& fixture) {
    const auto& target = hardware.devices.front().target;
    return {{
        {Layout::standard, "sch1-64k", std::string(64, 'a'), std::string(64, 'b'), {target}},
        {Layout::compact, "sch1-64k", std::string(64, 'c'), std::string(64, 'd'), {target}},
        {Layout::standard, "track-a-s0", std::string(64, 'e'), std::string(64, 'f'), {target}},
    }, fixture_digest(fixture)};
}

void test_admission(const Fixture& fixture) {
    FakeHardware hardware;
    FakeBenchmark benchmark;
    auto package = make_package(hardware.state, fixture);
    Options options{.cache_directory = {}};
    require(select(options, package, fixture, hardware, benchmark).reason == Reason::disabled,
            "default mode must be inert");
    require(hardware.probes == 0, "default mode probed hardware");

    options.workers = 2;
    const auto manual = select(options, package, fixture, hardware, benchmark);
    require(manual.source == Source::manual && manual.profile && manual.profile->workers == 2 &&
            manual.profile->devices.front().layout == Layout::standard, "manual worker override failed");
    options.workers = 0;
    require(select(options, package, fixture, hardware, benchmark).source == Source::invalid_override,
            "zero workers was accepted");
    options.workers = 3;
    hardware.state.available_cpus = 2;
    require(select(options, package, fixture, hardware, benchmark).source == Source::invalid_override,
            "worker override exceeded available CPUs");
    options.workers.reset();
    options.layout = Layout::compact;
    package.artifacts[1].qualified_targets.clear();
    require(select(options, package, fixture, hardware, benchmark).source == Source::invalid_override,
            "unqualified manual layout was accepted");
    package = make_package(hardware.state, fixture);
    hardware.state.devices.front().target.total_vram_mib = 8192;
    hardware.state.devices.front().free_vram_mib = 7168;
    package = make_package(hardware.state, fixture);
    require(select(options, package, fixture, hardware, benchmark).source == Source::manual,
            "compact layout was rejected at the minimum");
    options.layout = Layout::standard;
    require(select(options, package, fixture, hardware, benchmark).source == Source::invalid_override,
            "standard layout was allowed on an 8 GiB GPU");
    options.layout = Layout::compact;
    --hardware.state.devices.front().free_vram_mib;
    require(select(options, package, fixture, hardware, benchmark).source == Source::invalid_override,
            "layout was allowed below the memory threshold");

    require(benchmark.timings.empty() && benchmark.fixtures.empty(), "manual selection benchmarked");
    options.layout.reset();
    options.mode = Mode::automatic;
    hardware.state.devices.front().free_vram_mib = 7168;
    require(select(options, package, fixture, hardware, benchmark).reason == Reason::no_clear_gain &&
            !benchmark.timings.empty(), "qualified compact path did not screen the bounded worker set");
    for (const auto& trial : benchmark.timings) {
        require(trial.profile.workers <= 2 && trial.profile.devices.front().layout == Layout::compact &&
                trial.profile.devices.front().variant == "sch1-64k", "screen attempted an inadmissible profile");
    }

    hardware.state.devices.push_back(hardware.state.devices.front());
    require(select(options, package, fixture, hardware, benchmark).reason == Reason::unsupported,
            "unqualified multi-GPU configuration was accepted");
    hardware.state.devices.pop_back();
    hardware.state.devices.front().exclusive = false;
    require(select(options, package, fixture, hardware, benchmark).reason == Reason::unsupported,
            "shared GPU was accepted");
    hardware.state.devices.front().exclusive = true;
    hardware.state.devices.front().target.compute_capability = 90;
    package = make_package(hardware.state, fixture);
    require(select(options, package, fixture, hardware, benchmark).reason == Reason::unsupported,
            "architecture without an exact packaged SASS target was accepted");
}

void test_measurement(const Fixture& fixture) {
    FakeHardware hardware;
    const auto package = make_package(hardware.state, fixture);
    const Options options{.mode = Mode::automatic, .cache_directory = {}};
    FakeBenchmark benchmark;
    const auto selected = select(options, package, fixture, hardware, benchmark);
    require(selected.source == Source::tuned && selected.profile && selected.confirmed_gain_percent &&
            *selected.confirmed_gain_percent > 5.9 && selected.profile->workers == 2 &&
            selected.profile->devices.front().layout == Layout::compact, "combined winner was not confirmed");
    require(benchmark.timings.size() == 14, "unexpected startup block count");
    require(benchmark.timings.front().request.graphs == 16, "incorrect baseline warmup");
    require(benchmark.timings[1].request.graphs == 16 &&
            benchmark.timings[1].request.warmup_graphs == 8, "wrong block sizing for the mock workload");
    const std::array order{false, true, true, false, true, false, false, true};
    for (std::size_t i = 0; i < order.size(); ++i) {
        const auto& trial = benchmark.timings[i + 6];
        require((trial.profile == *selected.profile) == order[i], "confirm pairing order changed");
        require(trial.request.settle_before == (i == 0 ? 0s : 5s), "confirm settling changed");
    }
    require(benchmark.fixtures.back() == *selected.profile &&
            std::ranges::count(benchmark.fixtures, *selected.profile) == 2, "finalist fixture was not repeated");

    benchmark = {};
    benchmark.confirmation_regression = true;
    require(select(options, package, fixture, hardware, benchmark).reason == Reason::no_clear_gain,
            "regression in paired confirmation was accepted");

    benchmark = {};
    benchmark.compact_gain = 0;
    benchmark.worker_gain = 0.5;
    require(select(options, package, fixture, hardware, benchmark).reason == Reason::no_clear_gain,
            "sub-threshold gain was accepted");

    benchmark = {};
    benchmark.throws = true;
    require(select(options, package, fixture, hardware, benchmark).reason == Reason::provider_failure,
            "provider exception escaped fallback");

    benchmark = {};
    benchmark.expire = true;
    auto bounded = options;
    bounded.budget = 3ms;
    require(select(bounded, package, fixture, hardware, benchmark).reason == Reason::budget &&
            benchmark.timings.size() <= 1, "expired deadline did not stop measurement");

    benchmark = {};
    bounded.budget = 30s;
    require(select(bounded, package, fixture, hardware, benchmark).reason == Reason::budget &&
            benchmark.timings.size() == 5, "confirmation started without time for required settling");
}

void test_correctness(const Fixture& fixture) {
    FakeHardware hardware;
    auto package = make_package(hardware.state, fixture);
    package.artifacts[1].qualified_targets.clear();
    const Options options{.mode = Mode::automatic, .cache_directory = {}};
    using Fault = FakeBenchmark::Fault;
    for (const auto fault : {Fault::drop_proof, Fault::duplicate, Fault::invalid_proof, Fault::wrong_nonce,
                            Fault::limit, Fault::fault, Fault::retry, Fault::fallback, Fault::truncation,
                            Fault::unstable}) {
        FakeBenchmark benchmark;
        benchmark.fault = fault;
        const auto rejected = select(options, package, fixture, hardware, benchmark);
        require(rejected.source == Source::default_path && !rejected.profile &&
                rejected.reason == Reason::correctness_failed, "bad candidate was not rejected");
        require(std::ranges::none_of(benchmark.timings, [](const auto& trial) {
            return trial.profile.workers == 2;
        }), "failed candidate was timed");
    }

    FakeBenchmark benchmark;
    benchmark.bad_measurements = true;
    require(!select(options, package, fixture, hardware, benchmark).profile, "invalid timing was selected");
    benchmark = {};
    benchmark.fail_baseline = true;
    benchmark.fault = Fault::drop_proof;
    require(select(options, package, fixture, hardware, benchmark).reason == Reason::baseline_failed &&
            benchmark.timings.size() == 1, "bad baseline did not stop the screen");

    benchmark = {};
    auto changed = fixture;
    changed.graphs.front().solutions.clear();
    require(select(options, package, changed, hardware, benchmark).reason == Reason::invalid_fixture &&
            benchmark.timings.empty(), "invalid known-answer fixture reached the benchmark provider");
    ++package.fixture_digest.front();
    require(select(options, package, fixture, hardware, benchmark).reason == Reason::invalid_fixture,
            "a panel with a stale digest was accepted");
}

struct TemporaryDirectory {
    std::filesystem::path path;
    explicit TemporaryDirectory(const std::filesystem::path& parent)
        : path(parent / ("autotune-test-" + std::to_string(Clock::now().time_since_epoch().count()))) {
        require(std::filesystem::create_directory(path), "could not reserve test cache directory");
    }

    ~TemporaryDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
};

void test_cache(const Fixture& fixture, const std::filesystem::path& parent) {
    const TemporaryDirectory temp(parent);
    FakeHardware hardware;
    auto package = make_package(hardware.state, fixture);
    Options options{.mode = Mode::automatic, .cache_directory = temp.path};
    FakeBenchmark benchmark;
    const auto first = select(options, package, fixture, hardware, benchmark);
    require(first.source == Source::tuned && first.persisted, "winner was not cached");

    benchmark = {};
    hardware.state.devices.front().free_vram_mib -= 50;
    const auto hit = select(options, package, fixture, hardware, benchmark);
    require(hit.source == Source::cache && hit.profile == first.profile && benchmark.timings.empty() &&
            benchmark.fixtures.size() == 1, "cache hit did not reload and recheck the winner");

    benchmark = {};
    benchmark.fault = FakeBenchmark::Fault::drop_proof;
    const auto rejected = select(options, package, fixture, hardware, benchmark);
    require(!rejected.profile && rejected.reason == Reason::correctness_failed &&
            benchmark.timings.empty(), "cached profile bypassed revalidation");

    const auto path = std::filesystem::directory_iterator(temp.path)->path();
    std::ofstream(path) << "tst-autotune-v1\n" << path.stem().string() << '\n';
    benchmark = {};
    require(select(options, package, fixture, hardware, benchmark).source == Source::tuned,
            "truncated cache was not rebuilt");
    std::ofstream(path) << std::string(400, 'x');
    benchmark = {};
    require(select(options, package, fixture, hardware, benchmark).source == Source::tuned,
            "corrupt cache was not rebuilt");

    auto new_package = package;
    new_package.artifacts[1].binary_sha256.assign(64, 'f');
    require(select(options, new_package, fixture, hardware, benchmark).source == Source::tuned,
            "binary identity did not invalidate the cache");
    new_package = package;
    new_package.artifacts[1].kernel_sha256.assign(64, 'f');
    require(select(options, new_package, fixture, hardware, benchmark).source == Source::tuned,
            "kernel identity did not invalidate the cache");
    hardware.state.cpu_topology += " updated affinity";
    require(select(options, package, fixture, hardware, benchmark).source == Source::tuned,
            "CPU topology did not invalidate the cache");
    hardware.state.devices.front().target.driver += " updated";
    package = make_package(hardware.state, fixture);
    require(select(options, package, fixture, hardware, benchmark).source == Source::tuned,
            "driver change did not invalidate the cache");

    options.mode = Mode::retune;
    require(select(options, package, fixture, hardware, benchmark).source == Source::tuned,
            "retune reused the cache");

    options.cache_directory = path; // An existing file cannot be used as a cache directory.
    const auto no_write = select(options, package, fixture, hardware, benchmark);
    require(no_write.source == Source::tuned && !no_write.persisted, "cache I/O failure lost the winner");

    options.cache_directory = temp.path;
    benchmark = {};
    benchmark.worker_gain = 0;
    benchmark.compact_gain = 0;
    const auto default_result = select(options, package, fixture, hardware, benchmark);
    require(!default_result.profile && default_result.persisted, "safe default was not cached");
    options.mode = Mode::automatic;
    benchmark = {};
    const auto default_hit = select(options, package, fixture, hardware, benchmark);
    require(default_hit.source == Source::cache && !default_hit.profile && benchmark.timings.empty(),
            "cached default changed the normal launch path");
}

} // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 4, "expected fixture and test directory arguments");
        const auto fixture = read_fixture(argv[1], argv[2]);
        test_admission(fixture);
        test_measurement(fixture);
        test_correctness(fixture);
        test_cache(fixture, argv[3]);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
