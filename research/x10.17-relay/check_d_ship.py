#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""D-ship check. D (X10_K_HANDOFF undefined) is no longer byte-identical to
d008f7d: the supervisor turned the edge/node-cap guard on and asked for the
tail-copy race fix (2026-12-11). This check proves that D's source differs from
d008f7d by exactly the reviewed D-SHIP.patch and by nothing else, and that every
K' change is still an `#if X10_K_HANDOFF` block (check_k_gating.reduce_k0).

usage: check_d_ship.py [--write] [--base-dir DIR] [--src-dir DIR]
  default: d008f7d blobs from git, sources from this directory
  --base-dir DIR  d008f7d swap_sm86.relay.cu and mean_c29.relay.cu (flat), no git needed
  --src-dir DIR   the sources to check (flat), e.g. a staged copy
  --patch FILE    the reviewed patch (default D-SHIP.patch beside this script)
  --write         regenerates D-SHIP.patch from the sources (for the author only)"""
import difflib
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))  # embeddable Python omits the script dir
from check_k_gating import reduce_k0  # noqa: E402

BASE = "d008f7d"
FILES = ["cuda/swap_sm86.relay.cu", "cuda/mean_c29.relay.cu"]
HERE = Path(__file__).resolve().parent
PATCH = HERE / "D-SHIP.patch"


def git_show(rev, rel):
    top = subprocess.run(["git", "rev-parse", "--show-prefix"], cwd=HERE, capture_output=True,
                         text=True, check=True).stdout.strip()
    return subprocess.run(["git", "show", "%s:%s%s" % (rev, top, rel)], cwd=HERE, capture_output=True,
                          text=True, check=True).stdout.splitlines(keepends=True)


def opt(argv, name):
    return Path(argv[argv.index(name) + 1]) if name in argv else None


def d_patch(base_dir=None, src_dir=None):
    out = []
    for rel in FILES:
        name = Path(rel).name
        if base_dir:
            base = (base_dir / name).read_text(encoding="utf-8").splitlines(keepends=True)
        else:
            base = git_show(BASE, rel)
        src = (src_dir / name) if src_dir else (HERE / rel)
        new = src.read_text(encoding="utf-8").splitlines(keepends=True)
        reduced = reduce_k0(new, rel)
        out += difflib.unified_diff(base, reduced, "a/" + rel, "b/" + rel, n=3)
    return "".join(out)


def main(argv):
    patch = d_patch(opt(argv, "--base-dir"), opt(argv, "--src-dir"))
    if "--write" in argv:
        PATCH.write_text(patch, encoding="utf-8")
        print("wrote", PATCH.name, len(patch.splitlines()), "lines")
        return 0
    patch_file = opt(argv, "--patch") or PATCH
    same = patch_file.read_text(encoding="utf-8") == patch
    print("D source = %s + D-SHIP.patch: %s" % (BASE, "PASS" if same else "FAIL"))
    return 0 if same else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
