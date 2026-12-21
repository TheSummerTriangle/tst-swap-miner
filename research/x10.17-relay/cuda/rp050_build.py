#!/usr/bin/env python3
"""Build the isolated X10.17 + padfix reference with the dual-worker relay.

Environment (required): X10_RP047_ROOT (rp-047 workspace), X10_TARI_DIR (tari-r39d),
X10_WS_DIR (rp-023 ws), X10_ART_DIR (pinned X10.17 artifacts), X10_CUOBJDUMP (cuobjdump.exe)."""
import hashlib, json, os, shutil, subprocess, sys, time


def _env(name):
    """Machine-specific locations come from the environment; nothing private is committed."""
    value = os.environ.get(name)
    if not value:
        sys.exit("set %s (see the docstring at the top of this file)" % name)
    return value


ROOT = _env("X10_RP047_ROOT")
SRC = os.path.join(ROOT, "source")
BUILD = os.path.join(ROOT, "build")
OUT = os.path.join(ROOT, "out")
RELAY = os.path.join(BUILD, "relay-src")
TARI = _env("X10_TARI_DIR")
WS = _env("X10_WS_DIR")
ART = _env("X10_ART_DIR")
CUOBJDUMP = _env("X10_CUOBJDUMP")
ANCHORS = {
    os.path.join(ART, "mean_c29.cu"):
        "13baba0607637a1695bb526897d33315777d875cea80071b0108762002dc569e",
    os.path.join(ART, "swap_sm86.cu"):
        "f6f77837a7dc79bedc65afe316a51399229a8747a648739c96631fee9a77671c",
    os.path.join(ART, "build-release", "tst_x10_swap.exe"):
        "4f6b96e8a245842e993645e80fb8f599d36086658976bcd2e5161f8f327753a1",
    os.path.join(TARI, "mean_c29.cu"):
        "13baba0607637a1695bb526897d33315777d875cea80071b0108762002dc569e",
}
# tag, forced cap (None = off)
VARIANTS = [("control_padfix_relay", None), ("control_padfix_relay_cap", 256)]


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for c in iter(lambda: f.read(1 << 20), b""):
            h.update(c)
    return h.hexdigest()


def run(cmd, cwd, log, timeout=2400):
    t0 = time.perf_counter()
    with open(log, "w", encoding="utf-8", errors="replace") as f:
        f.write("cwd: %s\ncmd: %s\n\n" % (cwd, " ".join(cmd)))
        f.flush()
        p = subprocess.run(cmd, cwd=cwd, stdout=f, stderr=subprocess.STDOUT, timeout=timeout)
    return p.returncode, time.perf_counter() - t0


def main():
    os.makedirs(OUT, exist_ok=True)
    manifest = {"anchors": {}, "inputs": {}, "variants": []}
    for path, want in ANCHORS.items():
        got = sha(path)
        manifest["anchors"][path] = {"sha256": got, "expected": want, "ok": got == want}
        if got != want:
            print("ANCHOR MISMATCH", path, got, want)
            return 2
    for name in ["swap_sm86.relay.cu", "mean_c29.relay.cu", "tail_pipeline.hpp"]:
        path = os.path.join(RELAY, name)
        manifest["inputs"][name] = {"sha256": sha(path), "bytes": os.path.getsize(path)}
    for name in ["x10_cycle_search.padfix.h", "rp042_trc_schedule.h",
                 "rp042_seeda_kernel.orig.cu", "rp044_seeda_tu.cu", "rp044_seeda_checked_tu.cu", "rp043_msvc_compat.h"]:
        path = os.path.join(SRC, name)
        manifest["inputs"][name] = {"sha256": sha(path), "bytes": os.path.getsize(path)}

    x10 = os.path.join(BUILD, "x10_relay")
    if os.path.isdir(x10):
        shutil.rmtree(x10)
    shutil.copytree(os.path.join(BUILD, "x10"), x10)
    shutil.copyfile(os.path.join(RELAY, "swap_sm86.relay.cu"), os.path.join(x10, "swap_sm86.cu"))
    shutil.copyfile(os.path.join(RELAY, "tail_pipeline.hpp"), os.path.join(x10, "tail_pipeline.hpp"))

    for tag, forced_cap in VARIANTS:
        tari = os.path.join(BUILD, "tari_" + tag)
        if os.path.isdir(tari):
            shutil.rmtree(tari)
        shutil.copytree(TARI, tari)
        shutil.copyfile(os.path.join(RELAY, "mean_c29.relay.cu"), os.path.join(tari, "mean_c29.cu"))
        shutil.copyfile(os.path.join(SRC, "x10_cycle_search.padfix.h"), os.path.join(tari, "x10_cycle_search.hpp"))
        shutil.copyfile(os.path.join(SRC, "rp042_trc_schedule.h"), os.path.join(tari, "rp042_trc_schedule.h"))
        shutil.copyfile(os.path.join(SRC, "rp042_seeda_kernel.orig.cu"),
                        os.path.join(tari, "rp042_seeda_kernel_rp044.cu"))
        shutil.copyfile(os.path.join(SRC, "rp044_seeda_tu.cu"), os.path.join(tari, "rp044_seeda_tu.cu"))
        shutil.copyfile(os.path.join(SRC, "rp044_seeda_checked_tu.cu"), os.path.join(tari, "rp044_seeda_checked_tu.cu"))
        shutil.copyfile(os.path.join(SRC, "rp043_msvc_compat.h"), os.path.join(tari, "rp043_msvc_compat.h"))
        bdir = os.path.join(OUT, tag)
        if os.path.isdir(bdir):
            shutil.rmtree(bdir)
        os.makedirs(bdir)
        cfg = ["cmake", "-G", "NMake Makefiles", "-DCMAKE_BUILD_TYPE=Release",
               "-DRP044_WS=" + WS, "-DRP044_TARI=" + tari,
               "-DRP044_SEEDA_TU=" + os.path.join(tari, "rp044_seeda_checked_tu.cu"),
               "-DRP044_S=0", "-DRP044_TPB=512", "-DRP044_BPSM=2", "-DRP044_CAP=ON",
               "-DRP044_STAGE_TIMING=OFF", "-DRP044_SQUASH_OUTPUT=1"]
        if forced_cap is not None:
            cfg.append("-DRP044_FORCED_CAP=%d" % forced_cap)
        cfg.append(x10)
        rc, _ = run(cfg, bdir, os.path.join(OUT, tag + ".cmake.log"))
        e = {"tag": tag, "forced_cap": forced_cap, "configure_rc": rc}
        if rc == 0:
            rc2, _ = run(["nmake", "tst_x10_swap"], bdir, os.path.join(OUT, tag + ".nmake.log"))
            exe = os.path.join(bdir, "tst_x10_swap.exe")
            e.update(build_rc=rc2, exe=exe,
                     exe_bytes=os.path.getsize(exe) if os.path.exists(exe) else None,
                     exe_sha256=sha(exe) if os.path.exists(exe) else None)
            if os.path.exists(exe):
                for suffix, extra in [("sass", ["-sass"]), ("resusage", ["-res-usage"])]:
                    outp = os.path.join(OUT, "%s.%s" % (tag, suffix))
                    r, _ = run([CUOBJDUMP] + extra + [exe], bdir, outp)
                    e["exe_" + suffix] = {"rc": r,
                                          "sha256": sha(outp) if os.path.exists(outp) else None}
            e["ok"] = rc2 == 0 and e["exe_bytes"] is not None
        else:
            e["ok"] = False
        manifest["variants"].append(e)
        print("%-28s cfg=%s build=%s exe=%s" % (tag, e.get("configure_rc"),
                                                e.get("build_rc"), e.get("exe_sha256")))
    mp = os.path.join(OUT, "relay-manifest.json")
    with open(mp, "w", encoding="utf-8") as f:
        f.write(json.dumps(manifest, indent=2, sort_keys=True))
    print("manifest", mp, sha(mp))
    return 0 if all(v["ok"] for v in manifest["variants"]) else 1


if __name__ == "__main__":
    sys.exit(main())
