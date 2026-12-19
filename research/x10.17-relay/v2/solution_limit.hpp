// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
//
// Solution-limit rule shared by the V2 CUDA solver (installed into the ws as
// include/tst/solution_limit.hpp; see v2/solver.v2limit.patch) and the relay's
// V2 fallback (swap_sm86.relay.cu). Supervisor decision, 2026-12-11: a graph
// may publish up to max_solutions solutions; the run aborts only when a graph
// has MORE than max_solutions. Before this, V2 halted with solution_limit as
// soon as the count REACHED max_solutions, so a graph with exactly 64
// solutions aborted the run.
#pragma once

#include <cstddef>

#include "tst/solver.hpp"

namespace tst::solver {

// True once a graph has produced more solutions than may be published.
constexpr bool exceeds_solution_limit(std::size_t count, unsigned max_solutions) noexcept {
    return count > max_solutions;
}

// Candidate slots a search needs: every publishable solution plus one overflow
// slot, which holds the solution that proves the limit was exceeded.
constexpr std::size_t solution_slots(unsigned max_solutions) noexcept {
    return std::size_t{max_solutions} + 1;
}

enum class FallbackVerdict { publish, over_limit, incomplete };

// What the relay does with a V2 result: publish a complete result with at most
// max_solutions solutions, abort loudly on more, and abort on anything else
// that did not complete.
constexpr FallbackVerdict fallback_verdict(Status status, std::size_t count, unsigned max_solutions) noexcept {
    if (status == Status::solution_limit)
        return FallbackVerdict::over_limit;
    if (status != Status::complete)
        return FallbackVerdict::incomplete;
    return exceeds_solution_limit(count, max_solutions) ? FallbackVerdict::over_limit : FallbackVerdict::publish;
}

} // namespace tst::solver
