#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Deterministically repack an already-extracted corresponding-source tree.

Used by archive-only builds: the extracted tree already carries MANIFEST.json,
SHA256SUMS and file modes, so no Git repository or network access is needed.
"""
import argparse
import json
import sys
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import distribution_archive as da  # noqa: E402


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--extracted-root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args(argv)
    root = args.extracted_root.resolve()
    manifest = json.loads((root / "MANIFEST.json").read_text(encoding="utf-8"))
    entries = {}
    for name, rec in manifest["files"].items():
        try:
            canonical = da.canonical_archive_path(name)
            mode = da.parse_mode(rec["mode"], "manifest mode for %s" % name)
        except ValueError as exc:
            raise SystemExit(str(exc))
        if canonical != name:
            raise SystemExit("non-canonical source archive member: %s" % name)
        entries[name] = {"data": (root / name).read_bytes(), "mode": mode}
    entries["MANIFEST.json"] = {"data": (root / "MANIFEST.json").read_bytes(), "mode": 0o644}
    entries["SHA256SUMS"] = {"data": (root / "SHA256SUMS").read_bytes(), "mode": 0o644}
    digest = da.deterministic_tar_zst(args.output, entries, manifest["source_date_epoch"])
    print("%s  %s" % (digest, args.output))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
