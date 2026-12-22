#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify required recovery and VRAM-protection markers in packaged binaries."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
from zipfile import ZipFile

# Mandatory reliability corrections and the literal markers that prove each one
# is compiled into the packaged binaries. Every marker is required in both
# solver binaries; tst-cli requires all but the solver-only recovery message.
# A package built from a revision without one of these corrections fails here
# and names the missing correction.
FIX_MARKERS = {
    "MINER-REL-003": (
        b"solver recovery exhausted",
        b"productive_health",
        b"recovery_required",
        b"recovery_failed",
        b"solver_health",
        b"sustained_solver_fallback",
        b"vram_protection",
        b"memory_junction_hot",
        b"solver_recovery",
    ),
    # Epoch-synchronized worker telemetry and pre-verification stale-candidate
    # rejection (Constellation runtime).
    "MINER-REL-004R1": (
        b"heartbeat_late_epoch_ignored",
        b"stale_job_generation",
    ),
    # Qualified VRAM authority (display-only telemetry never arms) and WSL2
    # driver-stack classification.
    "MINER-THERMAL-001R1": (
        b"memory_junction_display_only",
        b"unsupported_wsl2",
    ),
}
SOLVER_ONLY_MARKERS = (b"solver recovery exhausted",)
SOLVER_MARKERS = tuple(m for markers in FIX_MARKERS.values() for m in markers)
CLI_MARKERS = tuple(m for m in SOLVER_MARKERS if m not in SOLVER_ONLY_MARKERS)
FIX_OF_MARKER = {m: fix for fix, markers in FIX_MARKERS.items() for m in markers}
MARKERS = dict(
    **{"tst-miner-12g": SOLVER_MARKERS, "tst-miner-8g": SOLVER_MARKERS},
    **{"tst-cli": CLI_MARKERS},
)
BINARIES = tuple(MARKERS)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def read_linux(package):
    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp)
        result = subprocess.run(
            ["tar", "--zstd", "-xf", str(package), "-C", str(root)],
            capture_output=True, text=True,
        )
        if result.returncode:
            raise SystemExit("failed to extract Linux package: %s" %
                             (result.stderr.strip() or result.returncode))
        found = {}
        for path in sorted(root.rglob("*")):
            if path.is_file() and path.name in BINARIES and path.name not in found:
                found[path.name] = path.read_bytes()
        return found


def read_windows(package):
    with ZipFile(package) as archive:
        names = archive.namelist()
        found = {}
        for name in BINARIES:
            member = name + ".exe"
            if member in names:
                found[name] = archive.read(member)
        return found


def check(label, binaries):
    failures = []
    records = {}
    if not binaries:
        failures.append("%s: no required binaries found" % label)
    else:
        # Every shipped binary carries the corrections; an absent binary must
        # not silently skip verification.
        for name in BINARIES:
            if name not in binaries:
                failures.append("%s: required binary %s not found" % (label, name))
    for name, data in sorted(binaries.items()):
        markers = MARKERS.get(name)
        if markers is None:
            failures.append("%s: unexpected binary %s" % (label, name))
            continue
        absent = [m for m in markers if m not in data]
        missing = [m.decode() for m in absent]
        missing_fixes = sorted({FIX_OF_MARKER[m] for m in absent})
        records[name] = {"sha256": sha(data), "bytes": len(data), "missing": missing,
                         "missing_fixes": missing_fixes}
        if missing:
            failures.append("%s/%s missing markers: %s (corrections: %s)" % (
                label, name, ", ".join(missing), ", ".join(missing_fixes)))
    return records, failures


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--linux-package", type=Path)
    parser.add_argument("--windows-package", type=Path)
    parser.add_argument("--json", type=Path)
    args = parser.parse_args()
    if not args.linux_package and not args.windows_package:
        parser.error("provide --linux-package and/or --windows-package")

    report = {
        "markers": {name: [m.decode() for m in markers] for name, markers in MARKERS.items()},
        "fixes": {fix: [m.decode() for m in markers] for fix, markers in FIX_MARKERS.items()},
        "packages": {},
    }
    failures = []
    if args.linux_package:
        records, problems = check("linux", read_linux(args.linux_package))
        report["packages"]["linux"] = {"path": str(args.linux_package), "binaries": records}
        failures.extend(problems)
    if args.windows_package:
        records, problems = check("windows", read_windows(args.windows_package))
        report["packages"]["windows"] = {"path": str(args.windows_package), "binaries": records}
        failures.extend(problems)
    report["ok"] = not failures
    report["failures"] = failures
    if args.json:
        args.json.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    print(json.dumps(report, indent=2, sort_keys=True))
    if failures:
        raise SystemExit(1)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
