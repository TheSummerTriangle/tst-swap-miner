# S2 aliased late-round trim (Track A S2: PASSED)

**Status:** this is the source that passed Track A S2 on the reference host (tst-research #24).

- **S2-P0 PASS:** tst-research #127.
- **S2 predeclaration:** tst-research #128.
- **S2 PASS:** tst-research #129.

S2 built and ran commit `5a400ac` of this PR. The source files below are
unchanged since then; later commits only edit this document and the build
recipe.

**Promotion prep (DO NOT MERGE until S2-R passes).** `cuda/ship_build.py` is
the ship recipe (a port of tst-research `analysis/d_ship_limit/dl_build.py`).
It makes the Track A aliased trim the default: the S3 D geometry, the V2-limit
workspace and the four S2 defines, with the three alias sources staged. The
tested dship2 fallback is selected with `ship_build.py --dship2`, which reads
the exact dship2 source blobs from tst-miner `6df188d` and adds no alias
define. `rp050_build.py` remains the X10.17 reference/qualification recipe and
is unchanged. No kernel or source file changes here. See `SHIP-BUILD.md` for
the flag-by-flag comparison. The effective promotion is gated on the pending
S2-R repeat and a supervisor merge.

## S2 result (MEASURED, tst-research #129)

One paired W3 session on the reference host: RTX 3080 12 GB, driver 621.01, CUDA 13.5.37.
The miner used schedule 0 with the default knobs.

| W3, 6 runs each | Steady ms | g/s | Board g/J | Board W mean / peak |
|---|---:|---:|---:|---:|
| dship2 | 68.779 | 14.539 | 0.04578 | 317.58 / 341.57 |
| `X10_ALIAS_TRIM=1` | 61.998 | 16.130 | 0.05085 | 317.20 / 344.63 |

- **Gain:** 6.726 / 6.761 / 6.854 ms in the three ABBA quartets, against the ≥ 2.0 ms gate. Steady time is under 66.667 ms. Complete time was 67.137 ms (descriptive, outside the gate). GPU recovery and verification are inside the timed runs.
- **Correctness:** solution sets equal #108 dship2 on nonces 0–9999. All 346 proofs pass `tst-verify`. Zero normal faults.
- **Residues:** every residue matched the #114 model on count, digest and stop round. The stop rounds were R63–R66, all inside the default fixed sequence (`X10_ALIAS_SEQ_END=67`). That gave 17,120 post-stop no-op launches over the 10,000-graph traced panel.
- **Forced faults:** the bucket-cap, round-ceiling and 65th-cycle controls each reached the exact V2 fallback.
- **Finisher:** S1 search p99 was 28.067 ms on three lanes, against 52.781 ms for dship2's search.
- **Registers:** the reference host ptxas matched the counts below: 64 registers and 16 B spill for `AliasRound<false>`.

Full receipts are in `research/nvidia/rp-052-15gs/adaptive-s2/RESULTS.md` in tst-research.

## What changes

With `-DX10_ALIAS_TRIM=1`, R0 to R6 stay the exact dship2 kernels. From R7 the
trim switches to the aliased rule that tst-research #113 modelled and that the
S1 residues (#114, #116) and the S2-P0 probe (#119) use. It runs to the first
round that leaves at most 2^19 edges, and the S1 CPU finisher (#116) replaces
the X10 cycle search. Every change to the dship2 sources is an
`#if X10_ALIAS_TRIM` block. `check_alias_gating.py` checks that, with the macro
off, both sources reduce byte for byte to `main`.

| File | Role |
|---|---|
| `cuda/alias_rules.h` | The rule: owners, destinations, plane, counter slot, stop. Shared by the kernels and the host reference. |
| `cuda/alias_trim.cuh` | `AliasRound<true>` (R7), `AliasRound<false>` (R8 on), `AliasTail`, and the host sequence `x10a::Trim`. |
| `cuda/alias_finisher.hpp` | The #116 finisher, copied unchanged and pinned by commit and SHA-256. |
| `cuda/mean_c29.relay.cu` | The late loop stops after R6. `x10a::Trim::run` replaces R7..R49 and Tail. The tail D2H reads the alias residue. Recovery also accepts the finisher's candidates. |
| `cuda/swap_sm86.relay.cu` | One finisher per relay lane replaces `x10_find_cycle_candidates`. Adds an `alias` line per graph. |
| `alias/alias_ref.cpp` | Host reference for the same rule. Audits removals, checks the 2-core and prints the relay's survivor digest. |
| `alias/gen_r7.cpp` | Writes the exact R7 input of a synthetic graph, using `src/consensus`. |
| `alias/alias_finish_check.cpp` | Runs the finisher on a residue, recovers the edge indices on the CPU and verifies each proof. |
| `alias/compile_check.cu` | Standalone nvcc check of `alias_trim.cuh`. |

### The rule (schedule 0, the #113 rule)

- **R7 owners:** 2048 owners, `v >> 18`. Each one is eight of R6's `v >> 15` rows.
- **Destinations of round r:** `min(2048, ceil(live_in / 12500))`.
- **Owner of an edge:** `(x * n) >> 29`, where x is the counted side. That is v in odd rounds and u in even rounds.
- **Plane:** 24 KiB if there are more than 1024 destinations, 32 KiB above 512, and 64 KiB otherwise.
- **Counter slot:** SplitMix64 of `x + 0x9e3779b97f4a7c15 * (r + 1)`, scaled to `4 * plane_bytes` two-bit slots.
- **Keep:** an edge is kept when its counter reads 2 or more. It is removed only when its slot saw exactly one edge of its owner.
- **Pass-through:** an owner above 16,384 edges is kept unfiltered.
- **Stop:** after the first round that leaves at most 2^19 edges.

Schedule 1 (`-DX10_ALIAS_SCHEDULE=1`) keeps at least 70 owners and uses the
whole shared tile as the plane: 64 KiB, or 80 KiB with
`-DX10_ALIAS_TILE_BYTES=81920`. This is the #117 direction. Its destination
count is derived from the round's input, because the GPU routes in one pass. So
it is not identical to #117's host model, and it needs its own replay before
an S2 arm uses it.

### Exactness

Every edge of a node is routed to that node's owner. Counters can only
over-count, because several nodes may share a slot. So an edge of degree 2 or
more is never removed, and the 2-core keeps every cycle. The residue is never
truncated, and every capacity problem sends the graph to the exact V2 fallback:

- A destination owner above 16,384 records is a capacity fault, flagged as `X10_ROUND_BUCKET`.
- A graph that is not at 2^19 by `X10_ALIAS_MAX_ROUND` (160) faults with `X10_TAIL_CAPACITY`.
- A finisher overflow faults the same way. That is a 65th candidate or the 16M-step limit.

The V2 fallback keeps the limit of 64 and fails loudly above it.

### Per-round fixed cost

There is one launch per round and no host synchronisation between rounds:

- **Persistent CTAs:** one per SM (`sms * occupancy`). They take owners from an atomic queue, so the grid does not depend on the owner count.
- **Device-side planning:** the last CTA of each round publishes the next round's input count, owner count and the stop decision in a device control block. The round number is not a launch parameter.
- **No memsets:** destination counts are triple-buffered and zeroed one round ahead inside the kernel.
- **One status read:** the host queues R7 to `X10_ALIAS_SEQ_END - 1` (default 67), then `AliasTail`, then one status read. That is the same single blocking read per graph that `copy_count` does today. Rounds after the stop exit on one load. A graph still running at that read gets `X10_ALIAS_EXTRA` (4) more rounds and another read.
- **Device loop:** `-DX10_ALIAS_DEVICE_LOOP=1` runs R8 onward as a CUDA graph WHILE node, which the last CTA ends at the stop. That removes the no-op launches and the continuation. It needs CUDA 12.4 or later and a matching driver.

Each owner is a single read of up to 16,384 edges held in registers (16 per
thread). The 2-bit plane sits in the shared tile. Each nonempty
(owner, destination) run gets one reservation. Runs are staged in the tile and
written coalesced. That is the S2-P0 kernel shape, with persistent CTAs and a
general R7 row mapping added.

### Proof recovery path

1. The residue (≤ 2^19 edges, `uint2 {u, v}`) leaves `bufferA + 256 MiB` by the staged D2D to `cutDev`, then by D2H on `copyStream`, as D-ship does. The build refuses `X10_TAIL_COPY=direct|serial`.
2. The relay lane's `s1::Finisher` peels and enumerates. Its endpoint cycles (up to 64) go to the unchanged GPU `RecoveryHashed` kernel (`RECOVERY_SMALL_OUTPUT`). That kernel maps each endpoint pair to its edge index and faults on missing or ambiguous pairs.
3. `tst::c29s::verify` checks every proof before publish.

All of this sits inside the relay's steady window.

## Build defaults

**Ship recipe update (2026-12-12).** `cuda/ship_build.py` now defaults to
schedule 1 with the 64 KiB tile (SCH1-64K), following the CONFIRM PASS in
tst-research #24 `issuecomment-7659551901`. The source default below remains 0
for a bare build; the previous Track A is selectable with
`ship_build.py --track-a-s0`.

`cuda/ship_build.py` is the ship recipe. It uses the tested S3 D geometry
(`RP044_S=40`, `TPB=256`, `BPSM=2`, `CAP=OFF`, `IDXSHIFT=9`, `NTRIMS=50`), the
V2-limit workspace, and the Track A defines by default. `--dship2` selects the
tested dship2 fallback. The full flag table and receipt comparison are in
`SHIP-BUILD.md`.

| Knob | Default | Meaning |
|---|---|---|
| `X10_ALIAS_TRIM` | 1 | Track A default; `--dship2` adds no alias define |
| `X10_ALIAS_SCHEDULE` | 0 | 0 = #113 rule, 1 = ≥70 owners with a full-tile plane |
| `X10_ALIAS_TILE_BYTES` | 65536 | shared staging tile; the plane reuses it (65536–81920) |
| `X10_ALIAS_SEQ_END` | 67 | rounds queued before the status read |
| `X10_ALIAS_EXTRA` | 4 | rounds per continuation |
| `X10_ALIAS_MAX_ROUND` | 160 | hard cap; faults to V2 |
| `X10_ALIAS_DEVICE_LOOP` | 0 | CUDA graph WHILE loop (CUDA ≥ 12.4) |
| `X10_ALIAS_TEST_BUCKET_CAP` | 0 | forced-fault test hook; never set in timing arms |
| env `X10_ALIAS_FINISHER` | `s1` | `x10` runs the old X10 search on the residue (comparison arm) |

`ship_build.py` stages the alias sources automatically:

- `alias_rules.h` and `alias_trim.cuh` go next to `mean_c29.cu` in the tari tree.
- `alias_finisher.hpp` goes next to `swap_sm86.cu`.
- The four S2 defines are added to the swap TU only; the manifest records the
  patched CMake SHA-256 and the source pins.

For a tree outside that recipe, stage the same files and add the defines
manually. The tracing variables stay off by default and are read only where
dship2 already reads them.

## Checked before S2 (no GPU)

All MEASURED results are from a cloud container: 4 vCPU, GCC, and nvcc 13.5
from NVIDIA's pip wheels. No timing claims.

- **Compile:** `alias/compile_check.cu` builds for sm_86 with `-maxrregcount=64` in these configurations: default, device loop, schedule 1 at 80 KiB, and the forced-fault knobs. `AliasRound<false>` uses 64 registers with 16 bytes of spill. R7 and the tail do not spill. The full miner translation units were **not** compiled, because the pinned X10 headers (`x10_cycle_search.hpp`, the tari tree) are not in this repository. S2 then built them on the reference host from `5a400ac` (tst-research #129).
- **Rule identity:** `gen_r7` reproduces the RP-035 counts for nonce 0 (R4 44,902,976, R7 input 26,442,480). With `alias_ref` on nonces 0 and 128, every round matches #113's `rounds.csv` at `c5c870a` exactly: R7–R64 for nonce 0 and R7–R63 for nonce 128. The columns compared are inputs, survivors, owners, destinations, plane, largest owner, pass-through, runs, leaves and kept leaves. The residues are 513,168 and 522,264, and both 2-cores (2 and 18 edges) equal the input's. No removal of a degree ≥ 2 edge occurred. The largest destination was 12,527, against the 16,384 cap.
- **Schedule 1 on nonce 0:** stops at R63 with a 64 KiB plane and at R62 with 80 KiB, against R64 for schedule 0. The 2-core is unchanged.
- **Finisher on a two-solution graph:** on nonce 217, the residue matches #113 (520,413 edges at R65), and the 2-core is 7,020 edges, the same as the input's. The finisher found 2 cycles. CPU recovery gave unique edge indices, and `tst::c29s::verify` accepted both proofs. They equal the two nonce-217 proofs in RP-035's `six_verified_proofs`.

## What S2 was asked to measure

These followed from Mav's S2 gate and #119/#117. The thresholds are frozen in #128, and #129 reports them.

1. **Correctness, traced and untimed.**
   - On each nonce, the `X10_SURVIVOR_DIGEST` of the residue must equal `alias_ref`'s digest from `gen_r7` input.
   - Solution sets must equal D-ship/#108 on 10,000 graphs, with valid proofs and zero faults or fallbacks.
   - Forced faults must reach V2 and publish the exact set: `X10_ALIAS_TEST_BUCKET_CAP`, a low `X10_ALIAS_MAX_ROUND`, and the 64/65-candidate boundary.
2. **Timing.**
   - Run an ABBA block against dship2 in the same session: steady ms, g/s, g/J, and average and peak board W.
   - PASS needs steady ≤ 66.667 ms and at least 2.0 ms faster than dship2, with tracing off.
   - Recovery and verification stay inside the steady window.
3. **Diagnostics.**
   - R7..stop ms from `TRIM_STAGE_TIMING` (`late`).
   - The per-round fixed cost of a tail round (≤ 70 owners) and of a no-op round, for #119's missing arm.
   - The stop-round distribution from the per-graph `alias` lines. `X10_ALIAS_SEQ_END` should come from that distribution, which can also be measured host-only with `alias_ref` on the #114 inputs.
   - Finisher p99 under W3 load, against the 200 ms budget.

## Decisions (coordinator, 2026-12-12; Mav may revisit)

1. **Schedule:** S2 starts with schedule 0, the #113 rule that every receipt so far uses (S0, S1, P0). Schedule 1, #117's larger planes, stays a compile-time option (`-DX10_ALIAS_SCHEDULE=1`) for a later arm.
2. **Stop check:** fixed launches with continuation stay the default. The CUDA graph loop is opt-in (`-DX10_ALIAS_DEVICE_LOOP=1`). S2 recorded the reference host at CUDA 13.5.37 with driver 621.01, so the loop (CUDA 12.4 or later) can be built there. It has not run on a GPU and was not part of the S2 PASS.
3. **Finisher pin:** the finisher stays pinned to #116 at `c6175a8`. If the S1 trial changes it, S2 must copy the revised finisher and update the commit and SHA-256 pin in `alias_finisher.hpp` before any S2 run.
