#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Package the Windows Track A reference and two pool builds with a native launcher."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]
SWAP_BASELINE_ZIP_SHA256 = "c608458d247bc179ddc4716a90c0fec7676b6b9eb75a58a5d9e685492bb2e149"
REFERENCE_SHA256 = "0c823226814509186bd34110a753c3584ed06fbc3092aff0a55551d020b7834f"
FATBIN_SHA256 = "84de1c466a5f51388ef73a58d6cdc6190757e52b4e33c78ca123a71ca2e0dd3d"
BASELINE_POOL_FATBIN = {
    "tst-miner-12g.exe": FATBIN_SHA256,
    "tst-miner-8g.exe": "cba6a4f1102f33d08cb43e9b260d7afefafdd542d3859a73a844989339e6c3d7",
}


def sha(data):
    return hashlib.sha256(data).hexdigest()


def fatbin_section(exe):
    pe, = struct.unpack_from("<I", exe, 0x3C)
    if exe[:2] != b"MZ" or exe[pe:pe + 4] != b"PE\0\0":
        raise ValueError("invalid PE signature")
    count, = struct.unpack_from("<H", exe, pe + 6)
    optional_size, = struct.unpack_from("<H", exe, pe + 20)
    for index in range(count):
        header = pe + 24 + optional_size + 40 * index
        if exe[header:header + 8] != b".nv_fatb":
            continue
        size, offset = struct.unpack_from("<II", exe, header + 16)
        if not size or offset + size > len(exe):
            raise ValueError("invalid .nv_fatb bounds")
        return exe[offset:offset + size]
    raise ValueError("executable has no .nv_fatb section")


def fatbin_sha(exe):
    return sha(fatbin_section(exe))


def read_build(root, mode):
    output = root / "out"
    receipt = (output / "ship-build-manifest.json").read_bytes()
    record = json.loads(receipt)
    if not record.get("ok") or record.get("mode") != mode or len(record["variants"]) != 1:
        raise ValueError(f"{root} does not contain a passing {mode} build")
    variant = record["variants"][0]
    exe = (output / mode / "tst_x10_swap.exe").read_bytes()
    digest = sha(exe)
    if not variant.get("ok") or digest != variant["exe_sha256"]:
        raise ValueError(f"{mode} executable does not match its build manifest")
    fatbin = fatbin_sha(exe)
    if mode == "track-a" and digest != REFERENCE_SHA256:
        raise ValueError("Track A executable differs from the pinned reference")
    if mode == "track-a" and fatbin != FATBIN_SHA256:
        raise ValueError(f"{mode} .nv_fatb SHA-256 {fatbin} differs from {FATBIN_SHA256}")
    result = {
        "mode": mode,
        "sha256": digest,
        "nv_fatb_sha256": fatbin,
        "source_commit": record["tst_miner_commit"],
        "build_manifest_sha256": sha(receipt),
    }
    if "host_compile_options" in variant:
        result["host_compile_options"] = variant["host_compile_options"]
    return exe, result


def extract_images(cuobjdump, directory, exe, *, ptx=False):
    directory.mkdir()
    path = directory / "miner.exe"
    path.write_bytes(exe)
    subprocess.run(
        [str(cuobjdump), "-xptx" if ptx else "-xelf", "all", path.name],
        cwd=directory, check=True,
    )
    images = {}
    for image in directory.glob("*.ptx" if ptx else "*.cubin"):
        # cuobjdump names both image kinds with their sm_NN architecture.
        arch = image.name.split(".")[-2].removeprefix("sm_")
        images.setdefault(arch, []).append(image.read_bytes())
    return images


def check_pool_images(cuobjdump, stage, filename, exe, previous=None, *, swap_baseline=None):
    prefix = Path(filename).stem
    old = None
    if previous is not None:
        if fatbin_sha(previous) != BASELINE_POOL_FATBIN[filename]:
            raise ValueError(f"Unexpected baseline .nv_fatb for {filename}")
        old = extract_images(cuobjdump, stage / f"{prefix}-baseline", previous)
    sass = extract_images(cuobjdump, stage / f"{prefix}-sass", exe)
    ptx = extract_images(cuobjdump, stage / f"{prefix}-ptx", exe, ptx=True)
    if old is not None:
        if not old.get("86") or sorted(old["86"]) != sorted(sass.get("86", [])):
            raise ValueError(f"{filename} sm_86 cubins differ from the previous release")
    if set(sass) != {"86", "89", "120"} or set(ptx) != {"86", "120"}:
        raise ValueError(f"{filename} CUDA image targets differ from the release targets")
    if not sass.get("86"):
        raise ValueError(f"{filename} has no sm_86 cubin images")
    count = len(old["86"]) if old is not None else len(sass["86"])
    if any(len(images) != count for images in (*sass.values(), *ptx.values())):
        raise ValueError(f"{filename} CUDA image count differs across targets")
    result = {
        "sass": {f"sm_{arch}": sorted(map(sha, images)) for arch, images in sass.items()},
        "ptx": {f"compute_{arch}": sorted(map(sha, images)) for arch, images in ptx.items()},
        "baseline_sm_86_cubins_match": True if old is not None else "NOT RUN",
        "baseline_nv_fatb_sha256": BASELINE_POOL_FATBIN[filename],
        "previous_zip_comparison": ("PASS" if old is not None else
                                    "NOT RUN (--previous-zip is optional historical comparison only)"),
    }
    if swap_baseline is not None:
        baseline_fatbin = fatbin_section(swap_baseline)
        if fatbin_section(exe) != baseline_fatbin:
            raise ValueError(f"{filename} .nv_fatb differs from the pinned Swap release")
        baseline_sass = extract_images(cuobjdump, stage / f"{prefix}-swap-baseline", swap_baseline)
        if not baseline_sass.get("86") or sorted(baseline_sass["86"]) != sorted(sass["86"]):
            raise ValueError(f"{filename} sm_86 cubins differ from the pinned Swap release")
        result["swap_baseline_zip_sha256"] = SWAP_BASELINE_ZIP_SHA256
        result["swap_baseline_nv_fatb_sha256"] = sha(baseline_fatbin)
        result["swap_baseline_sm_86_cubins_match"] = True
    return result


def read_swap_baseline(path, reference):
    data = path.read_bytes()
    if sha(data) != SWAP_BASELINE_ZIP_SHA256:
        raise ValueError("Swap baseline ZIP differs from the pinned fat release")
    with ZipFile(path) as baseline:
        if baseline.read("track-a-reference.exe") != reference:
            raise ValueError("Track A bytes differ from the pinned Swap release")
        return {filename: baseline.read(filename) for filename in BASELINE_POOL_FATBIN}



def add_package_file(manifest, files, name, data):
    files[name] = data
    entry = manifest.get(name)
    if not isinstance(entry, dict):
        entry = {}
        manifest[name] = entry
    entry["sha256"] = sha(data)
    entry["bytes"] = len(data)
    return entry


def write_sha256sums(files, sums_name="SHA256SUMS"):
    names = sorted(name for name in files if name != sums_name)
    lines = "".join("%s  %s\n" % (sha(files[name]), name) for name in names)
    files[sums_name] = lines.encode("utf-8")
    return lines


def write_deterministic_zip(path, files):
    with ZipFile(path, "w", compression=ZIP_DEFLATED, compresslevel=9) as archive:
        for name in sorted(files):
            info = ZipInfo(filename=name, date_time=(1980, 1, 1, 0, 0, 0))
            info.compress_type = ZIP_DEFLATED
            info.create_system = 3
            mode = 0o100755 if name.lower().endswith(".exe") else 0o100644
            info.external_attr = mode << 16
            archive.writestr(info, files[name], compress_type=ZIP_DEFLATED, compresslevel=9)


def finalize_windows_package(manifest, files, *, launcher_bytes, cli_bytes, licenses,
                             readme_bytes, readme_name="README-WINDOWS.md", version="2.3.0-early-access",
                             metadata=None):
    files.pop("manifest.json", None)
    files.pop("SHA256SUMS", None)
    manifest["version"] = version
    if metadata:
        for key, value in metadata.items():
            if key not in manifest:
                manifest[key] = value
    add_package_file(manifest, files, "tst-swap-miner.exe", launcher_bytes)
    add_package_file(manifest, files, "tst-miner.exe", launcher_bytes)   # compatibility name for existing scripts
    for name, data in sorted(licenses.items()):
        add_package_file(manifest, files, name, data)
    add_package_file(manifest, files, readme_name, readme_bytes)
    add_package_file(manifest, files, "tst-cli.exe", cli_bytes)
    for name, data in list(files.items()):
        if name in ("manifest.json", "SHA256SUMS"):
            continue
        add_package_file(manifest, files, name, data)
    required_executables = ("tst-swap-miner.exe", "tst-miner.exe", "tst-cli.exe", "tst-miner-12g.exe",
                            "tst-miner-8g.exe", "track-a-reference.exe")
    missing = [name for name in required_executables
               if name not in files or name not in manifest or
               manifest[name].get("sha256") != sha(files[name])]
    if missing:
        raise ValueError("manifest missing final executable coverage: %s" % missing)
    uncovered = [name for name in files
                 if name not in ("manifest.json", "SHA256SUMS")
                 and (name not in manifest or manifest[name].get("sha256") != sha(files[name]))]
    if uncovered:
        raise ValueError("manifest missing payload coverage: %s" % sorted(uncovered))
    manifest["files"] = {
        name: dict(manifest[name], name=name)
        for name in sorted(files) if name not in ("manifest.json", "SHA256SUMS")
    }
    manifest["manifest_self_exclusion"] = ["manifest.json", "SHA256SUMS"]
    files["manifest.json"] = json.dumps(manifest, indent=2, sort_keys=True).encode() + b"\n"
    write_sha256sums(files)
    return manifest, files


README_WINDOWS = r"""TST Swap Miner - Windows x64 release
COMMUNITY BETA - Revision 6 (v2.3.0-early-access-r6)

This is an unsigned preview for testers, not production-ready. No binary of this
revision had completed GPU qualification or endurance when it was packaged.

Zero developer fee. Cuckaroo29s for Swap (XWP). No account, telemetry,
advertisement or mandatory proprietary service.

Quick start:
  Expand-Archive tst-swap-miner-win64.zip -DestinationPath tst-swap-miner
  cd tst-swap-miner
  .\tst-swap-miner.exe --run --pool HOST:PORT --login LOGIN --pass x
  LOGIN is a worker name for your own MicroPool, or a public wallet address if
  the pool asks for one.

Live pool mining continues until Ctrl+C unless --duration-ms, --shares or
--max-graphs sets a session limit. `tst-swap-miner.exe --help` lists all options.
Machine-readable output: --output json. Exit codes are stable.

Console:
  Catppuccin Mocha scrolling output with compact GPU lines, 60-second session
  summaries and keyboard panels: H G E S N T P R ? Q. The console adapts to
  narrow, standard and wide terminals, supports color/ASCII fallbacks, and
  never requires a full-screen TUI.

First-time setup:
  .\tst-swap-miner.exe --setup          keyboard-driven wizard, no mining
  .\tst-swap-miner.exe --diagnostics    local health summary, no driver required
  .\tst-swap-miner.exe --diagnostics --diagnostics-export PATH
                                   write a redacted JSON diagnostic file

Configuration:
  --config PATH --profile NAME --generate-config PATH --validate-config PATH
  --list-profiles --list-devices --save-preferences. User preferences and
  optional persistent statistics use %LOCALAPPDATA%\tst-swap-miner by default. An existing tst-miner folder from an earlier release is copied once to tst-swap-miner (permissions preserved, canonical files never overwritten); the old folder is left untouched. Explicit config paths are respected.

Optional local features (no external service required):
  --monitor-port PORT       loopback-only Observatory dashboard and read-only API
  --persist-stats           bounded local session/lifetime statistics
  --guardian-dir PATH ...   opt-in thermal/watchdog protection and pause control
  --guardian-memory-junction-c N  VRAM protection limit (automatic 95 C default)
  --telemetry-json          legacy stderr telemetry snapshots
  --check-advanced-thermal  optional Aurel library/capability report
  --install-advanced-thermal  explicit Linux private install from the official
                            lightweight NVIDIA package (Windows keeps trusted
                            System32 loading only)
  --advanced-thermal-run-fallback  explicit separate consent for larger official
                            .run fallback when the lightweight package is unavailable
  --remove-advanced-thermal remove private application-owned thermal library

Guardian protection and recovery:
  Guardian pauses or stops mining at configured thermal limits. When reliable
  qualified memory-junction telemetry is detected, automatic VRAM protection
  arms at 95 C by default (configure with --guardian-memory-junction-c N).
  Sustained abnormal graphrate or persistent solver retries trigger bounded
  automatic solver reinitialization with fresh worker/CUDA context and
  exponential cooldowns; cumulative statistics and diagnostics are preserved.
  Exhausted recovery stops safely with solver_recovery_failed. Guardian thermal
  pauses and stops always take precedence.

Independence:
  No local Swap node, MicroPool, TST GPU coordinator, lease, research
  heartbeat, SSH tunnel, LAN service, account or custom driver is required.
  The optional node monitor is off by default and connects only to the
  loopback node you configure. The internal watchdog heartbeat is a private
  local file between the supervisor and its worker; it is not a research or
  coordinator heartbeat. `/v1/coordinator` is an optional read-only document
  and never acquires leases or sends heartbeats.

tst-miner.exe is an identical copy of tst-swap-miner.exe, kept so existing scripts keep working.
The launcher selects tst-miner-12g.exe or tst-miner-8g.exe from usable VRAM.
Set TST_VRAM_CAP_MIB to force a smaller free-VRAM budget, or pass --mem-mode.

Runtime:
  An official NVIDIA R580+ driver with CUDA 13.x UMD driver API (nvcuda.dll).
  Native sm_86/sm_89/sm_120 cubins use CUDA 13.x minor-version compatibility
  from API 13000; PTX fallback requires API 13050+. Pre-R580 drivers are not
  supported. No CUDA toolkit is required in the extracted package. API 13050 is
  the release baseline only; compatible execution is distinct from physical
  qualification, which requires a receipted GPU/OS/driver-release pairing.

Hardware boundary:
  Community beta: not yet release-qualified on any GPU. Earlier revisions were
  tested on NVIDIA GeForce RTX 3080 12 GB; those results do not carry over, and
  the SeedA P0 endurance gate is open. RTX 40/50 builds exist but community
  verification is pending.
  AMD, mixed-vendor and unlisted NVIDIA architectures are not supported.
  Native Windows Constellation C4 process/IPC and single-GPU validation are
  implemented; Linux C3 and Windows C4 multi-device orchestration is implemented
  but physical multi-GPU qualification remains pending and is not claimed as
  complete support.
  Detection or a successful compile is not a support claim.
  Board energy is GPU board energy and is estimated from power when the board
  has no hardware energy counter. It is not total system electricity.

Tools:
  track-a-reference.exe is the pinned reference solver. tst-cli.exe is the
  CPU-only combined CLI used internally by the launcher for help, configuration,
  setup and diagnostics; it does not require a GPU driver. Licenses for TST and third-party
  components are included.

Verify:
  Get-FileHash -Algorithm SHA256 * ; compare with SHA256SUMS.
  .\tst-swap-miner.exe --help and .\tst-cli.exe --list-profiles run without a
  GPU driver.

Corresponding source:
  Complete corresponding source for this release and the pinned third-party
  recipes are published alongside the package as
  tst-miner-corresponding-source.tar.zst (with its own MANIFEST.json and
  SHA256SUMS). TST licensing is GPL-3.0-or-later; third-party notices are
  included.

Qualification limitations:
  The CUDA SASS images are preserved from the qualified SCH1-64K solver
  identities. Physical RTX 30/40/50 release qualification and native Windows
  execution qualification remain mandatory; compilation or synthetic tests
  are not physical GPU qualification.

License: GPL-3.0-or-later. Third-party notices are included.
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reference", type=Path, required=True, help="default X10_SHIP_ROOT")
    parser.add_argument("--pool12", type=Path, required=True, help="--pool X10_SHIP_ROOT")
    parser.add_argument("--pool8", type=Path, required=True, help="--mem8-pool X10_SHIP_ROOT")
    parser.add_argument("--previous-zip", type=Path,
                        help="optional original RTX 3080 release ZIP for historical CUDA image comparison")
    parser.add_argument("--swap-baseline-zip", type=Path, help="also enforce the pinned Swap fat release bytes")
    parser.add_argument("--cuobjdump", type=Path, help="override CUDA_PATH/bin/cuobjdump.exe")
    parser.add_argument("--cli", type=Path, required=True,
                        help="tst-cli.exe built from the CPU-only combined CLI target")
    parser.add_argument("--output", type=Path, required=True, help="output ZIP path")
    args = parser.parse_args()
    args.output = args.output.resolve()
    if args.output.exists():
        parser.error("output already exists")
    cuda_path = os.environ.get("CUDA_PATH")
    if os.name != "nt" or not cuda_path:
        parser.error("run from an x64 MSVC developer prompt with CUDA_PATH set")
    cuda = Path(cuda_path)
    cuobjdump = args.cuobjdump or cuda / "bin" / "cuobjdump.exe"

    builds = {
        "tst-miner-12g.exe": (args.pool12, "pool"),
        "tst-miner-8g.exe": (args.pool8, "mem8-pool"),
        "track-a-reference.exe": (args.reference, "track-a"),
    }
    manifest = {}
    files = {}
    for filename, (root, mode) in builds.items():
        files[filename], manifest[filename] = read_build(root, mode)

    swap_baseline = {}
    if args.swap_baseline_zip:
        swap_baseline = read_swap_baseline(args.swap_baseline_zip, files["track-a-reference.exe"])

    args.output.parent.mkdir(parents=True, exist_ok=True)
    previous_zip = None
    if args.previous_zip is not None:
        if not args.previous_zip.exists():
            raise ValueError(f"missing previous ZIP: {args.previous_zip}")
        previous_zip = ZipFile(args.previous_zip)
    try:
        with tempfile.TemporaryDirectory(dir=args.output.parent) as temp:
            stage = Path(temp)
            for filename in BASELINE_POOL_FATBIN:
                previous_bytes = previous_zip.read(filename) if previous_zip is not None else None
                manifest[filename]["cuda_images"] = check_pool_images(
                    cuobjdump.resolve(), stage, filename, files[filename],
                    previous_bytes, swap_baseline=swap_baseline.get(filename),
                )
            subprocess.run(
                ["cl.exe", "/nologo", "/std:c++20", "/EHsc", "/O2", "/MT", "/W4",
                 "/DYYJSON_DISABLE_UTILS=1", "/DYYJSON_DISABLE_NON_STANDARD=1",
                 "/DYYJSON_DISABLE_FAST_FP_CONV=1",
                 f"/I{REPO / 'include'}", f"/I{REPO / 'src/cli'}",
                 f"/I{REPO / 'third_party/yyjson'}",
                 str(HERE / "ship_launcher.cpp"), str(REPO / "src/cli/hardware.cpp"),
                 str(REPO / "src/config/config.cpp"), str(REPO / "third_party/yyjson/yyjson.c"),
                 "/Fe:tst-swap-miner.exe", "/link", "/Brepro"],
                cwd=stage, check=True,
            )
            launcher = (stage / "tst-swap-miner.exe").read_bytes()
            if not args.cli.exists():
                raise ValueError(f"missing CPU CLI: {args.cli}")
            cli_bytes = args.cli.read_bytes()
            licenses = {
                "LICENSE": (REPO / "LICENSE").read_bytes(),
                "LICENSE.yyjson": (REPO / "third_party" / "yyjson" / "LICENSE").read_bytes(),
                "LICENSE.blake2": (REPO / "third_party/licenses/CC0-1.0.txt").read_bytes(),
                "LICENSE.tromp": (REPO / "third_party/licenses/Tromp-LICENSE.txt").read_bytes(),
                "LICENSE.swap": (REPO / "third_party/licenses/Swap-BSD.txt").read_bytes(),
                "LICENSE.tari": (REPO / "third_party/licenses/TARI-LICENSE.txt").read_bytes(),
                "NOTICE.tari": (REPO / "third_party/licenses/TARI-THIRD_PARTY_NOTICES.txt").read_bytes()
                    if (REPO / "third_party/licenses/TARI-THIRD_PARTY_NOTICES.txt").exists()
                    else (REPO / "third_party/licenses/TARI-THIRD_PARTY_NOTICES.md").read_bytes(),
            }
            commits = {entry.get("source_commit") for entry in manifest.values()
                       if isinstance(entry, dict) and entry.get("source_commit")}
            source_commit = sorted(commits)[0] if len(commits) == 1 else None
            payload_for_identity = {name: sha(data) for name, data in sorted(files.items())
                                    if name not in ("manifest.json", "SHA256SUMS")}
            identity = sha(json.dumps({
                "source_commit": source_commit,
                "payload": payload_for_identity,
                "build_receipts": {name: manifest[name].get("build_manifest_sha256")
                                   for name in sorted(BASELINE_POOL_FATBIN.keys() | {"track-a-reference.exe"})},
                "previous_zip_comparison": ("PASS" if previous_zip is not None else "NOT RUN"),
            }, sort_keys=True, separators=(",", ":")).encode())
            metadata = {
                "format": "tst-miner-windows-x64-v1",
                "build_identity": identity,
                "tst_miner_commit": source_commit,
                "target": {"os": "Windows", "arch": "x64", "driver_api": "CUDA 13.x R580+ (13000+; native cubins)"},
                "toolchain": {
                    "msvc": "MSVC 19.52.37029.0 (x64) or pinned compatible developer prompt",
                    "cuda": os.environ.get("TST_CUDA_TOOLKIT", "CUDA 13.5 toolkit via CUDA_PATH"),
                    "cmake": "CMake 4.5.1 + NMake (documented pin)",
                },
                "licenses": sorted(licenses),
                "supported_hardware": {
                    "release_qualified": [],
            "beta_target": ["NVIDIA GeForce RTX 3080 12 GB (Windows x64)"],
                    "built_pending_qualification": ["RTX 40-series", "RTX 50-series"],
                    "unsupported": ["AMD", "mixed-vendor"],
                    "windows_multi_gpu": "Constellation C4 native process/IPC implementation; physical multi-GPU qualification pending (unqualified support)",
                    "linux_multi_gpu": "Constellation C3 source path implemented; physical multi-GPU qualification pending",
                },
                "driver_requirements": {
                    "driver_api": "Official NVIDIA R580+ / CUDA 13.x UMD driver API, 13000+ for native cubins (nvcuda.dll)",
                    "ptx_fallback_driver_api": "13050+ (CUDA 13.5) for non-native >= 8.6 architectures",
                    "physical_qualification_baseline": "API 13050 is the release compatibility baseline only; physical qualification requires a receipted GPU/OS/driver-release pairing",
                    "cuda_runtime": "CUDA 13.5 static runtime API embedded in GPU solvers; CUDA 13.x minor-version compatibility; no toolkit required at runtime",
                    "cuda_toolkit_at_runtime": "not required",
                },
                "qualification_limitations": [
                    "Physical RTX 30/40/50 Windows qualification remains mandatory.",
                    "Native Windows package build/runtime qualification is NOT RUN in the Linux distribution campaign.",
                    "CUDA SASS images are pinned to qualified solver identities; this archive is not a public release authorization.",
                ],
                "previous_zip_comparison": ("PASS" if previous_zip is not None else "NOT RUN"),
            }
            finalize_windows_package(
                manifest, files,
                launcher_bytes=launcher,
                cli_bytes=cli_bytes,
                licenses=licenses,
                readme_bytes=README_WINDOWS.encode(),
                metadata=metadata,
            )
            archive = stage / "release.zip"
            write_deterministic_zip(archive, files)
            archive.rename(args.output)
    finally:
        if previous_zip is not None:
            previous_zip.close()
    print(args.output, sha(args.output.read_bytes()))
    print(json.dumps(manifest, indent=2, sort_keys=True))


if __name__ == "__main__":
    main()
