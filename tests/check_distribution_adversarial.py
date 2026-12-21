# SPDX-License-Identifier: GPL-3.0-or-later
"""Adversarial DIST-001B contracts: Windows-only dist, CUDA evidence, source, privacy."""
import contextlib
import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
sys.dont_write_bytecode = True
import tarfile
import tempfile
import warnings
from types import SimpleNamespace
from zipfile import ZIP_DEFLATED, ZIP_STORED, ZipFile, ZipInfo

ROOT = Path(__file__).resolve().parents[1]
CHECKS = 0


def check(ok, why):
    global CHECKS
    CHECKS += 1
    if not ok:
        raise AssertionError(why)


def sha_bytes(data):
    return hashlib.sha256(data).hexdigest()


def sha_file(path):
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


def make_package_dir(root, platform, commit, executable_bytes=None):
    da = load_module("archive_for_tests", "tools/distribution_archive.py")
    if platform == "windows":
        executables = ["tst-swap-miner.exe", "tst-miner.exe", "tst-cli.exe", "tst-miner-12g.exe",
                       "tst-miner-8g.exe", "track-a-reference.exe"]
        license_names = ["LICENSE", "LICENSE.yyjson", "LICENSE.blake2", "LICENSE.tromp",
                         "LICENSE.swap", "LICENSE.tari", "NOTICE.tari"]
        readme = "README-WINDOWS.md"
        fmt = "tst-miner-windows-x64-v1"
    else:
        executables = ["tst-swap-miner", "tst-miner", "tst-miner-12g", "tst-miner-8g", "track-a-reference",
                       "tst-cli", "tst-verify", "tst-solve", "tst-session"]
        license_names = ["LICENSE", "LICENSE.yyjson", "LICENSE.blake2", "LICENSE.tromp",
                         "LICENSE.swap", "LICENSE.tari", "NOTICE.tari"]
        readme = "README-LINUX.md"
        fmt = "tst-miner-linux-x86_64-v1"
    files = {}
    for name in executables:
        if executable_bytes and name in executable_bytes:
            files[name] = executable_bytes[name]
        else:
            files[name] = ("placeholder:" + name).encode()
    # The compatibility launcher is a byte-identical copy of the canonical one.
    for canonical, legacy in (("tst-swap-miner", "tst-miner"), ("tst-swap-miner.exe", "tst-miner.exe")):
        if canonical in files:
            files[legacy] = files[canonical]
    for name in license_names:
        files[name] = ("license:" + name).encode()
    files[readme] = ("readme:" + platform).encode()
    manifest = {
        "format": fmt,
        "version": "2.3.0-early-access",
        "build_identity": "a" * 64,
        "tst_miner_commit": commit,
        "target": {"os": platform, "arch": "x64"},
        "toolchain": {"test": True},
        "licenses": sorted(license_names),
        "supported_hardware": {"release_qualified": [], "unsupported": ["test"]},
        "driver_requirements": {"driver_api": "CUDA 13.5"},
        "qualification_limitations": ["fixture only"],
        "previous_zip_comparison": "NOT RUN",
        "manifest_self_exclusion": ["manifest.json", "SHA256SUMS"],
        "files": {},
    }
    for name, data in sorted(files.items()):
        manifest["files"][name] = {"name": name, "sha256": sha_bytes(data), "bytes": len(data)}
    files["manifest.json"] = json.dumps(manifest, indent=2, sort_keys=True).encode() + b"\n"
    files["SHA256SUMS"] = da.sha256sums_lines(files, exclude=("SHA256SUMS",)).encode()
    root.mkdir(parents=True, exist_ok=True)
    for name, data in files.items():
        (root / name).write_bytes(data)
        if platform == "linux" and name in executables:
            os.chmod(root / name, 0o755)
    return files


def make_windows_zip(path, files):
    da = load_module("archive_for_tests2", "tools/distribution_archive.py")
    da.deterministic_zip(path, files)


def make_linux_tar_zst(path, files):
    da = load_module("archive_for_tests3", "tools/distribution_archive.py")
    entries = {}
    for name, data in files.items():
        mode = 0o755 if name in {
            "tst-swap-miner", "tst-miner", "tst-miner-12g", "tst-miner-8g", "track-a-reference",
            "tst-cli", "tst-verify", "tst-solve", "tst-session",
        } else 0o644
        entries[name] = {"data": data, "mode": mode}
    da.deterministic_tar_zst(path, entries, 1733961600)


def build_source_manifest(commit):
    spec = importlib.util.spec_from_file_location("vr_consts", ROOT / "tools/verify-release.py")
    vr = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(vr)
    executables = {f"linux:{n}": ["x"] for n in vr.LINUX_EXECUTABLES}
    executables.update({f"windows:{n}": ["x"] for n in vr.WINDOWS_EXECUTABLES})
    return {
        "format": "tst-miner-corresponding-source-v1",
        "source_commit": commit,
        "executables": executables,
        "files": {"x": {"sha256": "a" * 64, "bytes": 1}},
    }


@contextlib.contextmanager
def patched_source_pins(vs, pins):
    saved = {name: getattr(vs, name) for name in pins}
    for name, value in pins.items():
        setattr(vs, name, value)
    try:
        yield
    finally:
        for name, value in saved.items():
            setattr(vs, name, value)


def inventory_digest(files_meta, prefix):
    lines = []
    for name in sorted(files_meta):
        if not name.startswith(prefix):
            continue
        rec = files_meta[name]
        mode = int(rec["mode"], 8) if isinstance(rec["mode"], str) else int(rec["mode"])
        lines.append("%s\t%04o\t%s\t%d\n"
                     % (name, mode, rec["sha256"], rec["bytes"]))
    return sha_bytes("".join(lines).encode("utf-8"))


def create_source_fixture(base, commit):
    """Create a real corresponding-source tree/archive for verifier regression tests."""
    da = load_module("archive_fixture_source", "tools/distribution_archive.py")
    vs = load_module("verify_source_fixture_source", "tools/verify-source-archive.py")
    entries = {}
    skip = {"tst-miner/third_party/tari-miner/UPSTREAM.json",
            "tst-miner/research/x10.17-relay/cuda/workspace-lock.json"}
    required = sorted(vs.REQUIRED_SOURCE_FILES | vs.POOL_REQUIRED_DEPENDENCIES)
    for name in required:
        if name in skip:
            continue
        if name.startswith("tst-miner/"):
            rel = name[len("tst-miner/"):]
            entries[name] = ((ROOT / rel).read_bytes(), 0o755 if rel.endswith((".sh", ".py")) else 0o644)
        elif name.startswith("third_party-derived/tari-r39d/"):
            rel = name[len("third_party-derived/tari-r39d/"):]
            if rel == "LICENSE":
                data = (ROOT / "LICENSE").read_bytes()
            elif rel == "THIRD_PARTY_NOTICES.md":
                data = (ROOT / "third_party/licenses/TARI-THIRD_PARTY_NOTICES.md").read_bytes()
            elif rel == "third_party/cuckoo/LICENSE.txt":
                data = (ROOT / "third_party/licenses/Tromp-LICENSE.txt").read_bytes()
            else:
                data = ("fixture tari source %s\n" % rel).encode()
            entries[name] = (data, 0o644)
        elif name == "workspace/rp023-base/src/cuda/solver.cpp":
            entries[name] = ((ROOT / "research/x10.17-relay/v2/solver.v2limit.cpp").read_bytes(), 0o644)
        elif name == "workspace/rp023-base/include/tst/solution_limit.hpp":
            entries[name] = ((ROOT / "research/x10.17-relay/v2/solution_limit.hpp").read_bytes(), 0o644)
        elif name == "workspace/rp023-base/LICENSE":
            entries[name] = ((ROOT / "LICENSE").read_bytes(), 0o644)
        elif name == "workspace/rp023-base/include/tst/solver.hpp":
            entries[name] = ((ROOT / "include/tst/solver.hpp").read_bytes(), 0o644)
        else:
            raise AssertionError("unhandled fixture path: %s" % name)
    for name in vs.PINNED_NOTICE_HASHES:
        if name in entries:
            continue
        if name.startswith("tst-miner/"):
            entries[name] = ((ROOT / name[len("tst-miner/"):]).read_bytes(), 0o644)
        elif name.startswith("third_party-derived/tari-r39d/"):
            rel = name[len("third_party-derived/tari-r39d/"):]
            if rel == "LICENSE":
                data = (ROOT / "LICENSE").read_bytes()
            elif rel == "THIRD_PARTY_NOTICES.md":
                data = (ROOT / "third_party/licenses/TARI-THIRD_PARTY_NOTICES.md").read_bytes()
            else:
                data = (ROOT / "third_party/licenses/Tromp-LICENSE.txt").read_bytes()
            entries[name] = (data, 0o644)
        elif name == "workspace/rp023-base/LICENSE":
            entries[name] = ((ROOT / "LICENSE").read_bytes(), 0o644)
        else:
            raise AssertionError("unhandled notice path: %s" % name)
    tari_files = sorted(n for n in entries if n.startswith("third_party-derived/tari-r39d/"))
    meta = {
        "component": "fixture",
        "schema_version": 1,
        "upstream": {"commit": vs.PINNED_TARI_COMMIT, "repository": "fixture",
                     "raw_base": "fixture"},
        "files": [{"path": n[len("third_party-derived/tari-r39d/"):],
                   "sha256": sha_bytes(entries[n][0]), "bytes": len(entries[n][0])}
                  for n in tari_files],
        "patches": [],
    }
    upstream_bytes = json.dumps(meta, indent=2, sort_keys=True).encode() + b"\n"
    entries["tst-miner/third_party/tari-miner/UPSTREAM.json"] = (upstream_bytes, 0o644)
    ws_files = sorted(n for n in entries if n.startswith("workspace/rp023-base/"))
    lock_files = {}
    rel_lines = []
    for name in ws_files:
        rel = name[len("workspace/rp023-base/"):]
        data, mode = entries[name]
        lock_files[rel] = {"sha256": sha_bytes(data), "bytes": len(data), "mode": mode}
        rel_lines.append("%s\t%04o\t%s\t%d\n"
                         % (rel, mode, sha_bytes(data), len(data)))
    ws_digest = sha_bytes("".join(rel_lines).encode())
    lock = {
        "schema_version": 1,
        "repository": "TheSummerTriangle/tst-miner",
        "commit": vs.PINNED_WS_COMMIT,
        "base_files": lock_files,
        "final_files": lock_files,
        "base_inventory_sha256": ws_digest,
        "final_inventory_sha256": ws_digest,
    }
    lock_bytes = json.dumps(lock, indent=2, sort_keys=True).encode() + b"\n"
    entries["tst-miner/research/x10.17-relay/cuda/workspace-lock.json"] = (lock_bytes, 0o644)
    executables = {}
    for exe in sorted(vs.EXPECTED_EXECUTABLES):
        if "12g" in exe or "8g" in exe:
            executables[exe] = sorted(vs.POOL_REQUIRED_DEPENDENCIES)
        else:
            executables[exe] = ["tst-miner/CMakeLists.txt"]
    metadata = {}
    for name, (data, mode) in sorted(entries.items()):
        metadata[name] = {
            "sha256": sha_bytes(data),
            "bytes": len(data),
            "mode": "%04o" % mode,
            "role": "fixture",
            "license": "fixture",
            "origin": "fixture",
        }
    inventories = {}
    for prefix in ("tst-miner/", "third_party-derived/tari-r39d/", "workspace/rp023-base/"):
        inventories[prefix] = {
            "file_count": sum(1 for n in metadata if n.startswith(prefix)),
            "inventory_sha256": inventory_digest(metadata, prefix),
        }
    manifest = {
        "format": "tst-miner-corresponding-source-v1",
        "version": "2.3.0-early-access",
        "source_commit": commit,
        "source_tree_dirty": False,
        "source_date_epoch": 1733961600,
        "upstream_tari": {
            "repository": "fixture",
            "commit": vs.PINNED_TARI_COMMIT,
            "upstream_files": meta["files"],
            "patches": [],
        },
        "workspace_base": {
            "repository": "TheSummerTriangle/tst-miner",
            "commit": vs.PINNED_WS_COMMIT,
            "workspace_lock_sha256": sha_bytes(lock_bytes),
            "inventory_sha256": ws_digest,
        },
        "inventories": inventories,
        "required_notices": sorted(vs.PINNED_NOTICE_HASHES),
        "executables": executables,
        "manifest_self_exclusion": ["MANIFEST.json", "SHA256SUMS"],
        "files": metadata,
    }
    manifest_bytes = da.canonical_json(manifest)
    root = base / "source-root"
    root.mkdir(parents=True)
    for name, (data, mode) in sorted(entries.items()):
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        if os.name == "posix":
            os.chmod(path, mode)
    (root / "MANIFEST.json").write_bytes(manifest_bytes)
    (root / "SHA256SUMS").write_text(
        da.sha256sums_lines({**{n: d for n, (d, _m) in entries.items()},
                             "MANIFEST.json": manifest_bytes}), encoding="utf-8")
    sums_bytes = (root / "SHA256SUMS").read_bytes()
    tar_entries = {name: {"data": data, "mode": mode}
                   for name, (data, mode) in entries.items()}
    tar_entries["MANIFEST.json"] = {"data": manifest_bytes, "mode": 0o644}
    tar_entries["SHA256SUMS"] = {"data": sums_bytes, "mode": 0o644}
    archive = base / "tst-miner-corresponding-source.tar.zst"
    da.deterministic_tar_zst(archive, tar_entries, 1733961600)
    manifest_path = base / "corresponding-source.manifest.json"
    manifest_path.write_bytes(manifest_bytes)
    derived_pins = {
        name[len("third_party-derived/tari-r39d/"):]: metadata[name]["sha256"]
        for name in ("third_party-derived/tari-r39d/mean_c29.cu",
                     "third_party-derived/tari-r39d/graph.hpp",
                     "third_party-derived/tari-r39d/compress.hpp")
    }
    pins = {
        "PINNED_PATCH_SHA256": {},
        "PINNED_DERIVED_TARI": derived_pins,
        "PINNED_NOTICE_HASHES": {
            name: metadata[name]["sha256"] for name in vs.PINNED_NOTICE_HASHES
        },
    }
    return {"root": root, "archive": archive, "manifest_path": manifest_path,
            "manifest": manifest, "manifest_bytes": manifest_bytes,
            "pins": pins, "entries": entries, "modes": {n: m for n, (_d, m) in entries.items()}}


def rebuild_fixture_archive(fx, base, manifest_mutator=None, tar_mode_overrides=None):
    da = load_module("archive_fixture_rebuild", "tools/distribution_archive.py")
    manifest = json.loads(json.dumps(fx["manifest"]))
    if manifest_mutator:
        manifest_mutator(manifest)
    manifest_bytes = da.canonical_json(manifest)
    entries = fx["entries"]
    sum_entries = {name: data for name, (data, _mode) in entries.items()}
    sum_entries["MANIFEST.json"] = manifest_bytes
    sums = da.sha256sums_lines(sum_entries).encode()
    tar_entries = {}
    for name, (data, mode) in entries.items():
        if tar_mode_overrides and name in tar_mode_overrides:
            mode = tar_mode_overrides[name]
        tar_entries[name] = {"data": data, "mode": mode}
    tar_entries["MANIFEST.json"] = {"data": manifest_bytes, "mode": 0o644}
    tar_entries["SHA256SUMS"] = {"data": sums, "mode": 0o644}
    archive = base / "modified-source.tar.zst"
    if tar_mode_overrides:
        base.mkdir(parents=True, exist_ok=True)
        tar_path = base / "modified-source.tar"
        with tarfile.open(tar_path, "w", format=tarfile.PAX_FORMAT) as bundle:
            for name in sorted(tar_entries):
                record = tar_entries[name]
                data = record["data"]
                info = tarfile.TarInfo(name=name)
                info.size = len(data)
                info.mtime = 1733961600
                info.uid = info.gid = 0
                info.uname = info.gname = "root"
                info.mode = tar_mode_overrides.get(name, record["mode"])
                bundle.addfile(info, io.BytesIO(data))
        with open(tar_path, "rb") as source, open(archive, "wb") as out:
            completed = subprocess.run(
                ["zstd", "-19", "--no-progress", "-T1", "-q", "-c"],
                stdin=source, stdout=out, stderr=subprocess.PIPE)
        tar_path.unlink(missing_ok=True)
        if completed.returncode:
            raise AssertionError("zstd fixture compression failed")
    else:
        da.deterministic_tar_zst(archive, tar_entries, 1733961600)
    manifest_path = base / "modified-corresponding-source.manifest.json"
    manifest_path.write_bytes(manifest_bytes)
    return archive, manifest_path


def write_dist_sums(dist):
    names = sorted(p.name for p in Path(dist).iterdir() if p.is_file() and p.name != "SHA256SUMS")
    (Path(dist) / "SHA256SUMS").write_text(
        "".join("%s  %s\n" % (sha_file(Path(dist) / name), name) for name in names))


def run_verify(vr, argv, pins, *, host_posix=None):
    with patched_source_pins(vr.SOURCE_VERIFIER, pins):
        old_host = getattr(vr.SOURCE_VERIFIER, "HOST_POSIX", None)
        if host_posix is not None:
            vr.SOURCE_VERIFIER.HOST_POSIX = host_posix
        try:
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                rc = vr.main(argv)
            text = out.getvalue().strip()
            data = json.loads(text) if text else {}
            return rc, data
        finally:
            if old_host is not None:
                vr.SOURCE_VERIFIER.HOST_POSIX = old_host


def test_cuda_identity_strict():
    vr = load_module("verify_release_test", "tools/verify-release.py")
    qual = json.loads((ROOT / "research/x10.17-relay/LINUX-QUALIFICATION.json").read_text())
    compare = json.loads((ROOT / "research/x10.17-relay/LINUX-SASS-COMPARE.json").read_text())
    package_files = {}
    for build, (compare_key, qual_key, package_name) in vr.CUDA_BUILDS.items():
        package_files[package_name] = {"sha256": sha_bytes(build.encode()),
                                       "bytes": len(build)}
    linux_manifest = {"files": package_files}
    report = {"schema_version": 2, "ok": True, "fatbin": {}, "sass": {},
              "matches": {}, "executables": {}, "expected": {}}
    for build, (compare_key, qual_key, package_name) in vr.CUDA_BUILDS.items():
        report["executables"][build] = {
            "name": package_name,
            "sha256": package_files[package_name]["sha256"],
            "bytes": package_files[package_name]["bytes"],
        }
        fit = qual["build_identities"]["nv_fatbin"][qual_key]
        report["fatbin"][build] = {"sha256": fit["sha256"], "bytes": fit["bytes"], "ok": True}
        report["sass"][build] = {
            key: {"sha256": want["sha256"], "bytes": want["bytes"]}
            for key, want in compare[compare_key]["linux"].items()
        }
        report["matches"][build] = {"fatbin": True, "sass": True}
    info = vr.validate_cuda_identity(report, linux_manifest, qual, compare)
    check(info == {"fatbins": 3, "sass_images": 14}, "complete CUDA identity did not validate")
    mutations = []
    missing = dict(report); missing.pop("fatbin"); mutations.append(("missing map", missing))
    empty = dict(report); empty["matches"] = {}; mutations.append(("empty matches", empty))
    failed = dict(report); failed["ok"] = False; mutations.append(("ok false", failed))
    missing_build = json.loads(json.dumps(report)); missing_build["fatbin"].pop("pool8")
    mutations.append(("missing build", missing_build))
    altered_fat = json.loads(json.dumps(report)); altered_fat["fatbin"]["pool12"]["sha256"] = "0" * 64
    mutations.append(("altered fatbin", altered_fat))
    missing_sass = json.loads(json.dumps(report)); missing_sass["sass"]["pool8"].pop("6sm_120")
    mutations.append(("missing sass image", missing_sass))
    altered_sass = json.loads(json.dumps(report)); altered_sass["sass"]["reference"]["1sm_86"]["sha256"] = "0" * 64
    mutations.append(("altered sass", altered_sass))
    wrong_binding = json.loads(json.dumps(report)); wrong_binding["executables"]["pool8"]["sha256"] = "0" * 64
    mutations.append(("wrong executable binding", wrong_binding))
    extra = json.loads(json.dumps(report)); extra["fatbin"]["extra"] = {}
    mutations.append(("extra build", extra))
    for label, bad in mutations:
        try:
            vr.validate_cuda_identity(bad, linux_manifest, qual, compare)
            check(False, "invalid CUDA evidence accepted: %s" % label)
        except AssertionError:
            check(True, "invalid CUDA evidence rejected: %s" % label)
    for empty_report in ({}, None, {"ok": True}):
        try:
            vr.validate_cuda_identity(empty_report, linux_manifest, qual, compare)
            check(False, "empty CUDA report accepted")
        except (AssertionError, AttributeError):
            check(True, "empty CUDA report rejected")


def test_windows_only_and_integrity_only():
    vr = load_module("verify_release_win", "tools/verify-release.py")
    commit = "1" * 40
    with tempfile.TemporaryDirectory(prefix="tst-win-fixture-") as temporary:
        base = Path(temporary)
        fixture = create_source_fixture(base / "source-fixture", commit)
        pins = fixture["pins"]
        dist = base / "dist"
        dist.mkdir()
        pkg = base / "tst-swap-miner-win64.zip"
        files = make_package_dir(base / "win", "windows", commit)
        make_windows_zip(pkg, files)
        shutil.copyfile(pkg, dist / "tst-swap-miner-win64.zip")
        shutil.copyfile(fixture["archive"], dist / "tst-miner-corresponding-source.tar.zst")
        shutil.copyfile(fixture["manifest_path"], dist / "corresponding-source.manifest.json")
        write_dist_sums(dist)
        rc, data = run_verify(vr, ["--dist", str(dist), "--platform", "windows"], pins)
        check(rc == 0 and data.get("status") == "PASS", "Windows-only distribution did not verify")
        check(data.get("targets") == ["windows"], "Windows-only target selection wrong")
        check(data.get("corresponding_source", {}).get("status") == "PASS",
              "real corresponding-source fixture did not verify in Windows-only run")
        check(data.get("cuda_identity", {}).get("status") == "NOT APPLICABLE",
              "Windows-only should not require Linux CUDA evidence")
        check(data["windows_package"]["smoke"].startswith("NOT RUN"),
              "integrity-only Windows verification must not smoke")
        # Integrity-only must not execute a Linux canary executable either.
        marker = base / "canary-executed"
        canary = ("#!/bin/sh\ntouch " + str(marker) + "\n").encode()
        lfiles = make_package_dir(base / "linux", "linux", commit,
                                  executable_bytes={"tst-swap-miner": canary})
        larchive = base / "linux.tar.zst"
        make_linux_tar_zst(larchive, lfiles)
        work = base / "work"
        work.mkdir()
        vr.verify_linux_package(larchive, work, smoke=False)
        check(not marker.exists(), "integrity-only verification executed package binary")
        # Binding failures: wrong package source commit.
        da = load_module("archive_for_tests5", "tools/distribution_archive.py")
        wrong_files = dict(files)
        wrong_manifest = json.loads(wrong_files["manifest.json"].decode())
        wrong_manifest["tst_miner_commit"] = "2" * 40
        wrong_files["manifest.json"] = json.dumps(
            wrong_manifest, indent=2, sort_keys=True).encode() + b"\n"
        wrong_files["SHA256SUMS"] = da.sha256sums_lines(
            wrong_files, exclude=("SHA256SUMS",)).encode()
        make_windows_zip(pkg, wrong_files)
        shutil.copyfile(pkg, dist / "tst-swap-miner-win64.zip")
        write_dist_sums(dist)
        rc, data = run_verify(vr, ["--dist", str(dist), "--platform", "windows"], pins)
        check(rc != 0 and "commit differs" in data.get("error", ""),
              "wrong source/package commit was accepted")
        make_windows_zip(pkg, files)
        shutil.copyfile(pkg, dist / "tst-swap-miner-win64.zip")
        write_dist_sums(dist)
        # Missing payload executable.
        missing_files = dict(files)
        missing_files.pop("tst-cli.exe")
        missing_manifest = json.loads(missing_files["manifest.json"].decode())
        missing_manifest["files"].pop("tst-cli.exe", None)
        missing_files["manifest.json"] = json.dumps(
            missing_manifest, indent=2, sort_keys=True).encode() + b"\n"
        missing_files["SHA256SUMS"] = da.sha256sums_lines(
            missing_files, exclude=("SHA256SUMS",)).encode()
        missing_zip = base / "missing.zip"
        make_windows_zip(missing_zip, missing_files)
        try:
            vr.verify_windows_package(missing_zip, base / "missing-work", smoke=False)
            check(False, "Windows package missing expected executable accepted")
        except AssertionError:
            check(True, "Windows package missing expected executable rejected")
        # Target/platform mismatch fails rather than silently skipping.
        rc, data = run_verify(vr, ["--dist", str(dist), "--platform", "linux"], pins)
        check(rc != 0 and "missing Linux package" in data.get("error", ""),
              "--platform linux with Windows-only dist did not fail")
        # compare-with runs independently of optional CUDA identity file.
        dist_b = base / "dist-b"
        shutil.copytree(dist, dist_b)
        rc, data = run_verify(vr, ["--dist", str(dist), "--platform", "windows",
                                   "--compare-with", str(dist_b)], pins)
        check(rc == 0 and data.get("comparison", {}).get("status") == "IDENTICAL",
              "compare-with was skipped or failed for identical Windows-only dists")
        (dist_b / "tst-miner-corresponding-source.tar.zst").write_bytes(b"different-source")
        write_dist_sums(dist_b)
        rc, data = run_verify(vr, ["--dist", str(dist), "--platform", "windows",
                                   "--compare-with", str(dist_b)], pins)
        check(rc != 0 and data.get("comparison", {}).get("status") == "DIFFERENT",
              "compare-with difference was not reported")
        # Missing external source manifest is rejected, not silently ignored.
        os.unlink(dist / "corresponding-source.manifest.json")
        write_dist_sums(dist)
        rc, data = run_verify(vr, ["--dist", str(dist), "--platform", "windows"], pins)
        check(rc != 0 and "missing external corresponding-source manifest" in data.get("error", ""),
              "missing source manifest was silently accepted")

def test_workspace_and_privacy_export():
    staging = load_module("stage_inputs_adv", "research/x10.17-relay/cuda/stage_inputs.py")
    privacy = load_module("privacy_export_adv", "tools/privacy_export.py")
    canary_doc = ("# internal\nPool 192.168.1.50:14650 worker --login secretworker.1\n"
                  "/home/alice/private TST-Evidence/foo/bar host Atlas\n").encode()
    sanitized = privacy.sanitize_document("docs/note.md", canary_doc).decode()
    for needle in ("192.168.1.50", "secretworker.1", "/home/alice/", "TST-Evidence", "Atlas"):
        check(needle not in sanitized, "documentation sanitizer left: %s" % needle)
    code = b"// Atlas comment\n--login realworker.1\n"
    check(privacy.sanitize_document("src/file.cpp", code) == code,
          "source code bytes must not be rewritten by documentation export")
    if subprocess.run(["git", "-C", str(ROOT), "cat-file", "-e", staging.WS_COMMIT],
                      capture_output=True).returncode == 0:
        with tempfile.TemporaryDirectory(prefix="tst-ws-adv-") as temporary:
            temp = Path(temporary)
            root = temp / "ws"
            staging.stage_workspace(root, repo=ROOT, overlay_v2=True)
            info = staging.verify_workspace_tree(root, overlay_v2=True)
            check(info["files"] == len(json.loads(
                (ROOT / "research/x10.17-relay/cuda/workspace-lock.json").read_text())["final_files"]),
                "workspace lock inventory count mismatch")
            (root / "unexpected.txt").write_text("extra\n")
            try:
                staging.verify_workspace_tree(root, overlay_v2=True)
                check(False, "unexpected workspace file accepted")
            except ValueError:
                check(True, "unexpected workspace file rejected")
            (root / "unexpected.txt").unlink()
            target = root / "src/README.md"
            if target.exists():
                target.unlink()
                target.symlink_to(root / "LICENSE")
                try:
                    staging.verify_workspace_tree(root, overlay_v2=True)
                    check(False, "workspace symlink accepted")
                except ValueError:
                    check(True, "workspace symlink rejected")


def test_real_source_archive_verification():
    vs = load_module("verify_source_real", "tools/verify-source-archive.py")
    da = load_module("archive_source_real", "tools/distribution_archive.py")
    commit = "1" * 40
    with tempfile.TemporaryDirectory(prefix="tst-real-source-") as temporary:
        base = Path(temporary)
        fx = create_source_fixture(base / "fx", commit)
        json_out = base / "source-verify.json"
        with patched_source_pins(vs, fx["pins"]):
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                rc = vs.main(["--archive", str(fx["archive"]),
                              "--manifest", str(fx["manifest_path"]),
                              "--json-out", str(json_out)])
            data = json.loads(out.getvalue().strip())
            check(rc == 0 and data.get("status") == "PASS",
                  "real source archive fixture did not verify: %s" % data.get("error"))
            check(json_out.is_file(), "source archive verification JSON missing")
            manifest, info = vs.verify_extracted_source(fx["root"], fx["manifest_path"])
            check(manifest["source_commit"] == commit and info["status"] == "PASS",
                  "real extracted source fixture did not verify")
            # Windows-style host mode handling: canonical manifest modes remain authoritative.
            probe = fx["root"] / "tst-miner/CMakeLists.txt"
            old_mode = probe.stat().st_mode & 0o777
            if os.name == "posix":
                os.chmod(probe, 0o600)
                vs.HOST_POSIX = False
                vs.verify_extracted_source(fx["root"], fx["manifest_path"])
                vs.HOST_POSIX = True
                try:
                    vs.verify_extracted_source(fx["root"], fx["manifest_path"])
                    check(False, "POSIX mode mismatch was accepted")
                except AssertionError as exc:
                    check("mode mismatch" in str(exc), "unexpected POSIX mode error: %s" % exc)
                os.chmod(probe, old_mode)
            # Tampered payload, extra file and symlink negative paths.
            target = fx["root"] / "tst-miner/LICENSE"
            original = target.read_bytes()
            target.write_bytes(original + b"tampered")
            try:
                vs.verify_extracted_source(fx["root"], fx["manifest_path"])
                check(False, "tampered source payload accepted")
            except AssertionError:
                check(True, "tampered source payload rejected")
            target.write_bytes(original)
            extra = fx["root"] / "tst-miner/extra.txt"
            extra.write_text("extra\n")
            try:
                vs.verify_extracted_source(fx["root"], fx["manifest_path"])
                check(False, "extra source file accepted")
            except AssertionError:
                check(True, "extra source file rejected")
            extra.unlink()
            if os.name == "posix":
                link = fx["root"] / "tst-miner/symlink"
                link.symlink_to("LICENSE")
                try:
                    vs.verify_extracted_source(fx["root"], fx["manifest_path"])
                    check(False, "source symlink accepted")
                except AssertionError as exc:
                    check("symlink" in str(exc), "unexpected symlink rejection: %s" % exc)
                link.unlink()
            # Missing commit in source manifest.
            bad_archive, bad_manifest_path = rebuild_fixture_archive(
                fx, base / "nocommit",
                manifest_mutator=lambda document: document.pop("source_commit"))
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                rc = vs.main(["--archive", str(bad_archive),
                              "--manifest", str(bad_manifest_path)])
            data = json.loads(out.getvalue().strip())
            check(rc != 0 and "source_commit" in data.get("error", ""),
                  "source manifest without commit was accepted")
            # Canonical TAR mode mismatch is rejected independently of host filesystem.
            mode_archive, mode_manifest = rebuild_fixture_archive(
                fx, base / "mode-mismatch",
                tar_mode_overrides={"tst-miner/CMakeLists.txt": 0o600})
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                rc = vs.main(["--archive", str(mode_archive),
                              "--manifest", str(mode_manifest)])
            data = json.loads(out.getvalue().strip())
            check(rc != 0 and "mode mismatch" in data.get("error", ""),
                  "canonical TAR mode mismatch was accepted")
            # Reserved permission metadata in TAR or manifest is rejected explicitly.
            reserved_archive, reserved_manifest = rebuild_fixture_archive(
                fx, base / "reserved-mode-tar",
                tar_mode_overrides={"tst-miner/CMakeLists.txt": 0o4644})
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                rc = vs.main(["--archive", str(reserved_archive),
                              "--manifest", str(reserved_manifest)])
            data = json.loads(out.getvalue().strip())
            check(rc != 0 and "permission metadata" in data.get("error", ""),
                  "canonical TAR reserved permission metadata was accepted")
            bad_manifest_archive, bad_manifest_path = rebuild_fixture_archive(
                fx, base / "reserved-mode-manifest",
                manifest_mutator=lambda document: document["files"][
                    "tst-miner/CMakeLists.txt"].__setitem__("mode", "04644"))
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                rc = vs.main(["--archive", str(bad_manifest_archive),
                              "--manifest", str(bad_manifest_path)])
            data = json.loads(out.getvalue().strip())
            check(rc != 0 and "non-canonical" in data.get("error", ""),
                  "canonical manifest reserved permission metadata was accepted")
            # Repack preserves manifest modes even when host filesystem bits differ.
            if os.name == "posix":
                os.chmod(probe, 0o600)
            repacked = base / "repacked.tar.zst"
            completed = subprocess.run(
                [sys.executable, str(ROOT / "tools/repack-source-archive.py"),
                 "--extracted-root", str(fx["root"]), "--output", str(repacked)],
                capture_output=True, text=True)
            check(completed.returncode == 0, "source repack failed: %s" % completed.stderr)
            check(sha_file(repacked) == sha_file(fx["archive"]),
                  "repack did not preserve canonical manifest modes")
            if os.name == "posix":
                os.chmod(probe, old_mode)
            # Workspace inventory uses canonical lock modes on non-POSIX hosts.
            staging = load_module("stage_inputs_mode", "research/x10.17-relay/cuda/stage_inputs.py")
            ws = base / "ws"
            (ws / "src").mkdir(parents=True)
            data = b"workspace fixture\n"
            (ws / "src/file.txt").write_bytes(data)
            lock = {
                "schema_version": 1,
                "commit": staging.WS_COMMIT,
                "base_files": {"src/file.txt": {
                    "sha256": sha_bytes(data), "bytes": len(data), "mode": 0o644}},
                "final_files": {"src/file.txt": {
                    "sha256": sha_bytes(data), "bytes": len(data), "mode": 0o644}},
                "final_inventory_sha256": sha_bytes(
                    ("src/file.txt\t%04o\t%s\t%d\n"
                     % (0o644, sha_bytes(data), len(data))).encode()),
            }
            lock_path = base / "ws-lock.json"
            lock_path.write_text(json.dumps(lock, indent=2, sort_keys=True) + "\n")
            if os.name == "posix":
                os.chmod(ws / "src/file.txt", 0o1644)
                try:
                    staging.verify_workspace_tree(ws, overlay_v2=True, lock_path=lock_path)
                    check(False, "POSIX workspace reserved permission metadata accepted")
                except ValueError as exc:
                    check("permission metadata" in str(exc),
                          "unexpected workspace reserved-mode rejection: %s" % exc)
                os.chmod(ws / "src/file.txt", 0o600)
                try:
                    staging.verify_workspace_tree(ws, overlay_v2=True, lock_path=lock_path)
                    check(False, "POSIX workspace mode mismatch accepted")
                except ValueError:
                    check(True, "POSIX workspace mode mismatch rejected")
            old_host = staging.HOST_POSIX
            staging.HOST_POSIX = False
            try:
                result = staging.verify_workspace_tree(ws, overlay_v2=True, lock_path=lock_path)
            finally:
                staging.HOST_POSIX = old_host
            check(result["ok"] and result["inventory_sha256"] == lock["final_inventory_sha256"],
                  "canonical workspace inventory did not survive non-POSIX mode handling")


def _write_tar_zst(path, specs):
    tar_path = Path(str(path) + ".tar")
    with tarfile.open(tar_path, "w", format=tarfile.PAX_FORMAT) as bundle:
        for spec in specs:
            info = tarfile.TarInfo(spec["name"])
            info.mode = spec.get("mode", 0o644)
            info.type = spec.get("type", tarfile.REGTYPE)
            info.linkname = spec.get("linkname", "")
            data = spec.get("data", b"")
            if info.type == tarfile.REGTYPE:
                info.size = len(data)
                bundle.addfile(info, io.BytesIO(data))
            else:
                info.size = 0
                bundle.addfile(info)
    with open(tar_path, "rb") as source, open(path, "wb") as out:
        completed = subprocess.run(["zstd", "-q", "-c"], stdin=source, stdout=out,
                                   stderr=subprocess.PIPE)
    tar_path.unlink(missing_ok=True)
    if completed.returncode:
        raise AssertionError("zstd fixture compression failed")


def test_archive_preflight_hardening():
    da = load_module("archive_hardening", "tools/distribution_archive.py")
    vr = load_module("verify_release_hardening", "tools/verify-release.py")
    vs = load_module("verify_source_hardening", "tools/verify-source-archive.py")
    with tempfile.TemporaryDirectory(prefix="tst-archive-hardening-") as temporary:
        base = Path(temporary)
        bad_names = [
            "../escape.txt", "/absolute.txt", "C:/drive.txt", "C:relative.txt",
            "//server/share/file.txt", "\\\\server\\share\\file.txt",
            "dir\\file.txt", "file.txt:ads", "CON", "aux.txt", "nul.tar",
            "COM1", "lpt9.log", "trailing.", "trailing ", ".", "a/./b", "a//b",
            "a/../b",
            "COM\u00b9", "com\u00b2.txt", "LPT\u00b3.log", "COM\u00b9 .txt",
            "CON .txt", "nul .tar.gz", "COM1 .txt", "LPT9 .log",
            "dir/CON .txt", "LPT\u00b2 .txt",
        ]
        if shutil.which("zstd"):
            for index, name in enumerate(bad_names):
                archive = base / ("bad-name-%d.tar.zst" % index)
                _write_tar_zst(archive, [
                    {"name": "ok.txt", "data": b"ok\n"},
                    {"name": name, "data": b"bad\n"},
                ])
                dest = base / ("dest-name-%d" % index)
                try:
                    da.safe_extract_tar_zst(archive, dest, allow_dirs=True)
                    check(False, "unsafe TAR path accepted: %s" % name)
                except ValueError:
                    check(True, "unsafe TAR path rejected: %s" % name)
                check(not dest.exists(), "TAR destination written before validation: %s" % name)
            collisions = [
                ("duplicate TAR member", [
                    {"name": "a.txt", "data": b"one"},
                    {"name": "a.txt", "data": b"two"}]),
                ("case-colliding TAR member", [
                    {"name": "A.txt", "data": b"one"},
                    {"name": "a.txt", "data": b"two"}]),
                ("normalization-colliding TAR member", [
                    {"name": "e\u0301.txt", "data": b"one"},
                    {"name": "\u00e9.txt", "data": b"two"}]),
                ("TAR file/directory conflict", [
                    {"name": "dir", "data": b"one"},
                    {"name": "dir/file.txt", "data": b"two"}]),
            ]
            for index, (label, specs) in enumerate(collisions):
                archive = base / ("bad-collision-%d.tar.zst" % index)
                _write_tar_zst(archive, specs)
                dest = base / ("dest-collision-%d" % index)
                try:
                    da.safe_extract_tar_zst(archive, dest)
                    check(False, "%s accepted" % label)
                except ValueError:
                    check(True, "%s rejected" % label)
                check(not dest.exists(), "TAR collision wrote destination: %s" % label)
            special_specs = [
                ("TAR symlink", {"name": "link", "type": tarfile.SYMTYPE, "linkname": "a"}),
                ("TAR hardlink", {"name": "link", "type": tarfile.LNKTYPE, "linkname": "a"}),
                ("TAR fifo", {"name": "fifo", "type": tarfile.FIFOTYPE}),
                ("TAR char device", {"name": "char", "type": tarfile.CHRTYPE}),
                ("TAR block device", {"name": "block", "type": tarfile.BLKTYPE}),
            ]
            for index, (label, spec) in enumerate(special_specs):
                archive = base / ("bad-special-%d.tar.zst" % index)
                _write_tar_zst(archive, [spec])
                dest = base / ("dest-special-%d" % index)
                try:
                    da.safe_extract_tar_zst(archive, dest)
                    check(False, "%s accepted" % label)
                except ValueError:
                    check(True, "%s rejected" % label)
                check(not dest.exists(), "TAR special member wrote destination: %s" % label)
            for index, mode in enumerate((0o4644, 0o2644, 0o1644, 0o4000, 0o2000, 0o1000)):
                archive = base / ("bad-mode-%d.tar.zst" % index)
                _write_tar_zst(archive, [
                    {"name": "ok.txt", "data": b"ok\n", "mode": 0o644},
                    {"name": "bad.txt", "data": b"bad\n", "mode": mode},
                ])
                dest = base / ("dest-mode-%d" % index)
                try:
                    da.safe_extract_tar_zst(archive, dest)
                    check(False, "TAR reserved permission metadata accepted: %04o" % mode)
                except ValueError as exc:
                    check("permission metadata" in str(exc),
                          "unexpected TAR mode rejection: %s" % exc)
                check(not dest.exists(),
                      "TAR reserved permission metadata wrote destination: %04o" % mode)
            try:
                da.deterministic_tar_zst(
                    base / "reserved-mode.tar.zst",
                    {"a.txt": {"data": b"x", "mode": 0o4644}}, 1733961600)
                check(False, "deterministic_tar_zst emitted reserved permission metadata")
            except ValueError:
                check(True, "deterministic_tar_zst rejected reserved permission metadata")
            for good_name in ("README.md", "COM10.txt", "console.txt", "nul_helper.txt"):
                check(da.canonical_archive_path(good_name) == good_name,
                      "valid Windows-like name rejected: %s" % good_name)
            for index, (label, specs, kwargs) in enumerate([
                ("TAR member count bound", [
                    {"name": "a", "data": b"a"}, {"name": "b", "data": b"b"}],
                 {"max_members": 1}),
                ("TAR member size bound", [
                    {"name": "a", "data": b"abcd"}], {"max_member_bytes": 3}),
                ("TAR total size bound", [
                    {"name": "a", "data": b"ab"}, {"name": "b", "data": b"cd"}],
                 {"max_total_bytes": 3}),
                ("TAR decompressed size bound", [
                    {"name": "a", "data": b"ab"}], {"max_tar_bytes": 10}),
            ]):
                archive = base / ("bad-limit-%d.tar.zst" % index)
                _write_tar_zst(archive, specs)
                dest = base / ("dest-limit-%d" % index)
                try:
                    da.safe_extract_tar_zst(archive, dest, **kwargs)
                    check(False, "%s accepted" % label)
                except ValueError:
                    check(True, "%s rejected" % label)
                check(not dest.exists(), "TAR bounded extraction wrote destination: %s" % label)
            # Both public extraction entry points reject unsafe TAR paths before writing.
            unsafe_tar = base / "unsafe-entry.tar.zst"
            _write_tar_zst(unsafe_tar, [
                {"name": "ok.txt", "data": b"ok\n"},
                {"name": "../escape.txt", "data": b"bad\n"}])
            for label, extractor in (
                    ("verify-release", lambda d: vr.safe_extract_tar_zst(unsafe_tar, d)),
                    ("verify-source-archive", lambda d: vs.extract_archive(unsafe_tar, d))):
                dest = base / ("entry-" + label)
                try:
                    extractor(dest)
                    check(False, "%s accepted unsafe TAR path" % label)
                except (AssertionError, ValueError):
                    check(True, "%s rejected unsafe TAR path" % label)
                check(not dest.exists() and not (base / "escape.txt").exists(),
                      "%s wrote files for unsafe TAR" % label)
        # ZIP hardening.
        def make_bad_zip(path, specs):
            with warnings.catch_warnings():
                warnings.simplefilter("ignore")
                with ZipFile(path, "w", compression=ZIP_DEFLATED) as zipped:
                    for spec in specs:
                        raw_name = spec["name"]
                        info = ZipInfo("placeholder", date_time=(1980, 1, 1, 0, 0, 0))
                        info.filename = raw_name
                        info.orig_filename = raw_name
                        info.create_system = 3
                        info.compress_type = spec.get("compress_type", ZIP_DEFLATED)
                        info.external_attr = spec.get("external_attr", 0o100644 << 16)
                        zipped.writestr(info, spec.get("data", b""))
        zip_bad_names = [name for name in bad_names if not name.endswith("/")]
        for index, name in enumerate(zip_bad_names):
            archive = base / ("bad-name-%d.zip" % index)
            make_bad_zip(archive, [
                {"name": "ok.txt", "data": b"ok\n"},
                {"name": name, "data": b"bad\n"},
            ])
            dest = base / ("zip-dest-name-%d" % index)
            try:
                da.safe_extract_zip(archive, dest)
                check(False, "unsafe ZIP path accepted: %s" % name)
            except ValueError:
                check(True, "unsafe ZIP path rejected: %s" % name)
            check(not dest.exists(), "ZIP destination written before validation: %s" % name)
        zip_collisions = [
            ("duplicate ZIP member", [
                {"name": "a.txt", "data": b"one"}, {"name": "a.txt", "data": b"two"}]),
            ("case-colliding ZIP member", [
                {"name": "A.txt", "data": b"one"}, {"name": "a.txt", "data": b"two"}]),
            ("normalization-colliding ZIP member", [
                {"name": "e\u0301.txt", "data": b"one"},
                {"name": "\u00e9.txt", "data": b"two"}]),
            ("ZIP file/directory conflict", [
                {"name": "dir", "data": b"one"},
                {"name": "dir/file.txt", "data": b"two"}]),
        ]
        for index, (label, specs) in enumerate(zip_collisions):
            archive = base / ("bad-collision-%d.zip" % index)
            make_bad_zip(archive, specs)
            dest = base / ("zip-dest-collision-%d" % index)
            try:
                da.safe_extract_zip(archive, dest)
                check(False, "%s accepted" % label)
            except ValueError:
                check(True, "%s rejected" % label)
            check(not dest.exists(), "ZIP collision wrote destination: %s" % label)
        zip_specials = [
            ("ZIP symlink", {"name": "link", "external_attr": (stat.S_IFLNK | 0o777) << 16}),
            ("ZIP fifo", {"name": "fifo", "external_attr": (stat.S_IFIFO | 0o644) << 16}),
            ("ZIP char device", {"name": "char", "external_attr": (stat.S_IFCHR | 0o644) << 16}),
            ("ZIP directory member", {"name": "dir/", "external_attr": (stat.S_IFDIR | 0o755) << 16}),
        ]
        for index, (label, spec) in enumerate(zip_specials):
            archive = base / ("bad-special-%d.zip" % index)
            make_bad_zip(archive, [spec])
            dest = base / ("zip-dest-special-%d" % index)
            try:
                da.safe_extract_zip(archive, dest, allow_dirs=False)
                check(False, "%s accepted" % label)
            except ValueError:
                check(True, "%s rejected" % label)
            check(not dest.exists(), "ZIP special member wrote destination: %s" % label)
        for index, mode in enumerate((0o4644, 0o2644, 0o1644)):
            archive = base / ("bad-mode-%d.zip" % index)
            make_bad_zip(archive, [{
                "name": "bad.txt", "data": b"bad\n",
                "external_attr": (stat.S_IFREG | mode) << 16,
            }])
            dest = base / ("zip-dest-mode-%d" % index)
            try:
                da.safe_extract_zip(archive, dest)
                check(False, "ZIP reserved permission metadata accepted: %04o" % mode)
            except ValueError as exc:
                check("permission metadata" in str(exc),
                      "unexpected ZIP mode rejection: %s" % exc)
            check(not dest.exists(),
                  "ZIP reserved permission metadata wrote destination: %04o" % mode)
        for index, (label, specs, kwargs) in enumerate([
            ("ZIP member count bound", [
                {"name": "a", "data": b"a"}, {"name": "b", "data": b"b"}],
             {"max_members": 1}),
            ("ZIP member size bound", [
                {"name": "a", "data": b"abcd"}], {"max_member_bytes": 3}),
            ("ZIP total size bound", [
                {"name": "a", "data": b"ab"}, {"name": "b", "data": b"cd"}],
             {"max_total_bytes": 3}),
        ]):
            archive = base / ("bad-limit-%d.zip" % index)
            make_bad_zip(archive, specs)
            dest = base / ("zip-dest-limit-%d" % index)
            try:
                da.safe_extract_zip(archive, dest, **kwargs)
                check(False, "%s accepted" % label)
            except ValueError:
                check(True, "%s rejected" % label)
            check(not dest.exists(), "ZIP bounded extraction wrote destination: %s" % label)
        # Integration: verify-release rejects an unsafe ZIP before writing.
        malicious_zip = base / "malicious-windows.zip"
        make_bad_zip(malicious_zip, [
            {"name": "ok.txt", "data": b"ok\n"},
            {"name": "../escape.txt", "data": b"bad\n"}])
        work = base / "verify-malicious-work"
        work.mkdir()
        try:
            vr.verify_windows_package(malicious_zip, work, smoke=False)
            check(False, "verify-release accepted unsafe ZIP")
        except (AssertionError, ValueError):
            check(True, "verify-release rejected unsafe ZIP")
        check(not (work / "windows-package").exists() and not (base / "escape.txt").exists(),
              "verify-release wrote files for unsafe ZIP")


def test_verification_before_smoke_ordering():
    vr = load_module("verify_release_order", "tools/verify-release.py")
    commit = "1" * 40
    with tempfile.TemporaryDirectory(prefix="tst-smoke-order-") as temporary:
        base = Path(temporary)
        fixture = create_source_fixture(base / "source-fixture", commit)
        pins = fixture["pins"]
        dist = base / "dist"
        dist.mkdir()
        shutil.copyfile(fixture["archive"], dist / "tst-miner-corresponding-source.tar.zst")
        shutil.copyfile(fixture["manifest_path"],
                        dist / "corresponding-source.manifest.json")
        marker = base / "canary-executed"
        canary = ("#!/bin/sh\ntouch " + str(marker)
                  + "\necho 'TST Miner tst-miner DIAGNOSTICS'\n").encode()
        files = make_package_dir(base / "linux-wrong-commit", "linux", "2" * 40,
                                 executable_bytes={"tst-swap-miner": canary})
        pkg = dist / "tst-swap-miner-linux-x86_64.tar.zst"
        make_linux_tar_zst(pkg, files)
        write_dist_sums(dist)
        rc, data = run_verify(vr, ["--dist", str(dist), "--platform", "linux", "--smoke"],
                              pins)
        check(rc != 0, "wrong-commit package with --smoke did not fail")
        check("commit differs" in data.get("error", ""),
              "wrong source commit was not rejected before smoke: %s" % data.get("error"))
        check(not marker.exists(),
              "package executable executed before source/commit verification completed")


def main():
    test_cuda_identity_strict()
    test_windows_only_and_integrity_only()
    test_real_source_archive_verification()
    test_archive_preflight_hardening()
    test_workspace_and_privacy_export()
    test_verification_before_smoke_ordering()
    print("PASS: %d DIST-001C adversarial distribution contracts" % CHECKS)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
