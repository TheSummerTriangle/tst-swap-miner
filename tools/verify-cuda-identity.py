#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare release solver ELF fatbins and extracted SASS against qualified pins."""
import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
sys.dont_write_bytecode = True
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_DEFAULT = HERE.parents[0]


def sha_bytes(data):
    return hashlib.sha256(data).hexdigest()


def sha_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def elf_fatbin(exe):
    p = subprocess.run(["readelf", "-SW", str(exe)], capture_output=True, text=True)
    for line in p.stdout.splitlines():
        if ".nv_fatbin" in line or ".nv_fatb" in line:
            m = re.search(r"\]\s+(\S+)\s+\S+\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)", line)
            if not m:
                continue
            name, off, size = m.group(1), int(m.group(3), 16), int(m.group(4), 16)
            with open(exe, "rb") as f:
                f.seek(off)
                data = f.read(size)
            return {"name": name, "offset": off, "size": size, "sha256": sha_bytes(data)}
    return None


def extract_sass(cuobjdump, exe, arch_list):
    with tempfile.TemporaryDirectory(prefix="tst-sass-") as temporary:
        directory = Path(temporary)
        staged = directory / "miner"
        staged.write_bytes(Path(exe).read_bytes())
        completed = subprocess.run([str(cuobjdump), "-xelf", "all", staged.name],
                                   cwd=directory, capture_output=True, text=True)
        if completed.returncode:
            raise RuntimeError("cuobjdump extraction failed: " + completed.stderr)
        cubins = sorted(directory.glob("*.cubin"))
        result = {}
        for cubin in cubins:
            # names are <basename>.<index>.<arch>.cubin
            parts = cubin.name.split(".")
            arch = parts[-2]
            index = parts[-3]
            sass = subprocess.run([str(cuobjdump), "-sass", str(cubin)],
                                  capture_output=True)
            if sass.returncode:
                raise RuntimeError("cuobjdump -sass failed: " + sass.stderr.decode(errors="replace"))
            key = "%s%s" % (index, arch)
            result[key] = {"bytes": len(sass.stdout), "sha256": sha_bytes(sass.stdout),
                           "cubin_bytes": cubin.stat().st_size,
                           "cubin_sha256": sha_file(cubin)}
        return result


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reference", type=Path, required=True)
    parser.add_argument("--pool12", type=Path, required=True)
    parser.add_argument("--pool8", type=Path, required=True)
    parser.add_argument("--cuobjdump", type=Path, default=Path("/usr/local/cuda/bin/cuobjdump"))
    parser.add_argument("--qualification", type=Path,
                        default=REPO_DEFAULT / "research/x10.17-relay/LINUX-QUALIFICATION.json")
    parser.add_argument("--sass-compare", type=Path,
                        default=REPO_DEFAULT / "research/x10.17-relay/LINUX-SASS-COMPARE.json")
    parser.add_argument("--json-out", type=Path)
    args = parser.parse_args(argv)
    qual = json.loads(args.qualification.read_text(encoding="utf-8"))
    compare = json.loads(args.sass_compare.read_text(encoding="utf-8"))
    builds = {"reference": (args.reference, "ref", "reference", "track-a-reference"),
              "pool12": (args.pool12, "12g", "pool12", "tst-miner-12g"),
              "pool8": (args.pool8, "8g", "pool8", "tst-miner-8g")}
    report = {"schema_version": 2, "fatbin": {}, "sass": {}, "matches": {},
              "executables": {}, "expected": {"fatbin": {}, "sass": {}}, "ok": True}
    for name, (path, compare_key, qual_key, package_name) in builds.items():
        exe_path = Path(path)
        if not exe_path.is_file():
            raise SystemExit("missing executable for CUDA identity: %s" % exe_path)
        fat = elf_fatbin(path)
        expected_fat = qual["build_identities"]["nv_fatbin"][qual_key]
        fat_ok = bool(fat and fat["sha256"] == expected_fat["sha256"]
                      and fat["size"] == expected_fat["bytes"])
        images = extract_sass(args.cuobjdump, path, compare_key)
        expected = compare[compare_key]["linux"]
        image_ok = set(images) == set(expected)
        for key, want in expected.items():
            got = images.get(key)
            if not got or got["sha256"] != want["sha256"] or got["bytes"] != want["bytes"]:
                image_ok = False
        report["fatbin"][name] = {"sha256": fat["sha256"] if fat else None,
                                  "bytes": fat["size"] if fat else None,
                                  "ok": fat_ok}
        report["sass"][name] = images
        report["matches"][name] = {"fatbin": fat_ok, "sass": image_ok}
        report["executables"][name] = {"name": package_name,
                                       "sha256": sha_file(path),
                                       "bytes": exe_path.stat().st_size}
        report["expected"]["fatbin"][name] = expected_fat
        report["expected"]["sass"][name] = expected
        report["ok"] &= fat_ok and image_ok
    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n")
    print(json.dumps(report, indent=2, sort_keys=True))
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
