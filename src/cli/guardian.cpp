// SPDX-License-Identifier: GPL-3.0-or-later
#include "guardian.hpp"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <thread>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace tst::guardian {
namespace {
using namespace std::chrono_literals;
using supervisor::Action;
constexpr std::uintmax_t journal_limit = 256 * 1024;

std::optional<Snapshot> read_snapshot(const std::filesystem::path& path) {
    std::ifstream file(path);
    std::array<char, 512> bytes{};
    file.getline(bytes.data(), bytes.size());
    if (!file) return {};
    std::istringstream line(bytes.data());
    Snapshot s;
    if (!(line >> s.elapsed_ms >> s.graphs >> s.graphs_started >> s.submissions >> s.accepted >> s.rejected >> s.stale >>
          s.pool_failures >> s.reconnects >> s.timeouts >> s.lost >> s.mining)) return {};
    line >> s.reason;
    if (s.reason.find_first_not_of("abcdefghijklmnopqrstuvwxyz_") != s.reason.npos) s.reason.clear();
    return s;
}

std::string totals_json(const Snapshot& s) {
    return ",\"graphs_completed\":" + std::to_string(s.graphs) +
        ",\"graphs_started\":" + std::to_string(s.graphs_started) + ",\"submissions\":" + std::to_string(s.submissions) +
        ",\"accepted\":" + std::to_string(s.accepted) + ",\"rejected\":" + std::to_string(s.rejected) +
        ",\"remote_stale\":" + std::to_string(s.stale) + ",\"pool_failures\":" + std::to_string(s.pool_failures) +
        ",\"reconnects\":" + std::to_string(s.reconnects) + ",\"timeouts\":" + std::to_string(s.timeouts) +
        ",\"lost_submissions\":" + std::to_string(s.lost);
}

std::string_view classify(int code) {
    switch (code) {
    case 0: return "completed";
    case 2: return "configuration";
    case 3: return "pool_session_failed";
    case 4: return "gpu_or_solver_fault";
    case 5: return "device_unavailable";
    case 6: return "gpu_memory_allocation_failed";
    case 127: return "worker_launch_failed";
    case 130: return "graceful_stop";
    default: return "worker_crash";
    }
}

class Journal {
public:
    explicit Journal(const std::filesystem::path& root) {
        std::filesystem::create_directories(root);
        const auto stamp = std::chrono::system_clock::now().time_since_epoch().count();
        directory = root / ("guardian-" + std::to_string(stamp));
        if (!std::filesystem::create_directory(directory))
            throw std::runtime_error("Guardian session directory already exists");
        write("{\"event\":\"guardian\",\"action\":\"starting\"}");
    }

    void write(std::string_view event) {
        const auto path = directory / "diagnostics.jsonl";
        if (bytes >= journal_limit) {
            const auto first = directory / "diagnostics.jsonl.1";
            const auto second = directory / "diagnostics.jsonl.2";
            std::filesystem::remove(second);
            if (std::filesystem::exists(first)) std::filesystem::rename(first, second);
            std::filesystem::rename(path, first);
            bytes = 0;
        }
        const auto time = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        std::ofstream file(path, std::ios::app);
        file.exceptions(std::ios::badbit | std::ios::failbit);
        const auto line = "{\"timestamp_unix_ms\":" + std::to_string(time) + "," + std::string(event.substr(1));
        file << line << '\n';
        file.close();
        bytes += line.size() + 2;
    }

    std::filesystem::path directory;
private:
    std::uintmax_t bytes = 0;
};
}

std::string canonical_pci(std::string_view input) {
    if (input.size() == 16 && input.substr(0, 4) == "0000") input.remove_prefix(4);
    if (input.size() != 12 || input[4] != ':' || input[7] != ':' || input[10] != '.' ||
        input.find_first_not_of("0123456789abcdefABCDEF:.") != input.npos)
        throw std::invalid_argument("Guardian PCI address must look like 0000:01:00.0");
    std::string result(input);
    for (auto& character : result)
        if (character >= 'A' && character <= 'F') character += 'a' - 'A';
    return result;
}

bool Options::thermal() const {
    return std::any_of(limits.begin(), limits.end(), [](unsigned value) { return value != 0; });
}
void Options::validate() const {
    if (directory.empty()) throw std::invalid_argument("Guardian requires --guardian-dir");
    if (thermal() && pci.empty())
        throw std::invalid_argument("Guardian thermal limits require --guardian-pci");
    if (!pci.empty()) (void)canonical_pci(pci);
    if (hysteresis < 1 || hysteresis > 20 || minimum_gps > 100000 ||
        std::any_of(limits.begin(), limits.end(), [&](unsigned limit) {
            return limit && (limit < 30 || limit > 120 || limit <= hysteresis);
        }))
        throw std::invalid_argument("invalid Guardian temperature, hysteresis or graph-rate limit");
}

void Snapshot::add(const Snapshot& other) {
    graphs += other.graphs;
    graphs_started += other.graphs_started;
    submissions += other.submissions;
    accepted += other.accepted;
    rejected += other.rejected;
    stale += other.stale;
    pool_failures += other.pool_failures;
    reconnects += other.reconnects;
    timeouts += other.timeouts;
    lost += other.lost;
}

ThermalGate::ThermalGate(Options options) : options_(std::move(options)) {}

supervisor::Gate ThermalGate::check(const console::BoardSample& sample, Clock::time_point now) {
    if (sample.device_lost) return {Action::stop, "gpu_lost"};
    if (!options_.thermal()) return {};
    const std::array readings{sample.temperature, sample.hotspot_c, sample.memory_c};
    const std::array display_only{sample.core_sensor.display_only,
                                  sample.hotspot_sensor.display_only,
                                  sample.memory_sensor.display_only};
    constexpr std::array<std::string_view, 3> names{"core_hot", "hotspot_hot", "memory_hot"};
    const auto fresh = sample.sampled_at != Clock::time_point{} && now - sample.sampled_at <= 3s;
    bool missing = !fresh;
    bool below_resume = true;
    std::string_view hot;
    for (std::size_t i = 0; i < readings.size(); ++i) {
        if (!options_.limits[i]) continue;
        if (display_only[i]) {
            missing = true;
            continue;
        }
        if (!readings[i] || !std::isfinite(*readings[i]) || *readings[i] < -30 || *readings[i] > 160) {
            missing = true;
            continue;
        }
        if (*readings[i] >= options_.limits[i]) hot = names[i];
        if (*readings[i] > options_.limits[i] - options_.hysteresis) below_resume = false;
    }
    if (missing) {
        if (!missing_since_) missing_since_ = now;
        cool_since_.reset();
        if (now - *missing_since_ >= 5s) return {Action::stop, "temperature_sensor_unavailable"};
        return {Action::pause, "waiting_for_temperature"};
    }
    missing_since_.reset();
    if (!hot.empty()) {
        cooling_ = true;
        cool_since_.reset();
        return {Action::pause, hot};
    }
    if (cooling_) {
        if (!below_resume) cool_since_.reset();
        else if (!cool_since_) cool_since_ = sample.sampled_at;
        if (!cool_since_ || sample.sampled_at - *cool_since_ < 3s) return {Action::pause, "cooling"};
        cooling_ = false;
        cool_since_.reset();
    }
    return {};
}

void checkpoint(const std::filesystem::path& path, const stratum::Statistics& s,
                std::uint64_t elapsed, bool mining, std::string_view reason) noexcept {
    try {
        auto temporary = path;
        temporary += ".tmp";
        std::ofstream file(temporary, std::ios::trunc);
        file << elapsed << ' ' << s.graphs_completed << ' ' << s.graphs_started
             << ' ' << s.submissions << ' ' << s.accepted << ' ' << s.rejected
             << ' ' << s.remote_stale << ' ' << s.pool_failures << ' ' << s.reconnects
             << ' ' << s.timeouts << ' ' << s.lost_submissions << ' ' << mining << ' ' << reason << '\n';
        file.close();
        if (!file) return;
        bool replaced = false;
#ifdef _WIN32
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                replaced = true;
                break;
            }
            if (GetLastError() != ERROR_SHARING_VIOLATION) break;
            std::this_thread::sleep_for(5ms);
        }
#else
        std::error_code rename_error;
        std::filesystem::rename(temporary, path, rename_error);
        replaced = !rename_error;
#endif
        if (!replaced) {
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
        }
    } catch (...) {
    }
}

struct Guardian::Impl {
    Options options;
    Journal journal;
    std::filesystem::path report;
    std::function<void(std::string_view)> output;
    ThermalGate thermal;
    std::unique_ptr<console::BoardMonitor> monitor;
    Snapshot total, current;
    Clock::time_point next_poll{}, next_journal = Clock::now() + 60s;
    unsigned slow_windows = 0;
    bool slow_warning = false;
    bool log_failed = false;
    std::string last_worker_reason;
    supervisor::Gate last_gate{};
    const Clock::time_point started = Clock::now();

    Impl(const Options& cfg, std::filesystem::path path, std::function<void(std::string_view)> out)
        : options(cfg), journal(cfg.directory), report(std::move(path)), output(std::move(out)), thermal(cfg) {
        if (!options.pci.empty()) monitor = std::make_unique<console::BoardMonitor>(canonical_pci(options.pci), true);
    }

    void emit(const std::string& event, bool console = true) {
        try {
            if (!log_failed) journal.write(event);
        } catch (const std::exception&) {
            log_failed = true;
            if (output) output("{\"event\":\"guardian\",\"action\":\"diagnostic_write_failed\"}");
        }
        if (console && output) output(event);
    }

    void collect(bool running) {
        const auto next = read_snapshot(report);
        if (!next || next->elapsed_ms < current.elapsed_ms ||
            (next->elapsed_ms == current.elapsed_ms && next->reason == current.reason)) return;
        if (options.minimum_gps && running && next->mining && current.mining &&
            next->elapsed_ms >= 30000 && next->elapsed_ms > current.elapsed_ms && next->pool_failures == current.pool_failures &&
            next->graphs >= current.graphs) {
            const auto gps = static_cast<double>(next->graphs - current.graphs) * 1000.0 /
                static_cast<double>(next->elapsed_ms - current.elapsed_ms);
            if (gps < options.minimum_gps) {
                if (!slow_warning && ++slow_windows >= 3) {
                    slow_warning = true;
                    emit("{\"event\":\"guardian\",\"action\":\"performance_degraded\",\"gps\":" +
                        std::to_string(gps) + ",\"minimum_gps\":" + std::to_string(options.minimum_gps) + "}");
                }
            } else {
                slow_windows = 0;
                if (slow_warning) emit("{\"event\":\"guardian\",\"action\":\"performance_recovered\"}");
                slow_warning = false;
            }
        } else {
            slow_windows = 0;
        }
        current = *next;
    }

    supervisor::Gate check(bool running) {
        const auto now = Clock::now();
        if (now < next_poll) return last_gate;
        next_poll = now + 250ms;
        if (running) collect(true);
        if (now >= next_journal) {
            next_journal = now + 60s;
            auto sum = total;
            sum.add(current);
            emit("{\"event\":\"guardian\",\"action\":\"checkpoint\"" + totals_json(sum) + "}", false);
        }
        const auto sample = monitor ? monitor->read() : console::BoardSample{};
        auto result = thermal.check(sample, now);
        if (!running && result.action != Action::stop) {
            if (options.graph_limit && total.graphs_started >= *options.graph_limit)
                result = {Action::stop, "graph_limit", 0};
            if (options.share_limit && total.submissions >= *options.share_limit)
                result = {Action::stop, "submission_limit", 0};
        }
        std::error_code error;
        const bool manual = std::filesystem::exists(journal.directory / "pause", error);
        if (result.action != Action::stop && error) result = {Action::stop, "pause_control_unavailable"};
        else if (result.action == Action::run && manual) result = {Action::pause, "operator_pause"};
        if (result.action != last_gate.action || result.reason != last_gate.reason) {
            const auto action = result.action == Action::stop ? "stop" :
                result.action == Action::pause ? "pause" : "resume";
            emit("{\"event\":\"guardian\",\"action\":\"" + std::string(action) +
                "\",\"reason\":\"" + std::string(result.reason) + "\"}");
        }
        last_gate = result;
        return result;
    }

    void stopped(int code) {
        collect(false);
        total.add(current);
        last_worker_reason = current.reason.empty() ? classify(code) : std::string_view(current.reason);
        current = {};
        next_poll = {};
        slow_windows = 0;
        slow_warning = false;
        emit("{\"event\":\"guardian\",\"action\":\"worker_exit\",\"reason\":\"" +
            last_worker_reason + "\",\"exit_code\":" + std::to_string(code) + totals_json(total) + "}");
    }
};

Guardian::Guardian(const Options& cfg, std::filesystem::path report,
                   std::function<void(std::string_view)> output)
    : impl_(std::make_unique<Impl>(cfg, std::move(report), std::move(output))) {}
Guardian::~Guardian() = default;
const std::filesystem::path& Guardian::directory() const { return impl_->journal.directory; }

bool Guardian::pause() {
    try {
        std::ofstream file(impl_->journal.directory / "pause", std::ios::trunc);
        file.close();
        return bool(file);
    } catch (const std::exception&) {
        return false;
    }
}
bool Guardian::resume() {
    try {
        std::error_code error;
        std::filesystem::remove(impl_->journal.directory / "pause", error);
        return !error;
    } catch (const std::exception&) {
        return false;
    }
}
bool Guardian::operator_paused() const {
    std::error_code error;
    return std::filesystem::exists(impl_->journal.directory / "pause", error) && !error;
}

void Guardian::attach(supervisor::Policy& policy) {
    const auto max_attempts = std::to_string(policy.max_restarts + 1);
    policy.gate = [this](bool running) { return impl_->check(running); };
    policy.prepare = [this, max_attempts](std::vector<std::string>& argv, unsigned attempt) {
        const auto remaining = [&](std::string_view flag, std::optional<unsigned> limit, std::uint64_t used) {
            if (!limit || !used) return;
            for (std::size_t i = 1; i + 1 < argv.size(); ++i)
                if (argv[i] == flag) {
                    argv[i + 1] = std::to_string(used < *limit ? *limit - used : 1);
                    break;
                }
        };
        remaining("--max-graphs", impl_->options.graph_limit, impl_->total.graphs_started);
        remaining("--shares", impl_->options.share_limit, impl_->total.submissions);
        std::filesystem::remove(impl_->report);
        argv.insert(argv.end(), {"--guardian-checkpoint", impl_->report.string(),
                                 "--guardian-nonce-first", std::to_string(attempt + 1),
                                 "--guardian-nonce-stride", max_attempts});
    };
    policy.worker_stopped = [this](int code) { impl_->stopped(code); };
    const auto watchdog_log = policy.log;
    policy.log = [this, watchdog_log](std::string_view event) {
        impl_->emit(std::string(event), false);
        if (watchdog_log) watchdog_log(event);
    };
}

void Guardian::finish(const supervisor::Outcome& result) {
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - impl_->started).count();
    const auto& reason = result.reason == "worker_exited" && !impl_->last_worker_reason.empty()
        ? impl_->last_worker_reason : result.reason;
    impl_->emit("{\"event\":\"guardian\",\"action\":\"exit\",\"reason\":\"" + reason +
        "\",\"elapsed_ms\":" + std::to_string(elapsed) + ",\"restarts\":" + std::to_string(result.restarts) +
        ",\"hangs\":" + std::to_string(result.hangs) + totals_json(impl_->total) + "}");
    std::error_code ignored;
    std::filesystem::remove(impl_->report, ignored);
    auto temporary = impl_->report;
    temporary += ".tmp";
    std::filesystem::remove(temporary, ignored);
}
} // namespace tst::guardian
