#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build the deterministic Linux release tarball from three Linux build roots.

Inputs are the reference (track-a), 12G pool and 8G pool receipts produced by
ship_build_linux.py. The package includes the native launcher, both pool
solvers, the offline reference, the CPU verifier/solver/session tools, the
licenses and a manifest. It verifies every executable hash, the ELF CUDA
section, the CUDA images and the runtime dependency floor before packaging.
"""
import argparse
import datetime
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]
SOURCE_DATE_EPOCH = int(os.environ.get("SOURCE_DATE_EPOCH", "1733961600"))
WINDOWS_REFERENCE_SHA256 = "0c823226814509186bd34110a753c3584ed06fbc3092aff0a55551d020b7834f"
WINDOWS_REFERENCE_FATBIN = "84de1c466a5f51388ef73a58d6cdc6190757e52b4e33c78ca123a71ca2e0dd3d"
WINDOWS_POOL_FATBIN = {
    "12g": "7432f0a8da98ff82ac76822131faccd7f5f1b6c5217e5e4aea1edabc143618dd",
    "8g": "56556fc9f08f23af5c69e78bc90b883bf38ae2ede2381b40c1421e2877ec19a7",
}
LICENSES = {
    "LICENSE": REPO / "LICENSE",
    "LICENSE.yyjson": REPO / "third_party/yyjson/LICENSE",
    "LICENSE.blake2": REPO / "third_party/licenses/CC0-1.0.txt",
    "LICENSE.tromp": REPO / "third_party/licenses/Tromp-LICENSE.txt",
    "LICENSE.swap": REPO / "third_party/licenses/Swap-BSD.txt",
    "LICENSE.tari": REPO / "third_party/licenses/TARI-LICENSE.txt",
    "NOTICE.tari": REPO / "third_party/licenses/TARI-THIRD_PARTY_NOTICES.md",
}
README = """TST Swap Miner - Linux x86_64 release
COMMUNITY BETA - Revision 6 (v2.3.0-early-access-r6)

This is an unsigned preview for testers, not production-ready. No binary of this
revision had completed GPU qualification or endurance when it was packaged.

Zero developer fee. Cuckaroo29s for Swap (XWP). No account, telemetry,
advertisement or mandatory proprietary service.

Quick start:
  mkdir tst-swap-miner
  tar --zstd -xf tst-swap-miner-linux-x86_64.tar.zst -C tst-swap-miner
  cd tst-swap-miner
  ./tst-swap-miner --run --pool HOST:PORT --login LOGIN --pass x
  LOGIN is a worker name for your own MicroPool, or a public wallet address if
  the pool asks for one.

Live pool mining continues until Ctrl+C/SIGTERM unless --duration-ms,
--shares or --max-graphs sets a session limit. `./tst-swap-miner --help` lists all
options. Machine-readable output: --output json. Exit codes are stable.

Console:
  Catppuccin Mocha scrolling output with compact GPU lines, 60-second session
  summaries and keyboard panels: H G E S N T P R ? Q. The console adapts to
  narrow, standard and wide terminals, supports color/ASCII fallbacks, and
  never requires a full-screen TUI.

First-time setup:
  ./tst-swap-miner --setup              keyboard-driven wizard, no mining
  ./tst-swap-miner --diagnostics        local health summary, no driver required
  ./tst-swap-miner --diagnostics --diagnostics-export PATH
                                   write a redacted JSON diagnostic file

Configuration:
  --config PATH --profile NAME --generate-config PATH --validate-config PATH
  --list-profiles --list-devices --save-preferences. User preferences live
  under XDG_CONFIG_HOME/tst-swap-miner (or ~/.config/tst-swap-miner); optional
  persistent statistics live under XDG_STATE_HOME/tst-swap-miner. An existing
  tst-miner folder from an earlier release is copied once to tst-swap-miner
  (permissions preserved, canonical files never overwritten); the old folder
  is left untouched. Explicit config paths are respected.

Optional local features (no external service required):
  --monitor-port PORT       loopback-only Observatory dashboard and read-only API
  --persist-stats           bounded local session/lifetime statistics
  --guardian-dir PATH ...   opt-in thermal/watchdog protection and pause control
  --guardian-memory-junction-c N  VRAM protection limit (automatic 95 C default)
  --telemetry-json          legacy stderr telemetry snapshots
  --check-advanced-thermal  optional Aurel library/capability report
  --install-advanced-thermal  explicit private install from the official
                            lightweight NVIDIA package into
                            $XDG_DATA_HOME/tst-swap-miner/aurel (no root, no driver/
                            kernel/system-library changes; explicit consent;
                            authenticated NVIDIA repository metadata; NVIDIA
                            license preserved; no bundled binary)
  --advanced-thermal-run-fallback  explicit separate consent for larger official
                            .run fallback when the lightweight package is unavailable
  --remove-advanced-thermal remove the private application-owned installation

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

The launcher selects tst-miner-12g or tst-miner-8g from usable VRAM. Set
TST_VRAM_CAP_MIB to force a smaller free-VRAM budget, or pass --mem-mode.
Both layouts are compiled from the same SCH1-64K Cuckaroo29s sources.

Runtime:
  glibc 2.35 or newer and an official NVIDIA R580+ driver with CUDA 13.x UMD
  driver API (libcuda.so.1). Native sm_86/sm_89/sm_120 cubins use CUDA 13.x
  minor-version compatibility from API 13000; PTX fallback requires API 13050+.
  Pre-R580 drivers are not supported. No CUDA toolkit is required in the
  extracted package. libstdc++/libgcc are static in the GPU solvers; the CPU
  tools use the host's glibc/libstdc++. API 13050 is the release baseline only;
  compatible execution is distinct from physical qualification, which requires
  a receipted GPU/OS/driver-release pairing.

Hardware boundary:
  Community beta: not yet release-qualified on any GPU. Earlier revisions were
  tested on NVIDIA GeForce RTX 3080 12 GB; those results do not carry over, and
  the SeedA P0 endurance gate is open. RTX 40/50 builds exist but community
  verification is pending.
  AMD, mixed-vendor and unlisted NVIDIA architectures are not supported.
  Linux N-device Constellation C3 orchestration is implemented in source;
  physical multi-GPU qualification is pending and is not claimed. Detection or
  a successful compile is not a support claim.
  Board energy is GPU board energy and is estimated from power when the board
  has no hardware energy counter. It is not total system electricity.

Tools:
  ./tst-swap-miner is the production CLI/launcher (./tst-miner is an identical
  copy kept so existing scripts keep working). ./tst-verify is the independent
  CPU proof verifier. ./tst-solve is the reduced-graph development solver.
  ./tst-session is an offline Swap protocol simulator, not the production
  miner. ./tst-cli is the CPU-only combined CLI used internally by the launcher
  for help, configuration, setup and diagnostics; it does not require a GPU
  driver. The setup wizard requires an interactive terminal; diagnostics do not. Licenses
  for TST and third-party components are included.

Verify:
  sha256sum -c SHA256SUMS
  ./tst-swap-miner --help
  ./tst-cli --list-profiles

Corresponding source:
  Complete corresponding source for this release and the pinned third-party
  recipes are published alongside the package as
  tst-miner-corresponding-source.tar.zst (with its own MANIFEST.json and
  SHA256SUMS). TST licensing is GPL-3.0-or-later; third-party notices are
  included.

Qualification limitations:
  The CUDA SASS images are preserved from the qualified SCH1-64K solver
  identities. Physical RTX 30/40/50 release qualification remains mandatory;
  CPU-only package checks and synthetic driver tests are not physical GPU
  qualification. Archive/reproducibility evidence covers the build, not native
  Windows execution.

License: GPL-3.0-or-later. Third-party notices are included.
"""


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def sha_data(data):
    return hashlib.sha256(data).hexdigest()


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, **kw)


def sanitize_ldd(text):
    return re.sub(r" \(0x[0-9a-fA-F]+\)", "", text)


def glibc_max(exe):
    p = run(["objdump", "-T", str(exe)])
    versions = re.findall(r"GLIBC_([0-9]+(?:\.[0-9]+)*)", p.stdout)
    return max(versions, key=lambda v: tuple(int(x) for x in v.split("."))) if versions else None


def ldd(exe):
    return sanitize_ldd(run(["ldd", str(exe)]).stdout)


def needed(exe):
    return sorted(set(re.findall(r"Shared library: \[([^\]]+)\]", run(["readelf", "-d", str(exe)]).stdout)))


def elf_fatbin(exe):
    p = run(["readelf", "-SW", str(exe)])
    for line in p.stdout.splitlines():
        if ".nv_fatbin" in line or ".nv_fatb" in line:
            m = re.search(r"\]\s+(\S+)\s+\S+\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)", line)
            if not m:
                continue
            name, off, size = m.group(1), int(m.group(3), 16), int(m.group(4), 16)
            with open(exe, "rb") as f:
                f.seek(off)
                data = f.read(size)
            return {"name": name, "offset": off, "size": size, "sha256": sha_data(data)}
    return None


def receipt(root):
    path = root / "ship-build-linux.json"
    data = json.loads(path.read_text())
    if not data.get("ok"):
        raise ValueError("%s is not a passing build" % root)
    return data, path


def build_receipt_hash(data):
    clean = json.loads(json.dumps(data))
    clean.pop("utc", None)
    clean.pop("ldd", None)
    if isinstance(clean.get("launcher"), dict):
        clean["launcher"].pop("ldd", None)
    return sha_data(json.dumps(clean, indent=2, sort_keys=True).encode())


def executable_record(path, kind, mode, build):
    if not path.exists():
        raise ValueError("missing %s" % path)
    return {
        "name": path.name,
        "kind": kind,
        "mode": mode,
        "bytes": path.stat().st_size,
        "sha256": sha(path),
        "glibc_max": glibc_max(path),
        "needed": needed(path),
        "ldd": ldd(path),
        "nv_fatbin": elf_fatbin(path) if kind in ("reference", "pool") else None,
        "source_commit": build.get("tst_miner_commit") if build else None,
        "build_receipt_sha256": build_receipt_hash(build) if build else None,
        "cuda_images": build.get("cuda_images") if build else None,
        "sass_sha256": build.get("sass_sha256") if build else None,
    }


def check_runtime(record):
    if record["glibc_max"] and tuple(map(int, record["glibc_max"].split("."))) > (2, 35):
        raise ValueError("%s requires glibc %s > 2.35" % (record["name"], record["glibc_max"]))
    missing = [line for line in record["ldd"].splitlines() if "not found" in line]
    allowed = [line for line in missing if "libcuda.so.1" in line]
    if len(allowed) != len(missing):
        raise ValueError("%s has unexpected missing libraries: %s" % (record["name"], missing))


def write_sha256sums(directory, exclude=("SHA256SUMS",)):
    names = sorted(path.name for path in directory.iterdir()
                   if path.is_file() and path.name not in exclude)
    lines = "".join("%s  %s\n" % (sha(directory / name), name) for name in names)
    (directory / "SHA256SUMS").write_text(lines, encoding="utf-8")
    return lines


def build_identity(records, commit, refdata):
    core = {
        "source_commit": commit,
        "executables": {name: record.get("sha256") for name, record in sorted(records.items())},
        "build_receipts": {name: record.get("build_receipt_sha256")
                           for name, record in sorted(records.items())},
        "cuda_images": {name: record.get("sass_sha256")
                        for name, record in sorted(records.items())},
        "image": refdata.get("image"),
        "toolchain": refdata.get("toolchain"),
        "source_date_epoch": SOURCE_DATE_EPOCH,
    }
    return sha_data(json.dumps(core, sort_keys=True, separators=(",", ":")).encode())


def package(args):
    roots = {"reference": args.reference, "pool12": args.pool12, "pool8": args.pool8}
    records = {}
    for key, root in roots.items():
        data, path = receipt(root)
        mode = {"reference": "track-a", "pool12": "pool", "pool8": "mem8-pool"}[key]
        if data.get("mode") != mode:
            raise ValueError("%s has mode %s, expected %s" % (root, data.get("mode"), mode))
        exe = root / data["tag"] / "tst_x10_swap"
        if sha(exe) != data["exe"]["sha256"]:
            raise ValueError("%s executable differs from its receipt" % exe)
        if elf_fatbin(exe) != data.get("elf_fatbin"):
            raise ValueError("%s CUDA section differs from its receipt" % exe)
        records[key] = executable_record(exe, "reference" if key == "reference" else "pool", mode, data)
        check_runtime(records[key])

    # The native launcher and CPU tools are built by the reference receipt.
    refroot = args.reference
    refdata, _ = receipt(refroot)
    launcher = refroot / refdata["tag"] / "tst-swap-miner"
    if not launcher.exists():   # references built before the rename
        launcher = refroot / refdata["tag"] / "tst-miner"
    if not launcher.exists():
        raise ValueError("missing launcher %s" % launcher)
    records["launcher"] = executable_record(launcher, "launcher", None, None)
    check_runtime(records["launcher"])
    # Existing scripts keep working: the same launcher is also shipped under its historical name.
    records["launcher_compat"] = dict(records["launcher"])
    for name in ("tst-verify", "tst-solve", "tst-session", "tst-cli"):
        path = refroot / refdata["tag"] / name
        if not path.exists():
            raise ValueError("missing %s" % path)
        records[name] = executable_record(path, "tool", None, None)
        check_runtime(records[name])

    # Keep the reference and both layouts on the same source tree.
    commits = {r["source_commit"] for r in records.values() if r.get("source_commit")}
    if len(commits) != 1:
        raise ValueError("reference and pool builds do not share one source commit: %s" % commits)
    commit = commits.pop()

    # Windows identity is preserved by the untouched Windows recipe. The Linux
    # GPU SASS is compared separately during qualification; record the pins.
    windows_identity = {
        "reference_exe_sha256": WINDOWS_REFERENCE_SHA256,
        "reference_nv_fatb_sha256": WINDOWS_REFERENCE_FATBIN,
        "pool12_nv_fatb_sha256": WINDOWS_POOL_FATBIN["12g"],
        "pool8_nv_fatb_sha256": WINDOWS_POOL_FATBIN["8g"],
        "note": "Windows ship recipe and binaries are unchanged; Linux SASS identity is recorded in the qualification receipt.",
    }

    package_names = {
        "reference": "track-a-reference",
        "pool12": "tst-miner-12g",
        "pool8": "tst-miner-8g",
        "launcher": "tst-swap-miner",
        "launcher_compat": "tst-miner",
        "tst-verify": "tst-verify",
        "tst-solve": "tst-solve",
        "tst-session": "tst-session",
        "tst-cli": "tst-cli",
    }
    files = {}
    for key, record in records.items():
        name = package_names[key]
        record = dict(record)
        record["name"] = name
        files[name] = record
    for name, source in LICENSES.items():
        files[name] = {"name": name, "kind": "license", "bytes": source.stat().st_size,
                       "sha256": sha(source)}
    files["README-LINUX.md"] = {"name": "README-LINUX.md", "kind": "text", "bytes": len(README.encode()),
                                "sha256": sha_data(README.encode())}
    manifest = {
        "format": "tst-miner-linux-x86_64-v1",
        "version": "2.3.0-early-access",
        "build_identity": build_identity(records, commit, refdata),
        "generated_utc": datetime.datetime.fromtimestamp(SOURCE_DATE_EPOCH, datetime.timezone.utc).isoformat().replace("+00:00", "Z"),
        "source_date_epoch": SOURCE_DATE_EPOCH,
        "tst_miner_commit": commit,
        "target": {"os": "Linux", "arch": "x86_64", "glibc": "2.35", "driver_api": "CUDA 13.x R580+ (13000+; native cubins)"},
        "build_image": refdata.get("image"),
        "build_base_image": refdata.get("base_image"),
        "containerfile_sha256": refdata.get("containerfile_sha256"),
        "toolchain": refdata.get("toolchain"),
        "input_provenance": refdata.get("input_provenance"),
        "licenses": sorted(LICENSES),
        "supported_hardware": {
            "release_qualified": [],
            "beta_target": ["NVIDIA GeForce RTX 3080 12 GB (Linux x86_64)"],
            "built_pending_qualification": ["RTX 40-series", "RTX 50-series"],
            "unsupported": ["AMD", "mixed-vendor"],
            "linux_multi_gpu": "Constellation C3 source path implemented; physical multi-GPU qualification pending",
        },
        "driver_requirements": {
            "driver_api": "Official NVIDIA R580+ / CUDA 13.x UMD driver API, 13000+ for native cubins (libcuda.so.1)",
            "ptx_fallback_driver_api": "13050+ (CUDA 13.5) for non-native >= 8.6 architectures",
            "physical_qualification_baseline": "API 13050 is the release compatibility baseline only; physical qualification requires a receipted GPU/OS/driver-release pairing",
            "cuda_runtime": "CUDA 13.5 static runtime API embedded in GPU solvers; CUDA 13.x minor-version compatibility; no toolkit required at runtime",
            "glibc": ">= 2.35",
            "cuda_toolkit_at_runtime": "not required",
        },
        "qualification_limitations": [
            "Physical RTX 30/40/50 qualification and public-pool gates remain mandatory.",
            "Linux CPU/package checks do not substitute for native Windows or physical GPU qualification.",
            "CUDA SASS/PTX identity is preserved from qualified solver receipts; this package is not a public release authorization.",
        ],
        "manifest_self_exclusion": ["manifest.json", "SHA256SUMS"],
        "windows_identity": windows_identity,
        "files": files,
    }
    args.output.parent.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(dir=args.output.parent) as temp:
        stage = Path(temp) / "stage"
        stage.mkdir()
        paths = {
            "tst-miner-12g": roots["pool12"] / json.loads((roots["pool12"] / "ship-build-linux.json").read_text())["tag"] / "tst_x10_swap",
            "tst-miner-8g": roots["pool8"] / json.loads((roots["pool8"] / "ship-build-linux.json").read_text())["tag"] / "tst_x10_swap",
            "track-a-reference": roots["reference"] / refdata["tag"] / "tst_x10_swap",
            "tst-swap-miner": launcher,
            "tst-miner": launcher,
            "tst-verify": refroot / refdata["tag"] / "tst-verify",
            "tst-solve": refroot / refdata["tag"] / "tst-solve",
            "tst-session": refroot / refdata["tag"] / "tst-session",
            "tst-cli": refroot / refdata["tag"] / "tst-cli",
        }
        for name, source in paths.items():
            shutil.copyfile(source, stage / name)
            os.chmod(stage / name, 0o755)
        for name, source in LICENSES.items():
            shutil.copyfile(source, stage / name)
        (stage / "README-LINUX.md").write_text(README, encoding="utf-8")
        (stage / "manifest.json").write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n",
                                             encoding="utf-8")
        write_sha256sums(stage)
        # Fixed metadata and sorted names make the tar reproducible.
        with tempfile.NamedTemporaryFile(dir=args.output.parent, suffix=".tar", delete=False) as t:
            tar_path = Path(t.name)
        try:
            with tarfile.open(tar_path, "w", format=tarfile.PAX_FORMAT) as archive:
                for path in sorted(stage.iterdir(), key=lambda p: p.name):
                    info = archive.gettarinfo(str(path), arcname=path.name)
                    info.mtime = SOURCE_DATE_EPOCH
                    info.uid = info.gid = 0
                    info.uname = info.gname = "root"
                    info.mode = 0o755 if path.stat().st_mode & 0o111 else 0o644
                    with open(path, "rb") as f:
                        archive.addfile(info, f)
            args.output.parent.mkdir(parents=True, exist_ok=True)
            with open(tar_path, "rb") as source, open(args.output, "wb") as out:
                zstd = subprocess.run(["zstd", "-19", "--no-progress", "-T1", "-q", "-c"],
                                      stdin=source, stdout=out, stderr=subprocess.PIPE)
            if zstd.returncode:
                raise RuntimeError(zstd.stderr.decode(errors="replace"))
        finally:
            tar_path.unlink(missing_ok=True)
    print(args.output, sha(args.output))
    print(json.dumps(manifest, indent=2, sort_keys=True))
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--reference", type=Path, required=True)
    ap.add_argument("--pool12", type=Path, required=True)
    ap.add_argument("--pool8", type=Path, required=True)
    ap.add_argument("--output", type=Path, required=True)
    args = ap.parse_args(argv)
    if args.output.exists():
        ap.error("output already exists")
    return package(args)


if __name__ == "__main__":
    sys.exit(main())
