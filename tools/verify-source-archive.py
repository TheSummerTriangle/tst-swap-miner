#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify a corresponding-source archive or extracted public export tree."""
import argparse
import hashlib
import importlib.util
import io
import json
import os
import stat
import subprocess
import sys
sys.dont_write_bytecode = True
import tarfile
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_DEFAULT = HERE.parents[0]
sys.path.insert(0, str(HERE))
import distribution_archive as da  # noqa: E402
import privacy_export  # noqa: E402

PINNED_TARI_COMMIT = "5c46f20dcc85ecd60a3e4187773373504f3e2ed3"
PINNED_WS_COMMIT = "3545e39f43aa70b43258925b6c6ef57bb6705dae"
PINNED_PATCH_SHA256 = {
    "mean_c29.r39d.patch": "648c7cf21743224e0d01f7bfa73ca9831595d733e560e095ae67d3a82dbf8d4b",
    "graph.r39b.patch": "cfb88970ec688b197f60a2355ab0f2cb2949739f3065f1087a311e7e6df0d4ce",
    "compress.r39.patch": "ad46d929d127081e46c3608f0ce7a9d56469337b13ac12e4c7488ebe597f0942",
}
PINNED_DERIVED_TARI = {
    "mean_c29.cu": "13baba0607637a1695bb526897d33315777d875cea80071b0108762002dc569e",
    "graph.hpp": "923dcc1747cd4e28e56691e3ec08d2d28278d42ed2517bd0ebbf016974d06dd6",
    "compress.hpp": "712dd7ef34296834cc78817f73af92c5063447eb3ad9fd775b464d168e7842d7",
}
PINNED_NOTICE_HASHES = {
    "tst-miner/LICENSE": "3972dc9744f6499f0f9b2dbf76696f2ae7ad8af9b23dde66d6af86c9dfb36986",
    "tst-miner/third_party/licenses/TARI-LICENSE.txt": "3972dc9744f6499f0f9b2dbf76696f2ae7ad8af9b23dde66d6af86c9dfb36986",
    "tst-miner/third_party/licenses/TARI-THIRD_PARTY_NOTICES.md": "dbf2bf2644896ad15ab099967454e9c559f2e1adfc09a95cce1c238c9e675876",
    "tst-miner/third_party/licenses/Tromp-LICENSE.txt": "2e1538252da6a25a74378c54acb2fb9f0bf7d0c99cef8f305bbef09573ae1b5e",
    "tst-miner/third_party/licenses/Swap-BSD.txt": "0d8e612321fac7acef02fc5024029663bd7831de8cd24ae980c59e6e6e77b2b8",
    "tst-miner/third_party/licenses/CC0-1.0.txt": "a2010f343487d3f7618affe54f789f5487602331c0a8d03f49e9a7c547cf0499",
    "tst-miner/third_party/yyjson/LICENSE": "45e384d3d52c73cba3a64d6e6c25d47cd738cd8a55c30629e3201046eda62947",
    "third_party-derived/tari-r39d/LICENSE": "3972dc9744f6499f0f9b2dbf76696f2ae7ad8af9b23dde66d6af86c9dfb36986",
    "third_party-derived/tari-r39d/THIRD_PARTY_NOTICES.md": "dbf2bf2644896ad15ab099967454e9c559f2e1adfc09a95cce1c238c9e675876",
    "third_party-derived/tari-r39d/third_party/cuckoo/LICENSE.txt": "2e1538252da6a25a74378c54acb2fb9f0bf7d0c99cef8f305bbef09573ae1b5e",
    "workspace/rp023-base/LICENSE": "230184f60bae2feaf244f10a8bac053c8ff33a183bcc365b4d8b876d2b7f4809",
}
REQUIRED_SOURCE_FILES = {
    "tst-miner/CMakeLists.txt",
    "tst-miner/tools/build-release.sh",
    "tst-miner/tools/build-release.ps1",
    "tst-miner/tools/verify-release.sh",
    "tst-miner/tools/verify-release.ps1",
    "tst-miner/tools/verify-release.py",
    "tst-miner/tools/verify-cuda-identity.py",
    "tst-miner/tools/verify-source-archive.py",
    "tst-miner/tools/make_source_archive.py",
    "tst-miner/tools/repack-source-archive.py",
    "tst-miner/tools/distribution_archive.py",
    "tst-miner/tools/privacy_export.py",
    "tst-miner/src/cli/energy_accounting.cpp",
    "tst-miner/src/cli/energy_accounting.hpp",
    "tst-miner/src/cli/nvml_abi.hpp",
    "tst-miner/src/cli/aurel_thermal.cpp",
    "tst-miner/src/cli/aurel_thermal.hpp",
    "tst-miner/src/cli/aurel_installer.cpp",
    "tst-miner/src/cli/aurel_installer.hpp",
    "tst-miner/src/cli/aurel_installer_context.hpp",
    "tst-miner/src/cli/nvapi_abi.hpp",
    "tst-miner/research/x10.17-relay/cuda/ship_build.py",
    "tst-miner/research/x10.17-relay/cuda/ship_build_linux.py",
    "tst-miner/research/x10.17-relay/cuda/ship_package.py",
    "tst-miner/research/x10.17-relay/cuda/ship_package_linux.py",
    "tst-miner/research/x10.17-relay/cuda/stage_inputs.py",
    "tst-miner/research/x10.17-relay/cuda/workspace-lock.json",
    "tst-miner/research/x10.17-relay/cuda/linux-build.Containerfile",
    "tst-miner/research/x10.17-relay/cuda/ship_launcher.cpp",
    "tst-miner/research/x10.17-relay/cuda/ship_launcher_linux.cpp",
    "tst-miner/research/x10.17-relay/cuda/swap_sm86.relay.cu",
    "tst-miner/include/tst/device_selection.hpp",
    "tst-miner/include/tst/constellation.hpp",
    "tst-miner/include/tst/constellation_c2.hpp",
    "tst-miner/include/tst/constellation_worker.hpp",
    "tst-miner/src/cli/constellation_session.cpp",
    "tst-miner/src/cli/constellation_session.hpp",
    "tst-miner/src/constellation/supervisor.cpp",
    "tst-miner/src/constellation/c2_ipc.cpp",
    "tst-miner/src/constellation/c2_process.cpp",
    "tst-miner/src/constellation/c2_runtime.cpp",
    "tst-miner/src/constellation/constellation_worker.cpp",
    "tst-miner/research/x10.17-relay/reference/track-a/swap_sm86.relay.cu",
    "tst-miner/research/x10.17-relay/reference/track-a/mean_c29.relay.cu",
    "tst-miner/research/x10.17-relay/reference/track-a/tail_pipeline.hpp",
    "tst-miner/research/x10.17-relay/reference/dship2/swap_sm86.relay.cu",
    "tst-miner/research/x10.17-relay/reference/dship2/mean_c29.relay.cu",
    "tst-miner/research/x10.17-relay/rp047/build/CMakeLists.rp047.txt",
    "tst-miner/research/x10.17-relay/rp047/source/rp042_trc_schedule.h",
    "tst-miner/research/x10.17-relay/rp047/source/rp042_seeda_kernel.orig.cu",
    "tst-miner/research/x10.17-relay/rp047/source/rp044_seeda_tu.cu",
    "tst-miner/research/x10.17-relay/rp047/source/rp044_seeda_checked_tu.cu",
    "tst-miner/research/x10.17-relay/rp047/source/rp043_msvc_compat.h",
    "tst-miner/research/x10.17-relay/rp047/source/x10_cycle_search.padfix.h",
    "tst-miner/third_party/tari-miner/UPSTREAM.json",
    "tst-miner/third_party/tari-miner/patches/mean_c29.r39d.patch",
    "tst-miner/third_party/tari-miner/patches/graph.r39b.patch",
    "tst-miner/third_party/tari-miner/patches/compress.r39.patch",
    "third_party-derived/tari-r39d/mean_c29.cu",
    "third_party-derived/tari-r39d/graph.hpp",
    "third_party-derived/tari-r39d/compress.hpp",
    "third_party-derived/tari-r39d/third_party/cuckoo/src/crypto/blake2.h",
    "third_party-derived/tari-r39d/third_party/cuckoo/src/crypto/siphash.cuh",
    "workspace/rp023-base/src/cuda/solver.cpp",
    "workspace/rp023-base/include/tst/solver.hpp",
    "workspace/rp023-base/include/tst/solution_limit.hpp",
}
EXPECTED_EXECUTABLES = {
    "linux:tst-swap-miner", "linux:tst-miner", "linux:tst-miner-12g", "linux:tst-miner-8g",
    "linux:track-a-reference", "linux:tst-cli", "linux:tst-verify",
    "linux:tst-solve", "linux:tst-session",
    "windows:tst-swap-miner.exe", "windows:tst-miner.exe", "windows:tst-cli.exe", "windows:tst-miner-12g.exe",
    "windows:tst-miner-8g.exe", "windows:track-a-reference.exe",
}
POOL_REQUIRED_DEPENDENCIES = {
    "tst-miner/src/cli/session.cpp",
    "tst-miner/src/cli/constellation_session.cpp",
    "tst-miner/src/cli/constellation_session.hpp",
    "tst-miner/src/constellation/supervisor.cpp",
    "tst-miner/src/constellation/c2_ipc.cpp",
    "tst-miner/src/constellation/c2_process.cpp",
    "tst-miner/src/constellation/c2_runtime.cpp",
    "tst-miner/src/constellation/constellation_worker.cpp",
    "tst-miner/include/tst/constellation.hpp",
    "tst-miner/include/tst/constellation_c2.hpp",
    "tst-miner/include/tst/constellation_worker.hpp",
    "tst-miner/include/tst/device_selection.hpp",
    "tst-miner/src/cli/pool_telemetry.cpp",
    "tst-miner/src/cli/pool_telemetry.hpp",
    "tst-miner/src/cli/energy_accounting.cpp",
    "tst-miner/src/cli/energy_accounting.hpp",
    "tst-miner/src/cli/nvml_abi.hpp",
    "tst-miner/src/cli/aurel_thermal.cpp",
    "tst-miner/src/cli/aurel_thermal.hpp",
    "tst-miner/src/cli/aurel_installer.cpp",
    "tst-miner/src/cli/aurel_installer.hpp",
    "tst-miner/src/cli/aurel_installer_context.hpp",
    "tst-miner/src/cli/nvapi_abi.hpp",
    "tst-miner/src/cli/observatory.cpp",
    "tst-miner/src/config/config.cpp",
    "tst-miner/src/stratum/client.cpp",
    "tst-miner/src/stratum/protocol.cpp",
    "tst-miner/src/stratum/supervisor.cpp",
    "tst-miner/src/stratum/swap_pool_dialect.cpp",
    "tst-miner/src/stratum/coin_plugin.cpp",
    "tst-miner/src/consensus/coin.cpp",
    "tst-miner/third_party/yyjson/yyjson.c",
    "tst-miner/third_party/yyjson/yyjson.h",
    "tst-miner/CMakeLists.txt",
    "tst-miner/research/x10.17-relay/cuda/ship_build.py",
    "tst-miner/research/x10.17-relay/cuda/ship_build_linux.py",
    "tst-miner/research/x10.17-relay/cuda/ship_package.py",
    "tst-miner/research/x10.17-relay/cuda/ship_package_linux.py",
    "tst-miner/research/x10.17-relay/cuda/linux-build.Containerfile",
    "tst-miner/research/x10.17-relay/cuda/swap_sm86.relay.cu",
    "tst-miner/research/x10.17-relay/rp047/build/CMakeLists.rp047.txt",
    "tst-miner/src/cli/hardware.cpp",
    "tst-miner/src/cli/hardware.hpp",
    "tst-miner/include/tst/hardware_discovery.hpp",
    "tst-miner/include/tst/memory_admission.hpp",
    "tst-miner/include/tst/coin_registry.hpp",
}
CHECKS = 0
HOST_POSIX = os.name == "posix"


def check(ok, why):
    global CHECKS
    CHECKS += 1
    if not ok:
        raise AssertionError(why)


def sha(path):
    return da.sha_file(path)


def parse_sums(text):
    result = {}
    for line in text.splitlines():
        if not line:
            continue
        digest, sep, name = line.partition("  ")
        check(sep == "  " and len(digest) == 64 and name, "malformed SHA256SUMS line")
        check(name not in result, "duplicate SHA256SUMS entry: %s" % name)
        result[name] = digest
    return result


def extract_archive(archive, destination, *, return_modes=False):
    destination = Path(destination)
    try:
        modes = da.safe_extract_tar_zst(archive, destination, allow_dirs=True)
    except ValueError as exc:
        raise AssertionError(str(exc))
    if return_modes:
        return destination, modes
    return destination


def inventory_digest(files_meta, prefix):
    lines = []
    for name in sorted(files_meta):
        if not name.startswith(prefix):
            continue
        rec = files_meta[name]
        lines.append("%s\t%04o\t%s\t%d\n" % (
            name, da.parse_mode(rec["mode"], "inventory mode for %s" % name),
            rec["sha256"], rec["bytes"]))
    return da.sha_bytes("".join(lines).encode("utf-8"))


def verify_extracted_source(root, external_manifest=None, canonical_modes=None):
    root = Path(root)
    registry = da.ArchivePathRegistry()
    for path in sorted(root.rglob("*")):
        rel = path.relative_to(root).as_posix()
        if path.is_symlink():
            raise AssertionError("symlink in source archive: %s" % rel)
        try:
            mode = os.lstat(path).st_mode
        except OSError as exc:
            raise AssertionError("cannot stat source archive entry %s: %s" % (rel, exc))
        if stat.S_ISDIR(mode):
            registry.add(rel, is_dir=True)
            continue
        check(stat.S_ISREG(mode), "special file in source archive: %s" % rel)
        registry.add(rel, is_dir=False)
    top = sorted(p.name for p in root.iterdir())
    allowed_top = ["MANIFEST.json", "SHA256SUMS", "third_party-derived", "tst-miner", "workspace"]
    check(top == sorted(allowed_top), "unexpected top-level source archive entries: %s"
          % (set(top) ^ set(allowed_top)))
    manifest_path = root / "MANIFEST.json"
    sums_path = root / "SHA256SUMS"
    check(manifest_path.is_file() and sums_path.is_file(), "missing source metadata")
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    sums = parse_sums(sums_path.read_text(encoding="utf-8"))
    actual = sorted(p.relative_to(root).as_posix() for p in root.rglob("*") if p.is_file())
    check(set(actual) == set(sums) | {"SHA256SUMS"}, "source SHA256SUMS inventory mismatch")
    check("MANIFEST.json" in sums, "MANIFEST.json not covered by SHA256SUMS")
    for name in actual:
        if name != "SHA256SUMS":
            check(sha(root / name) == sums.get(name), "source hash mismatch: %s" % name)
    check(manifest.get("format") == "tst-miner-corresponding-source-v1",
          "unexpected source manifest format")
    check(manifest.get("manifest_self_exclusion") == ["MANIFEST.json", "SHA256SUMS"],
          "source manifest self-exclusion missing")
    files = manifest.get("files")
    check(isinstance(files, dict), "source manifest files map missing")
    expected_files = set(actual) - {"MANIFEST.json", "SHA256SUMS"}
    check(set(files) == expected_files, "source manifest file coverage mismatch")
    for name, rec in files.items():
        path = root / name
        check(rec.get("sha256") == sha(path), "source manifest sha mismatch: %s" % name)
        check(rec.get("bytes") == path.stat().st_size, "source manifest bytes mismatch: %s" % name)
        check("mode" in rec and "license" in rec and "origin" in rec and "role" in rec,
              "source manifest metadata incomplete: %s" % name)
        try:
            mode = da.parse_mode(rec["mode"], "source manifest mode for %s" % name)
        except ValueError as exc:
            raise AssertionError(str(exc))
        if canonical_modes is not None:
            check(name in canonical_modes and canonical_modes[name] == mode,
                  "source archive member mode mismatch: %s expected %04o got %s"
                  % (name, mode, ("%04o" % canonical_modes[name])
                     if name in canonical_modes else "missing"))
        elif HOST_POSIX:
            actual_mode = stat.S_IMODE(path.stat().st_mode)
            check(not (actual_mode & ~0o777),
                  "reserved permission metadata in source file: %s (%04o)"
                  % (name, actual_mode))
            check(actual_mode == mode,
                  "source file mode mismatch: %s expected %04o got %04o"
                  % (name, mode, actual_mode))
    commit = manifest.get("source_commit")
    check(isinstance(commit, str) and len(commit) == 40
          and all(c in "0123456789abcdef" for c in commit),
          "source manifest missing/invalid source_commit")
    for prefix in ("tst-miner/", "third_party-derived/tari-r39d/", "workspace/rp023-base/"):
        check(any(name.startswith(prefix) for name in files), "empty source inventory: %s" % prefix)
    check(all(name.startswith(("tst-miner/", "third_party-derived/", "workspace/")) for name in files),
          "unexpected source archive prefix")
    inventories = manifest.get("inventories", {})
    for prefix in ("tst-miner/", "third_party-derived/tari-r39d/", "workspace/rp023-base/"):
        inv = inventories.get(prefix)
        check(isinstance(inv, dict), "missing source inventory: %s" % prefix)
        count = sum(1 for name in files if name.startswith(prefix))
        check(inv.get("file_count") == count, "source inventory count mismatch: %s" % prefix)
        check(inv.get("inventory_sha256") == inventory_digest(files, prefix),
              "source inventory digest mismatch: %s" % prefix)
    missing = sorted(REQUIRED_SOURCE_FILES - set(files))
    check(not missing, "corresponding-source missing required files: %s" % missing)
    for name, expected in PINNED_NOTICE_HASHES.items():
        check(name in files and files[name]["sha256"] == expected,
              "required license/notice hash mismatch: %s" % name)
    for name in manifest.get("required_notices", []):
        check(name in files, "required notice missing from archive: %s" % name)
    # TARI provenance.
    upstream = manifest.get("upstream_tari", {})
    check(upstream.get("commit") == PINNED_TARI_COMMIT, "TARI upstream commit mismatch")
    meta = json.loads((root / "tst-miner/third_party/tari-miner/UPSTREAM.json").read_text(encoding="utf-8"))
    check(meta["upstream"]["commit"] == PINNED_TARI_COMMIT, "UPSTREAM.json commit mismatch")
    tari_files = sorted(n[len("third_party-derived/tari-r39d/"):]
                        for n in files if n.startswith("third_party-derived/tari-r39d/"))
    expected_tari = sorted(item["path"] for item in meta["files"])
    check(tari_files == expected_tari, "TARI derived tree inventory mismatch")
    for item in meta["patches"]:
        patch = "tst-miner/third_party/tari-miner/patches/" + item["file"]
        check(item["file"] in PINNED_PATCH_SHA256
              and PINNED_PATCH_SHA256[item["file"]] == item["sha256"],
              "TARI patch pin mismatch: %s" % item["file"])
        check(patch in files and files[patch]["sha256"] == item["sha256"],
              "TARI patch hash mismatch: %s" % item["file"])
        derived = files.get("third_party-derived/tari-r39d/" + item["target"], {})
        check(derived.get("sha256") == item["result_sha256"],
              "TARI derived hash mismatch: %s" % item["target"])
    for name, expected in PINNED_DERIVED_TARI.items():
        check(files["third_party-derived/tari-r39d/" + name]["sha256"] == expected,
              "pinned derived TARI file mismatch: %s" % name)
    # Workspace inventory against lock.
    ws_meta = manifest.get("workspace_base", {})
    check(ws_meta.get("commit") == PINNED_WS_COMMIT, "workspace commit mismatch")
    lock_path = root / "tst-miner/research/x10.17-relay/cuda/workspace-lock.json"
    check(lock_path.is_file(), "workspace lock missing from source archive")
    lock = json.loads(lock_path.read_text(encoding="utf-8"))
    check(lock.get("commit") == PINNED_WS_COMMIT, "workspace lock commit mismatch")
    check(ws_meta.get("workspace_lock_sha256") == sha(lock_path),
          "workspace lock hash mismatch")
    ws_records = {}
    for name in files:
        if not name.startswith("workspace/rp023-base/"):
            continue
        rel = name[len("workspace/rp023-base/"):]
        rec = files[name]
        ws_records[rel] = {"sha256": rec["sha256"], "bytes": rec["bytes"],
                           "mode": da.parse_mode(rec["mode"],
                                                 "workspace manifest mode for %s" % rel)}
    check(set(ws_records) == set(lock["final_files"]),
          "workspace snapshot inventory differs from lock: missing=%s unexpected=%s"
          % (sorted(set(lock["final_files"]) - set(ws_records)),
             sorted(set(ws_records) - set(lock["final_files"]))))
    for rel, want in lock["final_files"].items():
        got = ws_records[rel]
        check(got["sha256"] == want["sha256"] and got["bytes"] == want["bytes"]
              and got["mode"] == want["mode"],
              "workspace file differs from lock: %s" % rel)
    ws_digest = inventory_digest(files, "workspace/rp023-base/")
    check(inventories.get("workspace/rp023-base/", {}).get("inventory_sha256") == ws_digest,
          "workspace prefix inventory digest mismatch")
    rel_lines = []
    for rel in sorted(ws_records):
        rec = ws_records[rel]
        rel_lines.append("%s\t%04o\t%s\t%d\n"
                         % (rel, rec["mode"], rec["sha256"], rec["bytes"]))
    ws_relative_digest = da.sha_bytes("".join(rel_lines).encode("utf-8"))
    check(ws_meta.get("inventory_sha256") == ws_relative_digest
          and lock.get("final_inventory_sha256") == ws_relative_digest,
          "workspace inventory digest mismatch")
    check(files["workspace/rp023-base/src/cuda/solver.cpp"]["sha256"]
          == "6043494b0ee3f52ada3cb51c71521642e94f0ba6ad8bb6578dce8952ad8d1df3",
          "workspace V2 solver overlay pin mismatch")
    check(files["workspace/rp023-base/include/tst/solution_limit.hpp"]["sha256"]
          == "6008d2030d01edad20da306c407ae5f649887aa0d9df6f009b08c36042a2bdd2",
          "workspace solution_limit pin mismatch")
    # Exclusions and complete executable coverage.
    for name in files:
        check(not name.startswith("tst-miner/docs/receipts/"),
              "private evidence receipt was not excluded: %s" % name)
        check(name != "tst-miner/docs/PRODUCTION-HANDOFF.md",
              "private handoff document was not excluded")
    exec_map = manifest.get("executables", {})
    check(set(exec_map) == EXPECTED_EXECUTABLES,
          "executable coverage inventory mismatch: %s" % (set(exec_map) ^ EXPECTED_EXECUTABLES))
    for exe, sources in exec_map.items():
        check(isinstance(sources, list) and bool(sources), "empty executable coverage: %s" % exe)
        check(not any(str(src).endswith("/") for src in sources),
              "directory-prefix coverage is not accepted: %s" % exe)
        check(len(sources) == len(set(sources)), "duplicate coverage entries: %s" % exe)
        for src in sources:
            check(src in files, "coverage source missing for %s: %s" % (exe, src))
        if "12g" in exe or "8g" in exe:
            check(POOL_REQUIRED_DEPENDENCIES <= set(sources),
                  "pool solver coverage missing required session/config/Stratum/yyjson/build dependencies: %s"
                  % sorted(POOL_REQUIRED_DEPENDENCIES - set(sources)))
    # Actual archive privacy scan.
    findings = privacy_export.scan_tree(root)
    blocking = [f for f in findings if f["severity"] in ("Critical", "High")]
    check(not blocking, "private residue found in generated source archive: %s"
          % [(f["category"], f["location"]) for f in blocking[:10]])
    def _doc_location(loc):
        for prefix in ("tst-miner/", "workspace/rp023-base/", "third_party-derived/tari-r39d/"):
            if loc.startswith(prefix):
                loc = loc[len(prefix):]
        return privacy_export.is_documentation(loc)

    medium_docs = [f for f in findings if f["severity"] == "Medium"
                   and _doc_location(f["location"])
                   and not "/tests/" in "/" + f["location"]
                   and not f["location"].startswith("tst-miner/tests/")]
    check(not medium_docs, "unresolved medium privacy residue in archive documentation: %s"
          % [(f["category"], f["location"]) for f in medium_docs[:10]])
    if external_manifest is not None:
        check(Path(external_manifest).is_file(), "missing external source manifest")
        check(json.loads(Path(external_manifest).read_text()) == manifest,
              "external corresponding-source manifest differs from archive")
    return manifest, {
        "status": "PASS",
        "source_commit": commit,
        "files": len(files),
        "inventories": inventories,
        "executables_covered": len(exec_map),
        "privacy": {"blocking": 0, "medium": 0, "total_findings": len(findings)},
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--archive", type=Path)
    parser.add_argument("--extracted-root", type=Path)
    parser.add_argument("--manifest", type=Path)
    parser.add_argument("--json-out", type=Path)
    args = parser.parse_args(argv)
    try:
        if args.extracted_root:
            result, info = verify_extracted_source(args.extracted_root, args.manifest)
        else:
            archive = args.archive or (REPO_DEFAULT / "dist/tst-miner-corresponding-source.tar.zst")
            check(archive.is_file(), "missing corresponding-source archive: %s" % archive)
            with tempfile.TemporaryDirectory(prefix="tst-source-verify-") as temporary:
                root, canonical_modes = extract_archive(
                    archive, Path(temporary) / "source", return_modes=True)
                result, info = verify_extracted_source(
                    root, args.manifest, canonical_modes=canonical_modes)
            info["archive_sha256"] = sha(archive)
            info["archive_bytes"] = archive.stat().st_size
        output = {"checks": CHECKS, "status": "PASS", "info": info}
        print(json.dumps(output, indent=2, sort_keys=True))
        if args.json_out:
            args.json_out.parent.mkdir(parents=True, exist_ok=True)
            args.json_out.write_text(json.dumps(output, indent=2, sort_keys=True) + "\n")
        return 0
    except Exception as exc:
        output = {"checks": CHECKS, "status": "FAIL",
                  "error": str(exc) if isinstance(exc, AssertionError) else repr(exc)}
        print(json.dumps(output, indent=2, sort_keys=True))
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
