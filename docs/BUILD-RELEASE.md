<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# External developer build and verification guide

TST Swap Miner is designed to be obtainable, buildable and verifiable from public
sources and pinned public build inputs without private infrastructure.

## Linux x86_64 (Ubuntu 22.04 / glibc 2.35 baseline)

### Prerequisites

- Linux x86_64 host with `git`, `python3`, `zstd` and `podman` (Docker-compatible
  container engine may be substituted in the commands if preferred).
- Network access for the first build to obtain the pinned public TARI.Miner
  upstream files at commit `5c46f20dcc85ecd60a3e4187773373504f3e2ed3`
  (verified by SHA-256; optionally cache them with `TST_TARI_CACHE_DIR`).
- The pinned base image `docker.io/nvidia/cuda:13.5.1-devel-ubuntu22.04` by
  digest is pulled/built from `research/x10.17-relay/cuda/linux-build.Containerfile`.
- No NVIDIA GPU or driver is needed for compilation/package verification.

### Build and verify

```bash
git clone https://github.com/TheSummerTriangle/tst-swap-miner.git
cd tst-swap-miner
git checkout main  # or the release tag you are verifying
./tools/build-release.sh
./tools/verify-release.sh
```

Expected outputs in `dist/`:

- `tst-swap-miner-linux-x86_64.tar.zst` — deterministic Linux package.
- `tst-miner-corresponding-source.tar.zst` — complete corresponding source
  (derived TARI source, public workspace snapshot, repo source, patches,
  licenses, scripts).
- `corresponding-source.manifest.json` — per-file source identities.
- `build-receipt.json` — deterministic build/toolchain/input provenance summary.
- `SHA256SUMS` — hashes of all files above (self-excluding `SHA256SUMS`).

`build-release.sh` stages the pinned inputs, builds the derived container image
from the Containerfile, compiles `track-a`, `pool` and `mem8-pool` in clean
containers with fixed paths, runs packaging and writes the source archive and
checksums. It refuses to overwrite an existing `dist/`; remove the old directory
or set `TST_RELEASE_DIR` to a fresh path. Dirty tracked trees are refused unless
`TST_ALLOW_DIRTY=1` is set for development.

### Two-build clean-room reproducibility check

Run `./tools/build-release.sh` twice in two independent fresh clones (no shared
build directories or output files), then:

```bash
./tools/verify-release.sh --dist /path/to/clone-a/dist \
  --compare-with /path/to/clone-b/dist
```

The verifier checks every archive hash, extracts packages/source into clean
temporary directories, verifies `SHA256SUMS` and `manifest.json` coverage and
self-exclusion, runs driverless launcher/CLI/session commands, checks
corresponding-source coverage and compares the two clean-room outputs.

### Driverless commands (compiled package)

```sh
tar --zstd -xf dist/tst-swap-miner-linux-x86_64.tar.zst -C /tmp/tst-swap-miner
cd /tmp/tst-swap-miner
sha256sum -c SHA256SUMS
./tst-swap-miner --help
./tst-swap-miner --version
./tst-cli --list-profiles
./tst-cli --diagnostics
./tst-session
```

Mining requires an explicit `--run`; none of the driverless commands above
contact a pool or start mining.

## Windows x64 (native build)

### Prerequisites

- Windows 10/11 x64 with a Visual Studio Build Tools x64 developer prompt:
  MSVC 19.52.37029.0 (toolset 14.52.37025) and Windows SDK 10.0.26100.
- NVIDIA CUDA 13.5 toolkit (`CUDA_PATH`, `nvcc`, `cuobjdump.exe`).
- CMake 4.5.1, PowerShell, Python 3 and `zstd` on `PATH`. In the qualified
  Windows host standalone `zstd.exe` was absent; an isolated deterministic
  shim over Python 3.14 `compression.zstd` (libzstd 1.5.7) implemented only the
  `zstd -19 --no-progress -T1 -q -c` and `zstd -dc <archive>` invocations used
  by the tools and was verified output-identical. `cuobjdump.exe`/`nvdisasm.exe`
  13.5.37 were supplied from a same-version CUDA 13.5.0 profiling component via
  an isolated overlay. See
  [`docs/WINDOWS-QUALIFICATION.md`](WINDOWS-QUALIFICATION.md#reproducing-the-documented-windows-environment-deviations)
  for the reproducible external procedure and equivalence checks; never modify
  the installed toolkit or system toolchain.
- Git checkout with the authenticated/historical public commit
  `3545e39f43aa70b43258925b6c6ef57bb6705dae` available in history (the script
  reconstructs the pinned workspace base from it).
- Fixed writable staging directory `C:\tst-ship-v1` (the qualified build embeds
  fixed staging paths; do not reuse a pre-existing directory concurrently).
- Optional: `TST_PREVIOUS_WIN_ZIP` or `TST_SWAP_BASELINE_ZIP` for historical
  CUDA-image comparison only; neither is required to compile/package.

### Build and verify

```powershell
git clone https://github.com/TheSummerTriangle/tst-swap-miner.git
cd tst-swap-miner
git checkout main  # or the release tag you are verifying
.\tools\build-release.ps1
.\tools\verify-release.ps1
```

Expected outputs in `dist\`: `tst-swap-miner-win64.zip`,
`tst-miner-corresponding-source.tar.zst`,
`corresponding-source.manifest.json`, `SHA256SUMS`.

On a non-Windows host the Windows archive hash/manifest checks are runnable, but
native `.exe` smoke and native build require a Windows host. Native Windows
packages are built and verified in release CI; physical Windows hardware
qualification remains open.

### Driverless Windows commands

```powershell
Expand-Archive dist\tst-swap-miner-win64.zip -DestinationPath C:\tst-swap-miner
cd C:\tst-swap-miner
Get-FileHash -Algorithm SHA256 *   # compare with SHA256SUMS
.\tst-swap-miner.exe --help
.\tst-swap-miner.exe --version
.\tst-cli.exe --list-profiles
.\tst-cli.exe --diagnostics
```

Runtime requires an official NVIDIA R580+ driver exposing the CUDA 13.x UMD
driver API (`nvcuda.dll` on Windows, `libcuda.so.1` on Linux). Native sm_86/
sm_89/sm_120 cubins accept CUDA 13.x minor-version compatibility from API
13000; PTX fallback requires API 13050 or newer. API 13050 is the release
baseline only; physical qualification requires a receipted GPU/OS/driver-release
pairing and remains required for all unqualified rows. No CUDA toolkit, local
node, coordinator, lease or research service is required in the extracted
package.

## Common failures and boundaries

- **Hash mismatch while staging TARI upstream**: network/proxy returned modified
  or truncated content, or the cache is corrupted; remove the cache entry and
  retry. The script never accepts an unverified upstream file.
- **`dist` already exists**: remove it or choose a fresh `TST_RELEASE_DIR`.
- **Dirty tracked tree**: commit changes or set `TST_ALLOW_DIRTY=1` for a local
  development build (dirty source commit is recorded; not a release recipe).
- **Missing `C:\tst-ship-v1` permission**: run from an elevated x64 developer
  prompt or grant write permission; clean a stale staging directory only after
  confirming no build is running.
- **CUDA driveless smoke failure**: `--help`, `--version`, `--list-profiles`,
  `--diagnostics` and `tst-session` must work without a driver. `--list-devices`,
  `--selftest` and mining need the official driver and are not exercised by the
  Linux package infrastructure verifier.
- **Linux container image build**: the Containerfile pins the base digest and
  direct package versions; if the Ubuntu mirror has removed a pinned version,
  record the mismatch rather than silently unpinning.

## Corresponding source retrieval and release signing

The corresponding-source archive is produced by the same release script and is
verified for per-file coverage by `tools/verify-release.py`; it includes the
complete derived TARI source, public workspace snapshot, repository source,
patches, notices and build instructions. See
[`docs/LICENSE-AUDIT.md`](LICENSE-AUDIT.md) and
[`docs/RELEASE-SIGNING.md`](RELEASE-SIGNING.md). Production signing keys are not
generated or published by these tools; see the signing design for the proposed
offline-key custody and verification procedure.

## DIST-001B verification and extracted-source builds

`verify-release.sh` / `verify-release.ps1` are **integrity-only by default** and
do not execute package binaries. Add `--smoke` on a trusted native host to run
platform-appropriate driverless smoke commands. Select a target with
`--platform auto|linux|windows|both` (Windows-only and combined distributions
verify independently). `--cuobjdump PATH` reruns independent CUDA extraction;
without it, CUDA verification is explicitly labelled `receipt-only` and still
requires bound 3-build/14-image evidence. `--compare-with OTHER_DIST` always
executes when requested and requires identical archive inventories and hashes.

The corresponding-source archive is itself buildable without the original Git
repository or network source staging:

```bash
tar --zstd -xf tst-miner-corresponding-source.tar.zst -C tst-src
cd tst-src/tst-miner
./tools/build-release.sh          # verifies bundled TARI + workspace inventory
./tools/verify-release.sh --smoke --platform linux
```

Windows archive-only builds use the same layout with
`.\tools\build-release.ps1` and `.\tools\verify-release.ps1 --smoke`
(native Windows host still mandatory; Linux hosts cannot run native Windows
smoke/build). `tools/repack-source-archive.py` deterministically
reproduces the source archive from the extracted tree without Git objects.

## DIST-001C preflight hardening and native Windows plan

- `tools/build-release.ps1` initializes the Python interpreter before reading
  `MANIFEST.json` source metadata in extracted-source builds.
- Source-archive mode verification validates canonical POSIX/TAR metadata
  independently of host filesystem semantics: exact extracted filesystem mode
  checks run on POSIX hosts, canonical manifest/TAR modes are authoritative on
  Windows (and during repack), and workspace inventory digests preserve the
  pinned canonical lock modes.
- TAR and ZIP extraction validates every member before writing anything:
  canonical relative paths, no drive/UNC/ADS/backslash paths, reserved Windows
  device names, trailing dots/spaces, normalization/case/duplicate/file-dir
  collisions, links/special files, path escapes, and bounded member counts,
  per-member/total sizes and decompressed TAR bytes.
- Native Windows build/package qualification steps, evidence retention and
  freeze/refresh rules are in
  [`docs/WINDOWS-QUALIFICATION.md`](WINDOWS-QUALIFICATION.md). The required
  physical Linux/Windows RTX 30/40/50 qualification rows and gates are in
  [`docs/HARDWARE-QUALIFICATION-MATRIX.md`](HARDWARE-QUALIFICATION-MATRIX.md).
  Native Windows and physical GPU execution remain **NOT RUN** unless actually
  performed on an authorized host.

## PKG-001 qualification preflight corrections

TAR/ZIP preflight now rejects superscript COM/LPT aliases and whitespace before
extensions in addition to the earlier Windows reserved-name rules, rejects
reserved permission metadata (setuid/setgid/sticky) in archives, manifests and
workspace locks, and verifies package/source/CUDA integrity before any
`--smoke` execution. Portable regression tests cover these cases and are
exercised natively by the Windows qualification sequence.

PKG-001C refreshes Linux qualification at the frozen source `461e9e1…` and
records the unified cross-platform manifest and preserved Windows identities in
`docs/receipts/2026-12-15-pkg-001c/`. Direct Windows/Linux archive comparison is
BLOCKED there until the retained Windows candidate archives are locally
available; build qualification does not imply physical GPU qualification or
release authorization.

## Release link maintenance

The GitHub release page is the authoritative download location. Keep
version-specific links in `README.md`, `docs/INSTALLATION.md` and
`docs/RELEASE-NOTES-2.3.md` so every published package remains reproducible.
Do not use `releases/latest/download` while only pre-releases exist.

Before publishing a release:

1. Build and verify both platform packages, the corresponding source and the
   provenance archive; publish them under the new tag.
2. Update the release tag in `README.md`, `docs/INSTALLATION.md` and the
   release notes. The validation script reads the current tag from
   `README.md` and rejects outdated tags elsewhere.
3. Run `python3 -I docs/showcase-001/check_showcase.py` and
   `python3 -I tools/check_public_links.py --online` with a GitHub token.
4. Confirm the release is marked pre-release for Early Access (or latest stable
   for 1.0), that all five assets exist, and that the companion-product link is
   intact.
5. For 1.0, update the Early Access and qualification wording in the README,
   release notes and hardware qualification records before publishing as a
   stable release.
