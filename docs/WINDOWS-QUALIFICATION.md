<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Native Windows build and package qualification procedure

Status: **EXECUTED — native Windows build/package/runtime qualification PASS
(2026-12-15, candidate source `461e9e1…`)**; independent supervisor review W8
and genuine driver-absent native testing remain outstanding. This procedure
remains the reproducible execution contract; WSL, Linux-hosted checks and
check-only runs are not native Windows evidence.

See `docs/receipts/2026-12-15-pkg-001b/README.md` for the source-bound native
results, candidate identities, environment deviations (standalone zstd absent;
isolated Python-stdlib zstd compatibility adapter and same-version CUDA
cuobjdump overlay) and the Linux evidence refresh requirement created by the
new candidate source commit.

PKG-001C (`docs/receipts/2026-12-15-pkg-001c/README.md`) refreshed Linux
qualification at the same frozen source `461e9e1…` and preserves these Windows
identities unchanged. Its combined manifest records direct Windows/Linux archive
comparison as BLOCKED while retained Windows candidate archives are unavailable
locally; Windows build/runtime wins do not imply physical GPU or release
authorization.

## Purpose and scope

Qualify a native Windows x64 package built from the frozen PKG-001 candidate
source (starting integration commit
`a311d882201c37aee031dfb574ee7b3dac5033c9`, corrected candidate commit recorded
in `docs/receipts/2026-12-15-pkg-001/`). Native Windows build, packaging,
archive verification and driverless runtime smoke require **no physical GPU**.
Physical RTX 30/40/50 runtime, pool, endurance and performance/energy gates are
separate rows in [`HARDWARE-QUALIFICATION-MATRIX.md`](HARDWARE-QUALIFICATION-MATRIX.md)
and remain **NOT RUN** until executed on authorized physical hardware.

WSL, Linux-hosted hash checks and check-only Windows recipe invocations are not
native Windows evidence. A Linux fixture run of the portable CTest tests is
Linux evidence only.

## Host and toolchain prerequisites (exact)

- Authorized **native Windows 10/11 x64** host (not a VM/WSL compatibility
  layer for terminal/socket/process qualification); native PowerShell 5.1 or
  PowerShell 7 in an **x64 Native Tools Command Prompt for VS** environment.
- MSVC **19.52.37029.0**, toolset **14.52.37025**.
- Windows SDK **10.0.26100**.
- NVIDIA CUDA Toolkit **13.5.x** (`CUDA_PATH` set; `nvcc.exe`,
  `cuobjdump.exe` available under `%CUDA_PATH%\bin`). The toolkit is required
  for building only; the extracted package requires only the official NVIDIA
  display driver exposing the CUDA 13.x R580+ UMD API (`nvcuda.dll`; API 13000+ for native cubins, 13050+ for PTX fallback). API 13050 is the baseline only; physical qualification is reported separately and requires a receipted pairing.
- CMake **4.5.1**, NMake generator (or the documented Visual Studio generator
  used by `build-release.ps1`), Python 3 with `python` or `python3` on `PATH`,
  `zstd.exe` on `PATH`, and Git for the clone path.
- Fixed writable staging directory **`C:\tst-ship-v1`** for the qualified
  Windows solver build (clean it only when no build is running). Do not use a
  shared or stale output directory.
- Record before starting: Windows build/revision, `cl.exe` version,
  `link.exe` version, SDK version, `nvcc --version`, `cmake --version`,
  `python --version`, `zstd --version`, GPU model (redacted public identifier),
  official driver version/API, and free disk space. Add exact host facts to the
  receipt; do not publish personal paths, machine aliases or credentials.

## Required qualification sequence

Run all steps on the authorized native host and preserve the raw logs privately.
Commit only sanitized summaries and hashes.

1. **Verify the frozen source first.** Copy `tst-miner-corresponding-source.tar.zst`
   and `corresponding-source.manifest.json` from the frozen candidate receipt,
   verify their SHA-256 against the receipt, then run:

   ```powershell
   python .\tools\verify-source-archive.py `
     --archive .\dist\tst-miner-corresponding-source.tar.zst `
     --manifest .\dist\corresponding-source.manifest.json `
     --json-out .\windows-source-verify.json
   ```

   Require `status: PASS` and `source_commit` equal to the frozen candidate
   commit. Confirm canonical TAR/manifest permission metadata validation does
   not rely on Windows POSIX mode bits.

2. **CPU regression on the native host.** From a clean checkout of the frozen
   candidate commit, build CPU-only Release and run the complete configured
   native CTest inventory:

   ```powershell
   cmake -S . -B build-windows-cpu -A x64 -DTST_ENABLE_CUDA=OFF -DBUILD_TESTING=ON
   cmake --build build-windows-cpu --config Release --parallel 2
   ctest --test-dir build-windows-cpu -C Release --output-on-failure `
     --timeout 300 --output-junit build-windows-cpu\ctest-windows.xml
   ```

   Record the exact test count, `0 failed`, `0 skipped` and JUnit XML hash.
   Include the native regression coverage described below:
   `distribution-contracts` and `distribution-adversarial` must pass on
   Windows natively (they are `portable` tests and include Windows-only package
   fixtures, real source-archive verification and the Windows alias/mode/smoke
   ordering contracts). Sanitizers remain a Linux-only bounded subset in this
   cycle; record that explicitly rather than claiming Windows sanitizer PASS.

3. **Two independent clean native builds (clone path).** In two fresh directories
   with independent `dist` outputs and no shared build cache, clone the frozen
   candidate source and run:

   ```powershell
   .\tools\build-release.ps1
   ```

   Confirm each run initializes Python before reading extracted metadata,
   refuses a dirty tracked tree and refuses a pre-existing `dist`, builds
   `tst-cli.exe` and all three CUDA solvers, writes the deterministic ZIP,
   corresponding-source archive/manifest, source verification JSON and dist
   `SHA256SUMS`. Record output hashes and compare byte-for-byte. Do not claim
   archive reproducibility unless both native ZIP archives and corresponding
   source archives compare identical; otherwise record each byte/hash
   difference and why.

4. **Extracted corresponding-source rebuild (no Git, no network staging).**
   Extract `tst-miner-corresponding-source.tar.zst` into a directory with **no
   `.git`**. Do not set `TST_TARI_UPSTREAM_DIR` or provide any TARI network
   cache; block network access for source staging. From the extracted
   `tst-miner\` tree run:

   ```powershell
   .\tools\build-release.ps1
   ```

   Confirm bundled TARI and workspace verification succeeds, workspace lock
   modes validate through canonical metadata on Windows, and the resulting
   binary package and corresponding-source archive reproduce the same
   identities (or record exact differences). Also confirm
   `tools\repack-source-archive.py` reproduces the supplied source archive
   digest from the extracted tree.

5. **ZIP and package verification, integrity first.** Run integrity-only
   verification before any package execution:

   ```powershell
   .\tools\verify-release.ps1 --dist <dist-a> --platform windows
   .\tools\verify-release.ps1 --dist <dist-a> --platform windows --compare-with <dist-b>
   ```

   Require `status: PASS`, exact payload/executable coverage
   (`tst-miner.exe`, `tst-cli.exe`, `tst-miner-12g.exe`, `tst-miner-8g.exe`,
   `track-a-reference.exe`, README, licenses, manifest and `SHA256SUMS`),
   source-commit binding, manifest self-exclusion, clean-room equality and
   `smoke: NOT RUN (integrity-only...)` in this mode. Integrity-only
   verification must never execute package binaries.

6. **Device image comparison (independent extraction).** After integrity
   verification, extract each packaged Windows solver's CUDA device images with
   `cuobjdump.exe` (for example `cuobjdump.exe -xelf all <exe>` and
   `cuobjdump.exe -xptx all <exe>` in a clean temporary directory) and compare
   the resulting SASS/PTX image hashes and `.nv_fatbin` sections with the pinned
   qualified Windows identities in
   `research/x10.17-relay/LINUX-SASS-COMPARE.json` (`windows` maps for `ref`,
   `12g` and `8g`: all 14 expected SASS images across `sm_86`, `sm_89`,
   `sm_120`) and the Windows fatbin pins in
   `research/x10.17-relay/cuda/ship_build.py`/the packaging manifest. Record the
   extracted hashes and confirm all three fatbins and all 14 images match;
   do not infer Windows identity from Linux ELF extraction alone.

7. **Driverless runtime smoke on the native host (explicit trusted opt-in).**
   Only after steps 1–6 pass, rerun with explicit smoke in a clean extraction:

   ```powershell
   .\tools\verify-release.ps1 --dist <dist-a> --platform windows --smoke
   ```

   This verifies help, version, profile listing, configuration generation and
   validation, and diagnostics for `tst-miner.exe` and `tst-cli.exe` with no
   driver dependency (driver override points to a nonexistent `nvcuda.dll`).
   Separately exercise the extracted package in a clean terminal for
   `--help`, `--version`, `--list-profiles`, `--validate-config`,
   `--generate-config`, `--diagnostics`, and confirm `--list-devices` reports
   an actionable missing-driver error rather than crashing. Do not start
   mining without separate authorization.

8. **Native archive/alias/mode/ordering regression coverage.** Confirm the
   native CTest run in step 2 executed and passed the hostile-archive and
   reporting contracts, specifically:
   - Windows path aliases: superscript device names (`COM¹`, `COM²`, `COM³`,
     `LPT¹`, `LPT²`, `LPT³`), whitespace before extensions (`CON .txt`,
     `COM1 .txt`, `LPT9 .log`, `nul .tar.gz`), trailing dot/space, drive/UNC/
     ADS/backslash paths, reserved device names, case/normalization collisions,
     links and special entries;
   - reserved permission metadata: TAR and ZIP members with setuid/setgid/
     sticky bits and manifests/workspace locks with non-canonical modes are
     rejected before extraction/writes; canonical POSIX modes validate from TAR
     metadata on Windows while exact filesystem mode checks remain POSIX-only;
   - verification-before-smoke ordering: a package whose source commit or
     integrity binding fails must never execute a package binary even when
     `--smoke` is requested; only fully verified packages reach smoke.
   Record the native `distribution-contracts` and `distribution-adversarial`
   check counts. These tests are cross-platform and are not a substitute for
   running them natively.

9. **Retain source-bound receipts.** Record: exact source commit, host facts,
   toolchain versions, source archive/manifest SHA-256, package ZIP SHA-256,
   package/source manifests, `cuda-identity`/device image comparison, integrity
   verification JSON, smoke verification JSON, CTest JUnit/JSON summary, build
   logs (sanitized) and known limitations. Label every item PASS / FAIL /
   BLOCKED / NOT RUN. Do not commit binary archives.

## Native Windows execution record — 2026-12-15

- **Candidate source:** `461e9e1220a3b3aa243ec6ca41b4ad90a2f0a28e`
  (`qualification/pkg-001b`); prior source `1e7f7a3…` retained historical.
- **W0 PASS:** authorized native Windows 11 x64 host idle/suitable; monitor
  process only; no miner/research job or lease; `C:\tst-ship-v1` free;
  existing checkouts untouched.
- **W1 PASS (deviations documented):** MSVC 19.52.37029.0/toolset
  14.52.37025, SDK 10.0.26100.0, CUDA 13.5.0/nvcc 13.5.37, cuobjdump 13.5.37,
  CMake 4.5.1, Python 3.14.10, PowerShell 5.1, NMake 14.52.37029.0,
  Git 2.55.0.windows.4. No standalone `zstd.exe` existed; an isolated
  deterministic wrapper over installed Python `compression.zstd` (libzstd
  1.5.7) was used and verified output-identical for archive generation.
  `cuobjdump.exe`/`nvdisasm.exe` came from the separately installed CUDA 13.5.0
  profiling component; an isolated same-version overlay was used for builds.
  No toolchain/driver was installed, upgraded or downgraded.
- **W2 PASS:** native CPU Release **44/44 PASS, 0 failed, 0 skipped**; six
  POSIX-only registrations excluded on WIN32 and in-test Windows conditions
  recorded in `native-cpu-results.json`. Sanitizers remain Linux-only; no
  Windows sanitizer claim.
- **W3 PASS:** two independent clean native clones (isolated output trees,
  sequential fixed `C:\tst-ship-v1`) produced byte-identical
  `tst-miner-win64.zip` (`5b6cf015…`), corresponding-source archive
  (`dd26784a…`), manifest (`495eeeca…`) and `SHA256SUMS`.
- **W4 PASS:** candidate corresponding-source archive verified before
  extraction; extracted with no `.git`, no network source staging and no
  private research inputs; repack reproduced `dd26784a…`; rebuild from the
  extracted archive reproduced the same byte-identical ZIP/source/dist
  artifacts. Prior PKG-001 `be33420e…` archive was verified and preserved
  historical.
- **W5 PASS:** Windows-only integrity verification **6113 checks PASS** and
  compare-with **6128 checks PASS / IDENTICAL**; integrity-only mode executed
  no package binaries; source privacy 0 blocking / 0 Medium findings (4 known
  Medium internal-alias comment findings remain in certified source).
- **W6 PASS:** independent `cuobjdump.exe` extraction: **3/3 fatbins**,
  **14/14 SASS images**, sm_86/sm_89/sm_120 coverage, qualified PTX identities
  preserved against historical Windows evidence; no device execution.
- **W7 PASS (driver-present controls):** `verify-release.ps1 --dist <dist-a>
  --platform windows --smoke` **6121 checks PASS**; manual help/version/config
  generation/validation/profile listing/diagnostics/redaction/export/error
  handling PASS; native ConPTY interactive setup wizard cancel and full guided
  save PASS (config validated by `tst-cli.exe`); six native CPU/loopback
  socket/process lifecycle tests PASS. Genuine driver-absent qualification is
  **OUTSTANDING** (driver retained; `TST_CUDA_DRIVER_LIB` does not bypass
  trusted System32 loading).
- **W8 NOT RUN:** independent supervisor review pending; no self-merge.

## Reproducing the documented Windows environment deviations

The qualified native host had no standalone `zstd.exe` and exposed
`cuobjdump.exe`/`nvdisasm.exe` through a separately installed CUDA 13.5.0
profiling component rather than the base toolkit `bin`. Nothing was installed,
upgraded, downgraded or modified system-wide. External reproductions should
prefer the exact official standalone tools; if reproducing the qualified host
layout, use isolated adapters as follows.

### Isolated zstd CLI compatibility adapter

`tools/build-release.ps1` and `tools/distribution_archive.py` invoke `zstd`
only as:

1. compression from stdin to stdout:
   `zstd -19 --no-progress -T1 -q -c`;
2. decompression of a named archive to stdout: `zstd -dc <archive>`.

When no standalone `zstd.exe` is installed:

1. Keep any official pinned standalone `zstd.exe` ahead of any adapter on
   `PATH` when available.
2. Otherwise place an isolated `zstd.exe`-compatible shim in a private tool
   directory (never inside the MSVC/CUDA toolkit tree) and prepend that
   directory to `PATH` only for the build shell. Back the shim with Python 3.14
   `compression.zstd` (libzstd 1.5.7) implementing the two invocations above:
   level 19, single thread, quiet, no progress output, stdin-to-stdout
   compression, and archive-to-stdout decompression. Preserve deterministic
   frame semantics (no host-dependent timestamps or metadata).
3. Do not trust an adapter without byte-equivalence evidence: from frozen source
   `461e9e1…`, the 876,636-byte corresponding-source archive must reproduce
   SHA-256 `dd26784ae642a55525dd1a55f9be4227c0c06f23dc4d0d50e141beb70759672b`,
   and `tools/repack-source-archive.py` must reproduce the same digest from the
   extracted tree. Comparing the adapter's compressed stream byte-for-byte with
   standalone zstd (1.5.7 or the pinned Linux container 1.4.8) for the same
   deterministic PAX TAR stream is an equivalent control. Keep adapter source,
   binary and command provenance with the private raw evidence and record its
   hashes in the receipt without publishing private harness details.

### Isolated CUDA cuobjdump/nvdisasm component overlay

- Builds require `nvcc` 13.5.37 from the CUDA 13.5.0 toolkit; device-image
  verification requires `cuobjdump.exe`/`nvdisasm.exe` 13.5.37.
- Preferred external procedure: install the complete CUDA 13.5.0 toolkit
  including its profiling tools so all binaries resolve in the normal
  `CUDA_PATH\bin`.
- If the profiling tools exist only in a separately installed same-version
  CUDA 13.5.0 component, copy those same-version `cuobjdump.exe` and
  `nvdisasm.exe` into an isolated overlay directory, prepend it to `PATH` (and
  tool lookup) for the build/verification shell only, and leave the installed
  toolkit untouched. Verify `cuobjdump --version` and `nvdisasm --version`
  report `V13.5.37` before building.
- Expected device-image pins remain `research/x10.17-relay/LINUX-QUALIFICATION.json`,
  `research/x10.17-relay/LINUX-SASS-COMPARE.json` and the PKG-001B receipt
  (`cuda-identity-windows.json`): 3/3 fatbins and 14/14 SASS images. No GPU
  execution is required for build or device-image identity verification.

## Freeze and evidence refresh rule

Historical Linux package/source identities from implementation commit
`190ecf96ac5a25a4f271e68dd5053b386163acfd` remain preserved in the DIST-001B
receipt and are **not** current candidate identities. The frozen PKG-001 Linux
package/source hashes are recorded in the PKG-001 receipt and must be bound to
that exact source commit. If any source correction is required after that
freeze, establish its identity first, rerun affected gates and rebuild final
package evidence from the corrected frozen commit; preserve all prior receipts
unchanged. Native Windows package identities remain **NOT RUN** until actually
built and verified on the authorized host.

## Boundaries

No GPU execution, GPU selftest, mining, benchmarking, external pool
connection, paid CI/rental, hardware or driver change, deployment, public
release, production signing key, history rewrite or self-merge occurred.
Genuine driver-absent native Windows testing remains outstanding; physical
RTX 30/40/50 qualification remains NOT RUN/BLOCKED.
