#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""V2 solution-limit check. Proves that the limit fix changes exactly what the
reviewed V2-LIMIT.patch shows and nothing else:
  swap_sm86.relay.cu  = D-ship (tst-miner bf14a7b, 702cf299...e59d) + patch
  solver.v2limit.cpp  = V2 src/cuda/solver.cpp (rp-023 ws, 07b141e9...a2c9) + patch
Line endings are normalised (the ws source is CRLF); the build pins exact bytes.

usage: check_v2_limit.py --base-dir DIR [--src-dir DIR] [--patch FILE] [--write]
  --base-dir DIR  swap_sm86.relay.cu (D-ship) and solver.cpp (V2 ws), flat
  --src-dir DIR   swap_sm86.relay.cu and solver.v2limit.cpp to check, flat
                  (default: cuda/ and v2/ beside this script)
  --patch FILE    the reviewed patch (default V2-LIMIT.patch beside this script)
  --write         regenerates V2-LIMIT.patch (for the author only)"""
import difflib
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
PATCH = HERE / "V2-LIMIT.patch"
# (base name, source name, layout path in this directory, label in the patch)
FILES = [("swap_sm86.relay.cu", "swap_sm86.relay.cu", "cuda/swap_sm86.relay.cu",
          "research/x10.17-relay/cuda/swap_sm86.relay.cu"),
         ("solver.cpp", "solver.v2limit.cpp", "v2/solver.v2limit.cpp", "ws/src/cuda/solver.cpp")]


def opt(argv, name):
    return Path(argv[argv.index(name) + 1]) if name in argv else None


def lines(path):
    return [l + "\n" for l in path.read_bytes().decode("utf-8").replace("\r\n", "\n").split("\n")[:-1]]


def limit_patch(base_dir, src_dir=None):
    out = []
    for base, src, layout, label in FILES:
        new = (src_dir / src) if src_dir else (HERE / layout)
        out += difflib.unified_diff(lines(base_dir / base), lines(new), "a/" + label, "b/" + label, n=3)
    return "".join(out)


def main(argv):
    base_dir = opt(argv, "--base-dir")
    if base_dir is None:
        print(__doc__)
        return 2
    patch = limit_patch(base_dir, opt(argv, "--src-dir"))
    if "--write" in argv:
        PATCH.write_text(patch, encoding="utf-8", newline="\n")
        print("wrote", PATCH.name, len(patch.splitlines()), "lines")
        return 0
    want = (opt(argv, "--patch") or PATCH).read_bytes().decode("utf-8").replace("\r\n", "\n")
    ok = patch == want
    print("v2-limit check", "PASS" if ok else "FAIL", "(%d patch lines)" % len(want.splitlines()))
    if not ok:
        sys.stdout.writelines(difflib.unified_diff(want.splitlines(True), patch.splitlines(True),
                                                   "reviewed", "actual", n=1))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
