<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Build inputs and release provenance (DIST-001)

This document is the human-readable companion to
[`docs/build-input-inventory.json`](build-input-inventory.json). It supersedes
the SNT-001C private-input list for release packaging; the historical audit
remains in git history and in `docs/SENTINEL.md`.

## Public input status

| Input | Previous private form | DIST-001 public resolution | Status |
| --- | --- | --- | --- |
| RP-047 anchors and CMake template | `X10_RP047_ROOT` private research tree | Exact TST-authored files archived in `research/x10.17-relay/rp047/` with pinned SHA-256 and original notices | **ELIMINATED / PASS** |
| TARI kernel base | `X10_TARI_DIR` private `tari-r39d` tree | Pinned `ket4min-susan/TARI.Miner@5c46f20dcc85ecd60a3e4187773373504f3e2ed3` raw files verified by SHA-256, plus three TST diffs in `third_party/tari-miner/patches/` and derived-hash checks in `stage_inputs.py` | **ELIMINATED / PASS** |
| Windows host workspace | `X10_WS_DIR` private rp-023 workspace | Reconstructed from public `tst-miner` commit `3545e39f43aa70b43258925b6c6ef57bb6705dae` (CRLF checkout) plus pinned `research/x10.17-relay/v2/` overlay files | **ELIMINATED / PASS** |
| Linux build container | `localhost/tst-miner-cuda13.5-ubuntu22.04` pre-existing local image | `linux-build.Containerfile` pins public base image digest `docker.io/nvidia/cuda:13.5.1-devel-ubuntu22.04@sha256:45a781…` and exact Ubuntu tool versions; `tools/build-release.sh` builds the derived image from that file | **ELIMINATED / PASS** |
| Previous Windows release ZIP | Required `--previous-zip` private artifact | Optional historical CUDA-image comparison only (`--previous-zip`); baseline fatbin hashes remain recorded; package creation and verification do not require it | **ELIMINATED / PASS** |
| Swap baseline ZIP | Optional private `--swap-baseline-zip` | Optional historical comparison only; never a compilation input | **OPTIONAL EVIDENCE** |
| CPU `tst-cli.exe` input | Manually supplied external artifact | Built from the public repository (`TST_ENABLE_CUDA=OFF`, target `tst-cli`) by `tools/build-release.ps1` | **ELIMINATED / PASS** |
| CUDA toolkit / container | External toolchain | CUDA 13.5.1 toolkit image pinned by digest for Linux; Windows requires user-installed CUDA 13.5 + MSVC/SDK. NVIDIA toolkit components are not redistributed | **EXTERNAL TOOLCHAIN** |
| Private evidence store / research machines / leases | Local private paths and services | Not referenced by build, package, source-archive or verification scripts; raw receipts are not compilation inputs | **ELIMINATED / PASS** |

## Pinned source identities

The machine-readable inventory records every file, origin, version/commit,
SHA-256, license, redistribution decision, public availability and required use
(compilation, verification, corresponding source or historical comparison).
Key pins:

- TST RP-047 anchors: `CMakeLists.rp047.txt` `e9950df6…`, `rp042_trc_schedule.h`
  `0b001cb6…`, `rp042_seeda_kernel.orig.cu` `1258a0e8…`,
  `rp044_seeda_tu.cu` `748e3e4b…`, `rp044_seeda_checked_tu.cu`
  `f03cf268…`, `rp043_msvc_compat.h` `c3629910…`,
  `x10_cycle_search.padfix.h` `6decece…`.
- TARI upstream commit `5c46f20dcc85ecd60a3e4187773373504f3e2ed3`:
  17 upstream files verified individually; derived results `mean_c29.cu`
  `13baba06…`, `graph.hpp` `923dcc17…`, `compress.hpp` `712dd7ef…`.
- Workspace base commit `3545e39f43aa70b43258925b6c6ef57bb6705dae`, with
  `src/cuda/solver.cpp` `07b141e9…` and `include/tst/solver.hpp` `300e4101…`
  before the pinned V2 overlay (`solver.v2limit.cpp` `6043494b…`,
  `solution_limit.hpp` `6008d203…`).
- Relay/alias/Track A inputs (see inventory): `swap_sm86.relay.cu`
  `a9bd11f8…`, `mean_c29.relay.cu` `f43dbcdd…`,
  `mean_c29.mem8.relay.cu` `9488de24…`, `tail_pipeline.hpp` `607542a5…`.
- Swap verifier (`swap-dev/swap` v3.4.1 lineage), BLAKE2 reference files
  (CC0-1.0) and yyjson 0.10.0 (commit `9ddba001…`, MIT) are hosted in
  `third_party/` with notices.
- Linux build environment: Ubuntu 22.04, glibc 2.35, CUDA 13.5.1/nvcc 13.5.79,
  GCC 11.4.0, CMake 3.22.1, Ninja 1.10.1, Python 3.10.6, zstd 1.4.8.
- Windows build environment (documented, **native build NOT RUN**): MSVC
  19.52.37029.0/toolset 14.52.37025, Windows SDK 10.0.26100, CUDA 13.5.37,
  CMake 4.5.1, NMake. Exact proprietary installer hashes are `unknown` and
  recorded as an open gap; the toolchain is not redistributed.

## Licensing and redistribution summary

| Component | License decision | Redistribution in release package / source archive |
| --- | --- | --- |
| TST Swap Miner original code | GPL-3.0-or-later | Corresponding source archive + notices; no fee obligations |
| TARI kernel base | GPL-3.0-or-later root; Tromp-derived files GPL-2.0-or-later; BLAKE2 CC0-1.0 | Complete derived source in corresponding-source archive; upstream license/notices bundled |
| Tromp/cuckoo adaptations | GPL-2.0-or-later alternative selected | Attribution retained; full license in `third_party/licenses/` |
| Swap verifier / BLAKE2 | Swap BSD-style / CC0-1.0 | Notices bundled (`LICENSE.swap`, `LICENSE.blake2`) |
| yyjson 0.10.0 | MIT | `LICENSE.yyjson` bundled |
| NVIDIA CUDA toolkit / container / drivers | Proprietary vendor terms | **Not redistributed**; external build toolchain and user-installed runtime driver only |
| Microsoft MSVC / Windows SDK | Proprietary vendor terms | **Not redistributed**; external user-installed build toolchain |

No dependency with unclear or incompatible licensing was introduced. See
[`docs/LICENSE-AUDIT.md`](LICENSE-AUDIT.md) for the detailed obligation audit.

## Historical comparison artifacts (never mandatory)

The private evidence store retains historical Windows ZIPs and the previous
Linux package for comparison. Their SHA-256 values are recorded in the inventory
(`0bdb5d51…` historical Windows ZIP, `c608458d…` PR #21 Swap baseline ZIP,
`a82ee558…` historical Linux package) but they are **not** compilation inputs,
not required by `tools/build-release.*` and not redistributed. Existing
qualified Linux/Windows SASS/PTX identity receipts remain in
`research/x10.17-relay/LINUX-QUALIFICATION.json` and
`research/x10.17-relay/LINUX-SASS-COMPARE.json`.

## Remaining blockers / gaps

- Native Windows build and runtime qualification: **NOT RUN / BLOCKED** (no
  authorized Windows host in this campaign).
- Physical RTX 30/40/50 Linux and Windows qualification, public-pool and
  endurance gates: **NOT RUN / BLOCKED** (unchanged REL-001 gates).
- Proprietary Windows installer hashes are unknown/not recorded; exact tool
  versions are documented in the inventory.
- No "latest" or unversioned external download is used at build time: TARI
  upstream files are fetched at an immutable commit and verified by SHA-256.

## DIST-001B additions

- Track A and dship2 reference source blobs are now vendored under
  `research/x10.17-relay/reference/` with pinned hashes; builds no longer need
  historical Git object access for source staging.
- The Windows workspace snapshot is filtered to build-required source/header/
  CMake/third-party/license files and pinned in
  `research/x10.17-relay/cuda/workspace-lock.json` (46 final files / 45 base
  files) with exact per-file hashes and modes; unexpected files and symlinks are
  rejected.
- The corresponding-source archive contains verified bundled TARI and workspace
  snapshots and can rebuild independently without Git or network source staging.
- The Linux/Windows verification tooling binds package commits/executable
  inventories to the source archive and distinguishes receipt-only from
  independently extracted CUDA evidence; integrity-only verification never
  executes package binaries.
