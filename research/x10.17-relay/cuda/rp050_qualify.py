#!/usr/bin/env python3
"""Qualify the dual-worker relay on the isolated X10.17 + padfix reference.

Environment (required): X10_RP047_ROOT (rp-047 workspace), X10_RP048_REF (rp-048 control_trace.exe)."""
import csv
import hashlib
import json
import math
import os
import statistics
import subprocess
import sys
import threading
import time
from pathlib import Path


def _env(name):
    """Machine-specific locations come from the environment; nothing private is committed."""
    value = os.environ.get(name)
    if not value:
        sys.exit("set %s (see the docstring at the top of this file)" % name)
    return value


ROOT = Path(_env("X10_RP047_ROOT"))
OUT = ROOT / "results" / "relay"
NORMAL = ROOT / "out" / "control_padfix_relay" / "tst_x10_swap.exe"
CAP = ROOT / "out" / "control_padfix_relay_cap" / "tst_x10_swap.exe"
REF = Path(_env("X10_RP048_REF"))
BATCHES = [(0, 96), (96, 128)]
SESSIONS = 2


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for c in iter(lambda: f.read(1 << 20), b""):
            h.update(c)
    return h.hexdigest()


def nvidia(query):
    try:
        return subprocess.check_output(
            ["nvidia-smi", "--query-gpu=" + query, "--format=csv,noheader,nounits"],
            text=True, timeout=10).strip().splitlines()[0]
    except Exception:
        return None


class Sampler:
    def __init__(self):
        self.samples = []
        self.stop = threading.Event()
        self.thread = threading.Thread(target=self._run, daemon=True)

    def _run(self):
        while not self.stop.is_set():
            row = nvidia("power.draw,memory.used,temperature.gpu,utilization.gpu")
            if row:
                v = [x.strip() for x in next(csv.reader([row]))]
                def num(x):
                    try:
                        return float(x)
                    except ValueError:
                        return None
                self.samples.append({"t": time.monotonic(), "power_w": num(v[0]),
                                     "mem_mib": num(v[1]), "temp_c": num(v[2]), "util": num(v[3])})
            self.stop.wait(0.5)

    def start(self):
        self.thread.start()

    def finish(self, start, end):
        self.stop.set()
        self.thread.join(timeout=5)
        samples = [s for s in self.samples if start - 1.0 <= s["t"] <= end + 1.0]
        joules = 0.0
        for a, b in zip(samples, samples[1:]):
            if a["power_w"] is None or b["power_w"] is None:
                continue
            t0, t1 = max(start, a["t"]), min(end, b["t"])
            if t1 <= t0:
                continue
            p0, p1 = a["power_w"], b["power_w"]
            at0 = p0 + (p1 - p0) * (t0 - a["t"]) / (b["t"] - a["t"])
            at1 = p0 + (p1 - p0) * (t1 - a["t"]) / (b["t"] - a["t"])
            joules += (at0 + at1) * (t1 - t0) / 2.0
        mems = [s["mem_mib"] for s in samples if s["mem_mib"] is not None]
        powers = [s["power_w"] for s in samples if s["power_w"] is not None]
        return {"joules": joules, "average_w": (joules / (end - start)) if end > start else None,
                "peak_mem_mib": max(mems) if mems else None,
                "max_power_w": max(powers) if powers else None}


def parse(text, first, count):
    r = {"graphs": {}, "proofs": [], "trace": {}, "tail": {}, "retries": [],
         "steady": None, "relay": {}}
    for line in text.splitlines():
        f = line.split()
        if not f:
            continue
        if f[0] == "graph" and len(f) >= 10:
            r["graphs"][int(f[1])] = {"fault": int(f[2]), "survivors": int(f[3]),
                                      "sols": int(f[4]), "trim_s": float(f[5]),
                                      "search_s": float(f[6]), "recovery_s": float(f[7]),
                                      "fallback_s": float(f[8]), "total_s": float(f[9])}
        elif f[0] == "proof" and len(f) >= 34:
            r["proofs"].append((int(f[1]), tuple(map(int, f[2:34]))))
        elif f[0] == "steady" and len(f) >= 4 and int(f[1]) == count - 1:
            r["steady"] = {"n": int(f[1]), "seconds": float(f[2]), "gps": float(f[3])}
        elif f[0] == "tail" and len(f) >= 4:
            r["tail"][int(f[1])] = {"overlap_s": float(f[2]), "wait_s": float(f[3])}
        elif f[0] == "retry" and len(f) >= 3:
            r["retries"].append((int(f[1]), int(f[2])))
        elif f[0] == "survivor-trace" and len(f) >= 8:
            r["trace"][int(f[1])] = {"real": int(f[3].split("=")[1]),
                                     "pad": int(f[4].split("=")[1]),
                                     "first_pad": int(f[5].split("=")[1]),
                                     "s1": f[6].split("=")[1], "s2": f[7].split("=")[1]}
        elif f[0] == "relay":
            for token in f[1:]:
                if "=" in token:
                    k, v = token.split("=", 1)
                    r["relay"][k] = v
    expected = list(range(first, first + count))
    if list(r["graphs"]) != expected:
        r["population_error"] = "%s != %s" % (list(r["graphs"]), expected)
    r["proofs"].sort()
    return r


def run(exe, first, count, tag, workers, extra_env=None, timeout=900, pass_workers=True):
    OUT.mkdir(parents=True, exist_ok=True)
    env = {**os.environ, "CUDA_VISIBLE_DEVICES": "0"}
    if extra_env:
        env.update(extra_env)
    sampler = Sampler()
    sampler.start()
    started = time.monotonic()
    cmd = [str(exe), str(first), str(count)]
    if pass_workers:
        cmd += ["--workers", str(workers)]
    cmd += ["--timeout-ms", "55000"]
    p = subprocess.run(cmd, cwd=str(OUT), env=env,
                       capture_output=True, text=True, timeout=timeout)
    ended = time.monotonic()
    tel = sampler.finish(started, ended)
    (OUT / (tag + ".log")).write_text(p.stdout, encoding="utf-8")
    (OUT / (tag + ".err")).write_text(p.stderr, encoding="utf-8")
    parsed = parse(p.stdout, first, count)
    steady = parsed["steady"]
    last_nonce = first + count - 1
    drain_wait = parsed["tail"].get(last_nonce, {}).get("wait_s")
    drain_excluded = None
    if steady and drain_wait is not None and steady["seconds"] > max(0.0, drain_wait):
        drain_excluded = steady["n"] / (steady["seconds"] - max(0.0, drain_wait))
    graphs = parsed["graphs"]
    return {
        "tag": tag, "workers": workers, "first": first, "count": count, "rc": p.returncode,
        "seconds": ended - started, "complete_gps": count / (ended - started),
        "steady_gps": steady["gps"] if steady else None,
        "steady_seconds": steady["seconds"] if steady else None,
        "drain_wait_s": drain_wait, "drain_excluded_steady_gps": drain_excluded,
        "graphs": graphs, "proofs": parsed["proofs"], "trace": parsed["trace"],
        "tail": parsed["tail"], "retries": parsed["retries"], "relay": parsed["relay"],
        "faults": sum(1 for g in graphs.values() if g["fault"]),
        "fallbacks": sum(1 for g in graphs.values() if g["fallback_s"] > 0),
        "search_over_trim": sum(1 for g in graphs.values() if g["search_s"] > g["trim_s"]),
        "trim_s_median": statistics.median(g["trim_s"] for g in graphs.values()) if graphs else None,
        "search_s_median": statistics.median(g["search_s"] for g in graphs.values()) if graphs else None,
        "total_s_median": statistics.median(g["total_s"] for g in graphs.values()) if graphs else None,
        "telemetry": tel, "binary_sha256": sha(exe),
    }


def aggregate(runs):
    g = sum(r["count"] for r in runs)
    s = sum(r["seconds"] for r in runs)
    den = sum((r["count"] - 1) / r["steady_gps"] for r in runs if r["steady_gps"])
    dden = sum((r["count"] - 1) / r["drain_excluded_steady_gps"]
               for r in runs if r["drain_excluded_steady_gps"])
    return {
        "graphs": g, "seconds": s, "complete_gps": g / s,
        "steady_gps": ((g - len(runs)) / den) if den else None,
        "drain_excluded_steady_gps": ((g - len(runs)) / dden) if dden else None,
        "joules": sum(r["telemetry"]["joules"] or 0 for r in runs),
        "peak_mem_mib": max((r["telemetry"]["peak_mem_mib"] or 0) for r in runs),
        "average_w": sum((r["telemetry"]["average_w"] or 0) * r["seconds"] for r in runs) / s,
        "faults": sum(r["faults"] for r in runs),
        "fallbacks": sum(r["fallbacks"] for r in runs),
        "search_over_trim": sum(r["search_over_trim"] for r in runs),
    }


def compare_parity(a, b):
    mism = []
    for n in range(224):
        ta, tb = a["trace"].get(n, {}), b["trace"].get(n, {})
        ga, gb = a["graphs"].get(n, {}), b["graphs"].get(n, {})
        ok = (ta.get("real"), ta.get("s1"), ta.get("s2")) == (tb.get("real"), tb.get("s1"), tb.get("s2"))
        ok = ok and (ga.get("fault"), ga.get("survivors"), ga.get("sols")) == (
            gb.get("fault"), gb.get("survivors"), gb.get("sols"))
        if not ok:
            mism.append(n)
    return mism


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    result = {"normal_sha256": sha(NORMAL), "cap_sha256": sha(CAP), "ref_sha256": sha(REF),
              "batches": BATCHES, "sessions": SESSIONS, "correctness": {}, "timing": {},
              "cap": {}, "verdict": {}}

    # Correctness: W=1 vs W=2 vs pinned trace reference on all 224 graphs.
    merged = {}
    for label, exe, workers in (("w1", NORMAL, 1), ("w2", NORMAL, 2), ("ref", REF, 1)):
        acc = {"graphs": {}, "proofs": [], "trace": {}, "retries": [], "faults": 0,
               "fallbacks": 0, "rc": 0}
        for first, count in BATCHES:
            run_res = run(exe, first, count, "correct-%s-%d" % (label, first), workers,
                          {"X10_SURVIVOR_DIGEST": "1", "X10_PADDING_TRACE": "1",
                           "X10_FORCE_PADDING": "0"}, pass_workers=(label != "ref"))
            for key in ("graphs", "trace"):
                acc[key].update(run_res[key])
            acc["proofs"] += run_res["proofs"]
            acc["retries"] += run_res["retries"]
            acc["faults"] += run_res["faults"]
            acc["fallbacks"] += run_res["fallbacks"]
            acc["rc"] = max(acc["rc"], run_res["rc"])
        acc["proofs"].sort()
        merged[label] = acc
    w1, w2, ref = merged["w1"], merged["w2"], merged["ref"]
    result["correctness"] = {
        "w1_vs_w2_mismatches": compare_parity(w1, w2),
        "w1_vs_ref_mismatches": compare_parity(w1, ref),
        "w1_proofs_equal_w2": w1["proofs"] == w2["proofs"],
        "w1_proofs_equal_ref": w1["proofs"] == ref["proofs"],
        "w1_faults": w1["faults"], "w1_fallbacks": w1["fallbacks"], "w1_retries": w1["retries"],
        "w2_faults": w2["faults"], "w2_fallbacks": w2["fallbacks"], "w2_retries": w2["retries"],
        "w1_rc": w1["rc"], "w2_rc": w2["rc"], "ref_rc": ref["rc"],
        "proofs": len(w1["proofs"]),
    }

    # Timing: two sessions per worker count over the 224-graph population.
    timing_runs = []
    for workers in (1, 2):
        for session in range(SESSIONS):
            for first, count in BATCHES:
                res = run(NORMAL, first, count, "timing-w%d-s%d-b%d" % (workers, session, first), workers)
                res["session"] = session
                timing_runs.append(res)
                print("TIMING w%d s%d b%d rc %d complete %.3f steady %s drain %s stalls %s" %
                      (workers, session, first, res["rc"], res["complete_gps"],
                       res["steady_gps"], res["drain_excluded_steady_gps"],
                       res["relay"].get("stalls")), flush=True)
    result["timing"]["runs"] = [{k: r[k] for k in
                                 ("tag", "workers", "session", "first", "count", "rc", "seconds",
                                  "complete_gps", "steady_gps", "drain_excluded_steady_gps",
                                  "faults", "fallbacks", "search_over_trim", "relay",
                                  "trim_s_median", "search_s_median", "total_s_median",
                                  "telemetry", "binary_sha256")} for r in timing_runs]
    result["timing"]["aggregate"] = {
        str(w): aggregate([r for r in timing_runs if r["workers"] == w]) for w in (1, 2)}
    a1 = result["timing"]["aggregate"]["1"]
    a2 = result["timing"]["aggregate"]["2"]
    result["timing"]["delta_pct"] = {
        "complete": (a2["complete_gps"] / a1["complete_gps"] - 1) * 100 if a1["complete_gps"] else None,
        "steady": (a2["steady_gps"] / a1["steady_gps"] - 1) * 100 if a1["steady_gps"] else None,
        "drain_excluded_steady": ((a2["drain_excluded_steady_gps"] / a1["drain_excluded_steady_gps"] - 1) * 100
                                  if a1["drain_excluded_steady_gps"] else None),
    }

    # Forced capacity at W=2 on known nonces; compare proofs to W=1 normal.
    cap_runs = {}
    for nonce in (0, 41, 73, 75, 222):
        c = run(CAP, nonce, 1, "cap-w2-%d" % nonce, 2,
                {"X10_PADDING_TRACE": "1", "X10_SURVIVOR_DIGEST": "1", "X10_FORCE_PADDING": "0"})
        r = run(NORMAL, nonce, 1, "cap-ref-w1-%d" % nonce, 1,
                {"X10_PADDING_TRACE": "1", "X10_SURVIVOR_DIGEST": "1", "X10_FORCE_PADDING": "0"})
        cap_runs[str(nonce)] = {
            "cap_rc": c["rc"], "ref_rc": r["rc"], "retries": c["retries"],
            "fallback": any(g["fallback_s"] > 0 for g in c["graphs"].values()),
            "proofs_equal": c["proofs"] == r["proofs"],
            "cap_proofs": len(c["proofs"]), "ref_proofs": len(r["proofs"]),
        }
    result["cap"] = {"nonces": cap_runs,
                     "passed": all(v["cap_rc"] == 0 and v["fallback"] and v["proofs_equal"]
                                   and any(f == 16 for _, f in v["retries"])
                                   for v in cap_runs.values())}

    c = result["correctness"]
    result["verdict"] = {
        "exact_224_w1_vs_w2": not c["w1_vs_w2_mismatches"] and c["w1_proofs_equal_w2"],
        "exact_224_w1_vs_ref": not c["w1_vs_ref_mismatches"] and c["w1_proofs_equal_ref"],
        "zero_faults_retries": (c["w1_faults"] == 0 and c["w2_faults"] == 0
                                and not c["w1_retries"] and not c["w2_retries"]),
        "cap_exact": result["cap"]["passed"],
        "peak_vram_ok": all((a["peak_mem_mib"] or 0) <= 12 * 1024
                            for a in result["timing"]["aggregate"].values()),
    }
    result["verdict"]["relay_qualification_pass"] = all(result["verdict"].values())
    with open(OUT / "relay-qualify.json", "w", encoding="utf-8") as f:
        f.write(json.dumps(result, indent=2, sort_keys=True))
    print(json.dumps(result["verdict"], indent=2, sort_keys=True))
    return 0 if result["verdict"]["relay_qualification_pass"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
