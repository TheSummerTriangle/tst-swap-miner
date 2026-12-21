# SPDX-License-Identifier: GPL-3.0-or-later
"""DIST-001 public distribution contracts: inventory, patches, archives, docs."""
import hashlib
import importlib.util
import json
from pathlib import Path
import re
import shutil
import sys
sys.dont_write_bytecode = True
import tempfile
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parents[1]
CHECKS = 0


def check(ok, why):
    global CHECKS
    CHECKS += 1
    if not ok:
        raise AssertionError(why)


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def load_module(name, relative):
    spec = importlib.util.spec_from_file_location(name, ROOT / relative)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def _sha256_hex(value):
    return isinstance(value, str) and len(value) == 64 and all(c in "0123456789abcdef" for c in value)


def test_inventory():
    path = ROOT / "docs/build-input-inventory.json"
    check(path.is_file(), "missing build-input inventory")
    data = json.loads(path.read_text(encoding="utf-8"))
    check(data.get("schema_version") == 1 and data.get("campaign") == "DIST-001",
          "inventory schema/campaign mismatch")
    entries = {entry["id"]: entry for entry in data.get("inputs", [])}
    check(len(entries) >= 15, "inventory has too few inputs")
    required_fields = ("id", "purpose", "origin", "version", "sha256", "license",
                       "redistribution_eligibility", "public_availability",
                       "required_for", "status")
    allowed_use = {"compilation", "verification", "corresponding_source",
                   "packaging", "historical_comparison"}
    allowed_archive_export = {"sanitized", "excluded"}
    for ident, entry in entries.items():
        for field in required_fields:
            check(field in entry and entry[field] not in (None, "", []),
                  "inventory %s missing %s" % (ident, field))
        check(set(entry["required_for"]) <= allowed_use,
              "inventory %s has unknown required_for" % ident)
        for file_record in entry.get("files", []):
            check("sha256" in file_record, "inventory %s file missing sha256" % ident)
            repo_path = file_record.get("repo_path")
            archive_export = file_record.get("archive_export")
            if archive_export is not None:
                check(archive_export in allowed_archive_export,
                      "inventory %s file has unknown archive_export: %s"
                      % (ident, archive_export))
                check(_sha256_hex(file_record.get("repo_sha256")),
                      "inventory %s archived file missing repo_sha256" % ident)
                check(isinstance(file_record.get("repo_bytes"), int)
                      and file_record["repo_bytes"] >= 0,
                      "inventory %s archived file missing repo_bytes" % ident)
                if archive_export == "sanitized":
                    check(repo_path, "inventory %s sanitized file missing repo_path" % ident)
                    local = ROOT / repo_path
                    check(local.is_file(), "inventory repo file missing: %s" % repo_path)
                    check(file_record["sha256"] == sha(local),
                          "inventory hash stale: %s" % repo_path)
                    check(file_record.get("bytes") == local.stat().st_size,
                          "inventory bytes stale: %s" % repo_path)
                else:
                    check(file_record["sha256"] == file_record["repo_sha256"]
                          and file_record.get("bytes") == file_record["repo_bytes"],
                          "inventory excluded file provenance mismatch: %s" % repo_path)
                    if repo_path:
                        check(not (ROOT / repo_path).exists(),
                              "inventory archive_excluded file unexpectedly present: %s"
                              % repo_path)
            elif repo_path:
                local = ROOT / repo_path
                check(local.is_file(), "inventory repo file missing: %s" % repo_path)
                check(file_record["sha256"] == sha(local),
                      "inventory hash stale: %s" % repo_path)
                if "bytes" in file_record:
                    check(file_record["bytes"] == local.stat().st_size,
                          "inventory bytes stale: %s" % repo_path)
    required_ids = {
        "tst-miner-release-sources", "rp047-tst-anchors", "tari-miner-upstream",
        "tari-derived-patches", "x10-relay-alias-inputs", "workspace-rp023-base",
        "swap-verifier", "yyjson", "linux-build-toolchain",
        "windows-build-toolchain", "historical-windows-release-zip",
        "historical-swap-baseline-zip", "eliminated-private-research-trees",
    }
    check(required_ids <= set(entries), "inventory missing required entries: %s"
          % sorted(required_ids - set(entries)))
    check(entries["tari-miner-upstream"]["commit"] ==
          "5c46f20dcc85ecd60a3e4187773373504f3e2ed3", "TARI commit pin mismatch")
    check(entries["workspace-rp023-base"]["commit"] ==
          "3545e39f43aa70b43258925b6c6ef57bb6705dae", "workspace commit pin mismatch")
    check(entries["historical-windows-release-zip"]["required_for"] == ["historical_comparison"],
          "historical ZIP must not be a compilation input")
    check(entries["historical-swap-baseline-zip"]["required_for"] == ["historical_comparison"],
          "baseline ZIP must not be a compilation input")
    check("MIT" in entries["yyjson"]["license"], "yyjson license missing MIT")
    return entries


def test_staging_contracts():
    staging = load_module("stage_inputs_test", "research/x10.17-relay/cuda/stage_inputs.py")
    record = staging.verify_rp047(ROOT / "research/x10.17-relay/rp047")
    check(len(record) == 7 and all(v["ok"] for v in record.values()),
          "vendor RP-047 hash verification failed")
    meta = json.loads((ROOT / "third_party/tari-miner/UPSTREAM.json").read_text())
    check(len(meta["files"]) == 17 and len(meta["patches"]) == 3, "TARI metadata count")
    for item in meta["patches"]:
        patch = ROOT / "third_party/tari-miner/patches" / item["file"]
        check(patch.is_file() and sha(patch) == item["sha256"],
              "TARI patch hash mismatch: %s" % item["file"])
        check(len(item["result_sha256"]) == 64, "derived hash missing")
    # Strict unified-diff application and verification.
    original = "one\ntwo\nthree\nfour\n"
    patch = "--- a/x\n+++ b/x\n@@ -2,3 +2,4 @@\n two\n-three\n+THREE\n+three-b\n four\n"
    patched = staging.apply_unified_patch(original.encode(), patch).decode()
    check(patched == "one\ntwo\nTHREE\nthree-b\nfour\n", "unified patch application")
    try:
        staging.apply_unified_patch(b"other\n", patch)
        check(False, "mismatched context was accepted")
    except ValueError:
        check(True, "strict patch context enforced")
    check(staging.WS_COMMIT == "3545e39f43aa70b43258925b6c6ef57bb6705dae",
          "workspace commit constant mismatch")
    check(len(staging.WS_BASE_PINS) == 2 and len(staging.WS_V2_FILES) == 2,
          "workspace pin counts")


def test_documentation_and_scripts():
    required = [
        "docs/DISTRIBUTION.md", "docs/BUILD-INPUTS.md",
        "docs/build-input-inventory.json", "docs/LICENSE-AUDIT.md",
        "docs/PRIVACY-AUDIT.md", "docs/RELEASE-SIGNING.md",
        "docs/BUILD-RELEASE.md", "docs/WINDOWS-QUALIFICATION.md",
        "docs/HARDWARE-QUALIFICATION-MATRIX.md",
        "tools/build-release.sh",
        "tools/build-release.ps1", "tools/verify-release.sh",
        "tools/verify-release.ps1", "tools/verify-release.py",
        "tools/make_source_archive.py", "tools/distribution_archive.py",
        "tools/verify-source-archive.py", "tools/privacy_export.py",
        "tools/repack-source-archive.py",
        "research/x10.17-relay/cuda/stage_inputs.py",
        "research/x10.17-relay/cuda/workspace-lock.json",
        "research/x10.17-relay/reference/track-a/swap_sm86.relay.cu",
        "research/x10.17-relay/reference/track-a/tail_pipeline.hpp",
        "research/x10.17-relay/reference/dship2/swap_sm86.relay.cu",
        "third_party/tari-miner/UPSTREAM.json",
        "third_party/licenses/TARI-LICENSE.txt",
        "third_party/licenses/TARI-THIRD_PARTY_NOTICES.md",
    ]
    for rel in required:
        check((ROOT / rel).is_file(), "missing distribution deliverable: %s" % rel)
    if sys.platform != "win32":
        for rel in ("tools/build-release.sh", "tools/verify-release.sh"):
            check((ROOT / rel).stat().st_mode & 0o111, "%s is not executable" % rel)
    ship = (ROOT / "research/x10.17-relay/cuda/ship_build.py").read_text()
    check("stage_inputs.stage_tari" in ship and "stage_inputs.stage_workspace" in ship,
          "Windows build does not stage public inputs")
    check("_env(\"X10" not in ship, "Windows build still requires private env vars")
    check("git_show(" not in ship and "reference_bytes" in ship,
          "Windows build still requires historical Git source blobs")
    linux = (ROOT / "research/x10.17-relay/cuda/ship_build_linux.py").read_text()
    check("BUILD_BASE_IMAGE" in linux and "localhost/tst-miner-cuda13.5" not in linux,
          "Linux recipe still depends on a locally named image")
    check("reference/track-a" in linux and "--source-commit" in linux
          and "verify_tari_tree" in linux,
          "Linux recipe lacks archive-only source inputs")
    verify = (ROOT / "tools/verify-release.py").read_text()
    for token in ("--platform", "--smoke", "receipt-only", "independent-extraction",
                  "--compare-with"):
        check(token in verify, "verify-release missing contract: %s" % token)
    source_verify = (ROOT / "tools/verify-source-archive.py").read_text()
    for token in ("POOL_REQUIRED_DEPENDENCIES", "PINNED_DERIVED_TARI", "scan_tree",
                  "workspace-lock.json", "safe_extract_tar_zst", "canonical_modes",
                  "HOST_POSIX"):
        check(token in source_verify, "verify-source-archive missing contract: %s" % token)
    archive_text = (ROOT / "tools/distribution_archive.py").read_text()
    for token in ("canonical_archive_path", "ArchivePathRegistry", "safe_extract_tar_zst",
                  "safe_extract_zip", "WINDOWS_RESERVED_NAMES", "MAX_ARCHIVE_MEMBERS",
                  "reserved permission metadata", "rstrip(\" \")"):
        check(token in archive_text, "distribution_archive missing contract: %s" % token)
    make_source = (ROOT / "tools/make_source_archive.py").read_text()
    for token in ("git archive", "sanitize_document", "inventories", "workspace-lock"):
        check(token in make_source, "make_source_archive missing contract: %s" % token)
    package = (ROOT / "research/x10.17-relay/cuda/ship_package.py").read_text()
    check('"LICENSE.tari"' in package and "write_deterministic_zip" in package,
          "Windows package missing TARI notice or deterministic zip")
    check("required=True" not in package.split("previous-zip")[1].splitlines()[0],
          "previous ZIP is still a mandatory packaging input")
    lpackage = (ROOT / "research/x10.17-relay/cuda/ship_package_linux.py").read_text()
    check("LICENSE.tari" in lpackage and "write_sha256sums" in lpackage,
          "Linux package missing TARI notice or SHA256SUMS")
    container = (ROOT / "research/x10.17-relay/cuda/linux-build.Containerfile").read_text()
    check("@sha256:45a781aa4eba7fee37221327b9f1b07cb1ed4c796c54041ece74c9566e5c3122" in container,
          "Containerfile base digest not pinned")
    for token in ("cmake=3.22.1", "ninja-build=1.10.1", "zstd=1.4.8"):
        check(token in container, "Containerfile tool pin missing: %s" % token)
    sh = (ROOT / "tools/build-release.sh").read_text()
    check("stage_inputs.py" in sh and "ship_package_linux.py" in sh and
          "make_source_archive.py" in sh and "podman build" in sh,
          "Linux orchestration missing self-contained stages")
    check("ARCHIVE_ROOT" in sh and "verify-source-archive.py" in sh
          and "--source-commit" in sh,
          "Linux orchestration missing extracted-source archive path")
    ps1 = (ROOT / "tools/build-release.ps1").read_text()
    check("stage_inputs.py" in ps1 and "ship_package.py" in ps1 and
          "tst-cli" in ps1 and "make_source_archive.py" in ps1,
          "Windows orchestration missing stages")
    check("$ArchiveRoot" in ps1 and "verify-source-archive.py" in ps1
          and "--source-commit" in ps1,
          "Windows orchestration missing extracted-source archive path")
    check(ps1.index("$Py = Get-Command") < ps1.index("$Py.Source"),
          "Windows orchestration initializes Python after manifest read")


def test_archive_determinism_and_package_manifest():
    archive = load_module("archive_test", "tools/distribution_archive.py")
    entries = {"z.txt": b"zeta\n", "a/b.txt": b"alpha\n", "run.sh": b"#!/bin/sh\n"}
    with tempfile.TemporaryDirectory() as temp:
        temp = Path(temp)
        z1, z2 = temp / "one.zip", temp / "two.zip"
        archive.deterministic_zip(z1, entries)
        archive.deterministic_zip(z2, entries)
        check(sha(z1) == sha(z2), "deterministic ZIP differs across runs")
        with ZipFile(z1) as zipped:
            for info in zipped.infolist():
                check(info.date_time == (1980, 1, 1, 0, 0, 0), "ZIP timestamp not fixed")
        if shutil.which("zstd"):
            t1, t2 = temp / "one.tar.zst", temp / "two.tar.zst"
            archive.deterministic_tar_zst(t1, entries, 1733961600)
            archive.deterministic_tar_zst(t2, entries, 1733961600)
            check(sha(t1) == sha(t2), "deterministic tar.zst differs across runs")
        out = temp / "sums"
        out.mkdir()
        for name, data in {"b.txt": b"beta\n", "a.txt": b"alpha\n"}.items():
            (out / name).write_bytes(data)
        lines = archive.write_sha256sums(out)
        check("SHA256SUMS  " not in lines, "SHA256SUMS hashed itself")
        check("  a.txt\n" in lines and "  b.txt\n" in lines, "flat sums missing entries")

    package = load_module("ship_package_test", "research/x10.17-relay/cuda/ship_package.py")
    manifest = {
        "tst-miner-12g.exe": {"mode": "pool", "sha256": package.sha(b"pool12")},
        "tst-miner-8g.exe": {"mode": "mem8-pool", "sha256": package.sha(b"pool8")},
        "track-a-reference.exe": {"mode": "track-a", "sha256": package.sha(b"reference")},
    }
    files = {"tst-miner-12g.exe": b"pool12", "tst-miner-8g.exe": b"pool8",
             "track-a-reference.exe": b"reference"}
    licenses = {"LICENSE": b"license", "LICENSE.yyjson": b"yyjson", "LICENSE.tari": b"tari"}
    package.finalize_windows_package(
        manifest, files, launcher_bytes=b"launcher", cli_bytes=b"cli",
        licenses=licenses, readme_bytes=b"readme",
    )
    document = json.loads(files["manifest.json"].decode())
    check(document["manifest_self_exclusion"] == ["manifest.json", "SHA256SUMS"],
          "Windows manifest self-exclusion missing")
    check("manifest.json" not in document and "SHA256SUMS" not in document,
          "manifest payload map hashes metadata circularly")
    sums = {}
    for line in files["SHA256SUMS"].decode().splitlines():
        digest, name = line.split("  ", 1)
        sums[name] = digest
    check("manifest.json" in sums and "SHA256SUMS" not in sums,
          "package SHA256SUMS coverage/self-exclusion wrong")
    for name, data in files.items():
        if name == "SHA256SUMS":
            continue
        check(sums.get(name) == package.sha(data), "SHA256SUMS missing/hash mismatch: %s" % name)
    for name in ("tst-miner.exe", "tst-cli.exe", "README-WINDOWS.md", "LICENSE.tari"):
        check(name in document and document[name]["sha256"] == package.sha(files[name]),
              "Windows manifest missing payload entry: %s" % name)
    with tempfile.TemporaryDirectory() as temp:
        z1, z2 = Path(temp) / "a.zip", Path(temp) / "b.zip"
        package.write_deterministic_zip(z1, files)
        package.write_deterministic_zip(z2, files)
        check(sha(z1) == sha(z2), "finalize ZIP not deterministic")


def test_privacy_of_new_distribution_files():
    patterns = [
        re.compile(r"\b(?:10\.(?:\d{1,3}\.){2}\d{1,3}|192\.168\.\d{1,3}\.\d{1,3}|172\.(?:1[6-9]|2\d|3[01])\.\d{1,3}\.\d{1,3})\b"),
        re.compile(r"/home/[A-Za-z0-9._-]+/"),
        re.compile(r"[A-Za-z]:\\Users\\"),
        re.compile(r"-----BEGIN [A-Z ]*PRIVATE KEY-----"),
        re.compile(r"\b(?:gh[pousr]_[A-Za-z0-9]{20,}|AKIA[0-9A-Z]{16})\b"),
    ]
    files = [
        "docs/DISTRIBUTION.md", "docs/BUILD-INPUTS.md", "docs/LICENSE-AUDIT.md",
        "docs/PRIVACY-AUDIT.md", "docs/RELEASE-SIGNING.md", "docs/BUILD-RELEASE.md",
        "docs/WINDOWS-QUALIFICATION.md", "docs/HARDWARE-QUALIFICATION-MATRIX.md",
        "docs/build-input-inventory.json", "third_party/tari-miner/UPSTREAM.json",
        "research/x10.17-relay/cuda/stage_inputs.py",
        "tools/build-release.sh", "tools/build-release.ps1",
        "tools/verify-release.sh", "tools/verify-release.ps1",
        "tools/verify-release.py", "tools/make_source_archive.py",
        "tools/distribution_archive.py", "tools/dist_checksums.py",
        "tools/verify-source-archive.py", "tools/privacy_export.py",
        "tools/repack-source-archive.py",
        "tools/verify-cuda-identity.py", "tools/privacy_audit.py",
        "research/x10.17-relay/cuda/workspace-lock.json",
        "tests/check_distribution.py", "tests/check_distribution_adversarial.py",
    ]
    for rel in files:
        if rel.startswith("tests/"):
            continue
        text = (ROOT / rel).read_text(encoding="utf-8", errors="ignore")
        for pattern in patterns:
            check(not pattern.search(text), "private-looking value in new file: %s" % rel)


def test_sanitized_inventory_inputs():
    make_source = load_module("make_source_inventory_test", "tools/make_source_archive.py")
    original_doc = b'{\n  "inputs": [\n    {\n      "id": "demo",\n      "files": [\n        {"path": "keep.txt", "sha256": "a", "bytes": 1, "repo_path": "keep.txt"},\n        {"path": "doc.json", "sha256": "b", "bytes": 2, "repo_path": "doc.json"},\n        {"path": "docs/receipts/x/README.md", "sha256": "c", "bytes": 3, "repo_path": "docs/receipts/x/README.md"}\n      ]\n    }\n  ]\n}\n'
    originals = {
        "keep.txt": b"keep\n",
        "doc.json": b'{"host":"atlas"}\n',
        "docs/receipts/x/README.md": b"private receipt\n",
    }
    entries = {
        "tst-miner/keep.txt": originals["keep.txt"],
        "tst-miner/doc.json": b'{"host":"<redacted-host>"}\n',
        "tst-miner/docs/build-input-inventory.json": original_doc,
    }
    first = make_source.reconcile_archived_inventory(original_doc, entries, originals.get)
    second = make_source.reconcile_archived_inventory(original_doc, entries, originals.get)
    check(first == second, "archived inventory reconciliation is not deterministic")
    doc = json.loads(first.decode("utf-8"))
    records = {r["repo_path"]: r for r in doc["inputs"][0]["files"]}
    check("archive_export" not in records["keep.txt"]
          and records["keep.txt"]["sha256"] == hashlib.sha256(originals["keep.txt"]).hexdigest()
          and records["keep.txt"]["bytes"] == len(originals["keep.txt"]),
          "unchanged inventory input was not preserved")
    sanitized = records["doc.json"]
    check(sanitized.get("archive_export") == "sanitized"
          and sanitized["sha256"] == hashlib.sha256(entries["tst-miner/doc.json"]).hexdigest()
          and sanitized["bytes"] == len(entries["tst-miner/doc.json"])
          and sanitized["repo_sha256"] == hashlib.sha256(originals["doc.json"]).hexdigest()
          and sanitized["repo_bytes"] == len(originals["doc.json"]),
          "sanitized inventory input lost archive/repository provenance")
    excluded = records["docs/receipts/x/README.md"]
    check(excluded.get("archive_export") == "excluded"
          and excluded["sha256"] == excluded["repo_sha256"]
          and excluded["bytes"] == excluded["repo_bytes"] == len(originals["docs/receipts/x/README.md"]),
          "excluded inventory input provenance mismatch")
    try:
        make_source.reconcile_archived_inventory(
            b'{"inputs":[{"files":[{"repo_path":"missing.txt"}]}]}\n', {}, originals.get)
        check(False, "missing repository input was accepted")
    except SystemExit:
        check(True, "missing repository input rejected")
    check(_sha256_hex(hashlib.sha256(b"x").hexdigest()),
          "sha256 helper rejected valid digest")


def main():
    test_inventory()
    test_sanitized_inventory_inputs()
    test_staging_contracts()
    test_documentation_and_scripts()
    test_archive_determinism_and_package_manifest()
    test_privacy_of_new_distribution_files()
    print("PASS: %d DIST-001 inventory/source/archive/document contracts" % CHECKS)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
