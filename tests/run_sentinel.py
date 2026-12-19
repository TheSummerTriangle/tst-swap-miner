#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run a Sentinel CTest gate and emit machine-readable evidence.

Example:
  python3 tests/run_sentinel.py --source . --build build-sentinel \
      --name linux-cpu-release --json docs/receipts/.../release-results.json

The JSON contains source identity, environment, exact command, per-test status
and a summary. It never records credentials, pool payloads or private logs.
"""
import argparse
import datetime
import json
import platform
import re
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path


def command_output(args):
    try:
        result = subprocess.run(args, capture_output=True, text=True, timeout=30)
        return result.stdout.strip().splitlines()[0] if result.stdout.strip() else "unknown"
    except Exception:
        return "unknown"


def source_identity(source):
    sha = command_output(["git", "-C", str(source), "rev-parse", "HEAD"])
    branch = command_output(["git", "-C", str(source), "rev-parse", "--abbrev-ref", "HEAD"])
    status = subprocess.run(["git", "-C", str(source), "status", "--porcelain"],
                            capture_output=True, text=True)
    dirty = bool(status.stdout.strip())
    return sha, branch, dirty


def parse_junit(path):
    tree = ET.parse(path)
    tests = []
    for case in tree.iter("testcase"):
        status = "PASS"
        detail = ""
        for child in case:
            if child.tag in {"failure", "error"}:
                status = "FAIL"
                detail = (child.get("message") or child.text or "").strip()
            elif child.tag == "skipped":
                status = "SKIPPED"
                detail = (child.get("message") or child.text or "").strip()
        tests.append({
            "name": case.get("name", ""),
            "classname": case.get("classname", ""),
            "status": status,
            "seconds": round(float(case.get("time", "0") or 0), 3),
            "detail": detail[:500],
        })
    return tests


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--source", default=".")
    parser.add_argument("--build", required=True)
    parser.add_argument("--name", default="sentinel")
    parser.add_argument("--label", default="")
    parser.add_argument("--json", required=True)
    parser.add_argument("--timeout", type=int, default=300)
    args = parser.parse_args()

    source = Path(args.source).resolve()
    build = Path(args.build).resolve()
    sha, branch, dirty = source_identity(source)

    with tempfile.TemporaryDirectory(prefix="tst-sentinel-junit-") as temporary:
        junit = Path(temporary) / "results.xml"
        command = ["ctest", "--test-dir", args.build, "--output-on-failure",
                   "--timeout", str(args.timeout), "--output-junit", str(junit)]
        if args.label:
            command += ["-L", args.label]
        completed = subprocess.run(command, capture_output=True, text=True)
        tests = parse_junit(junit) if junit.exists() else []

    summary = {status: sum(1 for test in tests if test["status"] == status)
               for status in ("PASS", "FAIL", "SKIPPED")}
    record = {
        "schema_version": 1,
        "campaign": "SNT-001 Project Sentinel",
        "name": args.name,
        "generated_unix": int(datetime.datetime.now(datetime.timezone.utc).timestamp()),
        "generated_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
        "source": {"sha": sha, "branch": branch, "dirty": dirty, "path": args.source},
        "environment": {
            "platform": platform.platform(),
            "system": platform.system(),
            "machine": platform.machine(),
            "python": sys.version.split()[0],
            "cmake": command_output(["cmake", "--version"]),
            "compiler": command_output(["c++", "--version"]),
        },
        "build": args.build,
        "command": " ".join(command),
        "exit_code": completed.returncode,
        "ctest_stdout_tail": completed.stdout[-4000:],
        "summary": summary,
        "tests": tests,
        "blocked": [
            "native Windows runtime qualification (no Windows host in this run)",
            "CUDA/GPU execution (TST_ENABLE_CUDA=OFF by design)",
            "final 2.3 package hashes (no release archive was built)",
            "public/controlled pool qualification (loopback simulation only)",
        ],
    }
    destination = Path(args.json)
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_text(json.dumps(record, indent=2, sort_keys=True) + "\n")
    print(f"{args.name}: {summary} -> {destination}")
    return completed.returncode


if __name__ == "__main__":
    raise SystemExit(main())
