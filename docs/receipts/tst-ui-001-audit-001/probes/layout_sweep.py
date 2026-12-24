# SPDX-License-Identifier: GPL-3.0-or-later
# Audit probe (TST-UI-001-AUDIT-001): width-overflow / ASCII-purity sweep of both consoles.
import itertools, pathlib, re, subprocess, sys, unicodedata

miner = sys.argv[1]
mp = sys.argv[2]
fixture = sys.argv[3]
ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")

def vw(s):
    n = 0
    for ch in s:
        if unicodedata.combining(ch): continue
        n += 2 if unicodedata.east_asian_width(ch) in "WF" else 1
    return n

def run(cmd, env=None):
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=30, env=env)
    return r.stdout + (r.stderr if r.returncode else "")

problems = []
checked = 0
def audit(label, text, width, ascii_mode):
    global checked
    plain = ANSI.sub("", text)
    for i, line in enumerate(plain.split("\n"), 1):
        checked += 1
        if vw(line) > width:
            problems.append(f"OVERFLOW {label} w={width} line{i} {vw(line)}>{width}: {line[:70]!r}")
        if ascii_mode and any(ord(c) > 127 for c in line):
            problems.append(f"NON-ASCII {label} w={width} line{i}: {line[:70]!r}")

WIDTHS = (20, 24, 30, 40, 48, 60, 72, 79, 80, 100, 120, 160)
import os
for width in WIDTHS:
    for ascii_mode in (False, True):
        env = dict(os.environ); env.pop("NO_COLOR", None)
        if ascii_mode: env["TST_PREVIEW_ASCII"] = "1"
        for kind in ("summary", "multi-summary", "compact-summary", "multi-compact-summary",
                     "thermal-summary", "missing-summary", "partial-multi-summary"):
            out = run([miner, "--preview", kind, str(width)] + (["2"] if "multi" in kind else []), env)
            audit(f"miner:{kind}", out, width, ascii_mode)
        for key in "HEGSNT":
            for scen in ("single", "multi", "single-compact", "multi-compact", "missing", "partial", "thermal"):
                cmd = [miner, "--preview-panel", key, str(width), scen] + (["ascii"] if ascii_mode else [])
                audit(f"miner-panel:{key}:{scen}", run(cmd), width, ascii_mode)
        for panel in "HSBNP?":
            for detail in ([], ["--detailed"]):
                cmd = [mp, "--snapshot", fixture, "--panel", panel, "--width", str(width),
                       "--color", "always", "--no-preferences"] + detail
                cmd += ["--ascii", "always"] if ascii_mode else ["--unicode", "always"]
                audit(f"mp-panel:{panel}{':d' if detail else ''}", run(cmd), width, ascii_mode)
print(f"lines checked: {checked}; problems: {len(problems)}")
from collections import defaultdict
by=defaultdict(set)
for p in problems:
    m=re.match(r"(OVERFLOW|NON-ASCII) (\S+) w=(\d+)",p)
    by[(m[1],m[2].split(':')[0])].add(int(m[3]))
for k,v in sorted(by.items()): print("WIDTHS",k,sorted(v))
seen = set()
for p in problems:
    key = re.sub(r" w=\d+ line\d+.*", "", p)
    if key in seen: continue
    seen.add(key); print(p)
print("distinct problem groups:", len(seen))
