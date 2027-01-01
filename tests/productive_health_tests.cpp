// SPDX-License-Identifier: GPL-3.0-or-later
#include "tst/productive_health.hpp"
#include <iostream>
#include <stdexcept>

using namespace tst::stratum;
namespace {
void require(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}
void calibrate(ProductiveHealth& monitor, ProductiveProgress& p) {
    monitor.update(0, true, p);
    p.useful += 137; p.solver += 137;
    require(monitor.update(10000, true, p).state == ProductiveState::starting, "single startup window");
    p.useful += 137; p.solver += 137;
    require(monitor.update(20000, true, p).state == ProductiveState::mining, "adaptive calibration");
}
}
int main() {
    try {
        ProductiveHealth health;
        ProductiveProgress p;
        calibrate(health, p);
        // Slow but continuously completing V2 fallback, like the incident.
        for (unsigned i = 1; i <= 3; ++i) {
            p.useful += 8; p.solver += 8; p.retries += 8; p.fallbacks += 8;
            const auto decision = health.update(20000 + i * 10000, true, p);
            require(decision.state == (i == 1 ? ProductiveState::recovering :
                i == 2 ? ProductiveState::degraded : ProductiveState::failed), "sustained fallback escalation");
            require(decision.reason == "sustained_solver_fallback", "fallback-specific diagnosis");
        }
        require(health.update(60000, false, p).state == ProductiveState::failed, "terminal failure cannot silently reset");
        health = {}; p = {}; calibrate(health, p);
        ++p.retries; ++p.fallbacks; ++p.useful; ++p.solver;
        require(health.update(21000, true, p).state == ProductiveState::recovering, "isolated retry visible");
        p.useful += 136; p.solver += 136;
        require(health.update(30000, true, p).state == ProductiveState::recovering, "isolated retry not fatal");
        p.useful += 137; p.solver += 137;
        require(health.update(40000, true, p).state == ProductiveState::mining, "healthy graph recovery");
        // A brief job replacement loses useful progress, then work resumes.
        p.dropped += 30;
        require(health.update(50000, true, p).state == ProductiveState::degraded, "job transition grace");
        p.useful += 137; p.solver += 137;
        require(health.update(60000, true, p).state == ProductiveState::mining, "transient job switch recovered");
        // Connection loss or explicit idle suspends observation time without
        // making the GPU look degraded; no fixed threshold across GPUs.
        require(health.update(61000, false, p).state == ProductiveState::starting, "reconnect/idle");
        require(health.update(100000, false, p).state == ProductiveState::starting, "long pause");
        require(health.update(101000, true, p).state == ProductiveState::starting, "reconnect startup grace");
        p.useful += 137; p.solver += 137;
        require(health.update(111000, true, p).state == ProductiveState::mining, "reconnected healthy");
        for (unsigned i = 1; i <= 3; ++i) {
            p.useful += 10; p.solver += 10;
            const auto decision = health.update(111000 + i * 10000, true, p);
            require(decision.state == (i == 1 ? ProductiveState::recovering : i == 2 ? ProductiveState::degraded : ProductiveState::failed), "relative-rate-only exhaustion");
        }
        // Cold start at 0.1 g/s legitimately: every active window completes a
        // graph; no absolute speed floor and no fallback.
        health = {}; p = {}; health.update(0, true, p);
        for (unsigned i = 1; i <= 12; ++i) {
            ++p.useful; ++p.solver;
            require(health.update(i * 10000, true, p).state != ProductiveState::failed, "slow GPU false positive");
        }
        health = {}; p = {}; health.update(0, true, p);
        for (unsigned i = 1; i <= 3; ++i) {
            p.dropped += 40;
            auto decision = health.update(i * 10000, true, p);
            require(decision.state == ProductiveState::degraded && decision.reason == "sustained_job_churn", "pool churn should degrade without stopping GPU");
        }
        health = {}; p = {}; calibrate(health, p);
        // Thermal/profile constraint is explicit; it cannot hide actual faults.
        for (unsigned i = 1; i <= 4; ++i) {
            p.useful += 20; p.solver += 20;
            auto d = health.update(20000 + i * 10000, true, p, true);
            require(d.state == ProductiveState::degraded && d.reason == "operating_rate_limited", "thermal rate is externally limited");
        }
        for (unsigned i = 1; i <= 3; ++i) {
            p.useful += 8; p.solver += 8; p.retries += 8; p.fallbacks += 8;
            auto d = health.update(60000 + i * 10000, true, p, true);
            require(d.state == (i == 1 ? ProductiveState::recovering : i == 2 ? ProductiveState::degraded : ProductiveState::failed), "thermal cannot mask true recovery failure");
        }
        // Disconnects suspend rather than erase the failure window.
        health = {}; p = {}; calibrate(health, p);
        std::uint64_t now = 20000;
        for (unsigned i = 1; i <= 3; ++i) {
            p.useful += 4; p.solver += 4;
            health.update(now += 5000, false, p);
            health.update(now += 60000, true, p);
            p.useful += 4; p.solver += 4;
            auto d = health.update(now += 5000, true, p);
            require(d.state == (i == 1 ? ProductiveState::recovering : i == 2 ? ProductiveState::degraded : ProductiveState::failed), "reconnect masked rate loss");
        }
        health = {}; p = {}; calibrate(health, p);
        for (unsigned i = 1; i <= 12; ++i) {
            p.useful += 137 - i * 7; p.solver += 137 - i * 7;
            auto d = health.update(20000 + i * 10000, true, p);
            require(d.reference_gps == 13.7, "degradation ratcheted reference");
            if (i == 12) require(d.state == ProductiveState::failed, "gradual degradation did not escalate");
        }
        // Persistent low-ratio retries still escalate even when enough graphs
        // complete, while a single isolated retry is allowed to recover.
        health = {}; p = {}; calibrate(health, p);
        for (unsigned i = 1; i <= 4; ++i) {
            p.useful += 130; p.solver += 130; p.retries += 2; p.fallbacks += 2;
            const auto decision = health.update(20000 + i * 10000, true, p);
            require(decision.state == (i <= 2 ? ProductiveState::recovering :
                i == 3 ? ProductiveState::degraded : ProductiveState::failed),
                "persistent low-ratio solver retries escalation");
            if (i >= 2) require(decision.reason == "sustained_solver_retries",
                                "persistent retry diagnosis");
        }
        ConsecutiveRecoveryBudget budget;
        for (unsigned i = 0; i < 8; ++i) require(budget.consume(), "bounded exact retry allowed");
        require(!budget.consume() && !budget.consume(), "persistent fault exhausts budget");
        budget.fast_completion(); require(budget.consume(), "healthy completion replenishes budget");
        std::cout << "PASS: productive health, sustained fallback, rate-only loss, grace, isolation and retry exhaustion\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
