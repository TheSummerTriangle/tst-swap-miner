# D-ship: V2 solution limit and default workers

Research only; on top of D-ship on `main` (`dca7ae8`, #5; the relay sources
are byte-identical to `research/k20-handoff` @ `bf14a7b`, #4).
Predeclared in tst-research `research/nvidia/rp-052-15gs/D-SHIP-LIMIT-PREREG.md`.

## The defect

When a graph cannot finish on the fast path (a guard, compressor, candidate or
tail fault), the relay re-solves it with the V2 CUDA solver (`run_fallback`).
V2 halted with `solution_limit` as soon as the solution count **reached**
`max_solutions` (64), and `run_fallback` treats that as a failure. So a graph
with exactly 64 solutions aborted the run, though all 64 can be published.
The supervisor's ruling (2026-12-11): abort only when the count **exceeds** 64.

## The fix

| File | Change |
|---|---|
| `v2/solution_limit.hpp` (new) | One rule for V2 and the relay: `exceeds_solution_limit(count, max) = count > max`; `solution_slots(max) = max + 1` (one overflow slot); `fallback_verdict(status, count, max)` → publish / over_limit / incomplete |
| `v2/solver.v2limit.cpp` | V2 `src/cuda/solver.cpp` (rp-023 ws, `07b141e9…a2c9`) with both emit sites (`DirectSink`, `TailSink`) halting only above the limit and the candidate reservation/memory accounting sized `max + 1`. Installed in a **copy** of the ws for the build; the shared ws is not modified |
| `cuda/swap_sm86.relay.cu` | `run_fallback` uses `fallback_verdict`: complete with ≤ 64 → publish; `solution_limit` (V2 saw a 65th) → abort with `V2 fallback over the solution limit (solution_limit)`; anything else incomplete → abort as before. `static_assert` keeps the limit in V2's 1..64 |
| `cuda/swap_sm86.relay.cu` | Default `--workers` is 3 (`X10_DEFAULT_WORKERS`), the count measured for D-ship; `--workers 1` is the fallback; `--serial` without `--workers` keeps one worker. The `search-guard` line reports `workers=` |
| `host/v2_limit_test.cpp` (new) | Forced test at the production limit: 64 solutions publish, 65 abort (plus 0, 1, 63, 66, 128 and a mutation check that the old rule fails it) |
| `check_v2_limit.py`, `V2-LIMIT.patch` (new) | Proof that both sources differ from their bases by exactly the reviewed patch |

Device code is unchanged: every edit is host code. The build compares the SASS
of the new binary with the measured D-ship binary.

## Tests

- `host/v2_limit_test.cpp`: `g++ -std=c++20 -I <ws>/include -I v2 host/v2_limit_test.cpp`
  or `cl /EHsc /std:c++20 /I <ws>\include /I v2 host\v2_limit_test.cpp`.
- End to end on the GPU (real graphs have at most 2 solutions, so no real
  graph can reach 64): builds with limit 1 and 2 and `X10_SEARCH_CAP=0` (every
  graph goes to V2). At limit 1, nonce 41 (1 solution) must publish and nonces
  217/1567 (2) must abort. At limit 2, all of 0/41/217/1567 must publish.
- `check_d_ship.py` checks D-ship's sources as of `dca7ae8` / `bf14a7b` (pass
  those blobs with `--src-dir`); this change on top is checked by `check_v2_limit.py`.
