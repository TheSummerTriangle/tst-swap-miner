#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
import sys
sys.dont_write_bytecode = True
"""Sanitized public-documentation export and actual-archive privacy scan."""
import hashlib
import re

DOC_SUFFIXES = (".md", ".txt", ".rst", ".html", ".json")
PLACEHOLDERS = {
    "wallet", "worker", "login", "user", "name", "address", "host:port", "x",
    "example", "placeholder", "qualification", "pool", "stratum",
}

REPLACEMENTS = [
    (re.compile(r"\b(?:10\.(?:\d{1,3}\.){2}\d{1,3}|192\.168\.\d{1,3}\.\d{1,3}|172\.(?:1[6-9]|2\d|3[01])\.\d{1,3}\.\d{1,3})\b"),
     "<redacted-private-endpoint>"),
    (re.compile(r"[A-Za-z]:\\Users\\[^\\\s\"']+"), "<redacted-user-path>"),
    (re.compile(r"/home/(?!<redacted>)[A-Za-z0-9._-]+/"), "/home/<redacted>/"),
    (re.compile(r"TST-Evidence(?:/[^\s`\"'\)]*)?(?:/)?|TST-Research(?:/[^\s`\"'\)]*)?(?:/)?"),
     "<private-evidence-store>"),
    (re.compile(r"(?i)\b(?:atlas|polaris|codex-dev|codex-windows)\b"), "<redacted-host>"),
]

CLI_CRED = re.compile(r"(--(?:login|pass)\s+)([A-Za-z0-9._-]{4,})")


def _replace_cred(match):
    value = match.group(2)
    if value.lower() in PLACEHOLDERS or value.startswith("<"):
        return match.group(0)
    return match.group(1) + "<redacted-credential>"


def is_documentation(rel):
    lower = rel.lower()
    base = lower.rsplit("/", 1)[-1]
    return lower.endswith(DOC_SUFFIXES) or base in ("readme", "notice", "agents.md")


def sanitize_document(rel, data):
    if not is_documentation(rel):
        return data
    text = data.decode("utf-8", errors="surrogateescape")
    for pattern, replacement in REPLACEMENTS:
        text = pattern.sub(replacement, text)
    text = CLI_CRED.sub(_replace_cred, text)
    return text.encode("utf-8", errors="surrogateescape")


SCAN_PATTERNS = [
    ("credential_private_key", "Critical", re.compile(r"-----BEGIN [A-Z ]*PRIVATE KEY-----")),
    ("credential_github_token", "Critical",
     re.compile(r"\b(?:gh[pousr]_[A-Za-z0-9]{20,}|github_pat_[A-Za-z0-9_]{20,})\b")),
    ("credential_aws_key", "Critical", re.compile(r"\bAKIA[0-9A-Z]{16}\b")),
    ("private_ipv4", "High",
     re.compile(r"\b(?:10\.(?:\d{1,3}\.){2}\d{1,3}|192\.168\.\d{1,3}\.\d{1,3}|172\.(?:1[6-9]|2\d|3[01])\.\d{1,3}\.\d{1,3})\b")),
    ("personal_path_linux", "High", re.compile(r"/home/[A-Za-z0-9._-]+/")),
    ("personal_path_windows", "High", re.compile(r"[A-Za-z]:\\Users\\")),
    ("evidence_store_reference", "High",
     re.compile(r"(?:TST-Evidence|TST-Research)")),
    ("cli_credential_argument", "Medium",
     re.compile(r"--(?:login|pass)\s+([A-Za-z0-9._-]{4,})")),
    ("internal_host_alias", "Medium",
     re.compile(r"(?i)\b(?:atlas|polaris|codex-dev|codex-windows)\b")),
]


def scan_tree(root):
    from pathlib import Path
    root = Path(root)
    findings = []
    for path in sorted(root.rglob("*")):
        if path.is_symlink():
            findings.append({"category": "symlink", "severity": "High",
                             "location": path.relative_to(root).as_posix()})
            continue
        if not path.is_file():
            continue
        data = path.read_bytes()
        if b"\x00" in data[:8192]:
            continue
        rel = path.relative_to(root).as_posix()
        if rel.endswith(("tools/privacy_export.py", "tools/privacy_audit.py")):
            continue
        text = data.decode("utf-8", errors="ignore")
        synthetic = "/tests/" in "/" + rel or rel.startswith("tests/")
        for number, line in enumerate(text.splitlines(), 1):
            for category, severity, pattern in SCAN_PATTERNS:
                for match in pattern.finditer(line):
                    value = match.group(0)
                    if category == "cli_credential_argument":
                        arg = match.group(1)
                        if arg.lower() in PLACEHOLDERS:
                            continue
                    if synthetic and category in {
                        "private_ipv4", "personal_path_linux", "personal_path_windows",
                        "evidence_store_reference", "cli_credential_argument",
                        "internal_host_alias",
                    }:
                        continue
                    findings.append({
                        "category": category,
                        "severity": severity,
                        "location": rel,
                        "line": number,
                        "sha256": hashlib.sha256(value.encode()).hexdigest()[:12],
                    })
    return findings
