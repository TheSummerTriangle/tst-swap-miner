# SPDX-License-Identifier: GPL-3.0-or-later
"""CPU-only CLI checks for the optional Advanced Telemetry Installer.

No network, driver initialization, system library change or real GPU is used.
The private library fixture is the isolated fake NVAPI shared object compiled
by the test build; its ELF carries the matching driver marker string.
"""
import hashlib
import json
import os
import pathlib
import platform
import shutil
import stat
import subprocess
import sys
import tempfile

program = pathlib.Path(sys.argv[1]).resolve()
fake_nvapi = pathlib.Path(sys.argv[2]).resolve()
checks = 0


def check(ok, why):
    global checks
    if not ok:
        raise AssertionError(why)
    checks += 1


def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def arch_name():
    machine = platform.machine().lower()
    if machine in ("x86_64", "amd64"):
        return "x86_64"
    if machine in ("aarch64", "arm64"):
        return "aarch64"
    raise AssertionError("unsupported test architecture: " + machine)


with tempfile.TemporaryDirectory(prefix="tst-aurel-cli-") as temporary:
    root = pathlib.Path(temporary)
    home = root / "home"
    home.mkdir()
    xdg_data = root / "data"
    env = {
        "HOME": str(home),
        "XDG_DATA_HOME": str(xdg_data),
        "XDG_CONFIG_HOME": str(root / "config"),
        "XDG_STATE_HOME": str(root / "state"),
        "TST_CUDA_DRIVER_LIB": "/nonexistent/libcuda.so.1",
        "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
        "LANG": "C.UTF-8",
        "LC_ALL": "C.UTF-8",
    }

    def run(args, extra=None, timeout=15):
        environment = dict(env)
        if extra:
            environment.update(extra)
        return subprocess.run([str(program), *args], capture_output=True, text=True,
                              env=environment, timeout=timeout)

    checked = run(["--check-advanced-thermal"])
    check(checked.returncode == 0, "driverless check command failed: " + checked.stderr)
    output = checked.stdout + checked.stderr
    for field in ("Advanced thermal telemetry (Aurel)", "System NVAPI library",
                  "Private installation:", "State:", "Probe:",
                  "Package resolution: unavailable (driver_identity_unavailable)",
                  "authoritative qualified memory junction telemetry may arm automatic Guardian VRAM protection"):
        check(field in output, "check report missing " + field)
    check(str(root) not in output and str(home) not in output,
          "check report leaked an absolute user directory path")

    invalid = run(["--advanced-thermal-package", str(root / "missing.run")])
    check(invalid.returncode == 2 and "require --install-advanced-thermal" in invalid.stderr,
          "offline package option without install not rejected")
    incomplete = run(["--install-advanced-thermal", "--advanced-thermal-package",
                      str(root / "missing.run")])
    check(incomplete.returncode == 2 and "requires both" in incomplete.stderr,
          "offline install without SHA-256 not rejected")
    combined = run(["--check-advanced-thermal", "--run"])
    check(combined.returncode == 2 and "cannot be combined" in combined.stderr,
          "advanced thermal command combined with mining option not rejected")
    fallback_only = run(["--advanced-thermal-run-fallback"])
    check(fallback_only.returncode == 2 and "requires --install-advanced-thermal" in fallback_only.stderr,
          "large-download fallback flag without install not rejected")
    fallback_combined = run(["--install-advanced-thermal", "--advanced-thermal-run-fallback",
                             "--advanced-thermal-package", str(root / "missing.deb"),
                             "--advanced-thermal-sha256", "0" * 64])
    check(fallback_combined.returncode == 2 and "cannot be combined" in fallback_combined.stderr,
          "large-download fallback flag with offline package not rejected")

    # Driverless install fails closed before any download and writes nothing.
    failed = run(["--install-advanced-thermal"])
    check(failed.returncode == 1 and "failed" in failed.stderr and
          "driver_identity_unavailable" in failed.stderr,
          "driverless install did not fail cleanly: " + failed.stdout + failed.stderr)
    check(not (xdg_data / "tst-swap-miner").exists() and not (xdg_data / "tst-miner").exists(),
          "driverless install created private installation state")

    removed = run(["--remove-advanced-thermal"])
    check(removed.returncode == 0 and "removed" in removed.stdout,
          "idempotent removal failed: " + removed.stderr)

    # Build a verified private installation fixture and verify CLI detection.
    arch = arch_name()
    driver = "595.99.02"
    data_root = xdg_data / "tst-swap-miner" / "aurel"
    version_rel = f"versions/{arch}/{driver}"
    version_dir = data_root / version_rel
    version_dir.mkdir(parents=True, mode=0o700)
    for directory in (xdg_data, xdg_data / "tst-swap-miner", data_root,
                      data_root / "versions", data_root / "versions" / arch,
                      version_dir):
        directory.chmod(0o700)
    library = version_dir / "libnvidia-api.so.1"
    shutil.copyfile(fake_nvapi, library)
    library.chmod(0o600)
    license_file = version_dir / "LICENSE"
    license_file.write_text("NVIDIA Driver License Agreement fixture\n")
    license_file.chmod(0o600)
    package_sha = "a" * 64
    manifest = {
        "schema_version": 1,
        "architecture": arch,
        "driver_version": driver,
        "driver_stack": "conventional_nvidia",
        "package_filename": f"NVIDIA-Linux-{arch}-{driver}.run",
        "package_sha256": package_sha,
        "source_url": f"https://download.nvidia.com/XFree86/Linux-{arch}/{driver}/NVIDIA-Linux-{arch}-{driver}.run",
        "version_key": f"{arch}/{driver}",
        "library_relative_path": f"{version_rel}/libnvidia-api.so.1",
        "library_sha256": sha(library),
        "notices": [f"{version_rel}/LICENSE"],
    }
    manifest_path = data_root / "manifest.json"
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n")
    manifest_path.chmod(0o600)

    checked = run(["--check-advanced-thermal"])
    check(checked.returncode == 0, "private-install check failed: " + checked.stderr)
    output = checked.stdout + checked.stderr
    check(f"Private installation: verified ({arch}/{driver})" in output,
          "verified private installation not detected: " + output)
    check("Hotspot: unsupported" in output and "Memory junction: unsupported" in output,
          "loaded library was not distinguished from genuine sensor support: " + output)
    check("Acquisition: legacy_v1" in output and "Cache: unknown" in output,
          "legacy schema v1 manifest compatibility broken: " + output)
    check(str(root) not in output and str(home) not in output,
          "private-install check leaked user path")

    # Schema v2 lightweight Debian installation provenance is reported without paths.
    manifest_v2 = dict(manifest)
    manifest_v2.update({
        "schema_version": 2,
        "package_filename": f"libnvidia-api1_{driver}-1_{'amd64' if arch == 'x86_64' else 'arm64'}.deb",
        "package_sha256": "b" * 64,
        "source_url": "https://developer.download.nvidia.com/compute/cuda/repos/debian13/x86_64/"
                      f"libnvidia-api1_{driver}-1_{'amd64' if arch == 'x86_64' else 'arm64'}.deb",
        "acquisition_method": "official_nvidia_standalone_deb",
        "package_format": "deb",
        "package_version": f"{driver}-1",
        "package_revision": "1",
        "package_bytes": 415948,
        "repository_identity": "debian13/x86_64",
        "repository_url": "https://developer.download.nvidia.com/compute/cuda/repos/debian13/x86_64",
        "signing_key_fingerprint": "02182E60104FCDC26EAE1B8597A5D4CB8793F200",
        "signing_key_uid": "Kitmaker (Debian 13 Trixie) <kitmaker@nvidia.com>",
        "repository_metadata_bytes": 815096,
        "metadata_network_bytes": 815096,
        "total_network_bytes": 1231044,
        "application_payload_bytes": 415948,
        "network_header_bytes": 0,
        "network_transport_bytes": 1231044,
        "transport_overhead_bytes": 815096,
        "failed_attempt_bytes": 0,
        "cache_read_bytes": 0,
        "cache_write_bytes": 1231044,
        "network_accounting_complete": True,
        "installation_duration_ms": 1980,
        "cache_utilization": "metadata_download+package_download",
        "fallback_reason": "",
        "installation_status": "installed_private",
        "probe": {
            "state": "unavailable",
            "reason": "fixture_probe",
            "hotspot_supported": False,
            "memory_junction_supported": False,
            "capability_mask_known": False,
            "capability_mask": 0,
        },
    })
    manifest_path.write_text(json.dumps(manifest_v2, indent=2) + "\n")
    manifest_path.chmod(0o600)
    checked = run(["--check-advanced-thermal"])
    check(checked.returncode == 0, "schema v2 check failed: " + checked.stderr)
    output = checked.stdout + checked.stderr
    for field in ("Acquisition: official_nvidia_standalone_deb",
                  "Package format: deb (" + manifest_v2["package_filename"] + ")",
                  "Package size: 415948 bytes",
                  "Repository: debian13/x86_64",
                  "Signing key: 02182E60104FCDC26EAE1B8597A5D4CB8793F200",
                  "Repository metadata: 815096 bytes (network 815096 bytes)",
                  "Total network: 1231044 bytes",
                  "Installation duration: 1980 ms",
                  "Cache: metadata_download+package_download",
                  "Installation payload: 415948 bytes",
                  "Installation transport overhead: 815096 bytes",
                  "Installation cache I/O: read 0 bytes, write 1231044 bytes",
                  "accounting complete"):
        check(field in output, "schema v2 check missing " + field + ": " + output)
    check(str(root) not in output and str(home) not in output,
          "schema v2 check leaked user path")

    removed = run(["--remove-advanced-thermal"])
    check(removed.returncode == 0 and not data_root.exists(),
          "private installation removal failed: " + removed.stderr)
    checked = run(["--check-advanced-thermal"])
    check(checked.returncode == 0 and "Private installation: not installed" in checked.stdout,
          "removed private installation still detected: " + checked.stdout)

print(f"PASS: {checks} advanced thermal installer CLI detection, consent-gated failure and removal assertions; no network")
