<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# DIST-001 license and corresponding-source audit

This audit covers every executable and payload in the Linux and Windows release
packages and the complete corresponding-source archive recipe. It is an
engineering and provenance audit, not legal advice; supervisor review remains
mandatory.

## Distributed executables and payloads

| Package | Executables / payloads |
| --- | --- |
| Linux `.tar.zst` | `tst-miner` launcher, `tst-miner-12g`, `tst-miner-8g`, `track-a-reference`, `tst-cli`, `tst-verify`, `tst-solve`, `tst-session`, `manifest.json`, `SHA256SUMS`, `README-LINUX.md`, `LICENSE` (project), `LICENSE.yyjson`, `LICENSE.blake2`, `LICENSE.tromp`, `LICENSE.swap`, `LICENSE.tari`, `NOTICE.tari` |
| Windows `.zip` | `tst-miner.exe`, `tst-miner-12g.exe`, `tst-miner-8g.exe`, `track-a-reference.exe`, `tst-cli.exe`, `manifest.json`, `SHA256SUMS`, `README-WINDOWS.md`, and the same license/notice set |

`tools/make_source_archive.py` emits `MANIFEST.json` with a per-file `role`,
`license`, `origin`, `bytes` and `sha256`, plus an `executables` map linking
each distributed executable (both platforms) to its required source groups.
`SHA256SUMS` covers every file including `MANIFEST.json`; the archive's
`MANIFEST.json` and `SHA256SUMS` are explicitly self-excluded from the manifest
payload map (`manifest_self_exclusion`).

## Component license decisions

| Component / source group | License and obligations | Audit result |
| --- | --- | --- |
| TST Swap Miner source and original docs | **GPL-3.0-or-later** (`LICENSE`). Complete corresponding source, notices and build scripts must accompany binaries. | **PASS** — repo source + scripts + notices in source archive; `LICENSE` in both packages |
| TST RP-047 anchors (`research/x10.17-relay/rp047/`) | TST-owned files marked **GPL-2.0-or-later** (Tromp-derived portions) or **GPL-3.0-or-later**; compatible with GPL-3.0-or-later. | **PASS** — exact files archived with notices/hashes |
| TARI.Miner pinned base (`ket4min-susan/TARI.Miner@5c46f20…`) | Root **GPL-3.0-or-later**; `mean_c29.cu`/`graph.hpp`/`compress.hpp` Tromp/Vadura-derived under **GPL-2.0-or-later** alternative; BLAKE2 reference files **CC0-1.0**. | **PASS** — not pasted whole in repo; upstream commit + SHA-256 + TST diffs + full derived source in corresponding-source archive; upstream `LICENSE` and `THIRD_PARTY_NOTICES.md` included as `LICENSE.tari`/`NOTICE.tari` |
| Tromp/cuckoo inherited headers/sources | Explicit **GPL-2.0-or-later** alternative (FAIR MINING alternative not selected). Attribution retained. | **PASS** — `LICENSE.tromp` bundled |
| Swap Cuckaroo29s verifier/oracle (`third_party/swap-c29`) | Swap **BSD-style** root terms with third-party notices; BLAKE2 files separately offer CC0 and CC0 is selected. | **PASS** — `LICENSE.swap`, `LICENSE.blake2` bundled; no GPL-incompatible code |
| yyjson 0.10.0 (`third_party/yyjson`) | **MIT**; copyright/license notice preserved. | **PASS** — `LICENSE.yyjson` bundled |
| Build scripts, CMake templates, tests and fixtures | TST-authored **GPL-3.0-or-later** (adapted algorithm files retain GPL-2.0-or-later attribution). | **PASS** — included in source archive |
| NVIDIA CUDA 13.5.1 toolkit, CUDA container image, driver libraries | Proprietary NVIDIA licenses. The miner package embeds compiled SASS/PTX generated from project/third-party source, not NVIDIA toolkit files. | **PASS with boundary** — toolkit/container/driver are external build/runtime dependencies and are **not redistributed**. Build container base image is pulled by digest by the developer; packages require an already-installed official NVIDIA driver |
| Microsoft MSVC, Windows SDK | Proprietary Microsoft licenses. | **PASS with boundary** — external user-installed build toolchain, not redistributed |
| Historical Windows/Linux comparison archives | Existing GPL/third-party binary packages held privately. | **NOT DISTRIBUTED** — optional comparison only; never a build input |

## GPL corresponding-source obligations

The corresponding-source recipe was checked against every distributed binary:

- **Source files and headers**: all TST `src/`, `include/`, `research/x10.17-relay/`,
  `third_party/`, tests and build templates at the release commit.
- **Generated-source inputs**: the TARI-derived `mean_c29.cu`, `graph.hpp`,
  `compress.hpp` and all pinned upstream helpers are reproduced from the pinned
  commit + recorded diffs and included in full in the source archive.
- **Generation and build scripts**: `research/x10.17-relay/cuda/stage_inputs.py`,
  `ship_build.py`, `ship_build_linux.py`, `ship_package.py`,
  `ship_package_linux.py`, `linux-build.Containerfile`, `tools/build-release.*`,
  `tools/make_source_archive.py`, `tools/verify-release.*`,
  `tools/distribution_archive.py`.
- **Required patches**: `third_party/tari-miner/patches/*.patch` with upstream
  and derived SHA-256 identities.
- **Configuration templates**: CMake templates, `CMakeLists.txt`,
  `rp047/build/CMakeLists.rp047.txt`, `cmake/EmbedPtx.cmake`, `examples/config`,
  `tools/mock_pool.py` fixtures.
- **Third-party source and notices**: full derived TARI tree, repo vendored
  Swap/BLAKE2/yyjson files, all license/notice texts including new TARI files.
- **Installation and compilation instructions**: `docs/BUILD-RELEASE.md`,
  `docs/DISTRIBUTION.md`, package READMEs and script `--help`/docstrings.
- **Windows workspace source**: public workspace commit snapshot plus V2 overlay
  included in the source archive (`workspace/rp023-base/`).

## Gaps and boundaries

- Native Windows package build/runtime and physical RTX 30/40/50 qualification
  are **NOT RUN / BLOCKED**; this is a qualification boundary, not a hidden
  dependency.
- The Linux package has been built and verified in this campaign; Windows package
  contents/manifest logic are divergence-tested with CPU fixture tests only.
- No production release signing key has been generated or published.
- Third-party copyleft files are stored in git only as pinned hashes, licenses
  and diffs; complete source is materialized into the corresponding-source
  archive at release time. Do not redistribute a binary package without
  publishing that archive (or an equivalent complete source offer) alongside it.

## DIST-001B source-archive export boundary

The sanitized public corresponding-source export preserves every source file,
build recipe, patch and license/notice text required for corresponding source.
Only non-build historical receipts/handoff documents are excluded and
non-build documentation/JSON fields are sanitized; source and license bytes are
unmodified. `verify-source-archive.py` enforces required notice hashes,
complete repo/TARI/workspace inventories, exact executable source coverage
(including Mocha/Sentinel session, configuration, Stratum, yyjson and build
recipes) and rejects unexpected files/symlinks or inventory drift.
