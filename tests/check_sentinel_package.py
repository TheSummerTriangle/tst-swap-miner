# SPDX-License-Identifier: GPL-3.0-or-later
"""Sentinel package integrity and extracted-package smoke harness.

Stages an explicitly labelled CPU stand-in archive from the built binaries,
writes a SHA-256 manifest, extracts it into a clean directory and runs the
driverless commands. It then proves that tampered, missing, extra and unsafe
archive members fail closed. This is not evidence for a final CUDA release
package; the receipt records that separately as BLOCKED.
"""
import hashlib
import json
import os
import pathlib
import platform
import shutil
import subprocess
import sys
import tarfile
import tempfile

session, cli, source = sys.argv[1:]
source = pathlib.Path(source)
checks = 0


def check(ok, why):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(why)


def sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def payload_files(root):
    metadata = {"MANIFEST.json", "SHA256SUMS"}
    return sorted(str(path.relative_to(root)) for path in root.rglob("*")
                  if path.is_file() and path.name not in metadata)


def verify(root):
    manifest_path = root / "MANIFEST.json"
    sums_path = root / "SHA256SUMS"
    if not manifest_path.is_file() or not sums_path.is_file():
        raise AssertionError("package metadata missing")
    manifest = json.loads(manifest_path.read_text())
    if not manifest.get("cpu_standin") or manifest.get("release_qualified"):
        raise AssertionError("stand-in package labelled as a release")
    expected = manifest["files"]
    actual = payload_files(root)
    missing = sorted(set(expected) - set(actual))
    extra = sorted(set(actual) - set(expected))
    if missing or extra:
        raise AssertionError(f"package inventory mismatch missing={missing} extra={extra}")
    sums = {}
    for line in sums_path.read_text().splitlines():
        digest, name = line.split("  ", 1)
        sums[name] = digest
    for name in expected:
        digest = sha256(root / name)
        if sums.get(name) != digest or manifest["files"][name] != digest:
            raise AssertionError(f"package hash mismatch: {name}")
    return manifest


def extract(archive, destination):
    destination.mkdir()
    with tarfile.open(archive, "r:gz") as bundle:
        for member in bundle.getmembers():
            path = pathlib.PurePosixPath(member.name)
            if path.is_absolute() or ".." in path.parts or member.issym() or member.islnk():
                raise AssertionError(f"unsafe archive member: {member.name}")
        bundle.extractall(destination)


def run(program, args, home):
    env = {
        "HOME": str(home),
        "XDG_CONFIG_HOME": str(home / "config"),
        "XDG_STATE_HOME": str(home / "state"),
        "TST_CUDA_DRIVER_LIB": "/nonexistent/libcuda.so.1",
        "LANG": "C.UTF-8",
        "LC_ALL": "C.UTF-8",
        "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
    }
    home.mkdir(parents=True, exist_ok=True)
    return subprocess.run([str(program), *args], capture_output=True, text=True, timeout=30, env=env)


with tempfile.TemporaryDirectory(prefix="tst-sentinel-package-") as temporary:
    root = pathlib.Path(temporary)
    stage = root / "stage"
    (stage / "bin").mkdir(parents=True)
    (stage / "docs").mkdir()
    shutil.copy2(cli, stage / "bin" / "tst-cli")
    shutil.copy2(session, stage / "bin" / "tst-session")
    (stage / "README.txt").write_text(
        "TST Miner CPU stand-in package for Sentinel harness testing. No CUDA release.\n")
    (stage / "docs" / "SENTINEL.txt").write_text(
        "Synthetic package fixture. Not a distribution artifact.\n")

    files = {name: sha256(stage / name) for name in payload_files(stage)}
    manifest = {
        "name": "tst-miner-cpu-standin",
        "version": "2.3.0-early-access",
        "platform": sys.platform,
        "machine": platform.machine(),
        "cpu_standin": True,
        "release_qualified": False,
        "files": files,
    }
    (stage / "MANIFEST.json").write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n")
    (stage / "SHA256SUMS").write_text("".join(f"{digest}  {name}\n" for name, digest in files.items()))

    archive = root / "tst-miner-cpu-standin.tar.gz"
    with tarfile.open(archive, "w:gz") as bundle:
        for path in sorted(stage.rglob("*")):
            bundle.add(path, arcname=str(path.relative_to(stage)))

    extracted = root / "extracted"
    extract(archive, extracted)
    verified = verify(extracted)
    check(verified["files"] == files, "extracted manifest differs from staged manifest")

    # Extracted-package smoke, driverless and no mining.
    profiles = run(extracted / "bin" / "tst-cli", ["--list-profiles"], root / "home")
    check(profiles.returncode == 0 and "default" in profiles.stdout,
          "extracted package profile listing failed")
    generated = root / "generated.json"
    made = run(extracted / "bin" / "tst-cli", ["--generate-config", str(generated)], root / "home")
    check(made.returncode == 0 and generated.exists(), "extracted package template generation failed")
    validated = run(extracted / "bin" / "tst-cli", ["--validate-config", str(generated)], root / "home")
    check(validated.returncode == 0 and "configuration valid" in validated.stdout,
          "extracted package configuration validation failed")
    diagnosed = run(extracted / "bin" / "tst-cli", ["--diagnostics"], root / "home")
    check(diagnosed.returncode == 0 and "DIAGNOSTICS" in diagnosed.stdout,
          "extracted package diagnostics failed")
    offline = run(extracted / "bin" / "tst-session", [], root / "home")
    check(offline.returncode == 0 and "OFFLINE" in offline.stdout,
          "extracted session did not default to offline help")

    # Tamper detection.
    readme = extracted / "README.txt"
    readme.write_text(readme.read_text() + "tampered\n")
    try:
        verify(extracted)
        check(False, "tampered package passed integrity verification")
    except AssertionError:
        check(True, "tampered package rejected")
    readme.unlink()
    try:
        verify(extracted)
        check(False, "missing package member passed verification")
    except AssertionError:
        check(True, "missing package member rejected")
    readme.write_text("restored\n")
    (extracted / "extra.txt").write_text("extra\n")
    try:
        verify(extracted)
        check(False, "extra package member passed verification")
    except AssertionError:
        check(True, "extra package member rejected")
    (extracted / "extra.txt").unlink()
    readme.write_text((stage / "README.txt").read_text())
    check(verify(extracted)["files"], "restored package no longer verifies")

    # Unsafe traversal and truncated archive rejection.
    unsafe = root / "unsafe.tar.gz"
    with tarfile.open(unsafe, "w:gz") as bundle:
        evil = tarfile.TarInfo("../escape.txt")
        payload = b"escape"
        evil.size = len(payload)
        import io
        bundle.addfile(evil, io.BytesIO(payload))
    try:
        extract(unsafe, root / "unsafe")
        check(False, "path traversal archive was extracted")
    except AssertionError:
        check(True, "path traversal archive rejected")
    truncated = root / "truncated.tar.gz"
    truncated.write_bytes(archive.read_bytes()[:256])
    try:
        extract(truncated, root / "truncated")
        check(False, "truncated archive was extracted")
    except (tarfile.TarError, EOFError, AssertionError):
        check(True, "truncated archive rejected")

    # Release archives are not present in this source snapshot.
    release_candidates = list(source.glob("**/*mocha23*")) + list(source.glob("**/*mocha-2.3*.tar*"))
    release_candidates = [path for path in release_candidates if path.is_file() and path.stat().st_size > 100000]
    check(not release_candidates, "unexpected release archive appeared during the harness run")

print(f"PASS: {checks} package integrity and extracted CPU stand-in smoke assertions")
