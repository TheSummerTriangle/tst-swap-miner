#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Sanitized public-history privacy audit for DIST-001.

Findings never contain the matched sensitive value: only category, severity,
location, count and a truncated SHA-256 fingerprint of the value are reported.
Synthetic test fixtures are still recorded but classified separately.
"""
import argparse
import hashlib
import json
import re
import subprocess
import sys
from collections import Counter, defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_DEFAULT = HERE.parents[0]

PATTERNS = [
    ("credential_private_key", "Critical",
     re.compile(r"-----BEGIN [A-Z ]*PRIVATE KEY-----")),
    ("credential_github_token", "Critical",
     re.compile(r"\b(?:gh[pousr]_[A-Za-z0-9]{20,}|github_pat_[A-Za-z0-9_]{20,})\b")),
    ("credential_aws_key", "Critical", re.compile(r"\bAKIA[0-9A-Z]{16}\b")),
    ("credential_assignment", "High",
     re.compile(r"(?i)(?:password|passwd|secret|api[_-]?key|access[_-]?token)\s*[:=]\s*[\"'][^\"']{8,}[\"']")),
    ("private_ipv4", "High",
     re.compile(r"\b(?:10\.(?:\d{1,3}\.){2}\d{1,3}|192\.168\.\d{1,3}\.\d{1,3}|172\.(?:1[6-9]|2\d|3[01])\.\d{1,3}\.\d{1,3})\b")),
    ("personal_path_linux", "High", re.compile(r"/home/[A-Za-z0-9._-]+/")),
    ("personal_path_windows", "High", re.compile(r"[A-Za-z]:\\Users\\[^\\\s\"']+")),
    ("evidence_store_reference", "High",
     re.compile(r"(?:TST-Evidence|TST-Research|/home/[A-Za-z0-9._-]+/(?:Projects|build|TST))")),
    ("gpu_uuid", "High", re.compile(r"\bGPU-[0-9A-Fa-f]{8}-[0-9A-Fa-f-]{27,}\b")),
    ("cli_wallet_worker_argument", "Medium",
     re.compile(r"--(?:login|pass)\s+([A-Za-z0-9._-]{6,})")),
    ("internal_host_alias", "Medium",
     re.compile(r"(?i)\b(?:atlas|polaris|codex-dev|codex-windows)\b")),
    ("localhost_or_loopback", "Informational",
     re.compile(r"\b(?:127\.0\.0\.1|localhost)\b")),
]


def sha_value(value):
    return hashlib.sha256(value.encode("utf-8", errors="replace")).hexdigest()[:12]


def is_binary(data):
    return b"\x00" in data[:8192]


PLACEHOLDER_RE = re.compile(r"(?i)test-only|canary|example|placeholder|wallet|worker|login|user|name|address|host:port|<[^>]+>")


def classify(category, severity, value, path):
    if category == "cli_wallet_worker_argument":
        arg = value.split(None, 1)[1] if " " in value else value
        if PLACEHOLDER_RE.search(arg):
            return "Low", "placeholder-example"
    if category == "credential_assignment" and PLACEHOLDER_RE.search(value):
        return "Low", "synthetic-placeholder-default"
    if path and path.startswith("tests/"):
        return "Low", "synthetic-test-fixture"
    return severity, None


def scan_text(text, location, findings, context_path=None):
    for number, line in enumerate(text.splitlines(), 1):
        for category, severity, pattern in PATTERNS:
            for match in pattern.finditer(line):
                value = match.group(0)
                sev, context = classify(category, severity, value, context_path)
                record = {
                    "category": category,
                    "severity": sev,
                    "location": location,
                    "line": number,
                    "value_fingerprint": sha_value(value),
                }
                if context:
                    record["context"] = context
                findings[category].append(record)


def audit_head(repo, findings, binaries):
    tracked = subprocess.run(["git", "-C", str(repo), "ls-files", "-z"],
                             capture_output=True, check=True).stdout.split(b"\0")
    for raw in tracked:
        if not raw:
            continue
        rel = raw.decode("utf-8")
        path = Path(repo) / rel
        if not path.is_file():
            continue
        data = path.read_bytes()
        if is_binary(data):
            binaries.append({"path": rel, "bytes": len(data), "source": "HEAD",
                             "classification": "intentional-evidence-image"
                             if rel.startswith("docs/receipts/") and rel.endswith(".png")
                             else "review-unexpected-binary"})
            continue
        try:
            text = data.decode("utf-8")
        except UnicodeDecodeError:
            text = data.decode("latin-1")
        scan_text(text, rel, findings, rel)


def audit_history(repo, findings):
    proc = subprocess.run(
        ["git", "-C", str(repo), "log", "--all", "--format=COMMIT %H", "-p", "--no-renames",
         "--unified=0", "--no-ext-diff"],
        capture_output=True, text=True, errors="replace")
    if proc.returncode:
        return {"status": "error", "detail": proc.stderr[:200]}
    commit = None
    path = None
    for line in proc.stdout.splitlines():
        if line.startswith("COMMIT "):
            commit = line.split(" ", 1)[1]
            continue
        if line.startswith("+++ "):
            target = line[4:].strip()
            path = target[2:] if target.startswith("b/") else target
            continue
        if line.startswith("+") and not line.startswith("+++"):
            content = line[1:]
            for category, severity, pattern in PATTERNS:
                for match in pattern.finditer(content):
                    sev, context = classify(category, severity, match.group(0), path or "")
                    record = {
                        "category": category,
                        "severity": sev,
                        "location": path or "unknown",
                        "commit": commit,
                        "value_fingerprint": sha_value(match.group(0)),
                    }
                    if context:
                        record["context"] = context
                    findings["history:" + category].append(record)
    return {"status": "scanned"}


def summarize(findings):
    summary = []
    for key, records in sorted(findings.items()):
        if not records:
            continue
        severities = Counter(r["severity"] for r in records)
        categories = Counter(r["category"] for r in records)
        samples = []
        seen = set()
        for r in records:
            marker = (r["category"], r["location"], r.get("commit"), r["value_fingerprint"])
            if marker in seen:
                continue
            seen.add(marker)
            samples.append({k: r[k] for k in ("category", "severity", "location", "line",
                                               "commit", "value_fingerprint", "context")
                            if k in r})
            if len(samples) >= 12:
                break
        summary.append({
            "group": key,
            "count": len(records),
            "severities": dict(severities),
            "categories": dict(categories),
            "sample_locations": samples,
        })
    return summary


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, default=REPO_DEFAULT)
    parser.add_argument("--json-out", type=Path)
    parser.add_argument("--no-history", action="store_true")
    args = parser.parse_args(argv)
    repo = args.repo.resolve()
    findings = defaultdict(list)
    binaries = []
    audit_head(repo, findings, binaries)
    history = {"status": "skipped"} if args.no_history else audit_history(repo, findings)
    result = {
        "schema_version": 1,
        "campaign": "DIST-001",
        "scope": "HEAD tracked tree plus all reachable public Git history",
        "sanitized": True,
        "history": history,
        "binary_files": binaries,
        "summary": summarize(findings),
    }
    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(result, indent=2, sort_keys=True) + "\n")
    print(json.dumps(result, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
