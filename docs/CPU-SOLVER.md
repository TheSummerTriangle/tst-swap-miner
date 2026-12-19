# CPU reference solver and offline harness

Phase 1B is a bounded algorithm-development foundation on top of unaccepted
Phase 1A. **Reduced-size synthetic cycles are not mainnet proofs.** The local
blockchain daemon and its fixture capture are outside this work; this harness
never contacts them or any other network service.

## Algorithm and scope

`CpuReferenceSolver` implements Tromp's incremental graph-search approach, using
Swap's chained block64 SipHash outputs and a fixed **32-edge** cycle length.
For every index `e` in `[0, 2^edge_bits)`, low and high halves of the keyed output
are masked to `edge_bits` and inserted into separate bipartitions. Before each
edge is inserted, depth-limited DFS searches the existing adjacency lists for a
31-edge simple path joining its endpoints. The closing edge's original index
and that path form a sorted 32-edge candidate. Visited nodes prevent branches
and repeated vertices. Every candidate is independently checked against the
job's generated graph before return.

This retains original edge IDs directly and does not need a probabilistic
recovery pass. Each simple cycle is found when its largest-index edge closes it;
there is no edge trimming or intentional yield reduction. Search completion is
conditional on resource/cancellation limits: hitting any cap returns a partial
status and zero completed graphs for that attempt, rather than implying all
cycles were searched. This simple reference is not an optimized production miner.
See [source admission and attribution](../third_party/README.md).

The algorithm accepts edge sizes 6–29 for interface/parameter development.
**Only reduced graphs are executed and tested in this phase.** The default
8 MiB workspace budget rejects a full 29-bit graph before allocation or hashing;
its planned workspace is approximately 13 GiB. No full-size solve is claimed.
The CLI adds an unconditional 14-bit ceiling and bounded batch/work quotas, so
it cannot launch a full-size CPU search on this laptop.

## Reusable interface

Include [`tst/solver.hpp`](../include/tst/solver.hpp), link `tst_solver`.

- `Job`: immutable-to-solver pre_pow bytes, uint32 nonce, graph parameters,
  `Identity{job_id, generation}` and explicit synthetic provenance.
- `Candidate`: sorted 32-edge proof plus original job identity/generation/nonce.
  Backends must preserve these fields; `validate_candidate` rejects a different
  owner or nonce before graph verification.
- `Solver`: backend name, `memory_required(Graph, Limits)` and
  `solve(Job, Limits, std::stop_token)`. The current CPU backend is single-threaded.
  No vendor handles, GUI types, pool protocol or node RPC cross this interface.
- `Limits`: accounted workspace payload, generation/DFS work steps and solution
  storage cap. Invalid parameters throw; insufficient budget, cancellation and
  exhausted caps return distinct `Status` values. Allocation failure is reported
  as `memory_limit`. Work is counted deterministically, not by CPU frequency.
- `Result`: candidates, status and started/completed graphs, generated edge
  count, consumed work, elapsed time and workspace-payload high-water mark.
  A complete graph with no cycles is a successful search, not an error.

`solve` borrows its job, retains no caller references and uses local workspace.
No hidden thread, background work or automatic job loop exists. A caller can
cancel through its own stop source; the solver checks it before allocation,
per generation step and at DFS visits. The DFS stack is at most 32 frames.
`solution_limit` deliberately stops immediately on filling the requested slots;
completeness has not been established at that point.

`validate_candidate` checks cycle membership, **not difficulty**. At 29 bits it
delegates to Phase 1A's structural verifier. A future mainnet submission path
must separately bind the real job/target and call `c29s::verify`; that path
remains gated on the historical fixture. Reduced-bit candidates must never be
submitted through a mainnet adapter or described as accepted mainnet work.
Future CUDA/OpenCL backends can implement `Solver` and return the same candidate
records for host verification, without copying GPU logic into the verifier.
This is a source interface; a cross-toolchain binary plugin ABI is not frozen.

## Deterministic synthetic jobs

`synthetic_job(seed, nonce, Graph)` builds a fixed pre_pow byte sequence:
ASCII `TST Miner synthetic Cuckaroo29s v1`, followed by an unsigned 64-bit seed
in little-endian order. Phase 1A key derivation appends the search nonce in
**big-endian** order and applies BLAKE2b-256. No timestamps, random seeds,
addresses or external templates enter the job. Equal seed/nonce/parameters
produce equal candidates and work counts; wall time and RSS need not repeat.

The first fixture in `tests/fixtures/reduced-10-v1.txt` records an actually
generated 10-bit cycle. Its companion provenance note identifies the algorithm,
seed, nonce and reduced-oracle check. It has 32 edges and the same chaining rule
as Swap, but its endpoint mask is 10 bits, not 29. Its rejection by the untouched
29-bit official verifier is tested explicitly. Do not copy it into
`swap-positive.txt` or use it to close Phase 1A.

## Build and explicit offline execution

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel 1
ctest --test-dir build -E authoritative-positive-fixtures --output-on-failure
./build/tst-solve --help
./build/tst-solve --run --seed 0 --edge-bits 10 --graphs 1
```

Use `nice -n 19` on this shared Linux laptop when building or running development
checks. The test exclusion is explicit: the complete CTest suite still contains
Phase 1A's failing historical-positive gate; no acceptance requirement is removed.
No daemon status is queried by configuration, compilation, tests or this CLI.
Windows is a source portability target, not a tested platform in this phase.

Starting without arguments or with `--help` only prints help. Computation needs
`--run`. The CLI accepts seed/nonce as uint32 decimal values, 6–14 edge bits,
1–64 graphs, at most 65536 total edges, at most 1000000 generation/DFS steps for
the entire invocation and at most 8 MiB accounted workspace per graph. It rejects
nonce wraparound, invalid/duplicate options and public-pool arguments. It never
accepts a live pool URL, wallet address or arbitrary network job.

Exit 0 means all requested reduced graphs completed, possibly with no cycles;
2 means malformed/unsafe input; 3 means a resource cap stopped the batch.
Partial candidates retain their identities and the overall partial status.
Do not interpret exit 0 as validation of the Swap chain or a mining result.

## Measurements and limits

JSON output labels every run `synthetic: true`, `mainnet_validation: false` and
includes graph size, seed, nonce range, status and counters. Measurements are:

- Execution time: sum of monotonic per-graph solver intervals, including workspace
  allocation, generation, search, candidate verification and workspace release;
  excludes job construction and JSON serialization.
- Graph throughput: **completed graphs / total measured solve time**, including
  time spent on a final partial graph. Cancelled/capped graphs add no completed
  work. These reduced-graph rates are not comparable with mainnet GPS.
- Workspace bytes: heads + links + visited arrays + reserved candidate payload,
  using actual vector capacity on successful allocation. Allocator bookkeeping,
  caller/job storage, stack, executable/shared libraries and accumulated CLI
  output candidates are excluded. Partial allocation failures have no exact
  accounted peak; they remain explicitly failed, not successful measurements.
- Process peak RSS: Linux `getrusage(RUSAGE_SELF)` high-water mark, including
  process overhead and runtime history; reported as null on other platforms.
  It is a different boundary from workspace bytes, not an energy estimate.

The harness records no power, clocks, graphs/J or GPU metrics. There is no
performance claim or broad benchmark campaign. Follow the existing
[benchmark methodology](BENCHMARKS.md) before meaningful future comparisons.

## Validation boundaries and outstanding work

Essential tests compare batched block64 output with the unmodified official
Swap implementation, verify generated reduced cycles with the explicitly
10/12-bit test oracles, replay the reduced fixture, test mutations, job ownership,
resource preflight/caps, cancellation and offline CLI counters. Phase 1A component
checks are rerun because the selected-edge primitive now shares the block API.

Outstanding: the historical positive **29-bit mainnet** fixture, successful
mainnet target/header interoperability, full-size solver execution/yield, Windows
builds and any GPU backend. Parameterized reduced-oracle success cannot resolve
these. No mainnet merge or Phase 1A acceptance follows from Phase 1B tests.
