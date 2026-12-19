# Phase 2D — CUDA V2 feasibility

Base **dbd7f4a**, branch `phase2d/cuda-v2`. One bounded architecture prototype;
V1 remains the default and its rejected experiments remain disabled. `--v2` /
`SolverOptions::v2` selects a separate SM 8.6 executor through the existing solver
interface. V1's best direct-endpoint option is the performance comparator.

## Architectural decision

Reuse the prior competition and source research in [Upstream research](UPSTREAM.md) and the retained
positive nonce-41 proof. The operator's [original RTX 3080 review](https://1stminingrig.com/rtx-3080-mining-hashrate-review/)
reports XWP 15.5 graphs/s at 350 W and 15.0 at 260 W. These historical claims
lack a reproducible miner/version, graph/yield counters and measurement window;
the 10 GB card also differs from our 12 GB card. They motivate investigation,
not a demonstrated speed ratio or a qualification target.

The selected foundation is Tromp's pinned [optimized mean CUDA solver](https://github.com/tromp/cuckoo/blob/558528250f981e900e9d1b1d3fd87a741a54e6e5/src/cuckaroo/mean.cu).
Its file credits Jiri Vadura/photon and John Tromp (2018–2020); the pinned
[root license](https://github.com/tromp/cuckoo/blob/558528250f981e900e9d1b1d3fd87a741a54e6e5/LICENSE.txt)
explicitly offers GPL-2.0-or-later. That option is selected. Detailed per-file
admission is in [third_party/README.md](../third_party/README.md#phase-2d-v2-feasibility-admission).
No GGM3 source, controller, binary or opaque PTX is imported. GGM3's inspected
kernel uses shared magazines/vectorized paired writes and specialized shrinking
rounds, but its FAIR MINING header versus GPLv3 root remains unresolved. Its
Cuckarood arithmetic/directed graph/42-edge recovery cannot be substituted for Swap.

| Largest plausible architectural gains | V1 direct endpoints | V2 feasibility implementation |
| --- | --- | --- |
| Carry records between partitions | Dense original endpoints, alive bytes, ID/local-endpoint plane; rebuild early histogram/prefix/scatter | Seed directly into U buckets; keep endpoint pairs resident and fuse filtering with opposite-endpoint scatter |
| Local degree traffic | Shared exact uint32 counters, then active IDs and global degree atomics | Two shared bit planes classify exactly zero/one/at-least-two; no global node-degree atomics |
| Shrinking active population | Active compaction transition and repeated original-endpoint gathers | Ping-pong only live 8-byte endpoint pairs from the first pass; no alive map or original endpoint gather |
| Original IDs | Retained everywhere | Regenerate/hash-match only after trimming, preserving existing exact survivor/CPU recovery interface |
| Append locality | Per-edge global reservations in exact scatter | Checked per-edge append in this first prototype; Tromp's staged buffered/vectorized seed remains unimplemented |

The existing V1 profile found 488.102 ms in early prefix/scatter against
137.245 ms in direct count/filter. Removing the repeated partition-building
pipeline is the strongest source-supported opportunity. Compact shared state is
useful as part of this architecture; this does **not** enable V1's rejected global
two-bit experiment or fused-histogram experiment. No claimed speed multiplier
comes from source inspection alone.

## Representation, capacity and safety

Full size: 2^29 edges; 32,768 endpoint buckets, each covering 16,384 node IDs.
Records contain full `{uint32 u,uint32 v}`, eight bytes; zero endpoints are valid.
Each 256-thread trim block owns one input bucket and a 4 KiB shared two-plane
table. Atomic OR marks seen-once and seen-at-least-twice, separated by a block
barrier from classification. This computes the exact `degree>=2` predicate,
including parallel endpoint pairs; it does not estimate numerical degree.

Generation appends directly to U buckets. Each pass reads its records to classify
one endpoint, then writes retained records into the other endpoint's buckets.
The first buffer reserves 18,432 records/bucket (12.5% initial headroom); the
second 12,288 (75% of initial mean). Expected first-pass retention is ~63.2%, but
**that expectation is never used as a correctness guarantee**. Any reservation
outside capacity sets a sticky error and suppresses the write. The host rejects
the graph before consuming that destination. No clamp, silent edge loss, partial
success or retry/fallback changes its nonce/yield. Adversarial or atypical graphs
can fail closed. This is a feasibility bound, not universal graph acceptance.

At the tail, a checked open-addressed table of full endpoint keys is built with
at most 50% load. `UINT64_MAX` is an impossible endpoint key; `{0,0}` remains
valid. Identical endpoint pairs share a key; regenerating every original edge
restores **all** matching original IDs and multiplicities. The regenerated count
must equal the retained population. CPU sorting, duplicate/range checks, cycle
search, job identity and independent candidate verification remain authoritative.
Oversized tails return the existing memory-limit status without reconstruction.

The stream has at most 32 submitted kernels between waits. Host stop checks stay
between existing aligned chunks; all work drains before buffer release or graph
reuse. Cancellation discards resources and emits no completed graph/candidate.
Memory reserve, work/memory limits, deadline and external thermal/watchdog guards
remain. Legacy V1 environment experiments have no effect on this separate executor.

## VRAM and bandwidth estimates

| Full-size payload, default 262,144 survivor slots | Bytes |
| --- | ---: |
| Endpoint buffer A | 4,831,838,208 |
| Endpoint buffer B | 3,221,225,472 |
| Endpoint hash, two count arrays and sticky status | 4,456,452 |
| Survivor output and counter | 3,145,732 |
| Total device payload | 8,060,665,864 |

The unchanged host recovery bound is 12,061,056 bytes with the default options;
combined payload is **8,072,726,920 bytes**. Host recovery uses `46*C + max_solutions*sizeof(Candidate)`;
the combined plan fits 8 GiB. Driver/JIT overhead is excluded; sampled physical
VRAM is reported below. Buffer overlap and narrower late-round records are
not implemented. The prototype saves traffic rather than payload capacity.

An illustrative random-graph model uses `q[0]=1`, `q[k+1]=1-exp(-q[k])` and
`M[k]=N*q[k-1]*q[k]` for the population after alternating pass k. For 128 passes,
counting two eight-byte reads of each input plus one eight-byte retained write
estimates **31.75 GB** trimming traffic; generation adds **4.29 GB**. At 3 graphs/s
this is **108 GB/s** of logical endpoint traffic before atomics, memory sectors,
local spills, hash reconstruction and host work. It is an estimate, not measured
DRAM bandwidth or a throughput prediction. Tail regeneration additionally does
one hash probe per original edge (~4.29 GB minimum logical key reads, plus probe
collisions) and another full SipHash generation. Small tables may hit cache.

SM 8.6 gets naturally aligned eight-byte records, contiguous bucket reads, small
shared tables and ordinary shared atomic OR. Unbuffered random append writes
still underuse memory sectors and require one global reservation per retained
edge. Tromp-style coarse seed shards/shared flushes and contiguous vector stores
are plausible larger improvements than changing a V1 counter. Ampere asynchronous
copies would need a staged/coalesced pipeline to help; they are not automatically
useful for random appends. No Tensor Core, reduced-precision arithmetic, custom
assembly, cache-setting sweep or tuning is used. Generation's 64-edge temporary
array can spill into local memory; its cost must be measured before further work.

## Validation and measurement

Native CUDA 13.5.37 / MSVC Release build at code commit **2b4d073**:

- 1,278 host/emulation assertions and five focused CTests pass; five native-build
  CLI memory-plan/conflicting-option checks pass without starting GPU work.
- 403 native V2 assertions: exact CPU partition survivors at 10/12/14 bits, CPU
  proof sets and deliberately reduced official oracles, multi-bucket alternating
  populations, persistent reuse and fresh recovery after cancellation. Forced
  generation-bucket, destination-bucket, hash-table and output-tail overflows
  all fail closed. Cancellation covers queued generation, trimming, reconstruction
  and a reused graph with changed job identity. V1 default's 396 assertions pass.
- Final-binary full-size seed-0 nonce-41 differential: nine assertions pass,
  **132,054 exact survivor IDs/endpoints** and identical retained proof on V1/V2.
  The independent, unmodified official Swap verifier accepts the recovered proof.
- Focused memcheck, racecheck, initcheck and synccheck each pass 403 assertions,
  exit 0 and report zero findings; memcheck reports zero leaked allocations.
  Memcheck uses 256-edge chunks; other tools use the existing wide diagnostic
  chunks. These are reduced/multi-bucket sanitizer runs, not full-size coverage.

The historical mainnet-fixture gate remains **OPEN**. The retained synthetic
positive and component checks do not establish mainnet-fixture acceptance or
release qualification. No full-suite consensus pass is claimed.

## Three matched offline pairs

Same RTX 3080 12 GB / SM 8.6, Windows, driver 621.01, existing CUDA/MSVC Release
toolchain. Dynamic stock clocks, unchanged 350 W limit and fan policy; device/
PCI identity and idle GPU checked. A is V1 `--endpoint-locality`, the fastest
existing V1 option; B is `--v2`. Rejected locality/fused options and profiling
flags unset. Order **A/B, B/A, A/B**. Both paths use the same executable, SHA-256
`fca8480173423004d3ed7020ca7cbe09a57be0e46d90b8dfa2591f710aac90b2`.

Each process generates seed 0/nonces 0–27, with full generation, trimming,
reconstruction and CPU cycle search included:

```text
--run --allow-full-size --edge-bits 29 --seed 0 --nonce 0 --graphs 28
--memory-bytes 8589934592 --work-steps 300000000000 --timeout-ms 60000
```

Append the mode flag above. Default 64 rounds/128 passes, 262,144 survivor slots,
16 solution slots and 512 MiB free-device reserve. An external 75-second
process-tree watchdog and 80°C thermal stop supervise every process.

Discard first four graphs; measure observed flushed completion 4 to completion 27
(23 completed graphs, nonces 4–26). Reuse the previous benchmark's monotonic
query-midpoint timing, boundary interpolation and trapezoidal integration of
`nvidia-smi power.draw` over the identical window. Gross board energy only,
no wall meter or idle subtraction. Requested sample sleep 100 ms plus query cost;
maximum observed gaps 0.218–0.343 s. Sensor averaging period is unknown. Boundary
polling gives roughly 1–2% uncertainty for these windows; short warmed runs do
not establish confidence intervals or long-term stability.

| Pair | Mode | Window seconds / graphs | Graphs/s | Mean W | Graphs/J | Peak MiB |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| 1 | V1 direct | 27.0945 / 23 | 0.84888 | 241.19 | 0.003520 | 7,882 |
| 1 | V2 | 21.3632 / 23 | 1.07662 | 180.89 | 0.005952 | 7,886 |
| 2 | V2 | 21.0271 / 23 | 1.09382 | 182.03 | 0.006009 | 7,886 |
| 2 | V1 direct | 27.1869 / 23 | 0.84600 | 245.62 | 0.003444 | 7,882 |
| 3 | V1 direct | 27.1593 / 23 | 0.84686 | 246.60 | 0.003434 | 7,882 |
| 3 | V2 | 21.3685 / 23 | 1.07635 | 183.58 | 0.005863 | 7,886 |
| Aggregate | V1 direct | 81.4407 / 69 | **0.84724** | **244.47** | **0.003466** | **7,882** |
| Aggregate | V2 | 63.7588 / 69 | **1.08220** | **182.17** | **0.005941** | **7,886** |

**168/168 graphs complete**, all six processes exit 0. Nonce/survivor/pass/proof
summaries match; no candidates, capacity failures or limit hits. Work counters
are conservative bounds and differ because V2 has no V1 active-ID compaction.
Exact equality is established separately by the native differentials. Maximum
sampled benchmark temperature 49.97°C; VRAM returns to 0 MiB. Peaks are sampled
lower bounds. Solver-clock rates agree with observed rates within 0.7%.
The machine-readable receipt retains these results and the raw logs/telemetry and
scripts remain in the original development repository's private toolchain receipts
(see [Provenance](PROVENANCE.md)).

V2 improves aggregate throughput **27.73%** and graphs/J **71.42%**, with mean
board power **25.48% lower** and essentially unchanged VRAM. **The 3 graphs/s
aspiration is not achieved.** The historical best V1 0.8566 graphs/s remains a
previous measurement; the contemporaneous 0.8472 control is the fair comparison.

| Mean solver stage, seconds/graph | V1 direct | V2 |
| --- | ---: | ---: |
| Generation | 0.13257 | 0.11060 |
| Trimming | 0.97041 | 0.68653 |
| Recovery including CPU | 0.07349 | 0.12533 |
| CPU recovery subset | 0.07290 | 0.06611 |

Queueing can shift time across stage boundaries; full-graph completion is the
primary metric. Deferred ID reconstruction adds measurable tail cost while
bucket-resident trimming removes more time. The first prototype still maps each
original 2^20-node chunk to just 64 bucket blocks: **65,536 trim kernel launches**
for 128 passes, including sparse/empty late buckets. Recorded synchronization
counts are **2,343/graph** versus V1's 1,193. This is a concrete scheduling gap,
not profiler-proven attribution of every millisecond. Scattered output atomics
also remain; no isolated DRAM/atomic throughput claim was measured.

## Decision and next step

Retain **V1 as default**, V2 as opt-in feasibility code. The exact bounded
endpoint architecture works and improves speed/efficiency, but this pass does not
establish a competitive solver. No rejected optimization was enabled by default.

Recommend one separately authorized V2 scheduling prototype: batch bounded groups
of endpoint buckets per launch independently of the dense V1 node-chunk mapping,
and avoid launching empty late buckets. Preserve explicit stop checkpoints,
capacity errors and exact survivor/proof gates. This directly addresses the
observed 65,536-launch/2,343-wait structure; measure its impact before implementing
Tromp-style staged/coalesced seed writes or cycle-only nonce reconstruction.
No further optimization, variant or tuning was attempted in this assignment.

The reference host remains internet-offline. No live mining, third-party miner execution,
merge, daemon restart, hardware/settings, network/system or Vega infrastructure
changes. Commit/push and stop after this receipt.

