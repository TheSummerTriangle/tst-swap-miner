# SPDX-License-Identifier: GPL-3.0-or-later
"""Sentinel privacy and transparency canaries.

Uses synthetic credentials and environment values only. Runs the CPU session
against a loopback mock pool, then checks session output, persistent statistics,
diagnostics rendering/export, configuration summaries and source-network
destinations for leaks, hidden telemetry or nonzero developer fees. No real
wallet, pool, private log or external endpoint is used.
"""
import getpass
import importlib.util
import json
import os
import pathlib
import re
import socket
import subprocess
import sys
import tempfile
import threading

root = pathlib.Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("tst_mock_pool", root / "tools/mock_pool.py")
mock = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mock)
session, cli, source = sys.argv[1:]
source = pathlib.Path(source)
checks = 0

CANARY_WALLET = "CANARY_WALLET_5c0ffee"
CANARY_PASSWORD = "CANARY_PASS_deadbeef"
CANARY_ENV = "CANARY_ENV_9a8b7c"
CANARY_DIR = "CANARY_PRIVATE_DIR_7f00d"


def check(ok, why):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(why)


def base_env(home):
    env = {
        "HOME": str(home),
        "XDG_CONFIG_HOME": str(home / "config"),
        "XDG_STATE_HOME": str(home / "state"),
        "TST_CUDA_DRIVER_LIB": "/nonexistent/libcuda.so.1",
        "SENTINEL_CANARY_ENV": CANARY_ENV,
        "LANG": "C.UTF-8",
        "LC_ALL": "C.UTF-8",
        "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
    }
    home.mkdir(parents=True, exist_ok=True)
    return env


def contains_any(text, needles):
    lowered = text.lower()
    return [needle for needle in needles if needle.lower() in lowered]


def source_scan():
    allowed_urls = ("http://www.w3.org/2000/svg", '"http://"', "'http://'")
    urls = []
    forbidden = []
    for directory in ("src", "include", "tools", "apps"):
        for path in (source / directory).rglob("*"):
            if (not path.is_file() or path.suffix in {".png", ".ico", ".bin"}
                    or "__pycache__" in path.parts):
                continue
            try:
                text = path.read_text(errors="ignore")
            except OSError:
                continue
            relative_path = path.relative_to(source).as_posix()
            for number, line in enumerate(text.splitlines(), 1):
                for match in re.finditer(r"https?://[^\s\"')]+", line):
                    nvidia_official = (
                        relative_path == "src/cli/aurel_installer.cpp" and
                        ("https://download.nvidia.com/XFree86/" in line or
                         "https://developer.download.nvidia.com/compute/cuda/repos/" in line))
                    public_docs_tool = (
                        relative_path == "tools/check_public_links.py" and
                        ("https://github.com/TheSummerTriangle/" in line or
                         "https://github.com/{REPO}/releases" in line or
                         "https://api.github.com/repos/{REPO}/releases/" in line))
                    if (not any(token in line for token in allowed_urls)
                            and not nvidia_official and not public_docs_tool):
                        urls.append(f"{relative_path}:{number}:{match.group(0)}")
                lowered = line.lower()
                for marker in ("curl ", "wget ", "posthog", "sentry", "google-analytics",
                               "segment.io", "mixpanel", "amplitude"):
                    if marker in lowered:
                        if relative_path == "src/cli/aurel_installer.cpp" and marker == "curl ":
                            continue
                        forbidden.append(f"{relative_path}:{number}:{marker}")
    check(not urls, "unexpected source network destinations: " + "; ".join(urls[:6]))
    check(not forbidden, "unexpected telemetry/upload marker: " + "; ".join(forbidden[:6]))


with tempfile.TemporaryDirectory(prefix="tst-sentinel-privacy-") as temporary:
    home = pathlib.Path(temporary)
    env = base_env(home)
    canary_dir = home / CANARY_DIR
    canary_dir.mkdir()

    # 1. Session output, credentials and persistent statistics.
    pool = mock.MockPool("canary", lifetime=6)
    thread = threading.Thread(target=pool.serve, daemon=True)
    thread.start()
    stats_path = canary_dir / "statistics.json"
    try:
        completed = subprocess.run(
            [session, "--run", "--port", str(pool.port), "--login", CANARY_WALLET,
             "--output", "json", "--duration-ms", "900",
             "--max-graphs", "1", "--persist-stats", "--stats-path", str(stats_path)],
            capture_output=True, text=True, timeout=20, env=env)
    finally:
        pool.close()
        thread.join(timeout=2)
        check(not thread.is_alive(), "privacy mock server leaked")
        if pool.failure:
            raise pool.failure

    check(completed.returncode == 0, "canary session failed: " + completed.stderr)
    check(completed.stdout.startswith("{"), "machine-readable report missing")
    report = json.loads(completed.stdout)
    check(report.get("dev_fee_percent") == 0, "session report does not state zero developer fee")
    check("dev_fee=0%" in completed.stderr, "visible zero-fee line missing")
    surfaces = [completed.stdout, completed.stderr]
    if stats_path.exists():
        surfaces.append(stats_path.read_text())
        stats = json.loads(surfaces[-1])
        check(isinstance(stats.get("sessions"), list), "statistics file is not the expected store")
    leaked = contains_any("\n".join(surfaces), [CANARY_WALLET, CANARY_PASSWORD, CANARY_ENV,
                                                CANARY_DIR, str(home), getpass.getuser()])
    check(not leaked, "session/statistics leaked synthetic private data: " + ", ".join(leaked))
    check(not contains_any("\n".join(surfaces), ["http://", "https://"]),
          "offline session referenced a network URL")

    # 2. Configuration validation and diagnostics redaction/export.
    config_path = canary_dir / "config.json"
    config_path.write_text(json.dumps({
        "schema_version": 1,
        "default_profile": "default",
        "defaults": {
            "pool": {"endpoints": ["127.0.0.1:14650"], "login": CANARY_WALLET,
                     "password": CANARY_PASSWORD},
            "statistics": {"persist": True, "path": str(canary_dir / "private-stats.json")},
        },
        "profiles": {"default": {}},
    }))
    validated = subprocess.run([cli, "--validate-config", str(config_path)],
                               capture_output=True, text=True, timeout=20, env=env)
    check(validated.returncode == 0, "canary configuration did not validate: " + validated.stderr)
    leaked = contains_any(validated.stdout + validated.stderr,
                          [CANARY_WALLET, CANARY_PASSWORD])
    check(not leaked, "configuration summary leaked credentials: " + ", ".join(leaked))
    check(str(config_path) in validated.stdout + validated.stderr,
          "validate-config no longer identifies the file being validated")

    export = canary_dir / "diagnostics.json"
    diagnosed = subprocess.run(
        [cli, "--diagnostics", "--config", str(config_path), "--diagnostics-export", str(export)],
        capture_output=True, text=True, timeout=30, env=env)
    check(diagnosed.returncode == 0, "driverless diagnostics failed: " + diagnosed.stderr)
    check(export.exists(), "diagnostics export missing")
    rendered = "\n".join(line for line in diagnosed.stdout.splitlines()
                         if not line.startswith("Diagnostics export written:"))
    surface = rendered + diagnosed.stderr + export.read_text()
    leaked = contains_any(surface, [CANARY_WALLET, CANARY_PASSWORD, CANARY_ENV, CANARY_DIR,
                                    str(home), getpass.getuser(), socket.gethostname()])
    check(not leaked, "diagnostics leaked synthetic private data: " + ", ".join(leaked))
    document = json.loads(export.read_text())
    check(document.get("redactions"), "diagnostics export has no redaction policy record")
    check("no upload" in surface.lower() or "no telemetry" in surface.lower(),
          "diagnostics does not state the no-upload boundary")

    # 3. Generated defaults must remain non-mining, non-telemetry and local.
    generated = home / "generated.json"
    made = subprocess.run([cli, "--generate-config", str(generated)], capture_output=True,
                          text=True, timeout=20, env=env)
    check(made.returncode == 0 and generated.exists(), "template generation failed")
    template = json.loads(generated.read_text())["defaults"]
    check(template["observatory"]["telemetry_json"] is False and
          template["observatory"]["monitor_port"] is None, "monitoring/telemetry enabled by default")
    check(template["node"]["enabled"] is False, "node monitoring enabled by default")
    check(template["statistics"]["persist"] is False, "persistent statistics enabled by default")
    check(template["coordinator"]["role"] == "mining", "unexpected coordinator default role")

    # 4. Explicit mining consent and zero-fee source statements.
    helped = subprocess.run([session], capture_output=True, text=True, timeout=10, env=env)
    check(helped.returncode == 0 and "OFFLINE" in helped.stdout, "no-argument launch did not stay offline")
    refused = subprocess.run([session, "--pool", "127.0.0.1:14650", "--login", CANARY_WALLET],
                             capture_output=True, text=True, timeout=10, env=env)
    check(refused.returncode == 2, "pool mode started without explicit --run")
    for path in (source / "src").rglob("*"):
        if not path.is_file() or path.suffix not in {".cpp", ".hpp", ".h", ".c"}:
            continue
        for number, line in enumerate(path.read_text(errors="ignore").splitlines(), 1):
            if "dev_fee_percent" in line:
                value = re.search(r"dev_fee_percent[^0-9-]*(-?[0-9]+)", line)
                check(value and value.group(1) == "0",
                      f"nonzero developer fee at {path.relative_to(source)}:{number}")

    source_scan()

print(f"PASS: {checks} privacy, consent, zero-fee and no-telemetry assertions; synthetic canaries only")
