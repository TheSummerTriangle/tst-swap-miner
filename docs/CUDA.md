# CUDA Cuckaroo29s solver (Phase 2A)

> **Historical phase note (2026-12-03).** The solver has since been packaged and qualified for single-GPU Windows/Linux SCH1-64K releases on the tested RTX 3080 12 GB configuration (PRs #21/#27/#28). The full-size execution and release evidence are retained in the original development repository's production handoff, [LINUX-BUILD](../research/x10.17-relay/LINUX-BUILD.md) and [README](../README.md). This phase note is retained for the design lineage; it is not the current release boundary. Multi-GPU is not implemented.

Source implements GPU generation/trimming, CPU recovery and CPU verification.
Native compilation and reduced 10/12-bit execution now pass on the RTX 3080 12 GB
under Windows; see [validation receipt](CUDA-VALIDATION.md). Compute Sanitizer
initialization is blocked by the WDDM debugger configuration, so acceptance remains
partial. At that phase, no full-size execution, mainnet compatibility or
performance claim followed. The authoritative mainnet fixture gate was open at
that phase; later single-GPU release qualification is recorded separately in
the original development repository's production handoff and PR #27. The node remains suspended.

## Foundation and exact Swap rules

The pinned Tromp Cuckaroo [`mean.cu`](https://github.com/tromp/cuckoo/blob/558528250f981e900e9d1b1d3fd87a741a54e6e5/src/cuckaroo/mean.cu)
provides the proven algorithmic foundation: chained block generation, alternating
partition leaf peeling, survivor cycle discovery and original-edge recovery.
Its `graph.hpp` incremental adjacency/DFS is adapted for bounded host recovery.
We select the explicit GPL-2.0-or-later alternative and retain attribution;
see [dependency admission](../third_party/README.md).

GGM3's pinned `src/Cudacka/kernel.cu` was evaluated, not imported: it targets
Cuckarood, uses a 25-bit SipHash rotation where Swap uses 21, has direction-specific
node rules and 42-edge recovery. Its per-file FAIR MINING provenance remains
unresolved for import. Replacing its proof length would not produce a Swap solver.

This first adaptation intentionally omits Tromp's optimized bounded buckets,
compressed-node hashes, assembly and recovery rehash kernel. Instead it stores
exact dense endpoints and byte liveness, uses exact 32-bit degree counters and
retains original edge IDs through compaction. No edge is discarded to fit a
bucket and endpoint zero/edge ID zero are ordinary values. Overflow is explicit.
This prioritizes correctness over throughput; upstream speed/memory claims do
not transfer to this code.

`detail/cuda_algorithm.hpp` is compiled as ordinary C++ in host tests and as
host/device C++ by nvcc. Keys come from the existing CPU verifier: BLAKE2b-256 of
`pre_pow || nonce_u32_BE`, loaded as four LE uint64 words. Each GPU thread chains
all 64 SipHash-2-4 inputs, XORs output 63 into outputs 0..62 and preserves output
63 itself. Each endpoint uses the appropriate low/high 32-bit word masked to the
graph bit size. Actual Swap uses 29 bits and 32-edge simple cycles; reduced graphs
retain 32-cycle structure but **are not mainnet proofs**.

A trim pass counts live edges at one partition, removes only degree-0/1 leaves,
then proceeds to the opposite partition. Neither operation can remove an edge
on a simple cycle. Degrees are not mutated during filtering. Separate ordered
launches prevent cross-phase races. The configured round cap need not reach the
2-core: remaining leaves affect search cost, not correctness, if all survivors fit.
GPU compaction retains `{u,v,original_edge_id}` with checked capacity. The host
sorts by original ID, compresses exact endpoints with separate bipartite labels,
finds length-32 simple cycles, sorts original IDs and independently checks each
candidate with `solver::validate_candidate`. At 29 bits it also runs `c29s::verify`
at difficulty 1. Job-specific pool/network difficulty still belongs to the caller;
the existing `Job` has no difficulty field. No proof is submitted by this solver.

## Build and offline controls

CPU-only default; no SDK/driver downloads or initialization during build/tests:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DTST_ENABLE_CUDA=OFF
cmake --build build --parallel 1
ctest --test-dir build -R '^(cuda-|solver-reference|solver-offline-cli)' --output-on-failure
./build/tst-cuda-solve --plan --edge-bits 29
```

Future authorized the reference host compilation, using an already installed compatible toolkit:

```sh
cmake -S . -B build-cuda -DCMAKE_BUILD_TYPE=Release -DTST_ENABLE_CUDA=ON \
  -DCUDAToolkit_ROOT=/path/to/toolkit -DTST_CUDA_ARCHITECTURE=86
cmake --build build-cuda --parallel 1
ctest --test-dir build-cuda -R '^(cuda-|solver-reference|solver-offline-cli)' --output-on-failure
./build-cuda/tst-cuda-info --list --memory
# Explicit, reduced-only native check; NOT registered in CTest:
./build-cuda/tst-cuda-solver-tests --native --run --device 0
```

Do not execute these GPU commands without the operator's scoped authorization and
existing GPU thermal supervision/watchdog. The native test has a cooperative
30-second deadline, checks known reduced seed 0/nonce 18 at 10 bits and seed 0/
nonce 0 at 12 bits against the CPU solver and the modified reduced Swap oracles.
It does not qualify mainnet, performance or stability. The scoped native checks
were run on the reference host as recorded in the validation receipt, with no CUDA installation
or GPU work on the laptop.

CMake uses [FindCUDAToolkit](https://cmake.org/cmake/help/latest/module/FindCUDAToolkit.html),
invokes nvcc's supported [`--ptx` phase](https://docs.nvidia.com/cuda/cuda-compiler-driver-nvcc/index.html)
with C++17, embeds the resulting project PTX and links only `CUDA::cuda_driver`.
Host code stays C++20. That default CPU/development target does not link a CUDA
runtime library. The shipping pool builds (`research/x10.17-relay/cuda/ship_build*.py`
and RP-047 CMake) additionally link the CUDA 13.5 static runtime
(`CUDA::cudart_static`) for the native fast-path CUDA Runtime API calls, embed
`sm_86`/`sm_89`/`sm_120` cubins and `compute_86`/`compute_120` PTX, and still
depend only on the official NVIDIA driver at runtime (no toolkit or
`libcudart.so` is required). PTX and device images are built from this repository,
not imported. The default compute target is 86 for the initial RTX 3080; the
driver checks the configured minimum capability and block size. Other
targets/toolkits/OSes remain unqualified. A newer toolkit's PTX can require a
newer driver even on the same GPU; the host capability contract admits native
packaged cubins on CUDA 13.x / R580+ drivers (API 13000+) while requiring API
13050+ for PTX fallback. Unsupported PTX JIT, missing native cubins and newer-driver
runtime API requirements are reported as explicit fail-closed errors. See
[DRIVER-COMPATIBILITY.md](DRIVER-COMPATIBILITY.md).

`tst-cuda-info` help/startup is inert; `--list` detects devices and `--memory`
explicitly retains contexts for VRAM queries. `tst-cuda-solve` also defaults to
help. `--plan` queries no driver; `--run` is required for one synthetic graph.
Default is reduced 10 bits, 8 MiB total payload budget, one million logical work
steps and a five-second deadline. Full-size execution additionally requires
`--edge-bits 29 --allow-full-size` and explicit sufficient budgets; default budgets
refuse it before touching a driver. Full-size execution/benchmarks are deferred
until reduced native correctness, cancellation and sanitizer checks pass.
There is no network, pool, node, wallet or hidden CPU fallback in this CLI.
`tst-session` remains CPU/reduced/loopback only.

## Interfaces, resource bounds and errors

`CudaSolver` preserves `Solver`, `Job`, `Candidate`, `Limits` and `Result` usage.
`SolverOptions` selects device, trim rounds (1..256), survivor capacity (1..2^20),
aligned chunk size (64..2^20 edges) and reserve VRAM. `memory_required` returns a
conservative **combined host/device payload bound**, not measured process RSS.
`MemoryPlan` exposes its parts. `Executor`/factory injection separates host
orchestration from context-bound GPU operations; the serial test emulator is never
a native fallback. A solve owns a fresh session, module, nonblocking stream and
buffers; all unwind before return, including faults and cancellation. Session/
buffer ownership, nonthrowing cleanup records and fail-closed behavior from
CUDA preparation are retained. Context push/pop preserves the caller's context;
we balance primary-context references and never reset a device or change controls.

For N=2^bits and C=min(N,survivor capacity), device payload is **13N+12C+4** bytes:
8N endpoints, N liveness bytes, 4N degrees, 12C survivor records and a 4-byte
counter. Host bound is **46C + solution slots**: records, exact labels, adjacency,
links, visited bytes and candidate payload. Full-size default capacity 262144
plans about 6.5 GiB device payload, plus at most about 12 MiB host graph storage.
This calculation does not prove a 12 GB board will fit or run correctly.

The solver leaves 512 MiB free VRAM by default, rechecks actual free bytes before
every allocation and enforces the cumulative device budget. Context, module/JIT,
compiler spill storage, driver/display overhead, allocator bookkeeping, stack and
small control objects are excluded from payload figures. Availability can change
between check and allocation: failures propagate; never silently lower capacity.
Host allocation failure returns `memory_limit`. If survivors exceed C, report
`memory_limit`, the needed count, zero completed graphs and no truncated search.

Work steps count logical edge/node visits in generation, clears, degree counts,
filters, compaction, host copy/validation and DFS. Each bulk operation checks its
charge before dispatch. Full-size work therefore needs much more than N steps.
Stop tokens are checked between launches of at most 2^20 edges/nodes and between
CPU search visits. There is no work queue or retained stale GPU result. Candidates
keep exact job/generation/nonce; cancellation discards candidates and completion.
Caller-side identity/stale checks remain mandatory for the final return race.
Synchronous vendor calls/JIT and bounded host sorting cannot be preempted; the
cooperative deadline is not a hardware-hang watchdog. Device errors propagate
with native codes; no retries, forced resets or automatic restart. Cleanup failure
invalidates the result and the session. New work requires a fresh solve/session.

`Statistics` adds synchronized wall times for generation, trimming and recovery,
plus payload, survivor and pass counts. `elapsed_seconds` includes setup/teardown;
graphs/second uses **completed** graphs only. Work/solution caps and cancellation
never claim a completed graph. Payload excludes overhead above and is not total
VRAM/RSS. No power/efficiency numbers or benchmark results are fabricated.

## Validation boundary

CPU tests compare shared arithmetic (including final block/output and nonce
boundaries) with the unchanged official 29-bit edge oracle; only tiny sampled
blocks are evaluated. Serial emulation runs the actual host orchestrator on
10/12-bit graphs, compares its complete candidate sets against the CPU reference
and validates reduced candidates with modified Swap code. It tests compaction
order, limits/overflow, stale cancellation at each stage, resource rollback,
corrupt survivors/proofs and recovery in a fresh session. CLI tests cover inert
startup, planning, validation and disabled/preflight refusal paths.

These checks do **not** test CUDA compilation, kernel scheduling/atomics, native
Driver ABI/JIT, hardware allocation, Windows, full-size execution or the missing
mainnet fixture. Essential next validation on the reference host: native build, reduced
cross-check above, Compute Sanitizer checks, cancellation/cleanup under the existing
hardware protections; only then a separately authorized bounded 29-bit synthetic
run. Obtain the authoritative historical mainnet fixture independently before
closing consensus acceptance. Binary redistribution obligations for the NVIDIA
driver/toolchain remain a release gate; no vendor files are redistributed here.

The first native validation above has now been performed: consult
[CUDA-VALIDATION.md](CUDA-VALIDATION.md) for exact scope and the sanitizer blocker.
Earlier host-only limitations describe those individual tests, not a native pass.

## Phase 2B.1

SM 8.6 uses bounded same-stream trimming batches; the legacy path remains
selectable. The trimming measurements and validation receipt are retained in the
original development repository; see [Provenance](PROVENANCE.md).

## Phase 2B.2

SM 8.6 now compacts active edge IDs within existing allocations; dense batched
trimming remains selectable. Compaction results are retained in the original
development repository; see [Provenance](PROVENANCE.md).
