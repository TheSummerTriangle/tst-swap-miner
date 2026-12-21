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
        require(health.update(50000, true, p).state == ProductiveState::recovering, "job transition grace");
        p.useful += 137; p.solver += 137;
        require(health.update(60000, true, p).state == ProductiveState::mining, "transient job switch recovered");
        // Connection loss or explicit idle resets observation window without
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
            require(decision.state == (i == 1 ? ProductiveState::recovering : i == 2 ? ProductiveState::degraded : ProductiveState::failed), "persistent no useful work despite job churn");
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
