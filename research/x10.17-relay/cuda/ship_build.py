#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Ship build recipe: SCH1-64K Track A by default, dship2 with --dship2.

This is a port of the tst-research recipe that produced the #129 binaries
(``research/nvidia/rp-052-15gs/analysis/d_ship_limit/dl_build.py`` plus the
Track A flag insertion in ``adaptive-s2/build.py``). The geometry, CMake
patches, V2 workspace patch and source pins are the tested ones:

  S3 D geometry: RP044_S=40, RP044_TPB=256, RP044_BPSM=2, RP044_CAP=OFF,
  RP044_STAGE_TIMING=OFF, RP044_SQUASH_OUTPUT=1, RP052_IDXSHIFT=9,
  RP052_NTRIMS=50.

Default (SCH1-64K Track A) adds the S2 defines with schedule 1 to the swap TU:
  -DX10_K_HANDOFF=0 -DX10_ALIAS_TRIM=1 -DX10_ALIAS_SCHEDULE=1
  -DX10_ALIAS_DEVICE_LOOP=0
The 64 KiB tile is the source default (X10_ALIAS_TILE_BYTES=65536).

--track-a-s0 builds the previous Track A schedule-0 binary.
--dship2 builds the tested dship2 recipe exactly: the two relay sources are
read from the tst-miner commit below (the same blobs pinned in the #108
receipt), no Track A define is added, and the CMake SHA-256 must equal the
published dship2/S3-D hash.

Default build inputs are self-contained in this repository:
  --rp047 PATH     vendored TST RP-047 anchors (default: research/x10.17-relay/rp047)
  --tari PATH      pinned TARI kernel base; when omitted it is fetched from the
                   pinned public commit, verified and patched by stage_inputs.py
  --ws PATH        workspace base; when omitted the pinned public tst-miner
                   commit is staged with CRLF checkout bytes and V2-limit files
  --out PATH       output root (out/ and check-only scratch files)
Optional:
  --tari-cache DIR reuse verified upstream TARI files
  --upstream-dir   pre-fetched pinned TARI tree for offline staging
  X10_CUOBJDUMP    cuobjdump path for res-usage/SASS diagnostics

Legacy X10_RP047_ROOT, X10_TARI_DIR, X10_WS_DIR and X10_SHIP_ROOT environment
variables remain accepted as explicit path overrides for historical receipts.

Modes:
  default          build the SCH1-64K Track A ship binary
  --track-a-s0     build the previous Track A schedule-0 binary
  --dship2         build the tested dship2 fallback
  --check-only     pins, source reduction, CMake hashes and ws copy only

Builds use a private, fixed Windows staging directory and never launch the
miner. See ../SHIP-NOTES.md for raw executable references and toolchain pins.
"""
import argparse
from contextlib import contextmanager
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
RELAY = HERE.parent
REPO = RELAY.parents[1]
REFERENCE = RELAY / "reference"
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
import stage_inputs  # noqa: E402

ROOT = (Path(os.environ["X10_RP047_ROOT"]) if os.environ.get("X10_RP047_ROOT")
        else REPO / "research/x10.17-relay/rp047")
TARI = Path(os.environ["X10_TARI_DIR"]) if os.environ.get("X10_TARI_DIR") else None
WS_BASE = Path(os.environ["X10_WS_DIR"]) if os.environ.get("X10_WS_DIR") else None
SHIP = Path(os.environ["X10_SHIP_ROOT"]) if os.environ.get("X10_SHIP_ROOT") else REPO / "out"
OUT = SHIP / "out"
STAGE = Path("C:/tst-ship-v1")
DETERMINISTIC = "/experimental:deterministic"
CUOBJDUMP = os.environ.get("X10_CUOBJDUMP")

# The two relay sources as tested for dship2 (#108). Commit 6df188d carries the
# same blobs as the tested 959f2bf5 tree.
DSHIP2_COMMIT = "6df188dd1460cc50ef50a42c8ad0cd3c6309b065"
TRACK_A_BENCHMARK_COMMIT = "528c730e858882f482d7546c09a6e943b8822b03"
DSHIP2_SOURCES = {
    "swap_sm86.relay.cu": "076d7956bda2181b428935d3572133d5eb5ca3a1e178db409971d417253448c1",
    "mean_c29.relay.cu": "98600b2afe1098b7d647f69c16c28b12ef0290c876e353c39a42a66d5e54fc3d",
}
TRACK_A_SOURCES = {
    "swap_sm86.relay.cu": "282fef03e2bbb769f9a8e4145233ebbd0ce30941f468899a4db89f8d62a68a86",
    "mean_c29.relay.cu": "f43dbcddf8c3a2516129f87c226b8f641adec97c25e86da1556ff5d70ccdf609",
    "alias_rules.h": "13eddc9eabdca3058f7f7d1b4201b08adb19cf3009f0bfbd417d742695204c8e",
    "alias_trim.cuh": "0d67b4cc8e45ecf260bbff78d132b0db2e95993fee2bdef10e7e3ba55c4540bf",
    "alias_finisher.hpp": "98568159b05f7f5123e03fbabecb299263e9ab02bd4292a39ba2cd47d4e2752e",
}
SHARED_SOURCES = {
    "tail_pipeline.hpp": "f4c092f4e3d00caa071b29dee39323123f3087a3a7989280484931fda2e53124",
    "solver.v2limit.cpp": "6043494b0ee3f52ada3cb51c71521642e94f0ba6ad8bb6578dce8952ad8d1df3",
    "solution_limit.hpp": "6008d2030d01edad20da306c407ae5f649887aa0d9df6f009b08c36042a2bdd2",
}
WS_BASE_PINS = {
    "src/cuda/solver.cpp": "07b141e9c013480c2408a60a070db59c48e70f63cb11c6c087352fb7b968a2c9",
    "include/tst/solver.hpp": "300e4101a42347799d1aa2558600a9ce54374f2b0cdb5b42646b8db052e714d2",
}
WS_FINAL_PINS = {
    "src/cuda/solver.cpp": "6043494b0ee3f52ada3cb51c71521642e94f0ba6ad8bb6578dce8952ad8d1df3",
    "include/tst/solver.hpp": "300e4101a42347799d1aa2558600a9ce54374f2b0cdb5b42646b8db052e714d2",
    "include/tst/solution_limit.hpp": "6008d2030d01edad20da306c407ae5f649887aa0d9df6f009b08c36042a2bdd2",
}
WS_PATCHED = {"src/cuda/solver.cpp": "replaced", "include/tst/solution_limit.hpp": "added"}
# Pool builds compile current CLI sources against the pinned workspace tst_cuda
# library. Keep the DeviceInfo ABI header and its runtime implementation
# consistent across both targets (the pinned workspace predates DeviceInfo.uuid).
POOL_RUNTIME_OVERLAY = {
    "include/tst/cuda.hpp": "abe08647fcee8242a484284d19c7c3c9c139cecb73a386be785e0b18e7c0303c",
    "src/cuda/native.cpp": "474cb2e6c7f8691e1eda9f8b15e6b39e616579dd27ed2e25678a214aa1dd73c7",
    "src/cuda/backend.cpp": "4384aa25d9095ded9b884506f5c6fc89c3955db22513aadd21150a46130c1ece",
}
TARI_MEAN_SHA = "13baba0607637a1695bb526897d33315777d875cea80071b0108762002dc569e"
ANCHORS = {
    ROOT / "source" / "rp042_trc_schedule.h": "0b001cb6ca7a8cbacdb40b3f861b5b7a2dc11851796c1b17672ef4e5d5821eac",
    ROOT / "source" / "rp042_seeda_kernel.orig.cu": "1258a0e80f9ab9d1a9f6c7f6cc7d21600f8e2533df5010a3de96c8b8e6414def",
    ROOT / "source" / "rp044_seeda_tu.cu": "748e3e4b20a3b167bfe9f63f00c53e7c4ac8c7fdded0ee268a946f6dcff61d95",
    ROOT / "source" / "rp044_seeda_checked_tu.cu": "f03cf26853f05555dff8c4ff47fe6d04df4dd924795f3805638dea10ed4b5b88",
    ROOT / "source" / "rp043_msvc_compat.h": "c362991042215c6669b66fbd1a8d998caf6fa19b1100129681e1eb5f88f5bf3f",
    ROOT / "source" / "x10_cycle_search.padfix.h": "6dececef8f1331fb6286384f29ebcf438a68265aca818929dc720e859d3425b5",
    ROOT / "build" / "CMakeLists.rp047.txt": "e9950df630a7ff939baa815a9a1167bccc19aabd4b048db413d3e3a65a09b275",
}
S3_D_CMAKE_SHA = "bd4001c2e3dc936a54aa764a25ad7b62aac2576e770ffcc81f711db558f815dd"
TRACK_A_CMAKE_SHA = "d7f8ef010a2dc86252527347ebf68d50a952beb930ee86fd770c85de98d02713"
TRACK_A_S0_CMAKE_SHA = "a0706a68b023866f330595721e8fa3c5af887a798664b68f07c6c7dcfe031ba1"
ALIAS_FLAGS = " -DX10_K_HANDOFF=0 -DX10_ALIAS_TRIM=1 -DX10_ALIAS_SCHEDULE=1 -DX10_ALIAS_DEVICE_LOOP=0"
ALIAS_FLAGS_S0 = " -DX10_K_HANDOFF=0 -DX10_ALIAS_TRIM=1 -DX10_ALIAS_SCHEDULE=0 -DX10_ALIAS_DEVICE_LOOP=0"
POOL_CODEGEN = (
    "-gencode=arch=compute_86,code=[sm_86,compute_86]",
    "-gencode=arch=compute_89,code=sm_89",
    "-gencode=arch=compute_120,code=[sm_120,compute_120]",
)
POOL_HOST_COMPILE_OPTIONS = (
    "$<$<COMPILE_LANGUAGE:CXX>:/utf-8>",
)


def is_pool_target(tag):
    return tag in ("pool", "mem8-pool") or tag.startswith("mem8-pool")


def pool_target_cmake(target_sources):
    return """
target_sources(tst_x10_swap PRIVATE %s)
target_compile_features(tst_x10_swap PRIVATE cxx_std_20)
target_compile_definitions(tst_x10_swap PRIVATE TST_SESSION_SHIP=1
    YYJSON_DISABLE_NON_STANDARD=1 YYJSON_DISABLE_FAST_FP_CONV=1)
target_compile_options(tst_x10_swap PRIVATE %s)
target_include_directories(tst_x10_swap PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/pool")
target_link_libraries(tst_x10_swap PRIVATE ws2_32)
""" % (target_sources, " ".join(POOL_HOST_COMPILE_OPTIONS))
POOL_SOURCE_RENAMES = {
    "src/constellation/supervisor.cpp": "constellation_supervisor.cpp",
    "src/constellation/c2_ipc.cpp": "constellation_c2_ipc.cpp",
    "src/constellation/c2_process.cpp": "constellation_c2_process.cpp",
    "src/constellation/c2_runtime.cpp": "constellation_c2_runtime.cpp",
}
POOL_TARGET_SOURCES = (
    "session.cpp", "observatory.cpp", "monitor_api.cpp", "guardian.cpp", "pool_display.cpp",
    "console_panels.cpp", "keyboard.cpp", "stats_store.cpp", "pool_telemetry.cpp",
    "aurel_thermal.cpp", "aurel_installer.cpp", "energy_accounting.cpp", "config.cpp",
    "dashboard_assets.cpp", "node_monitor.cpp", "coordinator.cpp", "setup_wizard.cpp",
    "diagnostics.cpp", "hardware.cpp", "sha256.cpp", "client.cpp", "protocol.cpp",
    "supervisor.cpp", "yyjson.c", "coin.cpp", "swap_pool_dialect.cpp", "coin_plugin.cpp",
    "constellation_session.cpp", "constellation_worker.cpp",
    "constellation_supervisor.cpp", "constellation_c2_ipc.cpp",
    "constellation_c2_process.cpp", "constellation_c2_runtime.cpp",
)
POOL_REPO_INPUTS = (
    "research/x10.17-relay/cuda/swap_sm86.relay.cu",
    "research/x10.17-relay/tail_pipeline.hpp",
    "src/cli/session.cpp", "src/cli/constellation_session.cpp", "src/cli/constellation_session.hpp",
    "src/cli/pool_display.cpp", "src/cli/pool_display.hpp",
    "src/cli/console_panels.cpp", "src/cli/console_panels.hpp", "src/cli/console_style.hpp",
    "src/cli/keyboard.cpp", "src/cli/keyboard.hpp",
    "src/cli/stats_store.cpp", "src/cli/stats_store.hpp",
    "src/cli/pool_telemetry.cpp", "src/cli/pool_telemetry.hpp",
    "src/cli/aurel_thermal.cpp", "src/cli/aurel_thermal.hpp",
    "src/cli/aurel_installer.cpp", "src/cli/aurel_installer.hpp",
    "src/cli/aurel_installer_context.hpp",
    "src/cli/nvapi_abi.hpp",
    "src/cli/energy_accounting.cpp", "src/cli/energy_accounting.hpp",
    "src/cli/nvml_abi.hpp",
    "src/cli/guardian.cpp", "src/cli/guardian.hpp",
    "src/cli/observatory.cpp", "src/cli/observatory.hpp",
    "src/cli/monitor_api.cpp", "src/cli/monitor_api.hpp",
    "src/cli/dashboard_assets.cpp", "src/cli/dashboard_assets.hpp",
    "src/cli/node_monitor.cpp", "src/cli/node_monitor.hpp",
    "src/cli/coordinator.cpp", "src/cli/coordinator.hpp",
    "src/cli/setup_wizard.cpp", "src/cli/setup_wizard.hpp",
    "src/cli/diagnostics.cpp", "src/cli/diagnostics.hpp",
    "src/cli/hardware.cpp", "src/cli/hardware.hpp",
    "src/cli/sha256.cpp", "src/cli/sha256.hpp",
    "src/config/config.cpp", "include/tst/naming.hpp",
    "src/constellation/constellation_worker.cpp",
    "src/constellation/supervisor.cpp",
    "src/constellation/c2_ipc.cpp",
    "src/constellation/c2_process.cpp",
    "src/constellation/c2_runtime.cpp",
    "src/stratum/client.cpp", "src/stratum/protocol.cpp", "src/stratum/json.hpp",
    "src/stratum/supervisor.cpp", "src/stratum/swap_pool_dialect.cpp",
    "src/stratum/pool_dialect.hpp", "src/stratum/coin_plugin.cpp",
    "src/consensus/coin.cpp",
    "include/tst/stratum.hpp", "include/tst/supervisor.hpp", "include/tst/productive_health.hpp",
    "include/tst/constellation.hpp", "include/tst/constellation_c2.hpp",
    "include/tst/constellation_worker.hpp", "include/tst/device_selection.hpp",
    "include/tst/config.hpp", "include/tst/cli_contract.hpp",
    "include/tst/coin.hpp", "include/tst/coin_registry.hpp",
    "include/tst/cuckaroo29s.hpp", "include/tst/cuda.hpp",
    "include/tst/hardware_discovery.hpp", "include/tst/memory_admission.hpp",
    "include/tst/solver.hpp", "include/tst/version.hpp",
    "research/x10.17-relay/cuda/selftest_fixtures.hpp",
    "third_party/yyjson/yyjson.c", "third_party/yyjson/yyjson.h",
)
GEOMETRY = {"s": 40, "tpb": 256, "bpsm": 2, "cap": False, "idxshift": 9, "ntrims": 50}
# Raw hashes for the fixed Windows stage and toolchain in SHIP-NOTES.md.
EXPECTED_EXE = {
    "track-a": "0c823226814509186bd34110a753c3584ed06fbc3092aff0a55551d020b7834f",
    "track-a-s0": "71febe4a672336eb3ca3080e01ee89930403b0a01ed4fbc91754039c5fae69e7",
    "dship2": "1fd8b5be41541e4e0d24a3c22657e6dd967dfc5655b21ca37d67e691cfcac1e5",
}
RP047_SOURCES = [("x10_cycle_search.padfix.h", "x10_cycle_search.hpp"),
                 ("rp042_trc_schedule.h", "rp042_trc_schedule.h"),
                 ("rp042_seeda_kernel.orig.cu", "rp042_seeda_kernel_rp044.cu"),
                 ("rp044_seeda_tu.cu", "rp044_seeda_tu.cu"),
                 ("rp043_msvc_compat.h", "rp043_msvc_compat.h")]


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for c in iter(lambda: f.read(1 << 20), b""):
            h.update(c)
    return h.hexdigest()


@contextmanager
def staging(check_only):
    if os.name == "nt" and SHIP.resolve().is_relative_to(STAGE):
        sys.exit("staging output root must be outside %s" % STAGE)
    if check_only:
        yield SHIP
        return
    if os.name != "nt":
        sys.exit("Ship builds require Windows. Use --check-only for offline checks.")
    # Exclusive creation also protects concurrent runs and pre-existing files.
    try:
        STAGE.mkdir()
    except FileExistsError:
        sys.exit("Ship staging directory already exists: %s" % STAGE)
    try:
        yield STAGE
    finally:
        shutil.rmtree(STAGE)


def compiler_env(stage, manifest):
    source = stage / "probe.cpp"
    source.write_text("int probe;\n", encoding="ascii")
    probe = subprocess.run(["cl.exe", "/nologo", "/WX", "/c", DETERMINISTIC, source.name],
                           cwd=stage, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    # Some MSVC versions warn about an ignored switch but still return success.
    supported = b"D9002" not in probe.stdout
    if probe.returncode and supported:
        sys.exit("cl option probe failed: %s" % probe.stdout.decode(errors="replace"))
    env = os.environ.copy()
    if supported:
        # Also reaches the host compiler invoked by nvcc.
        env["CL"] = (env.get("CL", "") + " " + DETERMINISTIC).strip()
    manifest["cl_deterministic"] = supported
    return env


def run(cmd, cwd, log, timeout=3600, env=None):
    t0 = time.perf_counter()
    with open(log, "w", encoding="utf-8", errors="replace") as f:
        f.write("cwd: %s\ncmd: %s\n\n" % (cwd, " ".join(str(x) for x in cmd)))
        f.flush()
        p = subprocess.run([str(x) for x in cmd], cwd=str(cwd), stdout=f,
                           stderr=subprocess.STDOUT, timeout=timeout, env=env)
    return p.returncode, time.perf_counter() - t0


def tree(root):
    return {p.relative_to(root).as_posix(): sha(p) for p in sorted(root.rglob("*")) if p.is_file()}


def write_text_crlf(path, text):
    """The tested CMake files were written with Windows CRLF; keep the hash stable."""
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\r\n") as f:
        f.write(text)
    return sha(path)


def cmake_text(alias_trim, schedule=1, mem8=False):
    """dl_build.py's three CMake patches plus the S2 defines for Track A."""
    text = (ROOT / "build" / "CMakeLists.rp047.txt").read_text(encoding="utf-8")
    pairs = [
        ("-DXBITS=7 -DIDXSHIFT=9 -DPROOFSIZE=32",
         "-DXBITS=7 -DIDXSHIFT=${RP052_IDXSHIFT} -DPROOFSIZE=32"),
        ("if(NOT DEFINED RP044_SQUASH_OUTPUT)",
         "if(NOT DEFINED RP052_IDXSHIFT)\n    set(RP052_IDXSHIFT 9)\nendif()\n"
         "if(NOT DEFINED RP052_NTRIMS)\n    set(RP052_NTRIMS 50)\nendif()\n"
         "if(NOT DEFINED RP044_SQUASH_OUTPUT)"),
        ("-DSEEDA_TRC_BPSM=${RP044_BPSM} -DRP044_SQUASH_OUTPUT=${RP044_SQUASH_OUTPUT}",
         "-DSEEDA_TRC_BPSM=${RP044_BPSM} -DRP044_SQUASH_OUTPUT=${RP044_SQUASH_OUTPUT} "
         "-DTARI_C29_DEFAULT_NTRIMS=${RP052_NTRIMS}"),
    ]
    for old, new in pairs:
        if text.count(old) != 1:
            raise SystemExit("CMake patch anchor not unique: %r" % old)
        text = text.replace(old, new)
    if alias_trim:
        anchor = "-DRP044_EXTERNAL_SEEDA=1"
        if text.count(anchor) != 1:
            raise SystemExit("Track A CMake anchor not unique")
        text = text.replace(anchor, anchor + (ALIAS_FLAGS if schedule == 1 else ALIAS_FLAGS_S0))
    if mem8:
        anchor = "-DRP044_EXTERNAL_SEEDA=1"
        if text.count(anchor) != 1:
            raise SystemExit("MEM8 CMake anchor not unique")
        text = text.replace(anchor, "-DX10_MEM8=1 " + anchor)
        old_forced = ('if(RP044_FORCED_CAP)\n'
                      '    set(forced_flag -DX10_R0_OV_CAP=${RP044_FORCED_CAP})\n'
                      'endif()')
        new_forced = ('if(RP044_FORCED_CAP)\n'
                      '    set(forced_flag -DX10_R0_OV_CAP=${RP044_FORCED_CAP} '
                      '-DX10_R0_OV_CAP_8G=${RP044_FORCED_CAP})\n'
                      'endif()')
        if text.count(old_forced) != 1:
            raise SystemExit("MEM8 forced-cap anchor not unique")
        text = text.replace(old_forced, new_forced)
        text += ("\ntarget_compile_definitions(tst_cuda PRIVATE X10_MEM8=1)\n"                 "target_compile_definitions(tst_x10_swap PRIVATE X10_MEM8=1)\n")
    return text


def reference_bytes(kind, name):
    path = REFERENCE / kind / name
    if not path.is_file():
        sys.exit("missing bundled reference source: %s" % path)
    return path.read_bytes()


def stage_sources(m, tag, alias_trim, build, current_sources=False, relax_pins=False, live_pool=False):
    if TARI is None:
        raise SystemExit("TARI base input was not staged")
    tari_mean = TARI / "mean_c29.cu"
    got_mean = sha(tari_mean) if tari_mean.exists() else None
    m.setdefault("anchors", {})["tari_mean_c29"] = {
        "sha256": got_mean, "expected": TARI_MEAN_SHA, "ok": got_mean == TARI_MEAN_SHA}
    if got_mean != TARI_MEAN_SHA:
        raise SystemExit("TARI mean_c29.cu anchor mismatch: %s != %s" % (got_mean, TARI_MEAN_SHA))
    src = build / "sources" / tag
    if src.is_dir():
        shutil.rmtree(src)
    src.mkdir(parents=True)
    if alias_trim:
        for name in ("swap_sm86.relay.cu", "mean_c29.relay.cu", "mean_c29.mem8.relay.cu",
                     "alias_rules.h", "alias_trim.cuh", "alias_finisher.hpp"):
            shutil.copyfile(HERE / name, src / name)
        name = "swap_sm86.relay.cu"
        if not current_sources:
            (src / name).write_bytes(reference_bytes("track-a", name))
            if not live_pool:
                name = "mean_c29.relay.cu"
                (src / name).write_bytes(reference_bytes("track-a", name))
    else:
        for name in DSHIP2_SOURCES:
            (src / name).write_bytes(reference_bytes("dship2", name))
    (src / "tail_pipeline.hpp").write_bytes(reference_bytes("track-a", "tail_pipeline.hpp"))
    pins = dict(TRACK_A_SOURCES if alias_trim else DSHIP2_SOURCES)
    if live_pool:
        pins["mean_c29.relay.cu"] = "f57ca136bc43dce476bb063215017dc6130b649e7d3175be319fff4372cd0b80"
        if current_sources:
            pins["mean_c29.mem8.relay.cu"] = "5d9c53d139ed9a85f64d6de33b0ac34db8c10717bcd0ba08e3ef2a67fb550c7e"
    for name, want in pins.items():
        path = src / name
        got = sha(path) if path.exists() else None
        expected = got if (current_sources or relax_pins) else want
        m.setdefault("sources", {})[name] = {"sha256": got, "expected": expected,
                                            "ok": got == expected,
                                            "current": current_sources}
        if got != expected:
            print("SOURCE PIN MISMATCH", tag, name, got, expected)
    for name in ("tail_pipeline.hpp", "solver.v2limit.cpp", "solution_limit.hpp"):
        path = (src / name) if name == "tail_pipeline.hpp" else (RELAY / "v2" / name)
        got = sha(path) if path.exists() else None
        want = SHARED_SOURCES[name]
        expected = got if (relax_pins or (current_sources and name == "solver.v2limit.cpp")) else want
        m.setdefault("sources", {})[name] = {"sha256": got, "expected": expected,
                                            "ok": got == expected,
                                            "current": current_sources}
        if got != expected:
            print("SOURCE PIN MISMATCH", tag, name, got, expected)
    return src


def check_alias_reduction(m):
    p = subprocess.run([sys.executable, str(RELAY / "check_alias_gating.py"),
                        "--base-dir", str(REFERENCE / "dship2"),
                        "--source-dir", str(REFERENCE / "track-a")], cwd=str(REPO),
                       capture_output=True, text=True)
    m["alias_gating"] = {"rc": p.returncode, "ok": p.returncode == 0,
                         "stdout": p.stdout.strip().splitlines()[-3:]}
    println = "alias-gating " + ("PASS" if p.returncode == 0 else "FAIL")
    print(println)
    return p.returncode == 0


def apply_pool_runtime_overlay(m, ws):
    overlay = {}
    ok = True
    for name, want in POOL_RUNTIME_OVERLAY.items():
        data = (REPO / name).read_bytes()
        got = hashlib.sha256(data).hexdigest()
        dest = ws / name
        dest.write_bytes(data)
        entry = {"sha256": got, "expected": want, "ok": got == want}
        overlay[name] = entry
        ok &= got == want
    m["runtime_overlay"] = overlay
    return ok


def prepare_ws(m, ws, current_sources=False, relax_pins=False):
    if ws.is_dir():
        shutil.rmtree(ws)
    base = tree(WS_BASE)
    base_ok = all(base.get(name) == want for name, want in WS_BASE_PINS.items())
    final_ok = all(base.get(name) == want for name, want in WS_FINAL_PINS.items())
    if not base_ok and not final_ok:
        for name, want in WS_BASE_PINS.items():
            got = base.get(name)
            m.setdefault("ws_base", {})[name] = {"sha256": got, "expected": want, "ok": got == want}
            print("WS BASE PIN MISMATCH", name, got, want)
        return False
    try:
        inventory = stage_inputs.verify_workspace_tree(
            WS_BASE, overlay_v2=final_ok)
    except Exception as exc:
        m["ws_inventory_error"] = str(exc)
        print("WS INVENTORY MISMATCH", exc)
        return False
    shutil.copytree(WS_BASE, ws)
    copy = tree(ws)
    if final_ok:
        patched = copy
        m["ws"] = {"files": len(base), "preoverlaid": True,
                   "inventory_sha256": inventory["inventory_sha256"],
                   "solver_cpp_sha256": patched.get("src/cuda/solver.cpp"),
                   "solution_limit_hpp_sha256": patched.get("include/tst/solution_limit.hpp")}
        solver_expected = patched.get("src/cuda/solver.cpp") if (current_sources or relax_pins) else SHARED_SOURCES["solver.v2limit.cpp"]
        ok = (patched.get("src/cuda/solver.cpp") == solver_expected
              and patched.get("include/tst/solver.hpp") == WS_BASE_PINS["include/tst/solver.hpp"]
              and patched.get("include/tst/solution_limit.hpp") == SHARED_SOURCES["solution_limit.hpp"])
        if str(m.get("mode", "")).startswith(("pool", "mem8-pool")):
            ok &= apply_pool_runtime_overlay(m, ws)
        print("ws preoverlaid copy %d files, inventory %s" % (len(base), inventory["inventory_sha256"][:12]))
        return ok
    shutil.copyfile(RELAY / "v2" / "solver.v2limit.cpp", ws / "src" / "cuda" / "solver.cpp")
    shutil.copyfile(RELAY / "v2" / "solution_limit.hpp", ws / "include" / "tst" / "solution_limit.hpp")
    patched = tree(ws)
    changed = {k: ("added" if k not in copy else "replaced") for k in patched if copy.get(k) != patched[k]}
    removed = sorted(k for k in copy if k not in patched)
    m["ws"] = {"files": len(base), "copy_equals_base": copy == base, "changed": changed,
               "removed": removed,
               "inventory_sha256": inventory["inventory_sha256"],
               "solver_cpp_sha256": patched.get("src/cuda/solver.cpp"),
               "solution_limit_hpp_sha256": patched.get("include/tst/solution_limit.hpp")}
    solver_expected = patched.get("src/cuda/solver.cpp") if (current_sources or relax_pins) else SHARED_SOURCES["solver.v2limit.cpp"]
    ok = (copy == base and changed == WS_PATCHED and not removed
          and patched.get("src/cuda/solver.cpp") == solver_expected
          and patched.get("include/tst/solution_limit.hpp") == SHARED_SOURCES["solution_limit.hpp"])
    if str(m.get("mode", "")).startswith(("pool", "mem8-pool")):
        ok &= apply_pool_runtime_overlay(m, ws)
    print("ws copy %d files, equals base: %s, changed: %s" % (len(base), copy == base, changed))
    return ok


def build_variant(m, tag, alias_trim, schedule, src, stage, mem8=False, forced_cap=None):
    env = compiler_env(stage, m)
    # The relay embeds staged source paths in the host executable.
    stage_tag = "mem8" if mem8 else ("track-a" if alias_trim else tag)
    x10 = stage / ("x10_" + stage_tag)
    tari = stage / ("tari_" + stage_tag)
    bdir = OUT / tag
    if bdir.is_dir():
        shutil.rmtree(bdir)
    x10.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(src / "swap_sm86.relay.cu", x10 / "swap_sm86.cu")
    shutil.copyfile(src / "tail_pipeline.hpp", x10 / "tail_pipeline.hpp")
    if alias_trim:
        shutil.copyfile(src / "alias_finisher.hpp", x10 / "alias_finisher.hpp")
    cmake = cmake_text(alias_trim, schedule, mem8)
    if is_pool_target(tag):
        arch = "-arch=sm_86"
        if cmake.count(arch) != 1:
            raise SystemExit("Pool CUDA architecture anchor not unique")
        cmake = cmake.replace(arch, " ".join(f'"{flag}"' for flag in POOL_CODEGEN))
        pool = x10 / "pool"
        pool.mkdir()
        inputs = POOL_REPO_INPUTS
        m["pool_inputs"] = {name: sha(REPO / name) for name in inputs}
        shutil.copyfile(REPO / inputs[0], x10 / "swap_sm86.cu")
        shutil.copyfile(REPO / inputs[1], x10 / "tail_pipeline.hpp")
        shutil.copyfile(REPO / "research/x10.17-relay/cuda/selftest_fixtures.hpp",
                        x10 / "selftest_fixtures.hpp")
        (pool / "tst").mkdir()
        for name in inputs[2:]:
            dest_name = POOL_SOURCE_RENAMES.get(name, Path(name).name)
            dest = pool / dest_name
            shutil.copyfile(REPO / name, dest)
            if name.startswith("include/tst/"):
                dest.rename(pool / "tst" / Path(name).name)
        cmake = cmake.replace("-DRP044_EXTERNAL_SEEDA=1", "-DTST_SESSION_SHIP=1 -I${CMAKE_CURRENT_SOURCE_DIR}/pool -DRP044_EXTERNAL_SEEDA=1")
        target_sources = " ".join("pool/" + name for name in POOL_TARGET_SOURCES)
        cmake += pool_target_cmake(target_sources)
    cmake_sha = write_text_crlf(x10 / "CMakeLists.txt", cmake)
    shutil.copytree(TARI, tari)
    shutil.copyfile(src / ("mean_c29.mem8.relay.cu" if mem8 else "mean_c29.relay.cu"),
                    tari / "mean_c29.cu")
    if alias_trim:
        for name in ("alias_rules.h", "alias_trim.cuh"):
            shutil.copyfile(src / name, tari / name)
    for name, dest in RP047_SOURCES:
        shutil.copyfile(ROOT / "source" / name, tari / dest)
    seeda_tu = "rp044_seeda_tu.cu"
    if is_pool_target(tag) or mem8:
        seeda_tu = "rp044_seeda_checked_tu.cu"
        shutil.copyfile(ROOT / "source" / seeda_tu, tari / seeda_tu)
    bdir.mkdir(parents=True)
    cfg = ["cmake", "-G", "NMake Makefiles", "-DCMAKE_BUILD_TYPE=Release",
           "-DCMAKE_EXE_LINKER_FLAGS=/machine:x64 /Brepro",
           "-DRP044_WS=%s" % (stage / "ws"), "-DRP044_TARI=%s" % tari,
           "-DRP044_SEEDA_TU=%s" % (tari / seeda_tu),
           "-DRP044_S=%d" % GEOMETRY["s"], "-DRP044_TPB=%d" % GEOMETRY["tpb"],
           "-DRP044_BPSM=%d" % GEOMETRY["bpsm"],
           "-DRP044_CAP=%s" % ("ON" if GEOMETRY["cap"] else "OFF"),
           "-DRP044_STAGE_TIMING=OFF", "-DRP044_SQUASH_OUTPUT=1",
           "-DRP052_IDXSHIFT=%d" % GEOMETRY["idxshift"],
           "-DRP052_NTRIMS=%d" % GEOMETRY["ntrims"]]
    if forced_cap is not None:
        cfg.append("-DRP044_FORCED_CAP=%d" % forced_cap)
    cfg.append(str(x10))
    e = {"tag": tag, "alias_trim": alias_trim, "schedule": schedule, "geometry": dict(GEOMETRY),
         "cmake_sha256": cmake_sha, "configure": cfg,
         "source_tag": tag, "exe_expected_sha256": EXPECTED_EXE.get(tag)}
    if is_pool_target(tag):
        e["host_compile_options"] = list(POOL_HOST_COMPILE_OPTIONS)
    rc, dt = run(cfg, bdir, OUT / (tag + ".cmake.log"))
    e.update(configure_rc=rc)
    if rc == 0:
        rc2, dt2 = run(["nmake", "tst_x10_swap"], bdir, OUT / (tag + ".nmake.log"), env=env)
        exe = bdir / "tst_x10_swap.exe"
        e.update(build_rc=rc2, exe=tag + "/tst_x10_swap.exe",
                 exe_bytes=exe.stat().st_size if exe.exists() else None,
                 exe_sha256=sha(exe) if exe.exists() else None)
        if tag in EXPECTED_EXE:
            e["exe_matches_receipt"] = e["exe_sha256"] == EXPECTED_EXE[tag]
        if CUOBJDUMP and Path(CUOBJDUMP).exists() and (bdir / "swap_sm86.obj").exists():
            outp = OUT / (tag + ".swap_sm86.resusage")
            r, _ = run([CUOBJDUMP, "-res-usage", bdir / "swap_sm86.obj"], bdir, outp, 600)
            e["swap_sm86_resusage"] = {"rc": r, "sha256": sha(outp) if outp.exists() else None}
    e["ok"] = e.get("build_rc") == 0 and e.get("exe_bytes") is not None
    m["variants"].append(e)
    print("%-10s alias=%s schedule=%d cfg=%s build=%s exe=%s match=%s" % (
        tag, int(alias_trim), schedule, e.get("configure_rc"), e.get("build_rc"),
        e.get("exe_sha256"), e.get("exe_matches_receipt")), flush=True)
    return e


def main(argv=None):
    ap = argparse.ArgumentParser(description="Build the SCH1-64K Track A ship binary, the previous schedule-0 Track A, or the dship2 fallback.")
    group = ap.add_mutually_exclusive_group()
    group.add_argument("--pool", action="store_true", help="build SCH1-64K with the live Swap pool client")
    group.add_argument("--track-a-s0", action="store_true",
                       help="build the previous Track A schedule-0 binary")
    group.add_argument("--dship2", action="store_true",
                       help="build the tested dship2 fallback instead of Track A")
    group.add_argument("--mem8", action="store_true",
                       help="build the opt-in 8 GB Track A layout from the current sources")
    group.add_argument("--mem8-pool", action="store_true",
                       help="build the opt-in 8 GB Track A layout with the Swap pool client")
    ap.add_argument("--forced-cap", type=int,
                    help="test-only R0 overflow cap override (with --mem8)")
    ap.add_argument("--exploratory-arm", action="store_true",
                    help="allow source pins to differ from the shipped receipt")
    ap.add_argument("--check-only", action="store_true",
                    help="pins, source reduction, CMake hashes and ws copy; no build")
    ap.add_argument("--rp047", type=Path,
                    help="override RP-047 TST anchor tree (default: vendored in repo)")
    ap.add_argument("--tari", type=Path,
                    help="override TARI base tree (default: fetch+patch pinned upstream)")
    ap.add_argument("--ws", type=Path,
                    help="override workspace base (default: stage pinned public commit)")
    ap.add_argument("--out", type=Path, help="output root (default: repo out/)")
    ap.add_argument("--tari-cache", type=Path,
                    default=Path(os.environ.get("TST_TARI_CACHE_DIR"))
                    if os.environ.get("TST_TARI_CACHE_DIR") else None,
                    help="optional verified upstream TARI download cache")
    ap.add_argument("--upstream-dir", type=Path,
                    help="pre-fetched pinned TARI upstream tree for offline staging")
    ap.add_argument("--source-commit",
                    help="explicit source commit identity (for no-Git extracted source builds)")
    args = ap.parse_args(argv)
    if args.forced_cap is not None and not (args.mem8 or getattr(args, "mem8_pool", False)):
        ap.error("--forced-cap requires --mem8 or --mem8-pool")
    with staging(args.check_only) as stage:
        global ROOT, TARI, WS_BASE, SHIP, OUT, ANCHORS
        if args.out:
            SHIP = args.out.resolve()
            OUT = SHIP / "out"
        if args.rp047:
            old_root = ROOT
            ROOT = args.rp047.resolve()
            if ANCHORS:
                rebuilt = {}
                for path, digest in ANCHORS.items():
                    if path.is_relative_to(old_root):
                        rebuilt[ROOT / path.relative_to(old_root)] = digest
                    else:
                        rebuilt[path] = digest
                ANCHORS = rebuilt
        if args.tari:
            TARI = args.tari.resolve()
        elif TARI is None:
            TARI = stage / "inputs" / "tari-r39d"
            stage_inputs.stage_tari(TARI, cache_dir=args.tari_cache,
                                    upstream_dir=args.upstream_dir)
        if args.ws:
            WS_BASE = args.ws.resolve()
        elif WS_BASE is None:
            WS_BASE = stage / "inputs" / "ws-base"
            stage_inputs.stage_workspace(WS_BASE, repo=REPO, overlay_v2=False)
        return build_ship(args, stage)


def build_ship(args, stage):
    if getattr(args, "pool", False):
        mode, tag, alias_trim, schedule = "pool", "pool", True, 1
    elif getattr(args, "mem8_pool", False):
        suffix = "-forced" if args.forced_cap is not None else ""
        mode, tag, alias_trim, schedule = "mem8-pool" + suffix, "mem8-pool" + suffix, True, 1
    elif args.dship2:
        mode, tag, alias_trim, schedule = "dship2", "dship2", False, 0
    elif args.mem8:
        suffix = "-forced" if args.forced_cap is not None else ""
        mode, tag, alias_trim, schedule = "mem8" + suffix, "mem8" + suffix, True, 1
    elif getattr(args, "track_a_s0", False):
        mode, tag, alias_trim, schedule = "track-a-s0", "track-a-s0", True, 0
    else:
        mode, tag, alias_trim, schedule = "track-a", "track-a", True, 1
    build = stage / "build"
    for d in (build, OUT):
        d.mkdir(parents=True, exist_ok=True)
    source_commit = getattr(args, "source_commit", None)
    if not source_commit:
        result = subprocess.run(["git", "-C", str(REPO), "rev-parse", "HEAD"],
                                capture_output=True, text=True)
        source_commit = (getattr(result, "stdout", "") or "").strip() or None
    source_epoch = int(os.environ.get("SOURCE_DATE_EPOCH", "1733961600"))
    m = {"utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(source_epoch)),
         "mode": mode, "schedule": schedule,
         "tile_bytes": 65536 if alias_trim else None,
         "tst_miner_commit": source_commit,
         "anchors": {}, "sources": {}, "variants": [], "gates": {},
         "input_provenance": {
             "rp047_vendored": True,
             "tari_upstream": stage_inputs.load_tari_meta()[0]["upstream"]["commit"],
             "workspace_base_commit": stage_inputs.WS_COMMIT,
             "v2_overlay": list(stage_inputs.WS_V2_FILES.values()),
         }}
    b1 = True
    for p, want in ANCHORS.items():
        got = sha(p) if p.exists() else None
        try:
            anchor_key = p.relative_to(ROOT).as_posix()
        except ValueError:
            anchor_key = p.name
        m["anchors"][anchor_key] = {"sha256": got, "expected": want, "ok": got == want}
        b1 &= got == want
    mem8_build = tag.startswith("mem8")
    exploratory = getattr(args, "exploratory_arm", False)
    src = stage_sources(m, "track-a" if tag == "pool" else tag, alias_trim, build,
                        current_sources=mem8_build, relax_pins=exploratory, live_pool=is_pool_target(tag))
    b1 &= all(v["ok"] for v in m["sources"].values())
    b1 &= check_alias_reduction(m)
    b1 &= prepare_ws(m, stage / "ws", current_sources=mem8_build, relax_pins=exploratory)
    m["gates"]["B1_pins_and_ws"] = b1
    print("B1 pins + ws + alias reduction", "PASS" if b1 else "FAIL")
    dship_cmake = hashlib.sha256(cmake_text(False, 0).replace("\n", "\r\n").encode()).hexdigest()
    track_s1_cmake = hashlib.sha256(cmake_text(True, 1).replace("\n", "\r\n").encode()).hexdigest()
    track_s0_cmake = hashlib.sha256(cmake_text(True, 0).replace("\n", "\r\n").encode()).hexdigest()
    m["cmake"] = {"dship2_sha256": dship_cmake, "dship2_expected": S3_D_CMAKE_SHA,
                  "dship2_ok": dship_cmake == S3_D_CMAKE_SHA,
                  "track_a_s1_sha256": track_s1_cmake, "track_a_s1_expected": TRACK_A_CMAKE_SHA,
                  "track_a_s1_ok": track_s1_cmake == TRACK_A_CMAKE_SHA,
                  "track_a_s0_sha256": track_s0_cmake, "track_a_s0_expected": TRACK_A_S0_CMAKE_SHA,
                  "track_a_s0_ok": track_s0_cmake == TRACK_A_S0_CMAKE_SHA}
    m["gates"]["B2_cmake"] = (m["cmake"]["dship2_ok"] and m["cmake"]["track_a_s1_ok"]
                              and m["cmake"]["track_a_s0_ok"])
    print("B2 CMake hashes", "PASS" if m["gates"]["B2_cmake"] else "FAIL",
          "(dship2=%s sch1-64k=%s track-a-s0=%s)" % (dship_cmake, track_s1_cmake, track_s0_cmake))
    if not (b1 and m["gates"]["B2_cmake"]):
        m["ok"] = False
    elif args.check_only:
        m["ok"] = True
    else:
        build_variant(m, tag, alias_trim, schedule, src, stage, mem8=mem8_build,
                      forced_cap=getattr(args, "forced_cap", None))
        m["ok"] = all(v["ok"] for v in m["variants"])
        if tag in EXPECTED_EXE and m["ok"] and not m["variants"][-1].get("exe_matches_receipt"):
            print("Executable SHA-256 differs from the ship reference (see SHIP-NOTES.md).")
            if not getattr(args, "exploratory_arm", False):
                m["ok"] = False
    mp = OUT / "ship-build-manifest.json"
    mp.parent.mkdir(parents=True, exist_ok=True)
    mp.write_text(json.dumps(m, indent=2, sort_keys=True), encoding="utf-8")
    print("manifest", mp, sha(mp), "ok" if m["ok"] else "FAIL")
    return 0 if m["ok"] else 1


if __name__ == "__main__":
    sys.exit(main())
