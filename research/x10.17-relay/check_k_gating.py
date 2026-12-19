#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""K' gating check: every K20 hand-off change must be an `#if X10_K_HANDOFF`
block, so that with the macro undefined (an undefined identifier is 0 in #if;
the D build never defines it) each source reduces exactly to its base text.

usage: check_k_gating.py BASE NEW [BASE NEW ...]
       e.g. BASE = `git show d008f7d:research/x10.17-relay/cuda/swap_sm86.relay.cu`
Exit 0 only if every pair reduces byte-identically."""
import re
import sys

IF_K = re.compile(r"^\s*#\s*if\s+X10_K_HANDOFF\s*$")
IF_ANY = re.compile(r"^\s*#\s*(if|ifdef|ifndef)\b")
ELIF = re.compile(r"^\s*#\s*elif\b")
ELSE = re.compile(r"^\s*#\s*else\b")
ENDIF = re.compile(r"^\s*#\s*endif\b")
DIRECTIVE = re.compile(r"^\s*#")


def reduce_k0(lines, name):
    out, stack = [], []  # stack entries: ["K", branch_included] or ["O", None]

    def included():
        return all(entry[1] for entry in stack if entry[0] == "K")

    for n, line in enumerate(lines, 1):
        bare = line.rstrip("\r\n")
        if "X10_K_HANDOFF" in bare and DIRECTIVE.match(bare) and not IF_K.match(bare):
            raise SystemExit("%s:%d: X10_K_HANDOFF used outside a plain '#if X10_K_HANDOFF'" % (name, n))
        if IF_K.match(bare):
            stack.append(["K", False])  # macro 0: the #if branch is dropped
            continue
        if IF_ANY.match(bare):
            stack.append(["O", None])
        elif ELIF.match(bare):
            if stack and stack[-1][0] == "K":
                raise SystemExit("%s:%d: #elif inside an X10_K_HANDOFF block" % (name, n))
        elif ELSE.match(bare):
            if stack and stack[-1][0] == "K":
                stack[-1][1] = True  # the #else branch is the D text
                continue
        elif ENDIF.match(bare):
            if not stack:
                raise SystemExit("%s:%d: unbalanced #endif" % (name, n))
            if stack.pop()[0] == "K":
                continue
        if included():
            out.append(line)
    if stack:
        raise SystemExit("%s: unterminated conditional" % name)
    return out


def main(argv):
    if len(argv) < 3 or len(argv) % 2 == 0:
        print(__doc__)
        return 2
    ok = True
    for base_path, new_path in zip(argv[1::2], argv[2::2]):
        base = open(base_path, encoding="utf-8").read().splitlines(keepends=True)
        new = open(new_path, encoding="utf-8").read().splitlines(keepends=True)
        reduced = reduce_k0(new, new_path)
        blocks = sum(1 for line in new if IF_K.match(line.rstrip("\r\n")))
        same = reduced == base
        if not same:
            for i, (a, b) in enumerate(zip(reduced, base)):
                if a != b:
                    print("%s: first difference at reduced line %d:\n  new : %r\n  base: %r" % (new_path, i + 1, a, b))
                    break
            else:
                print("%s: length differs (%d vs %d lines)" % (new_path, len(reduced), len(base)))
        print("%-40s K-blocks=%-3d reduced=%d lines base=%d lines %s" % (
            new_path.split("/")[-1], blocks, len(reduced), len(base), "IDENTICAL" if same else "DIFFERENT"))
        ok &= same
    print("k-gating", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
