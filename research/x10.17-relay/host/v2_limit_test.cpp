// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
//
// Forced solution-limit test at the production limit (64). Real graphs carry at
// most a few solutions, so no real graph can reach 64; this test drives the
// exact boundary through the same rule the V2 solver and the relay use
// (tst/solution_limit.hpp). The candidate loop below is V2's emit, line for
// line, after the v2limit patch (v2/solver.v2limit.patch: DirectSink::emit and
// TailSink::emit), followed by the relay's run_fallback verdict.
//   64 solutions at limit 64 -> search completes, all 64 published
//   65 solutions at limit 64 -> search halts with solution_limit on the 65th, run aborts
// Build: cl /nologo /EHsc /std:c++20 /I <ws>/include /I v2 v2_limit_test.cpp
#include <cstdio>
#include <vector>

#include "solution_limit.hpp"

using tst::solver::FallbackVerdict;
using tst::solver::Status;

namespace {
struct Halt { Status status; };

// V2's search outcome for a graph with `solutions` solutions under `limit`.
struct Outcome { Status status; std::size_t candidates; std::size_t reserved; };
template <class Rule>
Outcome v2_search_with(unsigned solutions, unsigned limit, Rule halts) {
    std::vector<unsigned> candidates;
    candidates.reserve(tst::solver::solution_slots(limit));
    const std::size_t reserved = candidates.capacity();
    try {
        for (unsigned i = 0; i < solutions; ++i) {
            candidates.push_back(i); // emit()
            if (halts(candidates.size(), limit)) throw Halt{Status::solution_limit};
        }
    } catch (const Halt& halted) {
        return {halted.status, candidates.size(), reserved};
    }
    return {Status::complete, candidates.size(), reserved};
}
Outcome v2_search(unsigned solutions, unsigned limit) {
    return v2_search_with(solutions, limit, tst::solver::exceeds_solution_limit);
}

int failures = 0;
void expect(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}
const char* name(FallbackVerdict v) {
    return v == FallbackVerdict::publish ? "publish" : v == FallbackVerdict::over_limit ? "abort(over_limit)" : "abort(incomplete)";
}
} // namespace

int main() {
    const unsigned L = 64;
    for (unsigned n : {0u, 1u, 63u, 64u, 65u, 66u, 128u}) {
        const auto o = v2_search(n, L);
        const auto v = tst::solver::fallback_verdict(o.status, o.candidates, L);
        std::printf("limit=%u solutions=%u -> status=%s candidates=%zu verdict=%s\n", L, n,
                    o.status == Status::complete ? "complete" : "solution_limit", o.candidates, name(v));
    }
    const auto at = v2_search(64, L), over = v2_search(65, L);
    expect(at.status == Status::complete && at.candidates == 64, "64 solutions: V2 search completes with all 64");
    expect(tst::solver::fallback_verdict(at.status, at.candidates, L) == FallbackVerdict::publish,
           "64 solutions: the relay publishes");
    expect(over.status == Status::solution_limit && over.candidates == 65, "65 solutions: V2 halts with solution_limit on the 65th");
    expect(tst::solver::fallback_verdict(over.status, over.candidates, L) == FallbackVerdict::over_limit,
           "65 solutions: the relay aborts (over_limit)");
    expect(v2_search(63, L).status == Status::complete, "63 solutions: completes");
    expect(v2_search(128, L).status == Status::solution_limit && v2_search(128, L).candidates == 65,
           "128 solutions: halts at 65, never holds more than limit+1");
    expect(at.reserved >= 65 && tst::solver::solution_slots(L) == 65, "one overflow slot reserved (65 for limit 64)");
    expect(tst::solver::fallback_verdict(Status::complete, 65, L) == FallbackVerdict::over_limit,
           "defensive: a 'complete' result with 65 is still rejected");
    expect(tst::solver::fallback_verdict(Status::work_limit, 3, L) == FallbackVerdict::incomplete,
           "work_limit: abort (incomplete)");
    expect(tst::solver::fallback_verdict(Status::cancelled, 0, L) == FallbackVerdict::incomplete,
           "cancelled: abort (incomplete)");
    // The pre-fix rule (halt when the count REACHES the limit) would abort at 64:
    expect(!(tst::solver::exceeds_solution_limit(64, 64)) && tst::solver::exceeds_solution_limit(65, 64),
           "boundary: 64 is within the limit, 65 exceeds it");
    // Mutation check: the pre-fix V2 rule (halt when the count REACHES the limit)
    // must fail this test's 64-solution case, so the test can tell the two apart.
    const auto old = v2_search_with(64, L, [](std::size_t count, unsigned limit) { return count == limit; });
    expect(old.status == Status::solution_limit &&
               tst::solver::fallback_verdict(old.status, old.candidates, L) != FallbackVerdict::publish,
           "mutation: the pre-fix rule (count == limit) aborts at 64, which this test would catch");
    std::printf("v2-limit-test %s (%d failures)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
