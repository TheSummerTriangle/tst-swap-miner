#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""S2 aliased-trim gating check: every change to the dship2 sources must be an
`#if X10_ALIAS_TRIM` block (optionally with an `#else` that holds the original
text), so that with the macro undefined (an undefined identifier is 0 in #if;
the dship2 build never defines it) each source reduces exactly to its base.

usage: check_alias_gating.py [--base-dir DIR] [--source-dir DIR] [--base REV] [--source-rev REV]
  The bundled offline mode reads swap_sm86.relay.cu and mean_c29.relay.cu from
  explicit directories (no Git access). Repository mode still accepts revisions.
Exit 0 only if both reduce byte-identically to their base text."""
import re
import subprocess
import sys
from pathlib import Path

MACRO = "X10_ALIAS_TRIM"
IF_M = re.compile(r"^\s*#\s*if\s+%s\s*$" % MACRO)
IF_ANY = re.compile(r"^\s*#\s*(if|ifdef|ifndef)\b")
ELIF = re.compile(r"^\s*#\s*elif\b")
ELSE = re.compile(r"^\s*#\s*else\b")
ENDIF = re.compile(r"^\s*#\s*endif\b")
DIRECTIVE = re.compile(r"^\s*#")
FILES = ["cuda/swap_sm86.relay.cu", "cuda/mean_c29.relay.cu"]
HERE = Path(__file__).resolve().parent


def reduce_off(lines, name):
    out, stack = [], []  # ["M", branch_included] or ["O", None]

    def included():
        return all(entry[1] for entry in stack if entry[0] == "M")

    for n, line in enumerate(lines, 1):
        bare = line.rstrip("\r\n")
        if MACRO in bare and DIRECTIVE.match(bare) and not IF_M.match(bare):
            raise SystemExit("%s:%d: %s used outside a plain '#if %s'" % (name, n, MACRO, MACRO))
        if IF_M.match(bare):
            stack.append(["M", False])  # macro 0: the #if branch is dropped
            continue
        if IF_ANY.match(bare):
            stack.append(["O", None])
        elif ELIF.match(bare):
            if stack and stack[-1][0] == "M":
                raise SystemExit("%s:%d: #elif inside an %s block" % (name, n, MACRO))
        elif ELSE.match(bare):
            if stack and stack[-1][0] == "M":
                stack[-1][1] = True  # the #else branch is the dship2 text
                continue
        elif ENDIF.match(bare):
            if not stack:
                raise SystemExit("%s:%d: unbalanced #endif" % (name, n))
            if stack.pop()[0] == "M":
                continue
        if included():
            out.append(line)
    if stack:
        raise SystemExit("%s: unterminated conditional" % name)
    return out


def git_show(rev, rel):
    top = subprocess.run(["git", "rev-parse", "--show-prefix"], cwd=HERE, capture_output=True,
                         text=True, check=True).stdout.strip()
    return subprocess.run(["git", "show", "%s:%s%s" % (rev, top, rel)], cwd=HERE, capture_output=True,
                          text=True, check=True).stdout.splitlines(keepends=True)


def read_bundle(directory, rel):
    path = Path(directory) / Path(rel).name
    return path.read_text(encoding="utf-8").splitlines(keepends=True)


def main(argv):
    rev = argv[argv.index("--base") + 1] if "--base" in argv else "origin/main"
    source_rev = argv[argv.index("--source-rev") + 1] if "--source-rev" in argv else None
    base_dir = argv[argv.index("--base-dir") + 1] if "--base-dir" in argv else None
    source_dir = argv[argv.index("--source-dir") + 1] if "--source-dir" in argv else None
    ok = True
    for rel in FILES:
        base = read_bundle(base_dir, rel) if base_dir else git_show(rev, rel)
        if source_dir:
            new = read_bundle(source_dir, rel)
        elif source_rev:
            new = git_show(source_rev, rel)
        else:
            new = (HERE / rel).read_text(encoding="utf-8").splitlines(keepends=True)
        reduced = reduce_off(new, rel)
        blocks = sum(1 for line in new if IF_M.match(line.rstrip("\r\n")))
        same = reduced == base
        if not same:
            for i, (a, b) in enumerate(zip(reduced, base)):
                if a != b:
                    print("%s: first difference at reduced line %d:\n  new : %r\n  base: %r" % (rel, i + 1, a, b))
                    break
            else:
                print("%s: length differs (%d vs %d lines)" % (rel, len(reduced), len(base)))
        print("%-28s alias-blocks=%-3d reduced=%d lines base(%s)=%d lines %s" % (
            Path(rel).name, blocks, len(reduced), rev, len(base), "IDENTICAL" if same else "DIFFERENT"))
        ok &= same
    print("alias-gating", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
