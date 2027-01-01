// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <cstdint>
#include <string_view>

namespace tst::stratum {

enum class ProductiveState { starting, mining, recovering, degraded, failed };
inline std::string_view productive_state_name(ProductiveState state) {
    switch (state) {
    case ProductiveState::starting: return "starting";
    case ProductiveState::mining: return "mining";
    case ProductiveState::recovering: return "recovering";
    case ProductiveState::degraded: return "degraded";
    case ProductiveState::failed: return "recovery_required";
    }
    return "starting";
}

struct ProductiveProgress {
    std::uint64_t useful = 0, solver = 0, dropped = 0, retries = 0, fallbacks = 0;
};
struct ProductiveDecision {
    ProductiveState state = ProductiveState::starting;
    std::string_view reason = "waiting_for_work";
    double useful_gps = 0, reference_gps = 0;
};

// Owner-thread, monotonic-clock health policy. Disconnects suspend active
// observation time without erasing failure history; ordinary job changes do
// not erase retry history. Absolute rates are never compared across GPUs.
// Persistent failure stops the worker for bounded supervisor solver
// reinitialization; it never silently resets.
class ConsecutiveRecoveryBudget {
public:
    bool consume() { if (used_ >= limit) return false; ++used_; return true; }
    void fast_completion() { used_ = 0; }
private:
    static constexpr unsigned limit = 8;
    unsigned used_ = 0;
};

class ProductiveHealth {
public:
    ProductiveDecision update(std::uint64_t now, bool active, ProductiveProgress progress,
                              bool rate_limited = false) {
        if (decision_.state == ProductiveState::failed) return decision_;
        const bool reset = now < last_at_ || progress.useful < prior_.useful ||
            progress.solver < prior_.solver || progress.retries < prior_.retries ||
            progress.dropped < prior_.dropped || progress.fallbacks < prior_.fallbacks;
        if (!initialized_ || reset) {
            initialized_ = true;
            last_at_ = now;
            active_before_ = active;
            prior_ = progress;
            observed_retries_ = progress.retries;
            if (reset) {
                healthy_windows_ = 0;
                decision_.reference_gps = 0;
                bad_windows_ = 0;
                consecutive_retry_windows_ = 0;
            }
            active_ms_ = 0;
            limited_window_ = false;
            decision_ = {ProductiveState::starting, active ? "startup_grace" : "waiting_for_work", 0, decision_.reference_gps};
            return decision_;
        }
        if (active_before_) active_ms_ += now - last_at_;
        last_at_ = now;
        active_before_ = active;
        limited_window_ = limited_window_ || (active && rate_limited);
        if (!active) {
            decision_ = {ProductiveState::starting, "waiting_for_work", 0, decision_.reference_gps};
            return decision_;
        }
        if (progress.retries > observed_retries_) {
            observed_retries_ = progress.retries;
            if (decision_.state == ProductiveState::starting || decision_.state == ProductiveState::mining) {
                decision_.state = ProductiveState::recovering;
                decision_.reason = "solver_retry";
            }
        }
        if (active_ms_ < window_ms) return decision_;
        const auto useful = progress.useful - prior_.useful;
        const auto solver = progress.solver - prior_.solver;
        const auto dropped = progress.dropped - prior_.dropped;
        const auto retries = progress.retries - prior_.retries;
        const auto fallbacks = progress.fallbacks - prior_.fallbacks;
        const bool limited = limited_window_;
        limited_window_ = false;
        prior_ = progress;
        decision_.useful_gps = 1000.0 * static_cast<double>(useful) / static_cast<double>(active_ms_);
        active_ms_ = 0;
        const bool retry_heavy = retries != 0 && static_cast<double>(std::max(retries, fallbacks)) >=
            0.5 * static_cast<double>(std::max<std::uint64_t>(1, solver));
        if (retries != 0 || fallbacks != 0) ++consecutive_retry_windows_;
        else consecutive_retry_windows_ = 0;
        const bool sustained_retries = consecutive_retry_windows_ >= 2;
        const bool calibrated = healthy_windows_ >= 2 && decision_.reference_gps > 0;
        const bool low_rate = calibrated && decision_.useful_gps < decision_.reference_gps * 0.5;
        const bool churn = dropped > useful / 2 && (low_rate || useful == 0);
        const bool no_useful_progress = useful == 0 && solver != 0;
        // External limitations suspend rate-only escalation. They never
        // suppress actual recovery faults or clear accrued eligible windows.
        if (retry_heavy || sustained_retries || ((low_rate || no_useful_progress) && !churn && !limited)) {
            ++bad_windows_;
            decision_.reason = retry_heavy ? "sustained_solver_fallback" :
                sustained_retries ? "sustained_solver_retries" :
                dropped > useful ? "sustained_job_churn" : "low_productive_graphrate";
            decision_.state = bad_windows_ >= 3 ? ProductiveState::failed :
                bad_windows_ >= 2 ? ProductiveState::degraded : ProductiveState::recovering;
        } else if (churn || limited) {
            decision_.state = ProductiveState::degraded;
            decision_.reason = churn ? "sustained_job_churn" : "operating_rate_limited";
        } else {
            if (!calibrated || decision_.useful_gps >= decision_.reference_gps * 0.9)
                bad_windows_ = 0;
            if (retries == 0 && fallbacks == 0 && useful && dropped <= useful / 4 && !calibrated) {
                // Freeze the healthy control after calibration. Otherwise a
                // gradual degradation repeatedly lowers its own threshold.
                decision_.reference_gps = healthy_windows_ == 0 ? decision_.useful_gps :
                    (decision_.reference_gps + decision_.useful_gps) / 2.0;
                ++healthy_windows_;
            }
            decision_.state = retries || fallbacks ? ProductiveState::recovering :
                bad_windows_ ? ProductiveState::degraded :
                healthy_windows_ >= 2 ? ProductiveState::mining : ProductiveState::starting;
            decision_.reason = retries || fallbacks ? "solver_retry" :
                bad_windows_ ? "low_productive_graphrate" :
                healthy_windows_ >= 2 ? "productive_progress" : "startup_grace";
        }
        return decision_;
    }

private:
    static constexpr std::uint64_t window_ms = 10000;
    bool initialized_ = false, active_before_ = false, limited_window_ = false;
    std::uint64_t last_at_ = 0, active_ms_ = 0, observed_retries_ = 0;
    unsigned healthy_windows_ = 0, bad_windows_ = 0, consecutive_retry_windows_ = 0;
    ProductiveProgress prior_{};
    ProductiveDecision decision_{};
};
} // namespace tst::stratum
