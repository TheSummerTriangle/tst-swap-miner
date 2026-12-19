#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Write sorted SHA256SUMS for a release output directory (self-excluding)."""
import hashlib
import sys
from pathlib import Path


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    directory = Path(sys.argv[1])
    names = sorted(p.name for p in directory.iterdir()
                   if p.is_file() and p.name != "SHA256SUMS")
    (directory / "SHA256SUMS").write_text(
        "".join("%s  %s\n" % (sha(directory / name), name) for name in names),
        encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
