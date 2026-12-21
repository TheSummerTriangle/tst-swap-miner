# SPDX-License-Identifier: GPL-3.0-or-later
"""CPU-only diagnostics checks: redaction, JSON export and manifest integrity."""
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
source_root = pathlib.Path(sys.argv[2]).resolve()
checks = 0


def check(ok, why):
    global checks
    if not ok:
        raise AssertionError(why)
    checks += 1


def sha(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def run(args, root, extra=None):
    env = {
        "HOME": str(root / "home"),
        "XDG_CONFIG_HOME": str(root / "config"),
        "XDG_STATE_HOME": str(root / "state"),
        "APPDATA": str(root / "config"),
        "LOCALAPPDATA": str(root / "state"),
        "CUDA_CACHE_DISABLE": "1",
        "TST_CUDA_DRIVER_LIB": "/nonexistent/libcuda.so.1",
        "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
        "LANG": "C.UTF-8",
        "LC_ALL": "C.UTF-8",
    }
    if extra:
        env.update(extra)
    pathlib.Path(env["HOME"]).mkdir(parents=True, exist_ok=True)
    return subprocess.run([str(program), *args], capture_output=True, text=True, timeout=30, env=env)


with tempfile.TemporaryDirectory(prefix="tst-diagnostics-") as temporary:
    root = pathlib.Path(temporary)
    config_dir = root / "config" / "tst-miner"
    config_dir.mkdir(parents=True)
    secret_config = config_dir / "config.json"
    secret_config.write_text(json.dumps({
        "schema_version": 1,
        "default_profile": "main",
        "defaults": {
            "pool": {"endpoints": ["private-pool.internal:3333"],
                     "login": "SECRETWALLET", "password": "secretworker"},
            "observatory": {"monitor_port": 9410},
            "statistics": {"persist": True, "path": str(root / "private" / "stats.json")},
            "guardian": {"directory": str(root / "private" / "guardian"),
                         "pci": "0000:01:00.0", "core_c": 0, "hotspot_c": 0, "memory_c": 0},
        },
        "profiles": {"main": {}},
    }))

    if os.name != "nt":
        # Synthetic driver discovery contract (not physical hardware qualification).
        driver_source = root / "synthetic_cuda_driver.c"
        driver_source.write_text((source_root / "tests/fixtures/synthetic_cuda_driver.c").read_text())
        driver = root / "libfakecuda.so"
        compiled = subprocess.run(
            ["cc", "-shared", "-fPIC", "-O0", "-o", str(driver), str(driver_source)],
            capture_output=True, text=True)
        check(compiled.returncode == 0, "synthetic driver compile failed: " + compiled.stderr)
        no_ctx_driver = root / "libfakecuda-no-ctx.so"
        compiled = subprocess.run(
            ["cc", "-shared", "-fPIC", "-O0", "-DTST_FAKE_NO_CTX_GET_CURRENT",
             "-o", str(no_ctx_driver), str(driver_source)],
            capture_output=True, text=True)
        check(compiled.returncode == 0, "synthetic no-ctx driver compile failed: " + compiled.stderr)
        synthetic_env = {
            "TST_CUDA_DRIVER_LIB": str(driver),
            "FAKE_TOTAL_MIB": "12288", "FAKE_FREE_MIB": "12000",
            "FAKE_DRIVER_VERSION": "13050", "FAKE_CC_MAJOR": "8", "FAKE_CC_MINOR": "6",
        }
        result = run(["--diagnostics"], root, synthetic_env)
        check(result.returncode == 0, f"synthetic-driver diagnostics failed: {result.stderr}")
        combined = result.stdout + result.stderr
        normalized = " ".join(combined.split())
        for expected in ("CUDA 13.5 (API 13050)", "Synthetic RTX Sentinel", "GPU 0",
                         "sm_86 (Ampere)", "compute 8.6", "total 12288 MiB",
                         "free 12000 MiB", "reserved 512 MiB", "usable 11776 MiB",
                         "compiled sm_86 image", "not physical qualification",
                         "12g eligible", "Hardware qualification", "omitted by privacy policy",
                         "Driver status", "Driver release", "Physical qualification",
                         "Physical qualification pending", "GPU 0 compatibility Eligible",
                         "GPU 0 kernel Native sm_86", "Launch compatibility Eligible"):
            check(expected in normalized, f"synthetic-driver diagnostics missing {expected!r}")
        check(str(root) not in combined and str(driver) not in combined,
              "synthetic-driver diagnostics leaked a local path")
        export = root / "export" / "diagnostics-synthetic.json"
        result = run(["--diagnostics"], root, {
            "TST_CUDA_DRIVER_LIB": str(driver), "FAKE_TOTAL_MIB": "12288",
            "FAKE_FREE_MIB": "12000", "FAKE_DRIVER_VERSION": "13050",
            "FAKE_CC_MAJOR": "8", "FAKE_CC_MINOR": "6",
            "FAKE_NAME": "NVIDIA GeForce RTX 3080"})
        normalized_rtx = " ".join((result.stdout + result.stderr).split())
        check(result.returncode == 0 and
              "Physical qualification physically qualified" in normalized_rtx and
              "GPU 0 physical qualification physically qualified" in normalized_rtx and
              "established RTX 3080 12 GB qualification" in normalized_rtx,
              "established RTX 3080 12 GB diagnostics qualification wrong: " + normalized_rtx)
        result = run(["--diagnostics", "--diagnostics-export", str(export)], root, synthetic_env)
        check(result.returncode == 0 and export.exists(), "synthetic diagnostics export failed")
        document = json.loads(export.read_text())
        serialized = json.dumps(document)
        check("CUDA 13.5 (API 13050)" in serialized and "Synthetic RTX Sentinel" in serialized and
              "12g eligible" in serialized, "diagnostics export lost hardware contract fields")
        check(str(root) not in serialized and str(driver) not in serialized,
              "synthetic diagnostics export leaked a local path")

        for api in ("13000", "13010", "13020", "13050", "14000"):
            result = run(["--diagnostics"], root, {
                "TST_CUDA_DRIVER_LIB": str(driver), "FAKE_TOTAL_MIB": "12288",
                "FAKE_FREE_MIB": "12000", "FAKE_DRIVER_VERSION": api,
                "FAKE_CC_MAJOR": "8", "FAKE_CC_MINOR": "6"})
            check(result.returncode == 0, f"CUDA 13.x API {api} diagnostics failed: {result.stderr}")
            normalized_api = " ".join((result.stdout + result.stderr).split())
            check("Driver API compatibility" in normalized_api and
                  "compatible (CUDA" in normalized_api and
                  "native compiled sm_86 cubin" in normalized_api and
                  "GPU 0 compatibility Eligible" in normalized_api,
                  f"CUDA 13.x API {api} compatibility/driver diagnostics missing: {normalized_api}")
            if api == "13050":
                check("Physical qualification pending" in normalized_api and
                      "release API baseline only" in normalized_api and
                      "compatible but not physically qualified" in normalized_api,
                      "API 13050 automatically claimed physical qualification")
            elif api == "14000":
                check("Physical qualification pending" in normalized_api and
                      "newer than the release API baseline" in normalized_api and
                      "not physically qualified" in normalized_api,
                      "future API qualification status missing")
            else:
                check("compatibility-only" in normalized_api and
                      "not physically qualified" in normalized_api and
                      "Physical qualification pending" in normalized_api,
                      f"CUDA 13.x API {api} qualification distinction missing")
        for raw, needle in (("12080", "pre-R580 drivers are not supported"),
                            ("13005", "inconsistent"),
                            ("0", "inconsistent")):
            result = run(["--diagnostics"], root, {
                "TST_CUDA_DRIVER_LIB": str(driver), "FAKE_TOTAL_MIB": "12288",
                "FAKE_FREE_MIB": "12000", "FAKE_DRIVER_VERSION": raw,
                "FAKE_CC_MAJOR": "8", "FAKE_CC_MINOR": "6"})
            normalized_raw = " ".join((result.stdout + result.stderr).split())
            check(result.returncode == 0 and "Driver API compatibility unsupported" in normalized_raw and
                  needle in normalized_raw and "Launch compatibility Blocked" in normalized_raw,
                  f"diagnostics API {raw} classification wrong: {normalized_raw}")
        result = run(["--diagnostics"], root, {
            "TST_CUDA_DRIVER_LIB": str(driver), "FAKE_TOTAL_MIB": "12288",
            "FAKE_FREE_MIB": "12000", "FAKE_DRIVER_VERSION": "13020",
            "FAKE_CC_MAJOR": "8", "FAKE_CC_MINOR": "7"})
        normalized_ptx = " ".join((result.stdout + result.stderr).split())
        check(result.returncode == 0 and "GPU 0 compatibility Blocked" in normalized_ptx and
              "PTX JIT requires CUDA 13.5 / API 13050" in normalized_ptx and
              "Launch compatibility Blocked" in normalized_ptx,
              "diagnostics disagreed with launcher PTX rejection: " + normalized_ptx)
        result = run(["--diagnostics"], root, {
            "TST_CUDA_DRIVER_LIB": str(no_ctx_driver), "FAKE_TOTAL_MIB": "12288",
            "FAKE_FREE_MIB": "12000", "FAKE_DRIVER_VERSION": "13050"})
        normalized_ctx = " ".join((result.stdout + result.stderr).split())
        check(result.returncode == 0 and "required symbol" in normalized_ctx and
              "cuCtxGetCurrent" in normalized_ctx and "Driver API compatibility unsupported" in normalized_ctx,
              "diagnostics missing required symbol classification wrong: " + normalized_ctx)
        result = run(["--diagnostics"], root, {
            "TST_CUDA_DRIVER_LIB": str(driver), "FAKE_FAIL": "1"})
        normalized_init = " ".join((result.stdout + result.stderr).split())
        check(result.returncode == 0 and "driver initialization failed" in normalized_init and
              "verify the official driver installation" in normalized_init,
              "diagnostics driver init failure message not actionable: " + normalized_init)
        result = run(["--diagnostics"], root, {
            "TST_CUDA_DRIVER_LIB": str(driver), "FAKE_COUNT": "2",
            "FAKE_DRIVER_VERSION": "13000",
            "FAKE_TOTAL_MIB": "12288", "FAKE_FREE_MIB": "12000",
            "FAKE_GPU0_CC_MAJOR": "8", "FAKE_GPU0_CC_MINOR": "6",
            "FAKE_GPU1_CC_MAJOR": "8", "FAKE_GPU1_CC_MINOR": "7"})
        normalized_multi = " ".join((result.stdout + result.stderr).split())
        check(result.returncode == 0 and "GPU 0 kernel Native sm_86" in normalized_multi and
              "GPU 1 kernel PTX fallback" in normalized_multi and
              "GPU 1 compatibility Blocked" in normalized_multi and
              "GPU 0 compatibility Eligible" in normalized_multi,
              "diagnostics multi-device architecture reporting wrong: " + normalized_multi)

        result = run(["--diagnostics"], root, {
            "TST_CUDA_DRIVER_LIB": str(driver), "FAKE_TOTAL_MIB": "12288",
            "FAKE_FREE_MIB": "12000", "FAKE_DRIVER_VERSION": "13050",
            "TST_NVML_LIBRARY": str(root / "missing-nvml.so")})
        normalized_nvml = " ".join((result.stdout + result.stderr).split())
        check(result.returncode == 0 and
              "Driver API compatibility compatible" in normalized_nvml and
              "Optional NVML is unavailable (not a CUDA driver incompatibility)" in normalized_nvml,
              "optional NVML absence was misclassified as CUDA incompatibility: " + normalized_nvml)

        result = run(["--diagnostics"], root, {
            "TST_CUDA_DRIVER_LIB": str(driver), "FAKE_TOTAL_MIB": "12288",
            "FAKE_MEMINFO_FAIL": "1"})
        check(result.returncode == 0, f"unknown-free diagnostics failed: {result.stderr}")
        combined = result.stdout + result.stderr
        normalized = " ".join(combined.split())
        check("free unknown (not measured)" in normalized and
              "usable unknown (not measured)" in normalized and
              "auto (free/usable VRAM not measured" in normalized and
              "usable 0 MiB" not in normalized,
              "diagnostics conflated unknown free VRAM with measured availability")

    if os.name != "nt":
        # Driverless help/configuration commands remain usable with no driver.
        for args in (["--help"],):
            result = run(args, root)
            check(result.returncode == 0, f"driverless {args} failed: {result.stderr}")
        generated = root / "driverless-generated.json"
        result = run(["--generate-config", str(generated), "--force"], root)
        check(result.returncode == 0 and generated.exists(),
              f"driverless config generation failed: {result.stderr}")
        result = run(["--validate-config", str(generated)], root)
        check(result.returncode == 0 and "configuration valid" in result.stdout,
              f"driverless config validation failed: {result.stderr}")
        result = run(["--list-profiles", "--config", str(generated)], root)
        check(result.returncode == 0 and "default" in result.stdout,
              f"driverless profile listing failed: {result.stderr}")

    result = run(["--diagnostics"], root)
    check(result.returncode == 0, f"driverless diagnostics failed: {result.stderr}")
    output = result.stdout + result.stderr
    for secret in ("SECRETWALLET", "secretworker", "private-pool.internal", "0000:01:00.0",
                   str(root), "/home/"):
        check(secret not in output, f"diagnostics leaked {secret!r}")
    for expected in ("Mocha 2.3", "2.3.0-early-access", "DIAGNOSTICS", "Driver API", "Recommendations",
                     "no upload", "redacted"):
        check(expected in output, f"diagnostics missing {expected!r}")
    check("Driver API  unavailable" in output or "Driver API" in output, "driver status missing")
    driverless_normalized = " ".join(output.split()).lower()
    if os.name == "nt":
        check(("fan telemetry unavailable (nvml not available)" in driverless_normalized or
               "fan telemetry supported (intended-speed readings; read-only)" in driverless_normalized),
              "native Windows fan diagnostics state missing")
    else:
        check("fan telemetry unavailable (nvml not available)" in driverless_normalized,
              "driverless fan diagnostics missing")
    check("Advanced thermal telemetry" in output and
          "Disabled (optional; enable with --advanced-thermal)" in output,
          "advanced thermal diagnostics missing")
    check("--advanced-thermal" in run(["--help"], root).stdout,
          "advanced thermal CLI flag missing from help")
    if os.name != "nt":
        advanced_config = root / "advanced.json"
        advanced_config.write_text(json.dumps({
            "schema_version": 1, "default_profile": "default",
            "defaults": {"observatory": {"advanced_thermal": True}},
            "profiles": {"default": {}},
        }))
        missing_thermal = root / "private" / "libnvidia-api.so.1"
        result = run(["--diagnostics", "--config", str(advanced_config)], root,
                     {"TST_NVAPI_LIBRARY": str(missing_thermal)})
        check(result.returncode == 0,
              f"advanced thermal missing-library diagnostics failed: {result.stderr}")
        advanced_output = result.stdout + result.stderr
        check("Unavailable (thermal library missing)" in advanced_output and
              "Not available" in advanced_output and "Mining unaffected" in advanced_output,
              "advanced thermal missing-library diagnostics state missing")
        check(str(missing_thermal) not in advanced_output,
              "advanced thermal diagnostics leaked explicit library path")

    if os.name != "nt":
        # Verified private lightweight installation provenance is reported without paths.
        machine = platform.machine().lower()
        arch = "x86_64" if machine in ("x86_64", "amd64") else "aarch64"
        driver = "620.70.10"
        data_root = root / "home" / ".local" / "share" / "tst-miner" / "aurel"
        for directory in (root / "home" / ".local",
                          root / "home" / ".local" / "share",
                          root / "home" / ".local" / "share" / "tst-miner",
                          data_root, data_root / "versions",
                          data_root / "versions" / arch,
                          data_root / "versions" / arch / driver):
            directory.mkdir(parents=True, exist_ok=True)
            directory.chmod(0o700)
        elfc = bytearray(128)
        elfc[0:4] = b"\x7fELF"
        elfc[4] = 2
        elfc[5] = 1
        elfc[16:18] = (3).to_bytes(2, "little")
        elfc[18:20] = (62 if arch == "x86_64" else 183).to_bytes(2, "little")
        elfc += driver.encode() + b"\0"
        version_dir = data_root / "versions" / arch / driver
        library_path = version_dir / "libnvidia-api.so.1"
        library_path.write_bytes(bytes(elfc))
        library_path.chmod(0o600)
        copyright_path = version_dir / "copyright"
        copyright_path.write_text("NVIDIA copyright fixture\n")
        copyright_path.chmod(0o600)
        version_rel = f"versions/{arch}/{driver}"
        manifest = {
            "schema_version": 2,
            "architecture": arch,
            "driver_version": driver,
            "driver_stack": "conventional_nvidia",
            "package_filename": f"libnvidia-api1_{driver}-1_{'amd64' if arch == 'x86_64' else 'arm64'}.deb",
            "package_sha256": "b" * 64,
            "source_url": "https://developer.download.nvidia.com/compute/cuda/repos/debian13/x86_64/"
                          f"libnvidia-api1_{driver}-1_{'amd64' if arch == 'x86_64' else 'arm64'}.deb",
            "version_key": f"{arch}/{driver}",
            "library_relative_path": f"{version_rel}/libnvidia-api.so.1",
            "library_sha256": sha(library_path),
            "notices": [f"{version_rel}/copyright"],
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
            "network_header_bytes": 1200,
            "network_transport_bytes": 1232244,
            "transport_overhead_bytes": 816296,
            "failed_attempt_bytes": 0,
            "cache_read_bytes": 0,
            "cache_write_bytes": 1232244,
            "network_accounting_complete": True,
            "installation_duration_ms": 1980,
            "cache_utilization": "metadata_download+package_download",
            "fallback_reason": "",
            "installation_status": "installed_private",
            "probe": {"state": "unavailable", "reason": "fixture", "hotspot_supported": False,
                      "memory_junction_supported": False, "capability_mask_known": False,
                      "capability_mask": 0},
        }
        manifest_path = data_root / "manifest.json"
        manifest_path.write_text(json.dumps(manifest, indent=2) + "\n")
        manifest_path.chmod(0o600)
        provenance = run(["--diagnostics"], root)
        check(provenance.returncode == 0, f"private provenance diagnostics failed: {provenance.stderr}")
        provenance_text = provenance.stdout + provenance.stderr
        for expected in ("Private installation", f"verified ({arch}/{driver})",
                         "Acquisition method", "official_nvidia_standalone_deb",
                         "Package format", "Package size", "415948 bytes",
                         "Repository", "debian13/x86_64",
                         "Signing key", "02182E60104FCDC26EAE1B8597A5D4CB8793F200",
                         "Repository metadata", "Total network", "Installation duration",
                         "Cache utilization", "Library SHA-256", "Package SHA-256",
                         "Application payload", "Network transport", "Transport overhead",
                         "Cache I/O", "Network accounting", "complete"):
            check(expected in provenance_text,
                  f"diagnostics private provenance missing {expected!r}")
        check(str(root) not in provenance_text, "private provenance diagnostics leaked user path")

    export = root / "export" / "diagnostics.json"
    result = run(["--diagnostics", "--diagnostics-export", str(export)], root)
    check(result.returncode == 0, f"diagnostics export failed: {result.stderr}")
    check(export.exists(), "diagnostics export missing")
    check("Export preview" in result.stdout, "export preview not shown")
    document = json.loads(export.read_text())
    check(document["format"] == "tst-miner-diagnostics-v1", "export format wrong")
    check(document["healthy"] is True, "diagnostics export is not healthy")
    if os.name == "nt":
        check(isinstance(document["driver_available"], bool),
              "native Windows diagnostics driver state missing")
    else:
        check(document["driver_available"] is False, "driverless export claimed a driver")
    check(any("wallet" in item for item in document["redactions"]), "redaction policy missing")
    serialized = json.dumps(document)
    for secret in ("SECRETWALLET", "secretworker", "private-pool.internal", "0000:01:00.0",
                   str(root)):
        check(secret not in serialized, f"export leaked {secret!r}")

    # Bad explicit configuration fails closed and redacts the path.
    missing = root / "private" / "missing-config.json"
    result = run(["--diagnostics", "--config", str(missing)], root)
    check(result.returncode == 1, "invalid configuration did not fail closed")
    check(str(missing) not in result.stdout + result.stderr, "invalid-config path leaked")
    check("<config>" in result.stdout + result.stderr, "invalid-config path not redacted")

    # Package integrity when a manifest is present.
    package = root / "package"
    package.mkdir()
    binary_name = "tst-cli.exe" if os.name == "nt" else "tst-cli"
    package_binary = package / binary_name
    shutil.copyfile(program, package_binary)
    package_binary.chmod(package_binary.stat().st_mode | stat.S_IXUSR)
    data = package / "data.txt"
    data.write_text("package payload\n")
    manifest = {
        "format": "tst-miner-linux-x86_64-v1",
        "version": "2.3.0-early-access",
        "files": {
            binary_name: {"name": binary_name, "sha256": sha(package_binary)},
            "data.txt": {"name": "data.txt", "sha256": sha(data)},
        },
    }
    (package / "manifest.json").write_text(json.dumps(manifest))
    result = subprocess.run([str(package_binary), "--diagnostics"], capture_output=True,
                            text=True, timeout=30, env={
                                "HOME": str(root / "home"), "XDG_CONFIG_HOME": str(root / "config"),
                                "XDG_STATE_HOME": str(root / "state"),
                                "APPDATA": str(root / "config"), "LOCALAPPDATA": str(root / "state"),
                                "CUDA_CACHE_DISABLE": "1",
                                "TST_CUDA_DRIVER_LIB": "/nonexistent/libcuda.so.1",
                                "PATH": os.environ.get("PATH", "/usr/bin:/bin")})
    combined = result.stdout + result.stderr
    check(result.returncode == 0, f"verified package diagnostics failed: {result.stderr}")
    check("present and verified" in combined and "2 file(s)" in combined, "manifest not verified")

    data.write_text("tampered\n")
    result = subprocess.run([str(package_binary), "--diagnostics"], capture_output=True,
                            text=True, timeout=30, env={
                                "HOME": str(root / "home"), "XDG_CONFIG_HOME": str(root / "config"),
                                "XDG_STATE_HOME": str(root / "state"),
                                "APPDATA": str(root / "config"), "LOCALAPPDATA": str(root / "state"),
                                "CUDA_CACHE_DISABLE": "1",
                                "TST_CUDA_DRIVER_LIB": "/nonexistent/libcuda.so.1",
                                "PATH": os.environ.get("PATH", "/usr/bin:/bin")})
    check(result.returncode == 1, "tampered package did not fail closed")
    check("SHA-256 mismatch" in result.stdout, "tampered package did not report mismatch")
    check(str(root) not in result.stdout + result.stderr, "package path leaked")

print(f"PASS: {checks} diagnostics redaction, export and integrity assertions; driverless")
