<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Ship build recipe (SCH1-64K Track A default; schedule 0 and dship2 selectable)

**Linux x86_64:** see [LINUX-BUILD.md](LINUX-BUILD.md). The Windows recipe and
its binary pins below are unchanged; the Linux GPU SASS for the reference,
12G and 8G builds matches the Windows images byte for byte.

For the current raw executable SHA-256 references and the fixed Windows
staging path, see [SHIP-NOTES.md](SHIP-NOTES.md).

`python cuda/ship_build.py --pool` builds the SCH1-64K ship relay with the Swap
pool client. Run `out/pool/tst_x10_swap.exe --run --pool HOST:PORT --login NAME`.
The relay keeps its GPU workspace and host search buffers across pool jobs.
Job updates apply at the next graph boundary, and the network loop submits
verified proofs independently of GPU work. Add `--profile-pool` to log graph
timings, job-switch dispatch delay and submit round-trip time.

A replacement can land while a graph is trimming. The pool pipeline rechecks
the job identity at the trim boundary and before search, recovery and
publication. A graph from a replaced job is dropped at the earliest of those
points, its slot is refilled with the next nonce of the current job, and it is
never searched, recovered, submitted or counted. The release summary reports
`graphs_superseded`, `graphs_superseded_completed` and the trim/search/recovery
seconds attached to superseded work. The GPU trim itself is unchanged: the
pinned `.nv_fatb`/`.nvFatBi` sections remain byte-identical to the SCH1-64K
reference.

`cuda/ship_build.py` is a port of the tst-research recipe that produced the
#129 binaries:

- dship2: `research/nvidia/rp-052-15gs/analysis/d_ship_limit/dl_build.py`
  (geometry, CMake patches, V2 workspace patch, source pins).
- Track A: the same recipe plus the S2 flags from
  `research/nvidia/rp-052-15gs/adaptive-s2/build.py`, promoted to
  `X10_ALIAS_SCHEDULE=1` with the 64 KiB tile by the 2026-12-12 CONFIRM.
  The previous schedule-0 Track A remains selectable with `--track-a-s0`.

`cuda/rp050_build.py` remains the X10.17 reference/qualification recipe
(`CUDA-QUALIFICATION.md`); it is not the ship recipe and is unchanged.

## Variants

| | Track A default (SCH1-64K) | Track A old (`--track-a-s0`) | dship2 (`--dship2`) |
|---|---|---|---|
| Tag | `track-a` | `track-a-s0` | `dship2` |
| Relay sources | current `cuda/*.relay.cu` | same | exact dship2 blobs from tst-miner `6df188d` |
| S2 defines on the swap TU | `-DX10_K_HANDOFF=0 -DX10_ALIAS_TRIM=1 -DX10_ALIAS_SCHEDULE=1 -DX10_ALIAS_DEVICE_LOOP=0` | `... -DX10_ALIAS_SCHEDULE=0 ...` | none |
| Tile | source default `X10_ALIAS_TILE_BYTES=65536` | same | n/a |
| Exe SHA-256 reference | `0c823226814509186bd34110a753c3584ed06fbc3092aff0a55551d020b7834f` (matched CONFIRM and two clean checkouts) | `71febe4a672336eb3ca3080e01ee89930403b0a01ed4fbc91754039c5fae69e7` | `1fd8b5be41541e4e0d24a3c22657e6dd967dfc5655b21ca37d67e691cfcac1e5` |

## Recipe provenance

From `analysis/d_ship_limit/dl_build.py` (dship2):

- `VARIANTS = [("dship2", 40, 256, 2, False, 9, 50, None)]`.
- `cmake_text()` applies the three `CMakeLists.rp047.txt` patches: the
  `RP052_IDXSHIFT` substitution, the `RP052_IDXSHIFT=9`/`RP052_NTRIMS=50`
  defaults, and `-DTARI_C29_DEFAULT_NTRIMS=${RP052_NTRIMS}` on the swap TU.
- `prepare_ws()` copies the rp-023 workspace, replaces
  `src/cuda/solver.cpp` with `solver.v2limit.cpp`, and adds
  `include/tst/solution_limit.hpp`.
- No `X10_ALIAS_*` define and no `X10_V2_SOLUTION_LIMIT` define; the V2 limit
  stays at the source default 64.

From `adaptive-s2/build.py` (Track A), with the CONFIRM promotion:

- Default flags are
  `-DX10_K_HANDOFF=0 -DX10_ALIAS_TRIM=1 -DX10_ALIAS_SCHEDULE=1 -DX10_ALIAS_DEVICE_LOOP=0`.
  The 64 KiB tile is the source default.
- `--track-a-s0` selects the previous
  `-DX10_ALIAS_SCHEDULE=0` Track A flags.
- The string is inserted after `-DRP044_EXTERNAL_SEEDA=1` in the same dship2
  CMake text.
- Geometry, workspace and the remaining flags are unchanged from dship2.

## Configure arguments (both variants)

```text
cmake -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=Release
  "-DCMAKE_EXE_LINKER_FLAGS=/machine:x64 /Brepro" \
  -DRP044_WS=<ship-ws-copy> -DRP044_TARI=<tari> \
  -DRP044_SEEDA_TU=<tari>/rp044_seeda_tu.cu
  -DRP044_S=40 -DRP044_TPB=256 -DRP044_BPSM=2 -DRP044_CAP=OFF
  -DRP044_STAGE_TIMING=OFF -DRP044_SQUASH_OUTPUT=1
  -DRP052_IDXSHIFT=9 -DRP052_NTRIMS=50 <rp-047 build/x10 copy>
```

This is the S3 D geometry used by #106, #108 and #129. `RP044_CAP=OFF` is the
tested ship setting; the old `rp050_build.py` used `S=0/TPB=512/CAP=ON` and a
forced-cap variant, which is a different configuration.

## Compiler flags (from the patched `CMakeLists.rp047.txt`)

Shared `common_flags`:

```text
-O3 -std=c++20 -arch=sm_86 --default-stream per-thread
-DXBITS=7 -DIDXSHIFT=${RP052_IDXSHIFT} -DPROOFSIZE=32 -DGRAPH_UNION_SKIP=1
-DRECOVERY_SMALL_OUTPUT=1 -DSEEDA_CHECKPOINT=16
-Xptxas -flcm=cg -Xptxas -v
-Xcompiler /MD,/EHsc,/wd4244,/wd4267,/wd4334,/wd4018
```

Swap TU (`swap_sm86.cu`):

```text
${common_flags}
-DRP044_EXTERNAL_SEEDA=1
[Track A only: -DX10_K_HANDOFF=0 -DX10_ALIAS_TRIM=1 -DX10_ALIAS_SCHEDULE=<1 default; 0 with --track-a-s0> -DX10_ALIAS_DEVICE_LOOP=0]
-DSEEDA_TRC_S=${RP044_S} -DSEEDA_TRC_TPB=${RP044_TPB}
-DSEEDA_TRC_BPSM=${RP044_BPSM} -DRP044_SQUASH_OUTPUT=${RP044_SQUASH_OUTPUT}
-DTRIM_STAGE_TIMING=0 -maxrregcount=64
-I${RP044_TARI} -I${RP044_TARI}/compat
-I<tari>/third_party/cuckoo/src/cuckaroo -I<tari>/third_party/cuckoo/src/crypto
-I${RP044_WS}/include
```

SeedA TU (`rp044_seeda_tu.cu`):

```text
${common_flags}
-include ${RP044_TARI}/rp043_msvc_compat.h
-DSEEDA_TRC_S=${RP044_S} -DSEEDA_TPB=${RP044_TPB} -DSEEDA_BPSM=${RP044_BPSM}
-I${RP044_TARI} -I${RP044_TARI}/compat
-I<tari>/third_party/cuckoo/src/cuckaroo -I<tari>/third_party/cuckoo/src/crypto
-I${RP044_WS}/include
```

`RP044_CAP=OFF` leaves the SeedA `-maxrregcount=64` off, as in the tested ship
build. `X10_V2_SOLUTION_LIMIT` is not defined at the command line for either
ship variant; the patched V2 workspace defaults it to 64. Forced 1/2 boundary
builds are test-only and are not part of the ship recipe.

## Exact-match checks

| Check | Track A default (SCH1-64K) | Track A old (`--track-a-s0`) | dship2 |
|---|---|---|---|
| Geometry | S40 / TPB256 / BPSM2 / CAP OFF / IDXSHIFT 9 / K50 | same | same |
| CMake SHA-256 | `d7f8ef010a2dc86252527347ebf68d50a952beb930ee86fd770c85de98d02713` (SCH1-64K sweep pin) | `a0706a68b023866f330595721e8fa3c5af887a798664b68f07c6c7dcfe031ba1` (old Track A pin) | `bd4001c2e3dc936a54aa764a25ad7b62aac2576e770ffcc81f711db558f815dd` (published #108/S3-D hash) |
| Relay source SHA-256 | `282fef03…` / `f43dbcdd…` (S2 pins) | same | `076d7956…` / `98600b2a…` (tested dship2 pins) |
| Alias sources | `13eddc9e…` rules, `0d67b4cc…` trim, `98568159…` finisher | same | not used |
| V2 workspace | `solver.v2limit.cpp` `1f063cd7…`, `solution_limit.hpp` `6008d203…` | same | same |

The dship2 relay sources are read from tst-miner `6df188d` because that tree
carries the same two blobs as the tested `959f2bf5` build. The current
alias-gated sources reduce byte-for-byte to the same text:
`check_alias_gating.py --base 6df188d` passes locally.

The Track A CMake hashes are derived from the same transformation as the S2
build: the dship2 CMake plus the four S2 defines inserted after
`-DRP044_EXTERNAL_SEEDA=1`, with Windows CRLF. `d7f8ef…` is the SCH1-64K
schedule-1 CMake pin used by the CONFIRM build; `a0706a…` is the previous
schedule-0 pin.

## Verified build identities

The [Windows ship notes](SHIP-NOTES.md) give the reference host verification receipts,
including the two default checkouts, the byte-for-byte GPU section comparison
and both rollback hashes.

## Reproducible builds

The release link uses `/Brepro`. The script probes `cl.exe` with
`/experimental:deterministic` and sets the child build's `CL` environment
variable when supported. The manifest records the result as
`cl_deterministic`. These options leave both pinned CMake source hashes
unchanged. See [SHIP-NOTES.md](SHIP-NOTES.md) for the two-checkout check.

## Track A sweep builds

Run `python cuda/sweep_build.py ARM` on the same Windows toolchain with
the same input environment. Use `--help` for the arm names and
`--check-only` for a host-only check of the source pins, workspace and
generated CMake. The sweep applies the [#138](https://github.com/TheSummerTriangle/tst-research/pull/138)
defines and geometry through the ship recipe with an arm-specific CMake
hash. `SCH1-64K` and `SCH1-80K` are the original `S1` and `S1-80`
configurations. The research predeclaration controls which arms to build.

Each build writes `sweep-build-receipt.json` in
`$X10_SHIP_ROOT/sweep/ARM/out/` alongside the ship manifest and build logs.
It records the arm, defines, geometry, generated CMake, configure command,
configured compiler and linker rules, and executable SHA-256. Check-only
receipts go under `$X10_SHIP_ROOT/check-only/ARM/out/` and have no executable
SHA-256. The sweep base remains schedule 0; `SCH1-64K` and `SCH1-80K` add
`X10_ALIAS_SCHEDULE=1`. Use a fresh output root to repeat an arm. For the
default SCH1-64K ship build and its reference checks, run
`python cuda/ship_build.py`; for the old Track A use
`python cuda/ship_build.py --track-a-s0`.

## 8 GB mode (opt-in)

The default Track A build is unchanged: same sources, same `0c823226…`
executable hash and the pinned GPU sections. `python cuda/ship_build.py --mem8`
builds an opt-in binary from `mean_c29.mem8.relay.cu` plus the current relay
and V2 sources with `X10_MEM8=1`. `--mem8-pool` adds the Swap pool client and
`--selftest`.

The opt-in binary carries one `bufferA` allocation of 6,656 MiB: D
`[0, 4,480)`, the packed R0 log at 4,480 (2,176 MiB with
`X10_R0_OV_CAP_8G=8192`), the R2/R3 deep log at 1,408 (2,734.4 MiB) and
`bufferB` at 4,480 (first written at R4). `--mem-mode {auto,12g,8g}` and
`TST_VRAM_CAP_MIB` select and emulate the card; `--selftest` uses the same
selection. The V2 fallback uses `capacity_a=nodes+1/16` and
`capacity_b=2/3` so its two bucket arrays fit the 8 GB cap; it fails with the
required/free MiB if the cap still cannot hold it.

Measured on the reference host (RTX 3080 12 GB, driver 621.01, CUDA 13.5):
peak 6,862 MiB in 8G mode (12G default 8,606 MiB), 10,000/10,000 exact
fault/survivor/solution parity against the 12G default, 0 fallbacks in
10,000 graphs, forced-cap fallbacks exact on 10 nonces under 7,168 and
7,680 MiB balls, ABBA steady delta `-0.148 ms`, and a 10-minute pool run at
15.63 g/s with 295/295 accepted and 0 rejected.

## Windows auto-mode package

Build the default, `--pool`, and `--mem8-pool` recipes with separate absolute
`X10_SHIP_ROOT` directories. Use a Windows x64 MSVC developer prompt with
`CUDA_PATH` pointing to the pinned toolkit, then assemble the ZIP from the
three passing build manifests.

```powershell
python cuda/ship_package.py --reference C:/ship/reference --pool12 C:/ship/pool12 --pool8 C:/ship/pool8 --previous-zip C:/ship/previous/tst-miner-win64.zip --output C:/ship/tst-miner-win64.zip
```

The ZIP includes `tst-miner.exe`, the two pool builds, the byte-identical
Track A reference, and a manifest with executable and build-receipt hashes.
Both pool executables embed `sm_86`, `sm_89` and `sm_120` SASS plus
`compute_86` and `compute_120` PTX. The packager verifies the pinned
reference and extracts the CUDA images with `cuobjdump`. It compares each
pool build's `sm_86` cubins byte for byte with its counterpart in the original
RTX 3080 release ZIP and records the image hashes in the manifest. Use
`--cuobjdump` if the tool is installed outside `CUDA_PATH/bin`.

Use the launcher from the extracted directory. Auto mode uses the free VRAM
on CUDA device 0, with 9,216 MiB required for 12G and 7,168 MiB for 8G.
An explicit `--mem-mode 12g` or `--mem-mode 8g` selects that layout if
it fits. For a release check on an idle 12 GB card, run both commands below
and check that the JSON reports `PASS` with modes `12G` and `8G`, respectively.

```powershell
Remove-Item Env:TST_VRAM_CAP_MIB -ErrorAction SilentlyContinue
.\tst-miner.exe --selftest --json --mem-mode auto
$env:TST_VRAM_CAP_MIB = '7680'
.\tst-miner.exe --selftest --json --mem-mode auto
Remove-Item Env:TST_VRAM_CAP_MIB
```

## Swap coin layer build gate

Use the original RTX 3080 archive as `--previous-zip` and the separately
retained fat CUDA archive from [PR #21](https://github.com/TheSummerTriangle/tst-miner/pull/21)
as `--swap-baseline-zip` when packaging a coin-layer change. The latter has
SHA-256 `c608458d247bc179ddc4716a90c0fec7676b6b9eb75a58a5d9e685492bb2e149`.
The packager checks the Track A executable byte for byte and independently
compares each pool layout's raw `.nv_fatb` section and extracted `sm_86`
cubins. It records the verified baseline hashes in the package manifest.

| Pool executable | Pinned fat CUDA `.nv_fatb` SHA-256 |
| --- | --- |
| `tst-miner-12g.exe` | `7432f0a8da98ff82ac76822131faccd7f5f1b6c5217e5e4aea1edabc143618dd` |
| `tst-miner-8g.exe` | `56556fc9f08f23af5c69e78bc90b883bf38ae2ede2381b40c1421e2877ec19a7` |

Run all configured CTest tests and the packaged launcher with
`--selftest --mem-mode 12g` and `--selftest --mem-mode 8g`. Both self-tests
must report 3/3 fixtures, 6/6 mutations, 4/4 graphs and zero faults.
