#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Regression checks for tools/verify-release-features.py.

Usage: check_release_features.py <verify-release-features.py> <tst-cli binary>

* The tst-cli built from this revision must contain every CLI marker of every
  mandatory correction (catches a marker list that the code does not carry).
* Synthetic Linux (tar.zst) and Windows (zip) packages that carry all markers
  pass verification.
* A package whose binaries lack any one correction's markers fails and names
  that correction; a package missing a required binary fails.
CPU only; no CUDA build, no network, no package publication.
"""
import importlib.util
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from zipfile import ZipFile

checks = 0


def check(ok, why):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(why)


verifier_path = Path(sys.argv[1]).resolve()
cli_path = Path(sys.argv[2]).resolve()
spec = importlib.util.spec_from_file_location("verify_release_features", verifier_path)
verifier = importlib.util.module_from_spec(spec)
spec.loader.exec_module(verifier)

MANDATORY = {"MINER-REL-003", "MINER-REL-004R1", "MINER-THERMAL-001R1"}
check(MANDATORY <= set(verifier.FIX_MARKERS),
      f"mandatory corrections missing from verifier: {sorted(MANDATORY - set(verifier.FIX_MARKERS))}")
for fix, markers in verifier.FIX_MARKERS.items():
    check(len(markers) >= 2, f"{fix}: needs at least two independent markers")

cli = cli_path.read_bytes()
absent = [m.decode() for m in verifier.CLI_MARKERS if m not in cli]
check(not absent, f"built tst-cli lacks markers {absent}; marker list does not match the code")


def solver_blob(tag):
    return b"\0".join([b"synthetic-solver-" + tag] + list(verifier.SOLVER_MARKERS)) + b"\0"


def strip(data, markers):
    for marker in markers:
        data = data.replace(marker, b"#" * len(marker))
    return data


def complete_binaries():
    return {"tst-cli": cli, "tst-miner-12g": solver_blob(b"12g"), "tst-miner-8g": solver_blob(b"8g")}


def make_linux(directory, binaries):
    root = directory / "tst-swap-miner-linux-x86_64"
    (root / "bin").mkdir(parents=True)
    for name, data in binaries.items():
        (root / "bin" / name).write_bytes(data)
    (root / "README.txt").write_text("synthetic package\n")
    package = directory / "linux.tar.zst"
    subprocess.run(["tar", "--zstd", "-cf", str(package), "-C", str(directory), root.name],
                   check=True)
    return package


def make_windows(directory, binaries):
    directory.mkdir(parents=True, exist_ok=True)
    package = directory / "windows.zip"
    with ZipFile(package, "w") as archive:
        for name, data in binaries.items():
            archive.writestr(name + ".exe", data)
        archive.writestr("README.txt", "synthetic package\n")
    return package


def run(*args):
    result = subprocess.run([sys.executable, "-I", str(verifier_path), *map(str, args)],
                            capture_output=True, text=True)
    report = json.loads(result.stdout) if result.stdout.strip() else {}
    return result.returncode, report


def case(name, binaries):
    directory = Path(tempfile.mkdtemp(prefix=f"tst-features-{name}-"))
    try:
        return run("--linux-package", make_linux(directory / "l", binaries),
                   "--windows-package", make_windows(directory / "w", binaries))
    finally:
        shutil.rmtree(directory, ignore_errors=True)


# Complete packages pass on both platforms.
rc, report = case("complete", complete_binaries())
check(rc == 0 and report.get("ok") is True, f"complete packages failed verification: {report}")
check(set(report.get("fixes", {})) >= MANDATORY, f"report does not list corrections: {report}")

# Each correction is independently enforced in every binary.
for fix, markers in verifier.FIX_MARKERS.items():
    for target in ("tst-cli", "tst-miner-12g", "tst-miner-8g"):
        binaries = complete_binaries()
        binaries[target] = strip(binaries[target], markers)
        rc, report = case("missing", binaries)
        check(rc != 0 and report.get("ok") is False,
              f"package without {fix} in {target} passed verification")
        joined = " ".join(report.get("failures", []))
        check(fix in joined and target in joined,
              f"failure for missing {fix} in {target} does not name it: {joined}")
        for platform in ("linux", "windows"):
            record = report["packages"][platform]["binaries"][target]
            check(fix in record["missing_fixes"],
                  f"{platform}/{target}: missing_fixes does not record {fix}: {record}")

# An absent binary is a failure, not a silent skip.
for target in ("tst-cli", "tst-miner-12g", "tst-miner-8g"):
    binaries = complete_binaries()
    del binaries[target]
    rc, report = case("absent", binaries)
    check(rc != 0 and any(f"required binary {target} not found" in f
                          for f in report.get("failures", [])),
          f"package without {target} passed verification: {report}")

print(f"PASS: {checks} release feature-marker verification checks; CPU/synthetic packages only")
