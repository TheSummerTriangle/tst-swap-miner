#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify DIST-001 Linux/Windows release packages, corresponding source and CUDA identity.

Integrity verification is separate from executable smoke testing: no package
executable is run unless --smoke is explicitly supplied on a matching native
host. Integrity verification is not a signature/authentication check.
"""
import argparse
import hashlib
import importlib.util
import json
import os
import subprocess
import sys
sys.dont_write_bytecode = True
import tempfile
from pathlib import Path
from zipfile import ZipFile

HERE = Path(__file__).resolve().parent
REPO_DEFAULT = HERE.parents[0]
sys.path.insert(0, str(HERE))
import distribution_archive as da  # noqa: E402

CHECKS = 0
LINUX_EXECUTABLES = {
    "tst-swap-miner", "tst-miner", "tst-miner-12g", "tst-miner-8g", "track-a-reference",
    "tst-cli", "tst-verify", "tst-solve", "tst-session",
}
WINDOWS_EXECUTABLES = {
    "tst-swap-miner.exe", "tst-miner.exe", "tst-cli.exe", "tst-miner-12g.exe",
    "tst-miner-8g.exe", "track-a-reference.exe",
}
COMMON_PAYLOAD = {
    "LICENSE", "LICENSE.yyjson", "LICENSE.blake2", "LICENSE.tromp",
    "LICENSE.swap", "LICENSE.tari", "NOTICE.tari",
}
LINUX_PAYLOAD = COMMON_PAYLOAD | LINUX_EXECUTABLES | {"README-LINUX.md"}
WINDOWS_PAYLOAD = COMMON_PAYLOAD | WINDOWS_EXECUTABLES | {"README-WINDOWS.md"}
CUDA_BUILDS = {
    "reference": ("ref", "reference", "track-a-reference"),
    "pool12": ("12g", "pool12", "tst-miner-12g"),
    "pool8": ("8g", "pool8", "tst-miner-8g"),
}


def load_source_verifier():
    path = HERE / "verify-source-archive.py"
    spec = importlib.util.spec_from_file_location("tst_verify_source_archive", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


SOURCE_VERIFIER = load_source_verifier()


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
        check(sep == "  " and len(digest) == 64 and bool(name), "malformed SHA256SUMS line")
        check(name not in result, "duplicate SHA256SUMS entry: %s" % name)
        result[name] = digest
    return result


def verify_tree_metadata(root, manifest_name, sums_name, expected_format=None):
    root = Path(root)
    manifest_path = root / manifest_name
    sums_path = root / sums_name
    check(manifest_path.is_file(), "missing %s" % manifest_name)
    check(sums_path.is_file(), "missing %s" % sums_name)
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    sums = parse_sums(sums_path.read_text(encoding="utf-8"))
    actual = sorted(p.relative_to(root).as_posix() for p in root.rglob("*") if p.is_file())
    check(set(actual) == set(sums) | {sums_name},
          "SHA256SUMS inventory mismatch: %s" % (set(actual) ^ (set(sums) | {sums_name})))
    check(manifest_name in sums, "%s not covered by %s" % (manifest_name, sums_name))
    for name in actual:
        if name == sums_name:
            continue
        check(sha(root / name) == sums.get(name), "hash mismatch for %s" % name)
    check(manifest.get("manifest_self_exclusion") == [manifest_name, sums_name],
          "manifest self-exclusion is not explicit")
    files = manifest.get("files")
    check(isinstance(files, dict), "manifest files map missing")
    expected_files = set(actual) - {manifest_name, sums_name}
    check(set(files) == expected_files,
          "manifest payload coverage mismatch: %s" % (set(files) ^ expected_files))
    for name, record in files.items():
        check(isinstance(record, dict), "manifest entry is not an object: %s" % name)
        check(record.get("sha256") == sha(root / name), "manifest sha mismatch: %s" % name)
        check(record.get("bytes") == (root / name).stat().st_size,
              "manifest byte size mismatch: %s" % name)
    if expected_format:
        check(manifest.get("format") == expected_format,
              "unexpected manifest format: %s" % manifest.get("format"))
    return manifest, sums


def safe_extract_tar_zst(archive, destination, *, allow_dirs=True):
    destination = Path(destination)
    try:
        da.safe_extract_tar_zst(archive, destination, allow_dirs=allow_dirs)
    except ValueError as exc:
        raise AssertionError(str(exc))
    return destination


def clean_env(home, windows=False):
    home.mkdir(parents=True, exist_ok=True)
    if windows:
        env = dict(os.environ)
        env["LOCALAPPDATA"] = str(home / "local")
        env["APPDATA"] = str(home / "roaming")
        env["USERPROFILE"] = str(home)
        env["TST_CUDA_DRIVER_LIB"] = str(home / "nonexistent-nvcuda.dll")
        return env
    return {
        "HOME": str(home),
        "XDG_CONFIG_HOME": str(home / "config"),
        "XDG_STATE_HOME": str(home / "state"),
        "TST_CUDA_DRIVER_LIB": "/nonexistent/libcuda.so.1",
        "LANG": "C.UTF-8",
        "LC_ALL": "C.UTF-8",
        "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
    }


def run_smoke(command, home, cwd, windows=False):
    completed = subprocess.run([str(c) for c in command], capture_output=True, text=True,
                               timeout=30, env=clean_env(home, windows), cwd=str(cwd))
    check(completed.returncode == 0,
          "driverless command failed (%s): %s" % (" ".join(map(str, command)), completed.stderr[:300]))
    return completed.stdout + completed.stderr


def linux_smoke(root, work):
    home = work / "home-linux"
    out = run_smoke([root / "tst-swap-miner", "--help"], home, root)
    check("TST Swap Miner" in out, "launcher help missing identity")
    out = run_smoke([root / "tst-swap-miner", "--version"], home, root)
    check(out.startswith("tst-swap-miner "), "launcher version missing identity")
    # The historical name must keep working and keep its historical identity line.
    out = run_smoke([root / "tst-miner", "--version"], home, root)
    check(out.startswith("tst-miner "), "compatibility launcher version missing identity")
    check((root / "tst-miner").read_bytes() == (root / "tst-swap-miner").read_bytes(),
          "compatibility launcher differs from tst-swap-miner")
    out = run_smoke([root / "tst-cli", "--list-profiles"], home, root)
    check("default" in out, "driverless profile listing failed")
    generated = home / "generated.json"
    run_smoke([root / "tst-cli", "--generate-config", str(generated)], home, root)
    check(generated.is_file(), "driverless config generation failed")
    out = run_smoke([root / "tst-cli", "--validate-config", str(generated)], home, root)
    check("configuration valid" in out, "driverless config validation failed")
    out = run_smoke([root / "tst-cli", "--diagnostics"], home, root)
    check("DIAGNOSTICS" in out, "driverless diagnostics failed")
    out = run_smoke([root / "tst-swap-miner", "--diagnostics"], home, root)
    check("DIAGNOSTICS" in out, "launcher-routed driverless diagnostics failed")


def windows_smoke(root, work):
    home = work / "home-windows"
    out = run_smoke([root / "tst-swap-miner.exe", "--help"], home, root, windows=True)
    check("TST Swap Miner" in out, "Windows launcher help missing identity")
    out = run_smoke([root / "tst-swap-miner.exe", "--version"], home, root, windows=True)
    check(out.startswith("tst-swap-miner "), "Windows launcher version missing identity")
    out = run_smoke([root / "tst-miner.exe", "--version"], home, root, windows=True)
    check(out.startswith("tst-miner "), "Windows compatibility launcher version missing identity")
    check((root / "tst-miner.exe").read_bytes() == (root / "tst-swap-miner.exe").read_bytes(),
          "Windows compatibility launcher differs from tst-swap-miner.exe")
    out = run_smoke([root / "tst-cli.exe", "--list-profiles"], home, root, windows=True)
    check("default" in out, "Windows driverless profile listing failed")
    out = run_smoke([root / "tst-cli.exe", "--diagnostics"], home, root, windows=True)
    check("DIAGNOSTICS" in out, "Windows driverless diagnostics failed")


def smoke_linux_package(root, work):
    if not sys.platform.startswith("linux"):
        return "NOT RUN (Linux package smoke requires a Linux host)"
    linux_smoke(root, work)
    return "PASS"


def smoke_windows_package(root, work):
    if os.name != "nt":
        return "NOT RUN (Windows package smoke requires a native Windows host)"
    windows_smoke(root, work)
    return "PASS"


def validate_commit(manifest, source_commit, expected_commit):
    commit = manifest.get("tst_miner_commit")
    check(isinstance(commit, str) and len(commit) == 40
          and all(c in "0123456789abcdef" for c in commit),
          "package manifest missing/invalid tst_miner_commit")
    check(commit == source_commit, "package commit differs from corresponding-source commit")
    if expected_commit:
        check(commit == expected_commit, "package source commit differs from expected commit")
    identity = manifest.get("build_identity")
    check(isinstance(identity, str) and len(identity) == 64,
          "package manifest missing/invalid build_identity")
    return commit


def verify_linux_package(archive, work, *, smoke=False):
    check(archive.is_file(), "missing Linux package: %s" % archive)
    root = safe_extract_tar_zst(archive, work / "linux-package")
    manifest, sums = verify_tree_metadata(root, "manifest.json", "SHA256SUMS",
                                          "tst-miner-linux-x86_64-v1")
    check(set(manifest["files"]) == LINUX_PAYLOAD,
          "Linux executable/payload inventory mismatch: %s"
          % (set(manifest["files"]) ^ LINUX_PAYLOAD))
    for field in ("version", "build_identity", "tst_miner_commit", "target",
                  "toolchain", "licenses", "supported_hardware", "driver_requirements",
                  "qualification_limitations"):
        check(field in manifest, "manifest missing field: %s" % field)
    for exe in sorted(LINUX_EXECUTABLES):
        check(os.access(root / exe, os.X_OK), "package executable not executable: %s" % exe)
    if smoke:
        smoke_status = smoke_linux_package(root, work)
    else:
        smoke_status = "NOT RUN (integrity-only; pass --smoke on a trusted native host)"
    return manifest, {"package": archive.name, "files": len(manifest["files"]),
                      "smoke": smoke_status}, root


def verify_windows_package(archive, work, *, smoke=False):
    check(archive.is_file(), "missing Windows package: %s" % archive)
    root = work / "windows-package"
    try:
        da.safe_extract_zip(archive, root, allow_dirs=False)
    except ValueError as exc:
        raise AssertionError(str(exc))
    manifest, sums = verify_tree_metadata(root, "manifest.json", "SHA256SUMS",
                                          "tst-miner-windows-x64-v1")
    check(set(manifest["files"]) == WINDOWS_PAYLOAD,
          "Windows executable/payload inventory mismatch: %s"
          % (set(manifest["files"]) ^ WINDOWS_PAYLOAD))
    for field in ("version", "build_identity", "tst_miner_commit", "target",
                  "toolchain", "licenses", "supported_hardware", "driver_requirements",
                  "qualification_limitations", "previous_zip_comparison"):
        check(field in manifest, "Windows manifest missing field: %s" % field)
    if smoke:
        smoke_status = smoke_windows_package(root, work)
    else:
        smoke_status = "NOT RUN (integrity-only; pass --smoke on a trusted native host)"
    return manifest, {"package": archive.name, "files": len(manifest["files"]),
                      "smoke": smoke_status}, root


def validate_cuda_identity(report, linux_manifest, qualification, sass_compare):
    check(isinstance(report, dict) and report.get("ok") is True,
          "CUDA identity report is missing/empty/failed")
    check(set(report.get("fatbin", {})) == set(CUDA_BUILDS),
          "CUDA identity report fatbin builds incomplete")
    check(set(report.get("sass", {})) == set(CUDA_BUILDS),
          "CUDA identity report SASS builds incomplete")
    check(set(report.get("matches", {})) == set(CUDA_BUILDS),
          "CUDA identity report matches builds incomplete")
    check(set(report.get("executables", {})) == set(CUDA_BUILDS),
          "CUDA identity report executable bindings incomplete")
    total_images = 0
    package_files = linux_manifest["files"]
    for build, (compare_key, qual_key, package_name) in CUDA_BUILDS.items():
        exe = report["executables"].get(build, {})
        check(exe.get("name") == package_name, "CUDA identity executable name mismatch: %s" % build)
        check(package_name in package_files, "package missing CUDA-bound executable: %s" % package_name)
        check(exe.get("sha256") == package_files[package_name]["sha256"]
              and exe.get("bytes") == package_files[package_name]["bytes"],
              "CUDA identity is not bound to packaged executable bytes: %s" % build)
        expected_fat = qualification["build_identities"]["nv_fatbin"][qual_key]
        fit = report["fatbin"].get(build, {})
        check(fit.get("sha256") and fit.get("bytes")
              and fit.get("sha256") == expected_fat["sha256"]
              and fit.get("bytes") == expected_fat["bytes"]
              and fit.get("ok") is True,
              "qualified fatbinary mismatch: %s" % build)
        check(report["matches"][build].get("fatbin") is True,
              "CUDA identity fatbin match flag false: %s" % build)
        expected_images = sass_compare[compare_key]["linux"]
        got_images = report["sass"].get(build, {})
        check(isinstance(got_images, dict) and set(got_images) == set(expected_images),
              "CUDA SASS image coverage mismatch: %s" % build)
        for key, want in expected_images.items():
            got = got_images.get(key)
            check(isinstance(got, dict) and got.get("bytes") and got.get("sha256")
                  and got.get("bytes") == want["bytes"]
                  and got.get("sha256") == want["sha256"],
                  "qualified SASS image mismatch: %s:%s" % (build, key))
            total_images += 1
        check(report["matches"][build].get("sass") is True,
              "CUDA identity SASS match flag false: %s" % build)
    check(total_images == 14, "complete 14-image SASS coverage required, got %d" % total_images)
    return {"fatbins": len(CUDA_BUILDS), "sass_images": total_images}


def cuda_identity_evidence(args, dist, work, linux_manifest, linux_root, source_root):
    qual_path = source_root / "tst-miner/research/x10.17-relay/LINUX-QUALIFICATION.json"
    sass_path = source_root / "tst-miner/research/x10.17-relay/LINUX-SASS-COMPARE.json"
    check(qual_path.is_file() and sass_path.is_file(),
          "corresponding source lacks pinned CUDA qualification evidence")
    qualification = json.loads(qual_path.read_text(encoding="utf-8"))
    sass_compare = json.loads(sass_path.read_text(encoding="utf-8"))
    report_path = args.cuda_identity or (dist / "cuda-identity.json")
    archived_report = None
    if report_path.is_file():
        archived_report = json.loads(report_path.read_text(encoding="utf-8"))
        validate_cuda_identity(archived_report, linux_manifest, qualification, sass_compare)
    independent_report = None
    if args.cuobjdump:
        independent_path = work / "independent-cuda-identity.json"
        completed = subprocess.run([
            sys.executable, str(HERE / "verify-cuda-identity.py"),
            "--reference", str(linux_root / "track-a-reference"),
            "--pool12", str(linux_root / "tst-miner-12g"),
            "--pool8", str(linux_root / "tst-miner-8g"),
            "--cuobjdump", str(args.cuobjdump),
            "--qualification", str(qual_path),
            "--sass-compare", str(sass_path),
            "--json-out", str(independent_path),
        ], capture_output=True, text=True)
        check(completed.returncode == 0,
              "independent cuobjdump CUDA identity extraction failed: " + completed.stderr[:300])
        independent_report = json.loads(independent_path.read_text(encoding="utf-8"))
        validate_cuda_identity(independent_report, linux_manifest, qualification, sass_compare)
        if archived_report is not None:
            for key in ("executables", "fatbin", "sass", "matches"):
                check(archived_report.get(key) == independent_report.get(key),
                      "archived CUDA identity differs from independent extraction: %s" % key)
        return {"status": "PASS", "mode": "independent-extraction",
                "receipt_present": archived_report is not None,
                "sass_verification": "independent cuobjdump extraction",
                "fatbins": 3, "sass_images": 14,
                "matches": independent_report["matches"]}
    check(archived_report is not None,
          "missing CUDA identity evidence (supply cuda-identity.json or --cuobjdump)")
    return {"status": "PASS", "mode": "receipt-only",
            "receipt_present": True,
            "sass_verification": "receipt-only (complete 14-image hashes bound to packaged executables; cuobjdump not rerun)",
            "fatbins": 3, "sass_images": 14,
            "matches": archived_report["matches"]}


def verify_dist_sums(dist_dir):
    dist_dir = Path(dist_dir)
    sums_path = dist_dir / "SHA256SUMS"
    check(sums_path.is_file(), "missing dist/SHA256SUMS: %s" % dist_dir)
    sums = parse_sums(sums_path.read_text(encoding="utf-8"))
    actual = sorted(p.name for p in dist_dir.iterdir() if p.is_file())
    check(set(actual) == set(sums) | {"SHA256SUMS"},
          "dist SHA256SUMS inventory mismatch: %s" % (set(actual) ^ (set(sums) | {"SHA256SUMS"})))
    for name, digest in sums.items():
        check(sha(dist_dir / name) == digest, "dist hash mismatch: %s" % name)
    return sums


def select_targets(args, dist):
    default_linux = dist / "tst-swap-miner-linux-x86_64.tar.zst"
    default_windows = dist / "tst-swap-miner-win64.zip"
    targets = []
    if args.platform == "auto":
        if args.package or args.windows_package:
            if args.package:
                targets.append("linux")
            if args.windows_package:
                targets.append("windows")
        else:
            if default_linux.is_file():
                targets.append("linux")
            if default_windows.is_file():
                targets.append("windows")
    else:
        if args.platform in ("linux", "both"):
            targets.append("linux")
        if args.platform in ("windows", "both"):
            targets.append("windows")
        if args.package and "linux" not in targets:
            raise AssertionError("--package conflicts with --platform %s" % args.platform)
        if args.windows_package and "windows" not in targets:
            raise AssertionError("--windows-package conflicts with --platform %s" % args.platform)
    check(bool(targets), "no binary package target requested or discovered")
    return targets


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dist", type=Path, default=REPO_DEFAULT / "dist")
    parser.add_argument("--platform", choices=("auto", "linux", "windows", "both"), default="auto")
    parser.add_argument("--package", type=Path, help="Linux .tar.zst package")
    parser.add_argument("--windows-package", type=Path, help="Windows .zip package")
    parser.add_argument("--source-archive", type=Path)
    parser.add_argument("--source-manifest", type=Path)
    parser.add_argument("--compare-with", type=Path)
    parser.add_argument("--expect-commit")
    parser.add_argument("--cuda-identity", type=Path)
    parser.add_argument("--cuobjdump", type=Path,
                        help="rerun cuobjdump for independent CUDA identity verification")
    parser.add_argument("--smoke", action="store_true",
                        help="explicitly run driverless smoke tests on a matching native host")
    parser.add_argument("--json", type=Path)
    args = parser.parse_args(argv)
    dist = args.dist.resolve()
    result = {"checks": 0, "format": "DIST-001B verification",
              "integrity_only": not args.smoke,
              "smoke_requested": bool(args.smoke)}
    try:
        targets = select_targets(args, dist)
        result["targets"] = targets
        dist_sums = verify_dist_sums(dist)
        result["dist_sha256sums"] = "PASS"
        if args.compare_with:
            other = Path(args.compare_with)
            other_sums = verify_dist_sums(other)
            comparison = {"with": str(other),
                          "status": "IDENTICAL" if other_sums == dist_sums else "DIFFERENT"}
            result["comparison"] = comparison
            check(other_sums == dist_sums, "clean-room dist SHA256SUMS differ")
        source_archive = args.source_archive or (dist / "tst-miner-corresponding-source.tar.zst")
        source_manifest_path = args.source_manifest or (dist / "corresponding-source.manifest.json")
        check(source_archive.is_file(), "missing corresponding-source archive: %s" % source_archive)
        check(source_manifest_path.is_file(),
              "missing external corresponding-source manifest: %s" % source_manifest_path)
        with tempfile.TemporaryDirectory(prefix="tst-verify-release-") as temporary:
            work = Path(temporary)
            extracted = SOURCE_VERIFIER.extract_archive(
                source_archive, work / "source", return_modes=True)
            if isinstance(extracted, tuple):
                source_root, canonical_modes = extracted
            else:
                source_root, canonical_modes = extracted, None
            source_manifest, source_info = SOURCE_VERIFIER.verify_extracted_source(
                source_root, source_manifest_path, canonical_modes=canonical_modes)
            result["corresponding_source"] = source_info
            pending_smoke = []
            for target in targets:
                if target == "linux":
                    archive = args.package or (dist / "tst-swap-miner-linux-x86_64.tar.zst")
                    manifest, info, pkg_root = verify_linux_package(archive, work, smoke=False)
                    validate_commit(manifest, source_manifest["source_commit"], args.expect_commit)
                    linux_coverage = {f"linux:{name}" for name in LINUX_EXECUTABLES}
                    check(linux_coverage <= set(source_manifest["executables"]),
                          "corresponding source lacks Linux executable coverage")
                    result["linux_package"] = info
                    result["cuda_identity"] = cuda_identity_evidence(
                        args, dist, work, manifest, pkg_root, source_root)
                    pending_smoke.append((target, pkg_root, info))
                elif target == "windows":
                    archive = args.windows_package or (dist / "tst-swap-miner-win64.zip")
                    manifest, info, pkg_root = verify_windows_package(archive, work, smoke=False)
                    validate_commit(manifest, source_manifest["source_commit"], args.expect_commit)
                    windows_coverage = {f"windows:{name}" for name in WINDOWS_EXECUTABLES}
                    check(windows_coverage <= set(source_manifest["executables"]),
                          "corresponding source lacks Windows executable coverage")
                    result["windows_package"] = info
                    pending_smoke.append((target, pkg_root, info))
            if "linux" not in targets:
                result["cuda_identity"] = {
                    "status": "NOT APPLICABLE",
                    "reason": "no Linux binary package verified",
                }
            if args.smoke:
                for target, pkg_root, info in pending_smoke:
                    if target == "linux":
                        info["smoke"] = smoke_linux_package(pkg_root, work)
                    else:
                        info["smoke"] = smoke_windows_package(pkg_root, work)
        result["checks"] = CHECKS + SOURCE_VERIFIER.CHECKS
        result["status"] = "PASS"
        print(json.dumps(result, indent=2, sort_keys=True))
        if args.json:
            args.json.parent.mkdir(parents=True, exist_ok=True)
            args.json.write_text(json.dumps(result, indent=2, sort_keys=True) + "\n")
        return 0
    except Exception as exc:
        result["checks"] = CHECKS + SOURCE_VERIFIER.CHECKS
        result["status"] = "FAIL"
        result["error"] = str(exc) if isinstance(exc, AssertionError) else repr(exc)
        print(json.dumps(result, indent=2, sort_keys=True))
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
