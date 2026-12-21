#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Reproducible Ubuntu 22.04 / glibc 2.35 Linux release build for the
SCH1-64K Track A relay and its 12G/8G Swap pool variants.

This script is additive: the Windows ship recipe in ship_build.py and the
Windows release identities are unchanged. It stages the pinned relay and
third-party inputs, generates the Linux equivalent of the RP-047 CMake build,
builds tst_x10_swap plus the CPU CLI tools and the native launcher, and writes
a receipt with source pins, toolchain, runtime dependencies and CUDA images.

The build is expected to run inside the pinned container image documented in
LINUX-BUILD.md. Run it from the repository root (or pass --repo). The external
inputs are the RP-047 source/build tree, the tari-r39d tree, and the current
tst-miner workspace; every pinned file is verified before use.
"""
import argparse
import hashlib
import importlib.util
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_DEFAULT = HERE.parents[2]
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
import stage_inputs  # noqa: E402
BUILD_BASE_IMAGE = ("docker.io/nvidia/cuda:13.5.1-devel-ubuntu22.04"
                    "@sha256:45a781aa4eba7fee37221327b9f1b07cb1ed4c796c54041ece74c9566e5c3122")
BUILD_IMAGE = os.environ.get("TST_BUILD_IMAGE", BUILD_BASE_IMAGE)
CONTAINERFILE = HERE / "linux-build.Containerfile"
CONTAINERFILE_SHA256 = None
if CONTAINERFILE.exists():
    import hashlib as _hashlib
    CONTAINERFILE_SHA256 = _hashlib.sha256(CONTAINERFILE.read_bytes()).hexdigest()
SOURCE_DATE_EPOCH = int(os.environ.get("SOURCE_DATE_EPOCH", "1733961600"))
os.environ["SOURCE_DATE_EPOCH"] = str(SOURCE_DATE_EPOCH)
os.environ.setdefault("LC_ALL", "C.UTF-8")
os.environ.setdefault("TZ", "UTC")

# Linux-only source pins. They are the current tst-miner main inputs used for
# the pool variants; the track-a reference is staged from the same commit as
# the Windows reference (528c730) so its GPU code remains the tested SCH1-64K.
POOL_PINS = {
    "swap_sm86.relay.cu": "27a4009fbd98b3678646d8160581b5e87ce047e390699f6954493348a75441d4",
    "mean_c29.relay.cu": "f57ca136bc43dce476bb063215017dc6130b649e7d3175be319fff4372cd0b80",
    "mean_c29.mem8.relay.cu": "5d9c53d139ed9a85f64d6de33b0ac34db8c10717bcd0ba08e3ef2a67fb550c7e",
    "tail_pipeline.hpp": "607542a58b82e4f46205cd2b827374969e1a74f567c5bd618bd11013d794055f",
    "alias_rules.h": "13eddc9eabdca3058f7f7d1b4201b08adb19cf3009f0bfbd417d742695204c8e",
    "alias_trim.cuh": "0d67b4cc8e45ecf260bbff78d132b0db2e95993fee2bdef10e7e3ba55c4540bf",
    "alias_finisher.hpp": "98568159b05f7f5123e03fbabecb299263e9ab02bd4292a39ba2cd47d4e2752e",
}
WS_PINS = {
    "src/cuda/solver.cpp": "6043494b0ee3f52ada3cb51c71521642e94f0ba6ad8bb6578dce8952ad8d1df3",
    "include/tst/solution_limit.hpp": "6008d2030d01edad20da306c407ae5f649887aa0d9df6f009b08c36042a2bdd2",
}
CLI_TARGETS = ("tst-verify", "tst-solve", "tst-session")
REFERENCE = REPO_DEFAULT / "research/x10.17-relay/reference/track-a"


def sha_bytes(data):
    return hashlib.sha256(data).hexdigest()


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def run(cmd, cwd=None, log=None, env=None, check=False):
    text = " ".join(str(c) for c in cmd)
    if log:
        log.parent.mkdir(parents=True, exist_ok=True)
        with open(log, "w", encoding="utf-8") as f:
            f.write("cwd: %s\ncmd: %s\n\n" % (cwd, text))
            f.flush()
            return subprocess.run(cmd, cwd=cwd, stdout=f, stderr=subprocess.STDOUT,
                                  env=env, check=check).returncode
    p = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, env=env)
    if check and p.returncode:
        raise RuntimeError("%s failed: %s" % (text, p.stdout + p.stderr))
    return p


def load_ship(args):
    spec = importlib.util.spec_from_file_location("ship_recipe", HERE / "ship_build.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    old_root = module.ROOT
    module.ROOT = args.rp047
    module.TARI = args.tari
    module.WS_BASE = args.ws
    module.REPO = args.repo
    module.SHIP = args.out
    module.OUT = args.out / "out"
    if module.ANCHORS and args.rp047 != old_root:
        rebuilt = {}
        for path, digest in module.ANCHORS.items():
            if path.is_relative_to(old_root):
                rebuilt[args.rp047 / path.relative_to(old_root)] = digest
            else:
                rebuilt[path] = digest
        module.ANCHORS = rebuilt
    return module


def check_hash(path, expected, manifest, key):
    got = sha(path) if path.exists() else None
    manifest[key] = {"path": str(path), "sha256": got, "expected": expected, "ok": got == expected}
    if got != expected:
        raise RuntimeError("%s hash %s != %s" % (path, got, expected))


def stage_sources(args, sb, manifest):
    stage = args.stage
    if stage.exists():
        shutil.rmtree(stage)
    (stage / "x10").mkdir(parents=True)
    (stage / "tari").mkdir()

    # RP-047 anchors and CMake source.
    for path, want in sb.ANCHORS.items():
        check_hash(path, want, manifest.setdefault("anchors", {}), str(path))
    check_hash(sb.ROOT / "build" / "CMakeLists.rp047.txt",
               "e9950df630a7ff939baa815a9a1167bccc19aabd4b048db413d3e3a65a09b275",
               manifest["anchors"], "rp047_cmake")
    for name in ("rp042_trc_schedule.h", "rp042_seeda_kernel.orig.cu", "rp044_seeda_tu.cu",
                 "rp043_msvc_compat.h", "x10_cycle_search.padfix.h"):
        check_hash(sb.ROOT / "source" / name,
                   {"rp042_trc_schedule.h": "0b001cb6ca7a8cbacdb40b3f861b5b7a2dc11851796c1b17672ef4e5d5821eac",
                    "rp042_seeda_kernel.orig.cu": "1258a0e80f9ab9d1a9f6c7f6cc7d21600f8e2533df5010a3de96c8b8e6414def",
                    "rp044_seeda_tu.cu": "748e3e4b20a3b167bfe9f63f00c53e7c4ac8c7fdded0ee268a946f6dcff61d95",
                    "rp043_msvc_compat.h": "c362991042215c6669b66fbd1a8d998caf6fa19b1100129681e1eb5f88f5bf3f",
                    "x10_cycle_search.padfix.h": "6dececef8f1331fb6286384f29ebcf438a68265aca818929dc720e859d3425b5"}[name],
                   manifest["anchors"], "rp047_" + name)

    # The base TARI tree must carry the pinned r39d mean source before it is
    # replaced by the relay transcription used by the build.
    check_hash(args.tari / "mean_c29.cu",
               "13baba0607637a1695bb526897d33315777d875cea80071b0108762002dc569e",
               manifest["anchors"], "tari_mean_c29")
    shutil.copytree(args.tari, stage / "tari", dirs_exist_ok=True)

    # Relay sources: track-a uses the tested 528c730 blobs; pool uses current.
    relay = args.repo / "research/x10.17-relay"
    sources = {}
    if args.mode == "track-a":
        reference_dir = args.repo / "research/x10.17-relay/reference/track-a"
        for name in ("swap_sm86.relay.cu", "tail_pipeline.hpp"):
            data = (reference_dir / name).read_bytes()
            sources[name] = sha_bytes(data)
            (stage / "x10" / ("swap_sm86.cu" if name.endswith(".cu") else name)).write_bytes(data)
        for name in ("mean_c29.relay.cu", "alias_rules.h", "alias_trim.cuh", "alias_finisher.hpp"):
            data = ((reference_dir if name == "mean_c29.relay.cu" else relay / "cuda") / name).read_bytes()
            sources[name] = sha_bytes(data)
            (stage / "tari" / ("mean_c29.cu" if name == "mean_c29.relay.cu" else name)).write_bytes(data)
        want = dict(sb.TRACK_A_SOURCES)
        want["tail_pipeline.hpp"] = "f4c092f4e3d00caa071b29dee39323123f3087a3a7989280484931fda2e53124"
        manifest["source_pins"] = {
            name: {"sha256": sources.get(name), "expected": expected, "ok": sources.get(name) == expected}
            for name, expected in want.items()
        }
        if not all(v["ok"] for v in manifest["source_pins"].values()):
            raise RuntimeError("track-a relay source pins do not match")
    else:
        for name in ("swap_sm86.relay.cu", "tail_pipeline.hpp", "mean_c29.relay.cu",
                     "alias_rules.h", "alias_trim.cuh", "alias_finisher.hpp"):
            path = (relay / "cuda" / name) if name != "tail_pipeline.hpp" else (relay / name)
            data = path.read_bytes()
            sources[name] = sha_bytes(data)
            if name == "swap_sm86.relay.cu":
                (stage / "x10" / "swap_sm86.cu").write_bytes(data)
            elif name == "tail_pipeline.hpp":
                (stage / "x10" / "tail_pipeline.hpp").write_bytes(data)
            elif name == "mean_c29.relay.cu":
                (stage / "tari" / "mean_c29.cu").write_bytes(data)
            else:
                (stage / "tari" / name).write_bytes(data)
        if args.mode == "mem8-pool":
            mem8 = (relay / "cuda" / "mean_c29.mem8.relay.cu").read_bytes()
            sources["mean_c29.mem8.relay.cu"] = sha_bytes(mem8)
            (stage / "tari" / "mean_c29.cu").write_bytes(mem8)
        expected = dict(POOL_PINS)
        if args.mode != "mem8-pool":
            expected.pop("mean_c29.mem8.relay.cu")
        manifest["source_pins"] = {
            name: {"sha256": sources.get(name), "expected": want, "ok": sources.get(name) == want}
            for name, want in expected.items()
        }
        if not all(v["ok"] for v in manifest["source_pins"].values()):
            raise RuntimeError("pool relay source pins do not match")

    for name, dest in (("x10_cycle_search.padfix.h", "x10_cycle_search.hpp"),
                       ("rp042_trc_schedule.h", "rp042_trc_schedule.h"),
                       ("rp042_seeda_kernel.orig.cu", "rp042_seeda_kernel_rp044.cu"),
                       ("rp044_seeda_tu.cu", "rp044_seeda_tu.cu"),
                       ("rp043_msvc_compat.h", "rp043_msvc_compat.h")):
        shutil.copyfile(sb.ROOT / "source" / name, stage / "tari" / dest)

    if args.mode != "track-a":
        shutil.copyfile(sb.ROOT / "source" / "rp044_seeda_checked_tu.cu", stage / "tari" / "rp044_seeda_checked_tu.cu")

    # Private workspace copy: the Windows recipe patches the rp-023 base with
    # the tested V2-limit solver. Do the same here and keep every build path
    # under the fixed stage root so the ELF is reproducible.
    ws_stage = stage / "ws"
    def _ws_ignore(_directory, names):
        drop = {".git", "build", "out", "dist", "__pycache__",
                "build-sentinel", "build-sentinel-sanitize", ".build-inputs"}
        return [name for name in names if name in drop or name.startswith("build-")]

    shutil.copytree(args.ws, ws_stage, ignore=_ws_ignore)
    (ws_stage / "src/cuda/solver.cpp").write_bytes(
        (args.repo / "research/x10.17-relay/v2/solver.v2limit.cpp").read_bytes())
    (ws_stage / "include/tst/solution_limit.hpp").write_bytes(
        (args.repo / "research/x10.17-relay/v2/solution_limit.hpp").read_bytes())
    for name, want in WS_PINS.items():
        check_hash(ws_stage / name, want, manifest.setdefault("ws_pins", {}), name)
    if args.mode != "track-a":
        manifest["runtime_overlay"] = {}
        for name, want in sb.POOL_RUNTIME_OVERLAY.items():
            data = (args.repo / name).read_bytes()
            got = sha_bytes(data)
            manifest["runtime_overlay"][name] = {"sha256": got, "expected": want, "ok": got == want}
            if got != want:
                raise RuntimeError("pool runtime overlay pin mismatch: %s" % name)
            (ws_stage / name).write_bytes(data)
    manifest["ws_root"] = str(ws_stage)

    # Pool CLI sources.
    if args.mode != "track-a":
        pool = stage / "x10" / "pool"
        (pool / "tst").mkdir(parents=True)
        inputs = tuple(name for name in sb.POOL_REPO_INPUTS
                       if name not in ("research/x10.17-relay/cuda/swap_sm86.relay.cu",
                                       "research/x10.17-relay/tail_pipeline.hpp"))
        manifest["pool_inputs"] = {}
        for name in inputs:
            data = (args.repo / name).read_bytes()
            manifest["pool_inputs"][name] = sha_bytes(data)
            dest_name = sb.POOL_SOURCE_RENAMES.get(name, Path(name).name)
            dest = pool / dest_name
            dest.write_bytes(data)
            if name.startswith("include/tst/"):
                dest.rename(pool / "tst" / Path(name).name)
        shutil.copyfile(args.repo / "research/x10.17-relay/cuda/selftest_fixtures.hpp",
                        stage / "x10" / "selftest_fixtures.hpp")

    # Generated Linux CMake.
    alias_trim = True
    schedule = 1
    mem8 = args.mode == "mem8-pool"
    cmake = sb.cmake_text(alias_trim, schedule, mem8)
    cmake = cmake.replace('if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)\n'
                          '    message(FATAL_ERROR "RP-044 requires the Windows x64 MSVC toolchain")\n'
                          'endif()\n', '')
    cmake = cmake.replace('    -Xcompiler /MD,/EHsc,/wd4244,/wd4267,/wd4334,/wd4018)',
                          '    -Xcompiler -fPIC)')
    cmake = cmake.replace('    "-I${RP044_TARI}" "-I${RP044_TARI}/compat"',
                          '    "-I${RP044_TARI}"')
    cmake = cmake.replace('.obj', '.o')
    if args.mode != "track-a":
        arch = '-arch=sm_86'
        if cmake.count(arch) != 1:
            raise RuntimeError("pool CUDA architecture anchor not unique")
        cmake = cmake.replace(arch, ' '.join('"%s"' % flag for flag in sb.POOL_CODEGEN))
        cmake = cmake.replace('-DRP044_EXTERNAL_SEEDA=1',
                              '-DTST_SESSION_SHIP=1 -I${CMAKE_CURRENT_SOURCE_DIR}/pool -DRP044_EXTERNAL_SEEDA=1')
        target_sources = " ".join("pool/" + name for name in sb.POOL_TARGET_SOURCES)
        cmake += '''
target_sources(tst_x10_swap PRIVATE %s)
target_compile_features(tst_x10_swap PRIVATE cxx_std_20)
target_compile_definitions(tst_x10_swap PRIVATE TST_SESSION_SHIP=1
    YYJSON_DISABLE_NON_STANDARD=1 YYJSON_DISABLE_FAST_FP_CONV=1)
target_include_directories(tst_x10_swap PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/pool")
target_link_libraries(tst_x10_swap PRIVATE ${CMAKE_DL_LIBS})
''' % target_sources
    cmake = cmake.replace('add_executable(tst_x10_swap',
                          'set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wl,--build-id=none -Wl,-z,relro,-z,now")\n'
                          'add_executable(tst_x10_swap')
    cmake += '\ntarget_link_options(tst_x10_swap PRIVATE -static-libstdc++ -static-libgcc -Wl,--strip-all)\n'
    (stage / "x10" / "CMakeLists.txt").write_text(cmake, encoding="utf-8")
    manifest["cmake"] = {"sha256": sha_bytes(cmake.encode()), "mode": args.mode,
                         "schedule": schedule, "mem8": mem8}
    return stage


def sanitize_ldd(text):
    return re.sub(r" \(0x[0-9a-fA-F]+\)", "", text)


def glibc_max(exe):
    p = subprocess.run(["objdump", "-T", str(exe)], capture_output=True, text=True)
    versions = re.findall(r"GLIBC_([0-9]+(?:\.[0-9]+)*)", p.stdout)
    def key(v):
        return tuple(int(x) for x in v.split("."))
    return max(versions, key=key) if versions else None


def elf_fatbin(exe):
    p = subprocess.run(["readelf", "-SW", str(exe)], capture_output=True, text=True)
    for line in p.stdout.splitlines():
        if ".nv_fatbin" in line or ".nv_fatb" in line:
            m = re.search(r"\]\s+(\S+)\s+\S+\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)", line)
            if not m:
                continue
            name, addr, off, size = m.group(1), int(m.group(2), 16), int(m.group(3), 16), int(m.group(4), 16)
            with open(exe, "rb") as f:
                f.seek(off)
                data = f.read(size)
            return {"name": name, "offset": off, "size": size, "sha256": sha_bytes(data)}
    return None


def extract_images(exe, outdir, ptx=False):
    outdir.mkdir(parents=True, exist_ok=True)
    cmd = ["cuobjdump", "-xptx" if ptx else "-xelf", "all", str(exe)]
    subprocess.run(cmd, cwd=outdir, capture_output=True, text=True)
    result = {}
    for path in sorted(outdir.glob("*.ptx" if ptx else "*.cubin")):
        arch = path.name.split(".")[-2].removeprefix("sm_")
        result.setdefault(arch, []).append({"name": path.name, "bytes": path.stat().st_size, "sha256": sha(path)})
    for v in result.values():
        v.sort(key=lambda x: x["sha256"])
    return result


def build_cpu_cli(args, manifest, out):
    """Build the combined CLI without CUDA so help/config commands work without a driver."""
    build = args.out / "cli-cpu-build"
    cfg = ["cmake", "-S", str(args.repo), "-B", str(build),
           "-DCMAKE_BUILD_TYPE=Release", "-DTST_ENABLE_CUDA=OFF", "-DBUILD_TESTING=OFF",
           "-DTST_BUILD_IDENTITY=" + args.source_commit[:7]]
    manifest["cli_cpu_configure"] = {"cmd": cfg,
        "rc": run(cfg, log=args.out / "cli-cpu.configure.log")}
    if manifest["cli_cpu_configure"]["rc"]:
        raise RuntimeError("CPU CLI configure failed; see cli-cpu.configure.log")
    build_cmd = ["cmake", "--build", str(build), "--target", "tst-cli", "-j", str(args.jobs)]
    manifest["cli_cpu_build"] = {"cmd": build_cmd,
        "rc": run(build_cmd, log=args.out / "cli-cpu.build.log")}
    if manifest["cli_cpu_build"]["rc"]:
        raise RuntimeError("CPU CLI build failed; see cli-cpu.build.log")
    exe = build / "tst-cli"
    if not exe.exists():
        raise RuntimeError("CPU CLI target did not produce tst-cli")
    target = out / "tst-cli"
    shutil.copyfile(exe, target)
    manifest["cli"] = manifest.get("cli", {})
    manifest["cli"]["tst-cli"] = {
        "path": str(target), "bytes": target.stat().st_size, "sha256": sha(target),
        "glibc_max": glibc_max(target),
        "ldd": sanitize_ldd(subprocess.run(["ldd", str(target)], capture_output=True, text=True).stdout),
        "needed": sorted(set(re.findall(r"Shared library: \[([^\]]+)\]",
            subprocess.run(["readelf", "-d", str(target)], capture_output=True, text=True).stdout))),
    }


def build_launcher(args, manifest, out):
    launcher_source = args.repo / "research/x10.17-relay/cuda/ship_launcher_linux.cpp"
    sources = [
        launcher_source,
        args.repo / "src/cli/hardware.cpp",
        args.repo / "src/config/config.cpp",
    ]
    yyjson_obj = out / "launcher-yyjson.o"
    yyjson_cmd = ["gcc", "-O2", "-std=c99",
                  "-DYYJSON_DISABLE_UTILS=1", "-DYYJSON_DISABLE_NON_STANDARD=1",
                  "-DYYJSON_DISABLE_FAST_FP_CONV=1",
                  "-I" + str(args.repo / "third_party/yyjson"),
                  "-c", str(args.repo / "third_party/yyjson/yyjson.c"), "-o", str(yyjson_obj)]
    run(yyjson_cmd, check=True)
    exe = out / "tst-swap-miner"
    cmd = ["g++", "-O2", "-std=c++20", "-static-libstdc++", "-static-libgcc",
           "-I" + str(args.repo / "include"),
           "-I" + str(args.repo / "src/cli"),
           "-I" + str(args.repo / "third_party/yyjson"),
           "-I" + str(args.ws / "include"),
           *[str(source) for source in sources], str(yyjson_obj), "-ldl",
           "-Wl,--build-id=none", "-Wl,-z,relro,-z,now", "-s", "-o", str(exe)]
    run(cmd, check=True)
    manifest["launcher"] = {"path": str(exe), "sha256": sha(exe), "bytes": exe.stat().st_size,
                            "ldd": sanitize_ldd(subprocess.run(["ldd", str(exe)], capture_output=True, text=True).stdout),
                            "glibc_max": glibc_max(exe)}


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--repo", type=Path, default=REPO_DEFAULT)
    ap.add_argument("--rp047", type=Path,
                    default=REPO_DEFAULT / "research/x10.17-relay/rp047")
    ap.add_argument("--tari", type=Path,
                    help="pinned TARI base; omitted = fetch+patch pinned upstream")
    ap.add_argument("--ws", type=Path, default=REPO_DEFAULT,
                    help="workspace source root (default: current repository)")
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--stage", type=Path, default=Path("/build/tst-stage"))
    ap.add_argument("--tari-cache", type=Path,
                    default=Path(os.environ.get("TST_TARI_CACHE_DIR"))
                    if os.environ.get("TST_TARI_CACHE_DIR") else None)
    ap.add_argument("--upstream-dir", type=Path,
                    help="pre-fetched pinned TARI upstream tree for offline staging")
    ap.add_argument("--mode", choices=("track-a", "pool", "mem8-pool"), required=True)
    ap.add_argument("--tag", default=None)
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    ap.add_argument("--check-only", action="store_true")
    ap.add_argument("--no-cli", action="store_true", help="do not build the CPU CLI tools")
    ap.add_argument("--no-launcher", action="store_true")
    ap.add_argument("--source-commit",
                    help="explicit source commit identity for no-Git extracted source builds")
    args = ap.parse_args(argv)
    args.repo = args.repo.resolve()
    args.rp047 = args.rp047.resolve()
    if args.tari is not None:
        args.tari = args.tari.resolve()
    args.ws = args.ws.resolve()
    args.out = args.out.resolve()
    args.stage = args.stage.resolve()
    tag = args.tag or args.mode
    args.out.mkdir(parents=True, exist_ok=True)
    if args.source_commit:
        source_commit = args.source_commit
    else:
        git_commit = subprocess.run(["git", "-C", str(args.repo), "rev-parse", "HEAD"],
                                    capture_output=True, text=True)
        if git_commit.returncode or not git_commit.stdout.strip():
            raise RuntimeError("source commit unavailable: pass --source-commit for a no-Git tree")
        source_commit = git_commit.stdout.strip()
    args.source_commit = source_commit
    rp047_record = stage_inputs.verify_rp047(args.rp047)
    if args.tari is None:
        inputs = args.stage.parent / "tst-inputs"
        args.tari = inputs / "tari-r39d"
        args.tari.parent.mkdir(parents=True, exist_ok=True)
        args.tari_record = stage_inputs.stage_tari(
            args.tari, cache_dir=args.tari_cache, upstream_dir=args.upstream_dir)
    else:
        args.tari_record = stage_inputs.verify_tari_tree(args.tari)

    sb = load_ship(args)
    manifest = {"utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                "mode": args.mode, "tag": tag, "image": BUILD_IMAGE,
                "base_image": BUILD_BASE_IMAGE,
                "containerfile_sha256": CONTAINERFILE_SHA256,
                "source_date_epoch": SOURCE_DATE_EPOCH,
                "input_provenance": {
                    "rp047_vendored": rp047_record,
                    "tari_staging": args.tari_record,
                    "workspace": {"path": str(args.ws),
                                  "v2_overlay": list(stage_inputs.WS_V2_FILES.values())},
                },
                "tst_miner_commit": source_commit,
                "toolchain": {
                    "nvcc": subprocess.run(["/usr/local/cuda/bin/nvcc", "--version"],
                                           capture_output=True, text=True).stdout.strip().splitlines()[-1],
                    "gcc": subprocess.run(["gcc", "--version"], capture_output=True, text=True).stdout.splitlines()[0],
                    "cmake": subprocess.run(["cmake", "--version"], capture_output=True, text=True).stdout.splitlines()[0],
                    "ninja": subprocess.run(["ninja", "--version"], capture_output=True, text=True).stdout.strip(),
                    "glibc": platform.libc_ver()[1],
                    "python": platform.python_version(),
                    "zstd": (subprocess.run(["zstd", "--version"], capture_output=True,
                                            text=True).stdout.strip() or "unknown"),
                }}
    try:
        stage = stage_sources(args, sb, manifest)
        if args.check_only:
            manifest["ok"] = True
        else:
            out = args.out / tag
            if out.exists():
                shutil.rmtree(out)
            out.mkdir(parents=True)
            cfg = ["cmake", "-S", str(stage / "x10"), "-B", str(out), "-G", "Ninja",
                   "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_C_COMPILER=gcc", "-DCMAKE_CXX_COMPILER=g++",
                   "-DCMAKE_CUDA_COMPILER=/usr/local/cuda/bin/nvcc",
                   "-DTST_BUILD_IDENTITY=" + args.source_commit[:7],
                   "-DRP044_WS=" + str(stage / "ws"), "-DRP044_TARI=" + str(stage / "tari"),
                   "-DRP044_SEEDA_TU=" + str(stage / "tari" / ("rp044_seeda_tu.cu" if args.mode == "track-a" else "rp044_seeda_checked_tu.cu")),
                   "-DRP044_S=40", "-DRP044_TPB=256", "-DRP044_BPSM=2", "-DRP044_CAP=OFF",
                   "-DRP044_STAGE_TIMING=OFF", "-DRP044_SQUASH_OUTPUT=1",
                   "-DRP052_IDXSHIFT=9", "-DRP052_NTRIMS=50"]
            manifest["configure"] = {"cmd": cfg, "rc": run(cfg, log=args.out / (tag + ".configure.log"))}
            if manifest["configure"]["rc"]:
                raise RuntimeError("cmake configure failed; see %s.configure.log" % tag)
            build = ["cmake", "--build", str(out), "--target", "tst_x10_swap", "-j", str(args.jobs)]
            manifest["build"] = {"cmd": build, "rc": run(build, log=args.out / (tag + ".build.log"))}
            if manifest["build"]["rc"]:
                raise RuntimeError("cmake build failed; see %s.build.log" % tag)
            exe = out / "tst_x10_swap"
            manifest["exe"] = {"path": str(exe), "bytes": exe.stat().st_size, "sha256": sha(exe)}
            manifest["elf_fatbin"] = elf_fatbin(exe)
            images = extract_images(exe, args.out / (tag + ".cuda-images"))
            manifest["cuda_images"] = {"sass": images,
                                       "ptx": extract_images(exe, args.out / (tag + ".cuda-ptx"), ptx=True)}
            sass = subprocess.run(["cuobjdump", "-sass", str(exe)], capture_output=True, text=True)
            manifest["sass_sha256"] = sha_bytes(sass.stdout.encode())
            manifest["ldd"] = sanitize_ldd(subprocess.run(["ldd", str(exe)], capture_output=True, text=True).stdout)
            manifest["needed"] = sorted(set(re.findall(r"Shared library: \[([^\]]+)\]",
                                                       subprocess.run(["readelf", "-d", str(exe)],
                                                                      capture_output=True, text=True).stdout)))
            manifest["glibc_max"] = glibc_max(exe)

            if not args.no_cli:
                cli = ["cmake", "--build", str(out), "--target", *CLI_TARGETS, "-j", str(args.jobs)]
                manifest["cli_build"] = {"cmd": cli, "rc": run(cli, log=args.out / (tag + ".cli.log"))}
                manifest["cli"] = {}
                for name in CLI_TARGETS:
                    path = out / name
                    manifest["cli"][name] = {"path": str(path), "sha256": sha(path) if path.exists() else None,
                                             "bytes": path.stat().st_size if path.exists() else None,
                                             "glibc_max": glibc_max(path) if path.exists() else None}
                if manifest["cli_build"]["rc"] or not all(v["sha256"] for v in manifest["cli"].values()):
                    raise RuntimeError("CLI build failed; see %s.cli.log" % tag)
            if not args.no_cli and args.mode == "track-a":
                build_cpu_cli(args, manifest, out)
            if not args.no_launcher:
                build_launcher(args, manifest, out)
            manifest["ok"] = True
    except Exception as exc:
        manifest["ok"] = False
        manifest["error"] = str(exc)
        raise
    finally:
        receipt = args.out / "ship-build-linux.json"
        receipt.write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        print("receipt", receipt, sha(receipt), "ok" if manifest["ok"] else "FAIL")
    return 0 if manifest["ok"] else 1


if __name__ == "__main__":
    sys.exit(main())
