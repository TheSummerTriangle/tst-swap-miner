<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Linux x86_64 release build and qualification

**Status: PASS.** The Linux production CLI was built in an Ubuntu 22.04
container targeting glibc 2.35 and qualified on the reference host Linux (Ubuntu 26.04.1,
RTX 3080 12 GB, driver 620.70.10, CUDA 13.5 UMD). The Windows ship recipe and
the pinned Windows release identities are unchanged. All Linux GPU SASS images
for the reference, 12G and 8G builds match the Windows release byte for byte.

This document describes the reproducible recipe and the qualification receipt.
Raw telemetry and logs remain in the private evidence stores; SHA-256 receipts
are listed below and in `LINUX-QUALIFICATION.json`.

## Deliverables

| Artifact | Identity |
|---|---|
| Release package | `tst-miner-linux-x86_64.tar.zst`, 2,167,659 bytes, SHA-256 `a82ee558ad64855279a49991217a995433e8702024fd34b47d1115f9c9af8501` |
| Reference solver | `track-a-reference`, SHA-256 `b9b95cd7765b1f25cae30d79ee5bc756f044e7ca9fe36e019ae105d7b8e914d4` |
| 12G pool solver | `tst-miner-12g`, SHA-256 `e8a12e23396420746e7b7a52a53a297ec762a8105e2d9de9c5c4f119899a9788` |
| 8G pool solver | `tst-miner-8g`, SHA-256 `15f905c6a5b645478fa1cb8fd724ab5b733443092dff952acda9942951cf1fad` |
| Launcher | `tst-miner`, SHA-256 `6a9faea6a18a696780489c6c889755a00a430027e1a3837841f864cdc318a573` |
| CPU verifier | `tst-verify`, SHA-256 `a34fa1a346e541cbe62f800110727d109f76ff32d8c97af1753c9c63f21c35e5` |
| CPU solver | `tst-solve`, SHA-256 `9629de0464d24f30d962eecad288fcdfa0dcb58ab068634237763a8c4e4e59e9` |
| Offline session | `tst-session`, SHA-256 `34b31d7c169c4255dc7c3b863ac9a39678a2c4e7269d09c7db3400151400843a` |
| Build image | `docker.io/nvidia/cuda:13.5.1-devel-ubuntu22.04@sha256:45a781aa…`; derived `localhost/tst-miner-cuda13.5-ubuntu22.04` (image ID `4d68bf5266d5…`) |
| Source | tst-miner `main` `98b4492354c9a009d3b874f2b169dd2d4a877116` |

The package contains the launcher, both pool layouts, the offline reference,
`tst-verify`, `tst-solve`, `tst-session`, the licenses and `manifest.json`.
It requires glibc 2.35 or newer and an official NVIDIA R580+ driver with CUDA
13.x driver API (native cubins API 13000+; PTX fallback API 13050+). API 13050
is the baseline only; physical qualification is reported separately. It does
not require a CUDA toolkit.

## Build recipe

`ship_build_linux.py` is additive. It reuses the tested `ship_build.py` CMake
generator and the pinned relay/alias inputs, then applies Linux-only
transformations: no MSVC probe, no `compat/unistd.h` shadow, `.o` objects,
Ninja instead of NMake, no `ws2_32`, a deterministic link, and static
`libstdc++`/`libgcc`.

Inputs and pins (the script verifies every one):

- Relay, Track A reference: `swap_sm86.relay.cu` `282fef03…` and
  `tail_pipeline.hpp` `f4c092f4…` from tst-miner `528c730`; `mean_c29.relay.cu`
  `f43dbcdd…`; alias rules/trim/finisher `13eddc9e…`/`0d67b4cc…`/`98568159…`.
- Relay, pool/mem8: current `swap_sm86.relay.cu` `fbbdc113…`,
  `tail_pipeline.hpp` `007180a7…`, `mean_c29.relay.cu` `f43dbcdd…`,
  `mean_c29.mem8.relay.cu` `9488de24…`, and the same alias sources.
- TARI r39d: `mean_c29.cu` `13baba06…`, `rp044_seeda_tu.cu` `748e3e4b…`,
  `rp042_trc_schedule.h` `0b001cb6…`, `rp042_seeda_kernel.orig.cu` `e90b59e6…`,
  `rp043_msvc_compat.h` `c3629910…`, `x10_cycle_search.padfix.h` `6dececef…`.
  The base tree supplies `gpu_compat.h` `96c4e006…`, `seeda_checkpoint.h`
  `58603757…`, `compat/unistd.h` `d071537…`, and the pinned cuckoo sources.
- Workspace: current tree at `98b4492`; the script copies it privately and
  replaces `src/cuda/solver.cpp` with `v2/solver.v2limit.cpp` `6043494b…` and
  `include/tst/solution_limit.hpp` with `6008d203…`, matching the Windows
  V2-limit patch.
- RP-047 CMake `e9950df6…`; geometry S40 / TPB256 / BPSM2 / CAP OFF /
  IDXSHIFT 9 / NTRIMS 50.

The generated CMake keeps the exact device flags from the Windows recipe
(`-O3 -std=c++20 -arch=sm_86 --default-stream per-thread`, `-Xptxas -flcm=cg`,
`-maxrregcount=64`, all X10 defines). The pool variants replace `-arch=sm_86`
with the release gencode set `sm_86` + compute 86, `sm_89`, and `sm_120` +
compute 120.

Run the build inside the pinned container from the repository root:

```sh
podman build -t localhost/tst-miner-cuda13.5-ubuntu22.04 \
  -f research/x10.17-relay/cuda/linux-build.Containerfile .
podman run --rm \
  -v "$PWD:/build/ws:ro" \
  -v /path/to/rp-047:/build/rp047:ro \
  -v /path/to/tari-r39d:/build/tari:ro \
  -v /path/to/out:/build/out \
  -e SOURCE_DATE_EPOCH=1733961600 \
  localhost/tst-miner-cuda13.5-ubuntu22.04 \
  python3 research/x10.17-relay/cuda/ship_build_linux.py \
    --repo /build/ws --rp047 /build/rp047 --tari /build/tari --ws /build/ws \
    --out /build/out/reference --stage /build/tst-stage --mode track-a
```

Use `--mode pool` and `--mode mem8-pool` for the two pool solvers. The receipt
is `out/<root>/ship-build-linux.json`; the executable is
`out/<root>/<tag>/tst_x10_swap`, with the launcher and CPU tools alongside the
Track A reference build.

Package and verify:

```sh
python3 research/x10.17-relay/cuda/ship_package_linux.py \
  --reference /build/out/reference --pool12 /build/out/pool12 \
  --pool8 /build/out/pool8 --output /build/tst-miner-linux-x86_64.tar.zst
```

The package manifest records every file hash, the ELF `.nv_fatbin` section,
the extracted SASS/PTX images, `ldd`/`NEEDED`, the maximum glibc symbol, the
source commit and the Windows identity pins. Tar metadata is fixed and the
archive is compressed with a single-thread zstd stream; two clean builds and
two package runs produce the same executable and package SHA-256.

## Build identities

| Build | Executable SHA-256 | `.nv_fatbin` SHA-256 | `.nv_fatbin` bytes |
|---|---|---|---|
| reference | `b9b95cd7…` | `17d1e4d8f88bca1e46ea89e70c202e4c373930e377066f345938479935bf8075` | 667,408 |
| 12G pool | `e8a12e23…` | `8565fc62bd0e8a6bdd3de8a936138ba187839afff97d09177042f56638b259fc` | 2,168,816 |
| 8G pool | `15f905c6…` | `a5f733f872fd9a5712de72d6f1ae08b278d191d2e6e2afb2d964ae99d5a7983c` | 2,323,984 |

The ELF container metadata differs from the Windows PE `.nv_fatb`; the SASS
does not. `LINUX-SASS-COMPARE.json` records the comparison: 14 of 14 extracted
SASS images match the Windows release, covering `sm_86`, `sm_89` and `sm_120`
for the reference and both layouts. The Windows pins remain
`0c823226…` (reference exe), `84de1c46…` (reference `.nv_fatb`),
`7432f0a8…` (12G pool) and `56556fc9…` (8G pool). The validated Windows
release ZIP remains SHA-256 `0bdb5d51842f674286cf4f9d0acdd8facc889cc7df7fb2dada0f5e473bdc1e2c`.

Runtime dependencies of the solvers are `ld-linux-x86-64.so.2`, `libc.so.6`
and `libcuda.so.1`; the launcher uses `libc.so.6` and `libcuda.so.1`.
`libstdc++` and `libgcc` are static. The maximum referenced glibc symbol is
`GLIBC_2.34`, below the 2.35 target.

## Qualification

Platform: the reference host Linux, Ubuntu 26.04.1, kernel `7.0.0-48-generic`, RTX 3080
12 GB, driver 620.70.10, CUDA 13.5 UMD, CPU governor
`performance`. Tests were run under `tst-gpu` exclusive leases; the leases were
released and the reference host returned to idle.

### Static and deterministic checks

- CTests: **18/18 PASS** in the Ubuntu 22.04 container (`ctest --output-on-failure`, log SHA-256 `6ef47eab924b78471fce9d4360e8bde6ea45e76e7249a6eb80fbc53da0160368`).
- Build receipt SHA-256: reference `0f238cea…`, 12G `df4d6685…`, 8G `618e5faa…`.
- Two clean builds: identical solver, launcher and CLI hashes. Two package runs: identical package SHA-256.
- Windows ship recipe: unchanged; reference exe and both pool `.nv_fatb` pins remain the release values above.

### Package self-test

From the extracted package, all of the following passed with 3/3 real-block
fixtures, 6/6 mutations, 4/4 graphs, zero faults and zero fallbacks:

| Invocation | Selected mode | Result |
|---|---|---|
| `tst-miner --selftest --json` (auto) | 12G | PASS |
| `tst-miner --selftest --json --mem-mode 12g` | 12G | PASS |
| `tst-miner --selftest --json --mem-mode 8g` | 8G | PASS |
| `TST_VRAM_CAP_MIB=7680 tst-miner --selftest --json` | 8G | PASS |

### 10,000-graph parity

The relay accepts 1–128 graphs per process, so the 10,000 nonces were covered
in 79 bounded batches per arm. All three arms used CPU workers 3 (the
reference uses its pinned default).

| Arm | Graphs | Proofs | Difference vs reference | Difference vs 12G |
|---|---:|---:|---|---|
| `track-a-reference` | 10,000 | 346 | — | — |
| `tst-miner-12g` | 10,000 | 346 | graph 0 / proof 0 | — |
| `tst-miner-8g` | 10,000 | 346 | graph 0 / proof 0 | graph 0 / proof 0 |

Every graph's fault code, survivor count and solution count matched; every
proof tuple matched. The package's independent CPU verifier
(`tst-verify`) accepted **346/346** proofs with zero failures. The four
difference files are empty (SHA-256 of empty input `e3b0c442…`).

### Ten-minute live pool

`tst-miner --run --pool POOL_HOST:14650 --login WALLET --pass x
--duration-ms 600000 --max-reconnects 2` on the 12G layout against the reference host LAN
micropool:

| Metric | Value |
|---|---|
| Duration | 600.072663 s |
| Current-job completions | 9,266 graphs |
| Solver-side graphs started | 9,492 |
| Current-job rate | **15.441463 graphs/s** |
| Solver-side rate | 15.818084 graphs/s |
| Accepted shares | 145 |
| Rejected / remote-stale / stale-dropped | 0 / 0 / 0 |
| Lost submissions / timeouts / protocol errors | 0 / 0 / 0 |
| Jobs / replacements / superseded graphs | 138 / 137 / 224 |
| Solutions | 292 |
| Peak temperature | 58.31 °C |
| Peak VRAM | 8,641 MiB |
| Average board power | 342.489 W (max 345.25 W) |
| Board energy | 57.088 Wh |
| Average GPU utilization | 99.57 % |

The current-job rate is 1.02 % below the 15.6 graphs/s reference target and
0.50 % below the Windows final-acceptance rate (15.518 graphs/s). The
difference is the pool's job-switch loss: 224 completed graphs were
superseded during the 600 s window. The solver-side rate is 15.82 graphs/s.
There were no invalid shares.

### Watchdog, failover and shutdown

- **Watchdog:** a localhost black-hole pool accepted the TCP connection but
  never answered. With `--watchdog-timeout-ms 1000 --watchdog-max-restarts 1`
  the supervisor logged a 1,049 ms stall, restarted the worker once, detected
  the second stall and stopped at the restart limit (exit 4). Receipt
  `watchdog-final-events.jsonl` `ab26942f…`.
- **Failover:** ordered pools `127.0.0.1:14661` (closed) then the reference host LAN
  micropool (TCP 14650), `--pool-failover 1`. One connection failure, one
  switch, 27 accepted shares, zero rejects over 60.027 s (exit 0). Receipt
  `failover-final-summary.json` `44e9f0cb…`.
- **Graceful shutdown, direct worker:** `--no-watchdog`, SIGTERM after 8 s.
  Exit 130 with `reason:"cancelled"`, 6 accepted shares, zero rejects.
  Receipt `shutdown-final-nowatch-summary.json` `5f50ae4b…`.
- **Graceful shutdown, supervisor:** default watchdog, SIGTERM after 8 s.
  Exit 130; no surviving `tst-miner` process; GPU returned to 0 % / 1 MiB.
  Receipt `shutdown-final-watch-events.jsonl` `26df6744…`.

## Reproduce the qualification

The build receipt, package manifest, CTests, parity logs, proof verification
and pool/watchdog/failover/shutdown receipts are hashed in
`LINUX-QUALIFICATION.json`. The SASS comparison is in
`LINUX-SASS-COMPARE.json`. `ship_build_linux.py --check-only` verifies the
inputs without compiling; `ship_package_linux.py` re-verifies every executable,
CUDA image and runtime dependency before writing the archive.
