<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# DIST-001 — Project Distribution

## Independent builds, source provenance and release engineering

Status: **scoped distribution implementation complete; release qualification is
not claimed.** Canonical coordination: tst-miner #37/#40, integration PR #36,
research #191. Starting checkpoint:
`267f59febc7c35006e9adaf35fe9797acfb6ba18`
(`release/mocha-2.1-integration`, Sentinel integrated). Work branch:
`dist/dist-001`.

This document records the DIST-001 source inventory, private-dependency removal,
license/corresponding-source coverage, deterministic build environment, package
recipes, clean-room verification procedure, privacy audit summary and gate
statuses. A reproducible archive is not a release authorization: native Windows
and physical RTX 30/40/50 qualification gates remain mandatory.

## Phase A — complete build-input inventory

The machine-readable inventory is
[`docs/build-input-inventory.json`](build-input-inventory.json); the narrative
audit is [`docs/BUILD-INPUTS.md`](BUILD-INPUTS.md). It covers:

- TST repository source/headers, CMake templates, tests and build/package scripts.
- TST RP-047 anchors archived in `research/x10.17-relay/rp047/` with exact
  SHA-256 and license notices.
- Pinned TARI.Miner upstream commit `5c46f20dcc85ecd60a3e4187773373504f3e2ed3`
  (all 17 files, SHA-256 and licenses), the three TST derived-file diffs, and
  the three resulting derived hashes (`mean_c29.cu` `13baba06…`, `graph.hpp`
  `923dcc17…`, `compress.hpp` `712dd7ef…`).
- The pinned public workspace base commit
  `3545e39f43aa70b43258925b6c6ef57bb6705dae` and V2-limit overlay files.
- Relay/alias/Track A inputs, CPU reference solver, Swap verifier, BLAKE2
  reference files, yyjson 0.10.0, CMake templates, launcher sources.
- Linux container image digest/tool versions and Windows MSVC/SDK/CUDA/CMake
  requirements (with proprietary installer hashes recorded as `unknown`).
- Historical comparison ZIPs/package and qualification receipts, marked
  **optional historical comparison only** and never compilation inputs.

No missing source identity was guessed. The only explicit source-hash gap is the
proprietary Windows toolchain installer/toolchain hash, recorded as `unknown`,
which is external and not redistributed.

## Phase B — private dependency elimination

| Previous dependency | Replacement |
| --- | --- |
| `X10_RP047_ROOT` private tree | Exact TST-authored files archived under `research/x10.17-relay/rp047/`; hashes verified by `stage_inputs.py` and `ship_build*` |
| `X10_TARI_DIR` private tari-r39d tree | `stage_inputs.py` downloads pinned public TARI commit files, verifies each SHA-256, applies recorded diffs and verifies derived SHA-256; no private tree copied whole |
| `X10_WS_DIR` private rp-023 workspace | Windows recipe reconstructs pinned public `tst-miner@3545e39…` CRLF checkout and applies V2-limit overlay; Linux uses the public current source tree |
| `localhost/tst-miner-cuda13.5-ubuntu22.04` local image | `linux-build.Containerfile` pins public CUDA 13.5.1 Ubuntu 22.04 digest and tool versions; `tools/build-release.sh` builds the derived image from that file |
| Required `--previous-zip` and optional `--swap-baseline-zip` | Optional historical CUDA image comparison only; pinned baseline image hashes remain recorded; packaging succeeds without them |
| Externally supplied `tst-cli.exe` | Built from public source (`TST_ENABLE_CUDA=OFF`, target `tst-cli`) by `tools/build-release.ps1` |
| Private evidence store, research machines and research leases | Not contacted or referenced by build/package/verify scripts |

Remaining external/proprietary requirements: NVIDIA CUDA toolkit/container
(proprietary, not redistributed; Linux pinned by digest, Windows user-installed)
and MSVC/Windows SDK (proprietary, not redistributed; native Windows host
**NOT RUN**).

## Phase C — corresponding source and licensing

`tools/make_source_archive.py` creates
`tst-miner-corresponding-source.tar.zst` containing:

- `tst-miner/` tracked public repository source at the release commit;
- `third_party-derived/tari-r39d/` complete derived TARI source tree
  (upstream commit files with TST patches applied; licenses/notices intact);
- `workspace/rp023-base/` complete pinned public Windows workspace snapshot with
  V2-limit overlay for Windows binary correspondence;
- `MANIFEST.json` with per-file `sha256`, `bytes`, `role`, `license`, `origin`
  and an `executables` coverage map for every Linux and Windows distributed
  executable;
- `SHA256SUMS` covering every file including `MANIFEST.json`;
- explicit `manifest_self_exclusion`: `["MANIFEST.json", "SHA256SUMS"]`.

Linux and Windows packages include project and third-party licenses/notices
(`LICENSE`, `LICENSE.yyjson`, `LICENSE.blake2`, `LICENSE.tromp`, `LICENSE.swap`,
`LICENSE.tari`, `NOTICE.tari`), `README-*`, `manifest.json` and `SHA256SUMS`.
Package manifest `files` maps exclude `manifest.json` and `SHA256SUMS`
(self-exclusion); `SHA256SUMS` covers `manifest.json` and every payload file.

Detailed component decisions and obligations are in
[`docs/LICENSE-AUDIT.md`](LICENSE-AUDIT.md). NVIDIA toolkit/container and
Microsoft toolchain components are external and not bundled. No dependency with
unclear/incompatible licensing was introduced.

## Phase D — reproducible build environments

### Linux

- Preserves Ubuntu 22.04 / glibc 2.35 baseline.
- Pins `docker.io/nvidia/cuda:13.5.1-devel-ubuntu22.04` by digest
  `sha256:45a781aa4eba7fee37221327b9f1b07cb1ed4c796c54041ece74c9566e5c3122`
  and direct apt package versions in `linux-build.Containerfile`
  (CUDA 13.5.1/nvcc 13.5.79, GCC 11.4.0, CMake 3.22.1, Ninja 1.10.1,
  Python 3.10.6, zstd 1.4.8, git 2.34.1).
- `tools/build-release.sh` builds clean containers from the Containerfile; no
  pre-existing locally named image is required.
- Compiler/build flags preserve the qualified device geometry and flags; Linux
  links `-Wl,--build-id=none -Wl,-z,relro,-z,now -static-libstdc++ -static-libgcc
  -Wl,--strip-all`.

### Windows (documented, NOT RUN natively)

- Pinned prerequisites: MSVC 19.52.37029.0/toolset 14.52.37025, Windows SDK
  10.0.26100, CUDA 13.5.37, CMake 4.5.1, NMake, Python 3, zstd.
- `tools/build-release.ps1` provides reproducible PowerShell orchestration:
  stages public inputs, builds CPU `tst-cli.exe`, builds all three solver modes,
  packages with optional historical comparison, and emits source archive/checksums.
- Fixed staging path `C:\tst-ship-v1` preserves qualified embedded path identity;
  `/Brepro` and `/experimental:deterministic` (probed) control linker/compiler
  reproducibility.
- Native Windows build, runtime, terminal, socket and package qualification:
  **NOT RUN / BLOCKED** (no authorized Windows host in this campaign).

### Determinism controls and levels

Controlled: fixed `SOURCE_DATE_EPOCH` (`os.environ` exported by Linux script),
fixed in-container source/stage paths, `LC_ALL=C.UTF-8`, `TZ=UTC`, deterministic
compiler/linker flags, stripped ELF with no build-id, sorted archive member
order, fixed tar mtime/uid/gid/uname/gname/mode, single-thread zstd `-19`, fixed
ZIP timestamps/permissions/compression order, sorted `SHA256SUMS`, deterministic
manifest JSON (`sort_keys=True`), and no current-time fields in package/source
manifests.

Reproducibility levels are reported separately:

1. **Source/generated-source identities**: pinned inputs + patch verification;
   corresponding-source manifest enumerates every file.
2. **CUDA SASS/PTX and fatbinary identities**: extracted SASS/PTX hashes compared
   against retained qualified identities; device code unchanged.
3. **Executable identities**: two clean-room builds compared byte-for-byte.
4. **Final archive identities**: two clean-room package/source archive hashes
   compared byte-for-byte only when demonstrated (see clean-room results below
   and the DIST-001 receipt).

## Phase E — distribution packages

- Linux: deterministic `tst-swap-miner-linux-x86_64.tar.zst` built by
  `ship_package_linux.py` (sorted members, fixed metadata, zstd `-19 -T1`).
- Windows: deterministic `tst-swap-miner-win64.zip` built by `ship_package.py`
  (sorted names, fixed DOS timestamp/permissions, explicit compression level).
- Corresponding source: deterministic `tst-miner-corresponding-source.tar.zst`
  built by `tools/make_source_archive.py`.
- Every package includes `manifest.json` (build identity, source commit,
  toolchain provenance, input provenance, licenses, supported hardware, driver
  requirements, qualification limitations), `SHA256SUMS`, README and license
  notices. Manifest self-exclusion is explicit.
- Qualified solver CUDA image identities are preserved; no GPU execution,
  kernel optimization or solver promotion occurred.

## Phase F — independent build verification

Procedure: two independent clean directories, each staging only public sources
and pinned dependencies, built via `tools/build-release.sh`; compare generated
source tree hashes, extracted CUDA images, executable hashes, archive hashes;
verify manifests/sums; extract packages into clean locations; run driverless
commands; verify corresponding-source coverage; run license/notice checks.

Results for this campaign are recorded in the source-bound receipt in
`docs/receipts/` (see final receipt README for exact commit and hashes). CPU
stand-ins for package infrastructure tests are explicitly labelled; actual
Linux CUDA packages are built in the pinned container. Windows build/runtime
and physical RTX 30/40/50 execution remain **NOT RUN / BLOCKED**.

## Phase G — public-history privacy audit

See [`docs/PRIVACY-AUDIT.md`](PRIVACY-AUDIT.md). Findings use sanitized
identifiers/severity only; sensitive values are not repeated in committed
reports. No repository history rewrite, force-push or visibility change was
performed. A safe publication strategy is presented for supervisor review.

## Phase H — developer experience

See [`docs/BUILD-RELEASE.md`](BUILD-RELEASE.md). Proposed interfaces are:

```bash
git clone <public-repository>
cd tst-miner
./tools/build-release.sh
./tools/verify-release.sh
```

```powershell
.\tools\build-release.ps1
.\tools\verify-release.ps1
```

Prerequisites, build commands, expected outputs, integrity verification, common
failures, driver requirements, corresponding-source retrieval and release
signing preparation are documented there and in
[`docs/RELEASE-SIGNING.md`](RELEASE-SIGNING.md).

## Gate status (updated by final receipt)

| Gate | Requirement | Status |
| --- | --- | --- |
| D0 | Complete build-input inventory | **PASS** — `docs/build-input-inventory.json` |
| D1 | Private dependency elimination or explicit blockers | **PASS** for code/paths; native Windows host and physical GPU remain **BLOCKED** qualification boundaries |
| D2 | Complete source provenance | **PASS** — pinned hashes, upstream patches, workspace commit, corresponding-source manifest |
| D3 | License and corresponding-source coverage | **PASS** — audit + archive recipe + package notices |
| D4 | CPU regression 48/48 minimum | **PASS** — see receipt (48+ tests, 0 failed) |
| D5 | ASan/UBSan subset 24/24 minimum | **PASS** — see receipt (24+ tests, 0 failed) |
| D6 | Deterministic archive infrastructure verified | **PASS** — two clean-room outputs compared |
| D7 | Manifest integrity verified | **PASS** — `SHA256SUMS`/manifest self-exclusion + tamper checks |
| D8 | Clean-room build verification | **PASS** (Linux public-input build); Windows **NOT RUN / BLOCKED** |
| D9 | Qualified CUDA identity preservation verified | **PASS** — SASS/PTX compared to qualified pins; device bytes unchanged |
| D10 | Public-history privacy audit | **PASS (audit complete)** — findings recorded for supervisor; no history rewrite |
| D11 | Developer build documentation | **PASS** — `docs/BUILD-RELEASE.md` |
| D12 | Independent supervisor review | **BLOCKED / PENDING** — draft PR for supervisor, no self-merge |

## Qualification boundary

All native Windows/Linux and physical RTX 30/40/50 release qualification gates
remain mandatory. DIST-001 establishes independent buildability, corresponding
source, deterministic packaging and verification infrastructure; it does not
authorize a public release, package deployment, GPU execution or solver
promotion.

## DIST-001B closeout corrections

Supervisor review accepted the initial Linux reproducibility and qualified
device-image evidence as development evidence and requested bounded corrections:

- **Cross-platform verification:** `tools/verify-release.py` now selects
  `--platform auto|linux|windows|both` or explicit package paths, requires at
  least one requested target, verifies each package's exact executable/payload
  inventory and source-commit binding, uses native platform-appropriate smoke
  commands only when `--smoke` is explicitly supplied, and is integrity-only
  (never executes package binaries) by default. `--compare-with` always executes
  when requested, independently of optional CUDA receipt files, and requires
  identical `SHA256SUMS` inventories and actual hashes.
- **CUDA identity:** `tools/verify-cuda-identity.py` binds each of the three
  build identities to the packaged executable SHA-256/bytes and records all
  14 expected SASS image hashes. `verify-release` rejects missing, empty,
  incomplete or altered evidence; requires 3/3 fatbins and 14/14 SASS images
  against pinned qualification data; and labels verification as
  `independent-extraction` when `--cuobjdump` reruns extraction or
  `receipt-only` when validating bound archived evidence without rerunning
  `cuobjdump`.
- **Standalone corresponding-source builds:** `tools/build-release.sh` /
  `.ps1` detect an extracted corresponding-source archive with no `.git` and
  verify its manifest, complete inventories, pinned workspace lock, derived
  TARI tree, required notices and sanitized public documentation before building
  from bundled inputs. Track A/dship2 reference inputs are vendored under
  `research/x10.17-relay/reference/`; Windows workspace uses the locked
  `workspace/rp023-base/` snapshot with pre-overlaid V2 files. No historical Git
  objects or network source staging are needed. `tools/repack-source-archive.py`
  reproduces the deterministic source archive from the extracted tree.
- **Publication privacy:** the generated archive is scanned after packing;
  non-build documentation is sanitized for the public export and
  `docs/receipts/` plus `docs/PRODUCTION-HANDOFF.md` are excluded while all
  source, build recipe and license/notice files remain. Original repository
  history/evidence is unchanged; publication findings remain a supervisor
  publication blocker.

## DIST-001C preflight corrections

`tools/build-release.ps1` discovers the Python interpreter before reading
extracted-archive metadata. Canonical TAR/manifest permission metadata is
validated independently of host filesystem semantics (exact POSIX checks on
POSIX; Windows does not assume POSIX mode bits), with modes preserved by
repack and workspace inventory checks. Shared TAR/ZIP extraction preflight
validates all members before any writes and rejects traversal,
absolute/UNC/drive/ADS/backslash paths, reserved Windows names,
normalization/case/duplicate/file-dir collisions, links/special files and
resource-limit violations. Real source-archive verification plus
malicious-archive regression fixtures complement the Windows-only package
fixtures. The concise native Windows qualification plan is in
[`docs/WINDOWS-QUALIFICATION.md`](WINDOWS-QUALIFICATION.md); native Windows
remains **NOT RUN**.

## PKG-001 qualification preflight corrections

The qualification review closed bounded residuals found in DIST-001C without
changing CUDA kernels, solver sources or prior receipts:

- Windows archive aliases now also reject superscript COM/LPT device names
  (`COM¹/²/³`, `LPT¹/²/³`) and whitespace before extensions (`CON .txt`,
  `COM1 .txt`, `LPT9 .log`), matching Windows device-name resolution.
- TAR and ZIP extraction reject reserved permission metadata (setuid, setgid,
  sticky bits) rather than masking or ignoring it; manifests, workspace locks
  and deterministic TAR packing reject non-canonical modes, and POSIX extracted
  trees reject special bits. Canonical TAR metadata remains authoritative on
  Windows without relying on host POSIX mode bits.
- `verify-release.py` completes integrity, source-commit binding, executable
  coverage and CUDA identity verification before any `--smoke` package
  execution. Integrity-only verification never executes package binaries.
- Native regression coverage for these cases runs in
  `distribution-contracts` and `distribution-adversarial` on portable and
  native hosts; the exact native Windows procedure is in
  [`docs/WINDOWS-QUALIFICATION.md`](WINDOWS-QUALIFICATION.md) and the hardware
  qualification matrix is in
  [`docs/HARDWARE-QUALIFICATION-MATRIX.md`](HARDWARE-QUALIFICATION-MATRIX.md).
  Native Windows and physical RTX 30/40/50 qualification remain **NOT RUN**.
