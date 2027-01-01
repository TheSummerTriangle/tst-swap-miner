# SPDX-License-Identifier: GPL-3.0-or-later
"""Compile and exercise the public Linux launcher without CUDA or a GPU.

The first block keeps the original driverless dispatch/help/version coverage.
Later blocks load synthetic libcuda shared objects through the existing
TST_CUDA_DRIVER_LIB test hook to verify unified VRAM admission, config-driven
dispatch, precedence, device listing, malformed driver data and signal
forwarding. No real driver, GPU or network endpoint is touched, and synthetic
results are not physical hardware qualification.
"""
import json
import os
import pathlib
import shutil
import signal
import socket
import stat
import subprocess
import sys
import tempfile
import threading
import time

source_root = pathlib.Path(sys.argv[1])
real_12g_path = pathlib.Path(sys.argv[2]) if len(sys.argv) > 2 else None
real_8g_path = pathlib.Path(sys.argv[3]) if len(sys.argv) > 3 else None
launcher_source = source_root / "research/x10.17-relay/cuda/ship_launcher_linux.cpp"
checks = 0


def check(ok, why):
    global checks
    if not ok:
        raise AssertionError(why)
    checks += 1


def executable(path):
    path.chmod(path.stat().st_mode | stat.S_IXUSR)
    return path


def fake_program(path):
    path.write_text(
        "#!/usr/bin/env python3\n"
        "import os, pathlib, signal, sys, time\n"
        "logdir = os.environ.get('TST_TEST_LOG_DIR')\n"
        "if logdir:\n"
        "    pathlib.Path(logdir, os.path.basename(sys.argv[0]) + '.json').write_text(\n"
        "        __import__('json').dumps(sys.argv[1:]))\n"
        "    pathlib.Path(logdir, os.path.basename(sys.argv[0]) + '.env.json').write_text(\n"
        "        __import__('json').dumps({'TST_CONSTELLATION_DEVICES': os.environ.get('TST_CONSTELLATION_DEVICES')}))\n"
        "marker = os.environ.get('TST_TEST_MARKER')\n"
        "def stop(signum, frame):\n"
        "    if marker: pathlib.Path(marker).write_text(str(signum))\n"
        "    sys.exit(128 + signum)\n"
        "signal.signal(signal.SIGTERM, stop)\n"
        "signal.signal(signal.SIGINT, stop)\n"
        "if os.environ.get('TST_FAKE_ERROR'):\n"
        "    sys.stderr.write(os.environ['TST_FAKE_ERROR'] + chr(10))\n"
        "if os.environ.get('TST_FAKE_WAIT'):\n"
        "    while True: time.sleep(0.05)\n"
        "sys.exit(int(os.environ.get('TST_FAKE_EXIT', '0')))\n")
    return executable(path)


FAKE_DRIVER = (source_root / "tests/fixtures/synthetic_cuda_driver.c").read_text()

def compile_fake_driver(directory, name="libfakecuda.so", *flags):
    source = directory / (name + ".c")
    source.write_text(FAKE_DRIVER)
    library = directory / name
    result = subprocess.run(["cc", "-shared", "-fPIC", "-O0", *flags, "-o", str(library), str(source)],
                            capture_output=True, text=True)
    check(result.returncode == 0, "fake driver compile failed: " + result.stderr)
    return library


def write_config(path, document):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(document, indent=2))


class LoopbackPool:
    """Minimal literal-loopback pool for real child session checks."""

    def __init__(self):
        self.header = (source_root / "tests/fixtures/swap-mainnet-16276124.txt").read_text().splitlines()[0]
        self.listener = socket.socket()
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(2)
        self.listener.settimeout(0.1)
        self.port = self.listener.getsockname()[1]
        self.stop_event = threading.Event()
        self.failure = None
        self.requests = []
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def serve(self):
        try:
            deadline = time.time() + 10
            while not self.stop_event.is_set() and time.time() < deadline:
                try:
                    connection, _ = self.listener.accept()
                except socket.timeout:
                    continue
                except OSError:
                    if self.stop_event.is_set():
                        break
                    raise
                with connection, connection.makefile("rb") as stream:
                    connection.settimeout(5)
                    while not self.stop_event.is_set():
                        line = stream.readline()
                        if not line:
                            break
                        request = json.loads(line)
                        self.requests.append(request)
                        method = request["method"]
                        if method == "login":
                            result = "ok"
                        elif method == "getjobtemplate":
                            result = {"algo": "cuckaroo", "edgebits": 29, "proofsize": 32,
                                      "noncebytes": 4, "job_id": "fixture", "height": 16276124,
                                      "difficulty": 1, "pre_pow": self.header}
                        elif method == "submit":
                            result = "ok"
                        elif method == "keepalived":
                            result = {"status": "KEEPALIVED"}
                            connection.sendall(json.dumps({"jsonrpc": "2.0", "id": request["id"],
                                                           "method": method, "result": result}).encode() + b"\n")
                            continue
                        else:
                            result = None
                        connection.sendall(json.dumps({"jsonrpc": "2.0", "id": request["id"],
                                                       "method": method, "result": result}).encode() + b"\n")
        except Exception as error:
            self.failure = error

    def __enter__(self):
        return self

    def __exit__(self, *ignored):
        self.stop_event.set()
        self.listener.close()
        self.thread.join(timeout=3)
        check(not self.thread.is_alive(), "real-child loopback server leaked")
        if self.failure:
            raise self.failure


with tempfile.TemporaryDirectory() as temporary:
    root = pathlib.Path(temporary)
    launcher = root / "tst-miner"
    yyjson_obj = root / "launcher-yyjson.o"
    yyjson_compile = [
        os.environ.get("CC", "cc"), "-O0", "-std=c99",
        "-DYYJSON_DISABLE_UTILS=1", "-DYYJSON_DISABLE_NON_STANDARD=1",
        "-DYYJSON_DISABLE_FAST_FP_CONV=1",
        "-I" + str(source_root / "third_party/yyjson"),
        "-c", str(source_root / "third_party/yyjson/yyjson.c"), "-o", str(yyjson_obj),
    ]
    result = subprocess.run(yyjson_compile, capture_output=True, text=True)
    check(result.returncode == 0, "yyjson compile failed: " + result.stderr)
    compile_command = [
        os.environ.get("CXX", "g++"), "-std=c++20", "-O0",
        "-I" + str(source_root / "include"),
        "-I" + str(source_root / "src/cli"),
        "-I" + str(source_root / "third_party/yyjson"),
        str(launcher_source),
        str(source_root / "src/cli/hardware.cpp"),
        str(source_root / "src/config/config.cpp"),
        str(yyjson_obj), "-ldl", "-o", str(launcher),
    ]
    result = subprocess.run(compile_command, capture_output=True, text=True)
    check(result.returncode == 0, "launcher compile failed: " + result.stderr)

    log = root / "cli-args.txt"
    fake = root / "tst-cli"
    fake.write_text("#!/bin/sh\nprintf '%s\\n' \"$@\" > \"$TST_TEST_LOG\"\nexit 0\n")
    executable(fake)

    env = dict(os.environ)
    env["TST_TEST_LOG"] = str(log)
    env["HOME"] = str(root / "home")
    env["XDG_CONFIG_HOME"] = str(root / "config")
    env["XDG_STATE_HOME"] = str(root / "state")
    for name in ("TST_CUDA_DRIVER_LIB", "TST_MINER_CONFIG", "TST_MINER_PROFILE",
                 "TST_MINER_PREFERENCES", "TST_VRAM_CAP_MIB"):
        env.pop(name, None)
    (root / "home").mkdir()

    for args, expected in (
        (["--validate-config", "/tmp/example.json"], "--validate-config"),
        (["--generate-config", "/tmp/example.json", "--force"], "--generate-config"),
        (["--list-profiles"], "--list-profiles"),
        (["--setup"], "--setup"),
        (["--diagnostics"], "--diagnostics"),
        (["--diagnostics", "--diagnostics-export", "/tmp/diag.json"], "--diagnostics-export"),
        (["--check-advanced-thermal"], "--check-advanced-thermal"),
        (["--remove-advanced-thermal"], "--remove-advanced-thermal"),
        (["--install-advanced-thermal"], "--install-advanced-thermal"),
        (["--install-advanced-thermal", "--advanced-thermal-run-fallback"],
         "--advanced-thermal-run-fallback"),
    ):
        if log.exists():
            log.unlink()
        completed = subprocess.run([str(launcher), *args], capture_output=True, text=True,
                                   env=env, timeout=10)
        check(completed.returncode == 0, f"control dispatch failed: {args} {completed.stderr}")
        check(log.exists() and expected in log.read_text(), f"control command not routed: {args}")

    helped = subprocess.run([str(launcher), "--help"], capture_output=True, text=True, env=env)
    check(helped.returncode == 0 and "--run --pool HOST:PORT" in helped.stdout and
          "--run --config PATH" in helped.stdout and
          "--validate-config" in helped.stdout and "--setup" in helped.stdout and
          "--diagnostics" in helped.stdout and "--check-advanced-thermal" in helped.stdout and
          "--install-advanced-thermal" in helped.stdout and "--remove-advanced-thermal" in helped.stdout and
          "9216 MiB usable" in helped.stdout,
          "public help is incomplete")
    version = subprocess.run([str(launcher), "--version"], capture_output=True, text=True, env=env)
    check(version.returncode == 0 and version.stdout.startswith("tst-miner 2.3.0-early-access"),
          "public version output is wrong")
    # BRAND-001R1: the same binary under the canonical name identifies itself as tst-swap-miner,
    # and keeps its historical identity when started as tst-miner.
    canonical = root / "tst-swap-miner"
    shutil.copy2(launcher, canonical)
    canonical_version = subprocess.run([str(canonical), "--version"], capture_output=True, text=True, env=env)
    check(canonical_version.returncode == 0 and canonical_version.stdout.startswith("tst-swap-miner 2.3.0-early-access"),
          "canonical launcher version output is wrong")
    canonical_help = subprocess.run([str(canonical), "--help"], capture_output=True, text=True, env=env)
    check("tst-swap-miner --run" in canonical_help.stdout and "  tst-miner --run" not in canonical_help.stdout,
          "help does not use the canonical command name")
    # Interactive launches set the canonical terminal title; legacy launcher name
    # still carries the canonical title while keeping legacy --version identity.
    import pty
    for title_launcher in (canonical, launcher):
        master, slave = pty.openpty()
        tty_env = dict(env)
        tty_env.pop("TST_PREVIEW_ASCII", None)
        tty_env["TERM"] = "xterm-256color"
        process = subprocess.Popen([str(title_launcher), "--version"], stdout=slave, stderr=slave,
                                   stdin=slave, env=tty_env, close_fds=True)
        os.close(slave)
        captured = b""
        try:
            while True:
                try:
                    chunk = os.read(master, 4096)
                except OSError:
                    break
                if not chunk:
                    break
                captured += chunk
        finally:
            os.close(master)
            process.wait(timeout=10)
        check(process.returncode == 0 and b"\x1b]0;TST Swap Miner\x07" in captured,
              "interactive launcher did not set the TST Swap Miner terminal title")

    missing = dict(env)
    missing["TST_CUDA_DRIVER_LIB"] = "/nonexistent/libcuda.so.1"
    logdir = root / "logs"
    logdir.mkdir()
    for args in (["--run", "--pool", "127.0.0.1:14650", "--login", "WALLET"],
                 ["--selftest", "--json"], ["--list-devices"]):
        completed = subprocess.run([str(launcher), *args], capture_output=True, text=True,
                                   env=missing, timeout=10)
        check(completed.returncode == 2, f"missing driver did not fail cleanly: {args}")
        check("NVIDIA CUDA driver library" in completed.stderr and
              "official NVIDIA" in completed.stderr and "R580+" in completed.stderr,
              "missing driver error is not actionable: " + completed.stderr)
    check(not list(logdir.glob("*.json")), "missing driver launched a solver")

    # --- Sentinel: synthetic driver, layout and lifecycle coverage ----------
    driver = compile_fake_driver(root)
    legacy_driver = compile_fake_driver(root, "libfakecuda-legacy.so", "-DNO_MEMINFO_V2",
                                        "-DLEGACY_MEMINFO_ABI")
    no_version_driver = compile_fake_driver(root, "libfakecuda-no-version.so",
                                            "-DTST_FAKE_NO_DRIVER_VERSION")
    no_uuid_driver = compile_fake_driver(root, "libfakecuda-no-uuid.so", "-DTST_FAKE_NO_UUID")
    no_pci_driver = compile_fake_driver(root, "libfakecuda-no-pci.so", "-DTST_FAKE_NO_PCI_BUS_ID")
    no_ctx_driver = compile_fake_driver(root, "libfakecuda-no-ctx.so", "-DTST_FAKE_NO_CTX_GET_CURRENT")
    for name in ("tst-cli", "tst-session", "tst-miner-8g", "tst-miner-12g"):
        fake_program(root / name)

    base = dict(env)
    base["TST_CUDA_DRIVER_LIB"] = str(driver)
    base["TST_TEST_LOG_DIR"] = str(logdir)
    base.pop("TST_VRAM_CAP_MIB", None)
    base.pop("TST_FAKE_WAIT", None)
    base.pop("TST_TEST_MARKER", None)

    def run(args, **extra):
        environment = dict(base)
        for key, value in extra.items():
            if value is None:
                environment.pop(key, None)
            else:
                environment[key] = str(value)
        return subprocess.run([str(launcher), *args], capture_output=True, text=True,
                              env=environment, timeout=10)

    def logged(name):
        path = logdir / (name + ".json")
        if not path.exists():
            return None
        return json.loads(path.read_text())

    def logged_env(name):
        path = logdir / (name + ".env.json")
        if not path.exists():
            return None
        return json.loads(path.read_text())

    def clear_logs():
        for path in logdir.glob("*.json"):
            path.unlink()

    def expect_layout(free_mib, expected, args=("--run", "--pool", "127.0.0.1:14650",
                                                 "--login", "CANARY", "--duration-ms", "500"),
                      total_mib=12288, cap=None):
        clear_logs()
        extra = {"FAKE_FREE_MIB": str(free_mib), "FAKE_TOTAL_MIB": str(total_mib)}
        if cap is not None:
            extra["TST_VRAM_CAP_MIB"] = str(cap)
        completed = run(list(args), **extra)
        check(completed.returncode == 0, f"layout run failed: {completed.stderr}")
        chosen = logged("tst-miner-" + expected)
        check(chosen is not None, f"expected {expected} solver was not launched")
        return chosen

    forwarded = expect_layout(12000, "12g")
    check(forwarded[:2] == ["--run", "--pool"], "session args not forwarded")
    check("127.0.0.1:14650" in forwarded and "CANARY" in forwarded, "pool/login args lost")
    check(forwarded.count("--mem-mode") == 1 and
          forwarded[forwarded.index("--mem-mode") + 1] == "12g",
          "12G session selection not forwarded explicitly")

    forwarded = expect_layout(7600, "8g")
    check(forwarded.count("--mem-mode") == 1 and
          forwarded[forwarded.index("--mem-mode") + 1] == "8g", "8G override not forwarded")

    forwarded = expect_layout(12000, "12g", args=("--run", "--pool", "127.0.0.1:14650",
                                                   "--login", "CANARY", "--duration-ms", "500",
                                                   "--guardian-memory-junction-c", "90"))
    check(forwarded.count("--guardian-memory-junction-c") == 1 and
          forwarded[forwarded.index("--guardian-memory-junction-c") + 1] == "90",
          "Guardian VRAM junction option was not forwarded by the launcher")

    check(expect_layout(12000, "8g", args=("--run", "--pool", "127.0.0.1:14650",
                                           "--login", "CANARY", "--mem-mode", "8g")) is not None,
          "explicit 8g ignored")
    check(expect_layout(10000, "12g", args=("--run", "--pool", "127.0.0.1:14650",
                                            "--login", "CANARY", "--mem-mode", "12g")) is not None,
          "explicit 12g ignored")
    check(expect_layout(12000, "8g", cap=8000) is not None, "VRAM test cap ignored")
    check(expect_layout(8000, "8g", total_mib=8192) is not None, "8GB auto layout wrong")

    # Legacy selftest and direct positional contracts must not receive
    # unsupported --mem-mode 12g on non-X10_MEM8 executables.
    clear_logs()
    completed = run(["--selftest", "--json"], FAKE_FREE_MIB=12000, FAKE_TOTAL_MIB=12288)
    chosen = logged("tst-miner-12g")
    check(completed.returncode == 0 and chosen is not None and "--selftest" in chosen and
          "--json" in chosen and "--mem-mode" not in chosen,
          "12g selftest legacy argument contract changed: " + completed.stderr)
    clear_logs()
    completed = run(["--selftest", "--json"], FAKE_FREE_MIB=7600, FAKE_TOTAL_MIB=12288)
    chosen = logged("tst-miner-8g")
    check(completed.returncode == 0 and chosen is not None and
          chosen.count("--mem-mode") == 1 and chosen[chosen.index("--mem-mode") + 1] == "8g",
          "8g selftest mem-mode forwarding wrong: " + completed.stderr)
    for free_mib, expected in ((12000, "tst-miner-12g"), (7600, "tst-miner-8g")):
        clear_logs()
        completed = run(["1", "2", "--serial", "--profile-buckets", "--timeout-ms", "5"],
                        FAKE_FREE_MIB=free_mib, FAKE_TOTAL_MIB=12288)
        chosen = logged(expected)
        check(completed.returncode == 0 and chosen is not None and chosen[:2] == ["1", "2"] and
              "--serial" in chosen and "--profile-buckets" in chosen and
              "--timeout-ms" in chosen,
              "direct positional legacy argument contract changed: " + completed.stderr)
        if expected == "tst-miner-12g":
            check("--mem-mode" not in chosen, "direct 12g received unsupported --mem-mode")
        else:
            check(chosen.count("--mem-mode") == 1 and
                  chosen[chosen.index("--mem-mode") + 1] == "8g",
                  "direct 8g mem-mode override missing")

    # Config-driven mining: wizard-style --run --config PATH --profile NAME.
    config_dir = root / "config dir"
    config_path = config_dir / "mine 'quoted' \"name\".json"
    write_config(config_path, {
        "schema_version": 1,
        "default_profile": "big",
        "defaults": {
            "pool": {"endpoints": ["127.0.0.1:14650"], "login": "CANARY"},
            "device": {"memory_layout": "auto"},
            "console": {"output": "json"},
        },
        "profiles": {
            "big": {"device": {"memory_layout": "12g"}},
            "small": {"device": {"memory_layout": "8g"}},
            "auto": {"device": {"memory_layout": "auto"}},
        },
    })
    clear_logs()
    completed = run(["--run", "--config", str(config_path), "--profile", "big"],
                    FAKE_FREE_MIB=9500, FAKE_TOTAL_MIB=12288)
    check(completed.returncode == 0, "config-only mining failed: " + completed.stderr)
    chosen = logged("tst-miner-12g")
    check(chosen is not None, "config-only explicit 12g profile did not select 12g solver")
    check(str(config_path) in chosen and "big" in chosen, "config path/profile not forwarded intact")

    clear_logs()
    completed = run(["--config", str(config_path), "--profile", "auto", "--run"],
                    FAKE_FREE_MIB=7600, FAKE_TOTAL_MIB=12288)
    check(completed.returncode == 0, "config-only auto mining failed: " + completed.stderr)
    chosen = logged("tst-miner-8g")
    check(chosen is not None and chosen.count("--mem-mode") == 1 and
          chosen[chosen.index("--mem-mode") + 1] == "8g",
          "config-only auto did not select/forward 8g")

    clear_logs()
    completed = run(["--run", "--config", str(config_path), "--profile", "auto"],
                    FAKE_FREE_MIB=12000, FAKE_TOTAL_MIB=12288)
    check(completed.returncode == 0 and logged("tst-miner-12g") is not None,
          "config-only auto did not select 12g on sufficient VRAM")

    # Default profile from config, profile override, preferences and CLI mem-mode.
    clear_logs()
    completed = run(["--run", "--config", str(config_path)], FAKE_FREE_MIB=12000, FAKE_TOTAL_MIB=12288)
    check(completed.returncode == 0 and logged("tst-miner-12g") is not None,
          "config default profile not selected")

    prefs = root / "prefs.json"
    prefs.write_text(json.dumps({"schema_version": 1, "profile": "small"}))
    clear_logs()
    completed = run(["--run", "--config", str(config_path)], FAKE_FREE_MIB=12000,
                    FAKE_TOTAL_MIB=12288, TST_MINER_PREFERENCES=str(prefs))
    check(completed.returncode == 0 and logged("tst-miner-8g") is not None,
          "preferred profile did not select the 8g layout")
    clear_logs()
    completed = run(["--run", "--config", str(config_path), "--profile", "big"],
                    FAKE_FREE_MIB=12000, FAKE_TOTAL_MIB=12288,
                    TST_MINER_PREFERENCES=str(prefs))
    check(completed.returncode == 0 and logged("tst-miner-12g") is not None,
          "explicit profile did not override preferences")
    clear_logs()
    completed = run(["--run", "--config", str(config_path), "--mem-mode", "12g"],
                    FAKE_FREE_MIB=12000, FAKE_TOTAL_MIB=12288,
                    TST_MINER_PREFERENCES=str(prefs))
    check(completed.returncode == 0 and logged("tst-miner-12g") is not None,
          "CLI mem-mode did not override config/profile/preferences")
    clear_logs()
    completed = run(["--run", "--config", str(config_path), "--profile", "big", "--mem-mode", "8g"],
                    FAKE_FREE_MIB=12000, FAKE_TOTAL_MIB=12288)
    chosen = logged("tst-miner-8g")
    check(completed.returncode == 0 and chosen is not None and
          chosen.count("--mem-mode") == 1 and chosen[chosen.index("--mem-mode") + 1] == "8g",
          "CLI mem-mode 8g did not override config/profile")

    # Constellation multi-device / explicit selection launcher dispatch.
    multi_config = root / "multi.json"
    write_config(multi_config, {
        "schema_version": 1, "default_profile": "default",
        "defaults": {
            "pool": {"endpoints": ["127.0.0.1:14650"], "login": "CANARY"},
            "multi_gpu": {"enabled": True, "devices": []},
            "device": {"memory_layout": "auto"},
            "console": {"output": "json"},
        },
        "profiles": {"default": {}},
    })
    clear_logs()
    completed = run(["--run", "--config", str(multi_config)],
                    FAKE_COUNT="2", FAKE_GPU0_TOTAL_MIB=12288, FAKE_GPU0_FREE_MIB=12000,
                    FAKE_GPU1_TOTAL_MIB=12288, FAKE_GPU1_FREE_MIB=12000)
    chosen = logged("tst-miner-12g")
    check(completed.returncode == 0 and chosen is not None and
          "launcher constellation=on devices=2 binary=12g" in completed.stderr,
          "multi_gpu all-device launch failed: " + completed.stderr)
    check(chosen.count("--mem-mode") == 1 and
          chosen[chosen.index("--mem-mode") + 1] == "auto",
          "multi_gpu auto layout was not forwarded as auto: " + repr(chosen))
    env_logged = logged_env("tst-miner-12g")
    check(env_logged and env_logged.get("TST_CONSTELLATION_DEVICES") ==
          "GPU-47505501-0000-0000-0000-000000000000:12g,"
          "GPU-47505502-0000-0000-0000-000000000000:12g",
          "resolved device identity/layout contract missing: " + repr(env_logged))

    clear_logs()
    completed = run(["--run", "--config", str(multi_config)],
                    FAKE_COUNT="2", FAKE_GPU0_TOTAL_MIB=12288, FAKE_GPU0_FREE_MIB=12000,
                    FAKE_GPU1_TOTAL_MIB=8192, FAKE_GPU1_FREE_MIB=8000)
    chosen = logged("tst-miner-8g")
    check(completed.returncode == 0 and chosen is not None and
          "launcher constellation=on devices=2 binary=8g" in completed.stderr,
          "mixed-VRAM multi_gpu did not select compact solver package: " + completed.stderr)
    env_logged = logged_env("tst-miner-8g")
    check(env_logged and env_logged.get("TST_CONSTELLATION_DEVICES") ==
          "GPU-47505501-0000-0000-0000-000000000000:12g,"
          "GPU-47505502-0000-0000-0000-000000000000:8g",
          "mixed per-device layout contract missing: " + repr(env_logged))

    clear_logs()
    completed = run(["--run", "--config", str(multi_config), "--mem-mode", "12g"],
                    FAKE_COUNT="2", FAKE_GPU0_TOTAL_MIB=12288, FAKE_GPU0_FREE_MIB=12000,
                    FAKE_GPU1_TOTAL_MIB=8192, FAKE_GPU1_FREE_MIB=8000)
    check(completed.returncode == 2 and "GPU 1 need 9216 MiB usable VRAM" in completed.stderr and
          not list(logdir.glob("*.json")),
          "multi_gpu explicit 12g admitted an 8G device: " + completed.stderr)

    index_config = root / "selected-index.json"
    write_config(index_config, {
        "schema_version": 1, "default_profile": "default",
        "defaults": {
            "pool": {"endpoints": ["127.0.0.1:14650"], "login": "CANARY"},
            "device": {"index": 1, "memory_layout": "auto"},
            "console": {"output": "json"},
        },
        "profiles": {"default": {}},
    })
    clear_logs()
    completed = run(["--run", "--config", str(index_config)],
                    FAKE_COUNT="2", FAKE_DEVICE_GET_FAIL_ORDINAL=0,
                    FAKE_GPU1_TOTAL_MIB=12288, FAKE_GPU1_FREE_MIB=12000)
    check(completed.returncode == 0 and logged("tst-miner-12g") is not None and
          "launcher constellation=on devices=1 binary=12g" in completed.stderr,
          "explicit non-default device.index did not select GPU 1: " + completed.stderr)
    env_logged = logged_env("tst-miner-12g")
    check(env_logged and env_logged.get("TST_CONSTELLATION_DEVICES") ==
          "GPU-47505502-0000-0000-0000-000000000000:12g",
          "index selection did not resolve to stable UUID: " + repr(env_logged))

    uuid_config = root / "selected-uuid.json"
    write_config(uuid_config, {
        "schema_version": 1, "default_profile": "default",
        "defaults": {
            "pool": {"endpoints": ["127.0.0.1:14650"], "login": "CANARY"},
            "device": {"uuid": "GPU-47505502-0000-0000-0000-000000000000", "memory_layout": "auto"},
            "console": {"output": "json"},
        },
        "profiles": {"default": {}},
    })
    clear_logs()
    completed = run(["--run", "--config", str(uuid_config)],
                    FAKE_COUNT="2", FAKE_GPU0_TOTAL_MIB=8192, FAKE_GPU0_FREE_MIB=8000,
                    FAKE_GPU1_TOTAL_MIB=12288, FAKE_GPU1_FREE_MIB=12000)
    chosen = logged("tst-miner-12g")
    check(completed.returncode == 0 and chosen is not None and
          "launcher constellation=on devices=1 binary=12g" in completed.stderr,
          "explicit stable UUID selection failed: " + completed.stderr)
    check(chosen.count("--mem-mode") == 1 and
          chosen[chosen.index("--mem-mode") + 1] == "auto",
          "explicit UUID selection did not preserve auto layout forwarding: " + repr(chosen))
    env_logged = logged_env("tst-miner-12g")
    check(env_logged and env_logged.get("TST_CONSTELLATION_DEVICES") ==
          "GPU-47505502-0000-0000-0000-000000000000:12g",
          "UUID selection did not resolve to stable identity: " + repr(env_logged))

    invalid_multi = root / "invalid-multi.json"
    write_config(invalid_multi, {
        "schema_version": 1, "default_profile": "default",
        "defaults": {"multi_gpu": {"devices": ["GPU-47505501-0000-0000-0000-000000000000"]},
                     "pool": {"endpoints": ["127.0.0.1:14650"], "login": "CANARY"}},
        "profiles": {"default": {}},
    })
    clear_logs()
    completed = run(["--run", "--config", str(invalid_multi)],
                    FAKE_COUNT="2", FAKE_GPU0_TOTAL_MIB=12288, FAKE_GPU0_FREE_MIB=12000)
    check(completed.returncode == 2 and "requires multi_gpu.enabled" in completed.stderr and
          not list(logdir.glob("*.json")),
          "invalid multi_gpu device list was accepted: " + completed.stderr)

    duplicate_multi = root / "duplicate-multi.json"
    write_config(duplicate_multi, {
        "schema_version": 1, "default_profile": "default",
        "defaults": {
            "pool": {"endpoints": ["127.0.0.1:14650"], "login": "CANARY"},
            "multi_gpu": {"enabled": True,
                          "devices": ["0", "GPU-47505501-0000-0000-0000-000000000000"]},
            "console": {"output": "json"},
        },
        "profiles": {"default": {}},
    })
    clear_logs()
    completed = run(["--run", "--config", str(duplicate_multi)],
                    FAKE_COUNT="2", FAKE_GPU0_TOTAL_MIB=12288, FAKE_GPU0_FREE_MIB=12000,
                    FAKE_GPU1_TOTAL_MIB=12288, FAKE_GPU1_FREE_MIB=12000)
    check(completed.returncode == 2 and "duplicate device" in completed.stderr and
          not list(logdir.glob("*.json")),
          "duplicate GPU admission was not rejected: " + completed.stderr)

    clear_logs()
    completed = run(["--run", "--config", str(multi_config)],
                    FAKE_COUNT="2", FAKE_GPU0_TOTAL_MIB=12288, FAKE_GPU0_FREE_MIB=12000,
                    FAKE_GPU0_CC_MAJOR=8, FAKE_GPU0_CC_MINOR=6,
                    FAKE_GPU1_TOTAL_MIB=12288, FAKE_GPU1_FREE_MIB=12000,
                    FAKE_GPU1_CC_MAJOR=8, FAKE_GPU1_CC_MINOR=9)
    check(completed.returncode == 0 and logged("tst-miner-12g") is not None,
          "mixed supported architecture selection failed: " + completed.stderr)
    clear_logs()
    completed = run(["--run", "--config", str(multi_config)],
                    FAKE_COUNT="2", FAKE_GPU0_TOTAL_MIB=12288, FAKE_GPU0_FREE_MIB=12000,
                    FAKE_GPU0_CC_MAJOR=8, FAKE_GPU0_CC_MINOR=6,
                    FAKE_GPU1_TOTAL_MIB=12288, FAKE_GPU1_FREE_MIB=12000,
                    FAKE_GPU1_CC_MAJOR=8, FAKE_GPU1_CC_MINOR=0)
    check(completed.returncode == 2 and "not supported" in completed.stderr and
          not list(logdir.glob("*.json")),
          "unsupported mixed architecture was admitted: " + completed.stderr)

    # Child-side effective configuration checks using real session binaries.
    if real_12g_path and real_8g_path:
        check(real_12g_path.exists() and real_8g_path.exists(),
              "real child binaries missing for effective-configuration checks")
        real_root = root / "real-child"
        real_root.mkdir()
        real_launcher = real_root / "tst-miner"
        shutil.copy2(launcher, real_launcher)
        shutil.copy2(real_12g_path, real_root / "tst-miner-12g")
        shutil.copy2(real_8g_path, real_root / "tst-miner-8g")
        executable(real_launcher)
        executable(real_root / "tst-miner-12g")
        executable(real_root / "tst-miner-8g")
        real_counter = [0]

        def run_real_child(flags, *, free_mib, expected_child, expected_mode=None,
                           total_mib=12288, default_profile="eight",
                           prefs_profile=None, extra_env=None):
            real_counter[0] += 1
            counter = real_counter[0]
            with LoopbackPool() as pool:
                config_path = root / f"real-config-{counter}.json"
                write_config(config_path, {
                    "schema_version": 1,
                    "default_profile": default_profile,
                    "defaults": {
                        "pool": {"endpoints": [f"127.0.0.1:{pool.port}"],
                                 "login": "CANARY", "password": "x"},
                        "session": {"duration_ms": 2000, "max_reconnects": 1},
                        "device": {"memory_layout": "auto"},
                        "watchdog": {"enabled": False},
                        "console": {"output": "json", "color": "never",
                                    "verbosity": "quiet", "compact": True},
                    },
                    "profiles": {
                        "eight": {"device": {"memory_layout": "8g"}},
                        "twelve": {"device": {"memory_layout": "12g"}},
                        "auto": {"device": {"memory_layout": "auto"}},
                    },
                })
                environment = dict(base)
                environment.update({
                    "FAKE_FREE_MIB": str(free_mib),
                    "FAKE_TOTAL_MIB": str(total_mib),
                    "TST_TEST_CHILD_MODE": "",
                })
                for name in ("TST_MINER_PREFERENCES", "TST_MINER_PROFILE"):
                    environment.pop(name, None)
                if prefs_profile:
                    prefs = root / f"real-prefs-{counter}.json"
                    prefs.write_text(json.dumps({"schema_version": 1, "profile": prefs_profile}))
                    environment["TST_MINER_PREFERENCES"] = str(prefs)
                mode_path = root / f"real-child-mode-{counter}.txt"
                if expected_mode:
                    environment["TST_TEST_CHILD_MODE"] = str(mode_path)
                if extra_env:
                    environment.update(extra_env)
                actual = [str(config_path) if item == "{config}" else item for item in flags]
                completed = subprocess.run([str(real_launcher), *actual], capture_output=True,
                                           text=True, env=environment, timeout=20)
                check(completed.returncode == 0,
                      f"real child failed ({expected_child}/{expected_mode}): {completed.stderr}")
                lines = [line for line in completed.stdout.splitlines() if line.strip()]
                check(lines, "real child produced no JSON report")
                report = json.loads(lines[-1])
                check(report.get("offline") is False and report.get("accepted", 0) >= 1,
                      "real child session did not complete a pool round-trip: " + completed.stdout[-300:])
                check(f"launcher mem-mode={expected_child}" in completed.stderr,
                      "launcher did not report selected layout: " + completed.stderr)
                if expected_mode:
                    check(mode_path.exists() and mode_path.read_text() == expected_mode,
                          f"8g child effective mode {mode_path.read_text() if mode_path.exists() else 'missing'!r} != {expected_mode!r}")
                else:
                    check(not mode_path.exists(), "expected 12g child ran the 8g executable")

        run_real_child(
            ["--run", "--config", "{config}", "--profile", "eight", "--mem-mode", "12g",
             "--duration-ms", "600", "--max-graphs", "1", "--no-watchdog"],
            free_mib=12000, expected_child="12g")
        run_real_child(
            ["--run", "--config", "{config}", "--profile", "eight", "--mem-mode", "auto",
             "--duration-ms", "600", "--max-graphs", "1", "--no-watchdog"],
            free_mib=12000, expected_child="12g")
        run_real_child(
            ["--run", "--config", "{config}", "--profile", "twelve", "--mem-mode", "8g",
             "--duration-ms", "600", "--max-graphs", "1", "--no-watchdog"],
            free_mib=12000, expected_child="8g", expected_mode="8g")
        run_real_child(
            ["--run", "--config", "{config}", "--profile", "twelve", "--mem-mode", "auto",
             "--duration-ms", "600", "--max-graphs", "1", "--no-watchdog"],
            free_mib=7600, expected_child="8g", expected_mode="8g")
        run_real_child(
            ["--run", "--config", "{config}", "--profile", "auto",
             "--duration-ms", "600", "--max-graphs", "1", "--no-watchdog"],
            free_mib=7600, expected_child="8g", expected_mode="8g")
        run_real_child(
            ["--run", "--config", "{config}", "--profile", "auto",
             "--duration-ms", "600", "--max-graphs", "1", "--no-watchdog"],
            free_mib=12000, expected_child="12g")
        run_real_child(
            ["--run", "--config", "{config}",
             "--duration-ms", "600", "--max-graphs", "1", "--no-watchdog"],
            free_mib=7600, expected_child="8g", expected_mode="8g",
            default_profile="twelve", prefs_profile="auto")
    else:
        check(False, "real child binaries were not supplied by CTest")

    # Invalid configurations and CLI must fail before any solver starts.
    bad_cases = [
        (["--run", "--config", str(root / "missing.json")], {}, "configuration file not found"),
        (["--run", "--config", str(config_path), "--profile", "ghost"],
         {"FAKE_FREE_MIB": "12000", "FAKE_TOTAL_MIB": "12288"}, "not found"),
        (["--run", "--pool", "127.0.0.1:14650", "--login", "CANARY", "--mem-mode", "bogus"],
         {"FAKE_FREE_MIB": "12000", "FAKE_TOTAL_MIB": "12288"}, "--mem-mode must be auto, 12g or 8g"),
        (["--run", "--pool", "127.0.0.1:14650", "--login", "CANARY", "--bogus"],
         {"FAKE_FREE_MIB": "12000", "FAKE_TOTAL_MIB": "12288"}, "unknown option"),
        (["--pool", "127.0.0.1:14650", "--login", "CANARY"],
         {"FAKE_FREE_MIB": "12000", "FAKE_TOTAL_MIB": "12288"}, "explicit --run required"),
    ]
    corrupt = root / "corrupt.json"
    corrupt.write_text("{not json")
    bad_cases.append((["--run", "--config", str(corrupt)],
                      {"FAKE_FREE_MIB": "12000", "FAKE_TOTAL_MIB": "12288"}, "not valid JSON"))
    invalid_field = root / "invalid-field.json"
    write_config(invalid_field, {"schema_version": 1, "defaults": {"mystery": {"x": 1}}})
    bad_cases.append((["--run", "--config", str(invalid_field)],
                      {"FAKE_FREE_MIB": "12000", "FAKE_TOTAL_MIB": "12288"}, "unknown field"))
    invalid_coin = root / "invalid-coin.json"
    write_config(invalid_coin, {"schema_version": 1, "defaults": {"session": {"coin": "nope"}}})
    bad_cases.append((["--run", "--config", str(invalid_coin)],
                      {"FAKE_FREE_MIB": "12000", "FAKE_TOTAL_MIB": "12288"}, "unknown coin"))
    for args, extra, needle in bad_cases:
        clear_logs()
        completed = run(args, **extra)
        check(completed.returncode == 2 and needle in completed.stderr,
              f"invalid config/CLI not rejected: {args} {completed.stderr}")
        check(not list(logdir.glob("*.json")),
              f"solver started for invalid config/CLI: {args}")

    # Explicit threshold overrides must fail closed rather than silently fall back.
    clear_logs()
    completed = run(["--run", "--config", str(config_path), "--profile", "small"],
                    FAKE_FREE_MIB=7000, FAKE_TOTAL_MIB=12288)
    check(completed.returncode == 2 and "need 7168 MiB usable VRAM, have 7000 MiB" in completed.stderr
          and not list(logdir.glob("*.json")),
          "explicit 8g insufficient VRAM not rejected: " + completed.stderr)
    clear_logs()
    completed = run(["--run", "--config", str(config_path), "--profile", "big"],
                    FAKE_FREE_MIB=9000, FAKE_TOTAL_MIB=12288)
    check(completed.returncode == 2 and "need 9216 MiB usable VRAM, have 9000 MiB" in completed.stderr
          and not list(logdir.glob("*.json")),
          "explicit 12g insufficient VRAM not rejected: " + completed.stderr)

    # Malformed and unsupported driver data.
    for extra, needle in (
        ({"FAKE_FREE_MIB": "100", "FAKE_TOTAL_MIB": "12288"}, "need 7168 MiB usable VRAM"),
        ({"FAKE_FAIL": "1"}, "driver initialization"),
        ({"FAKE_COUNT_FAIL": "1"}, "device count"),
        ({"FAKE_NEGATIVE_COUNT": "1"}, "device count"),
        ({"FAKE_TOTAL_ZERO": "1", "FAKE_FREE_MIB": "12000"}, "VRAM could not be measured"),
        ({"FAKE_TOTAL_MIB": "12288", "FAKE_FREE_GT_TOTAL": "1"}, "inconsistent"),
        ({"FAKE_TOTAL_MIB": "12288", "FAKE_MEMINFO_FAIL": "1"}, "free VRAM query failed"),
        ({"FAKE_TOTAL_MIB": "12288", "FAKE_RETAIN_FAIL": "1"}, "free VRAM query failed"),
        ({"FAKE_TOTAL_MIB": "12288", "FAKE_RELEASE_FAIL": "1"}, "context release failed"),
        ({"TST_VRAM_CAP_MIB": "12x"}, "positive MiB count"),
        ({"TST_VRAM_CAP_MIB": "0"}, "outside the supported range"),
    ):
        clear_logs()
        completed = run(["--run", "--pool", "127.0.0.1:14650", "--login", "CANARY"], **extra)
        check(completed.returncode == 2 and needle in completed.stderr,
              f"bad driver/VRAM input not rejected: {extra} {completed.stderr}")
        check(not list(logdir.glob("*.json")), f"solver started on bad driver data: {extra}")

    clear_logs()
    completed = run(["--list-devices"], TST_CUDA_DRIVER_LIB=str(legacy_driver))
    check(completed.returncode == 2 and "cuMemGetInfo_v2" in completed.stderr and
          not list(logdir.glob("*.json")),
          "legacy memory ABI was accepted instead of requiring v2: " + completed.stderr)

    # Device listing contract and synthetic capacity classes.
    list_cases = [
        # (total, free, cc_major, cc_minor, expected fragments)
        (12288, 12000, 8, 6, ["CUDA 13.5 (API 13050)", "#0", "Synthetic RTX Sentinel",
                              "sm_86 (Ampere)", "compute 8.6", "total 12288 MiB",
                              "free 12000 MiB", "reserved 512 MiB", "usable 11776 MiB",
                              "12g eligible", "not physical qualification",
                              "Driver API compatibility: compatible",
                              "Physical qualification: pending",
                              "kernel: Native sm_86",
                              "compatibility: Eligible",
                              "physical qualification: pending"]),
        (8192, 8192, 8, 9, ["sm_89 (Ada)", "usable 7680 MiB", "8g eligible",
                            "physical qualification pending"]),
        (10240, 9216, 12, 0, ["sm_120 (Blackwell)", "usable 9216 MiB", "12g eligible",
                              "physical qualification pending"]),
        (6144, 6144, 8, 6, ["usable 5632 MiB", "insufficient usable VRAM", "need 7168 MiB"]),
        (12288, 12000, 8, 0, ["not compiled for sm_80", "sm_86, sm_89, sm_120"]),
        (12288, 12000, 8, 7, ["PTX fallback only", "unqualified"]),
    ]
    for total, free, major, minor, expected in list_cases:
        clear_logs()
        completed = run(["--list-devices"], FAKE_TOTAL_MIB=total, FAKE_FREE_MIB=free,
                        FAKE_CC_MAJOR=major, FAKE_CC_MINOR=minor)
        check(completed.returncode == 0 and "CPU reference" in completed.stdout,
              "device listing failed: " + completed.stderr)
        check(not list(logdir.glob("*.json")), "device listing launched a solver")
        for fragment in expected:
            check(fragment in completed.stdout,
                  f"device listing missing {fragment!r}: " + completed.stdout)

    clear_logs()
    completed = run(["--list-devices"], FAKE_TOTAL_MIB=12288, FAKE_FREE_MIB=12000,
                    FAKE_DRIVER_VERSION=13050, FAKE_CC_MAJOR=8, FAKE_CC_MINOR=6,
                    FAKE_NAME="NVIDIA GeForce RTX 3080")
    normalized_rtx = " ".join(completed.stdout.split())
    check(completed.returncode == 0 and
          "Physical qualification: physically qualified" in normalized_rtx and
          "physical qualification: physically qualified" in normalized_rtx and
          "release API baseline; established RTX 3080 12 GB qualification" in normalized_rtx,
          "established RTX 3080 12 GB qualification not reported: " + completed.stdout)

    clear_logs()
    completed = run(["--list-devices"], FAKE_TOTAL_MIB=12288, FAKE_FREE_MIB=12000,
                    FAKE_DRIVER_VERSION=12040, FAKE_NAME_FAIL="1")
    check(completed.returncode == 0 and "CUDA 12.4 (API 12040)" in completed.stdout and
          "unknown GPU" in completed.stdout and "warning:" in completed.stdout and
          "Driver API compatibility: unsupported" in completed.stdout and
          "pre-R580 drivers are not supported" in completed.stdout,
          "partial/versioned device listing wrong: " + completed.stdout)

    for api, label in ((13000, "compatible"), (13010, "compatible"), (13020, "compatible"),
                       (13050, "compatible"), (14000, "compatible")):
        clear_logs()
        completed = run(["--list-devices"], FAKE_TOTAL_MIB=12288, FAKE_FREE_MIB=12000,
                        FAKE_DRIVER_VERSION=api, FAKE_CC_MAJOR=8, FAKE_CC_MINOR=6)
        major, minor = api // 1000, (api % 1000) // 10
        check(completed.returncode == 0 and f"CUDA {major}.{minor} (API {api})" in completed.stdout and
              f"Driver API compatibility: {label}" in completed.stdout and
              "native compiled sm_86 cubin" in completed.stdout and
              "physical qualification: " in completed.stdout,
              f"CUDA 13.x API {api} device listing wrong: " + completed.stdout)
        if api == 13050:
            check("Physical qualification: pending" in completed.stdout and
                  "release API baseline only" in completed.stdout,
                  "API 13050 automatically claimed physical qualification: " + completed.stdout)
        elif api >= 13000:
            check("Physical qualification: pending" in completed.stdout and
                  "not physically qualified" in completed.stdout,
                  f"API {api} qualification status missing: " + completed.stdout)

    # Pre-baseline CUDA 12.8 and malformed/inconsistent API reporting.
    for raw, needle in ((12080, "pre-R580 drivers are not supported"),
                        (13005, "inconsistent"),
                        (0, "inconsistent"),
                        (-10, "inconsistent")):
        clear_logs()
        completed = run(["--list-devices"], FAKE_TOTAL_MIB=12288, FAKE_FREE_MIB=12000,
                        FAKE_DRIVER_VERSION=raw, FAKE_CC_MAJOR=8, FAKE_CC_MINOR=6)
        check(completed.returncode == 0 and needle in completed.stdout and
              "Driver API compatibility: unsupported" in completed.stdout,
              f"API {raw} listing/reporting wrong: " + completed.stdout)

    clear_logs()
    completed = run(["--list-devices"], FAKE_TOTAL_MIB=12288, FAKE_MEMINFO_FAIL="1")
    check(completed.returncode == 0 and "free unknown (not measured)" in completed.stdout and
          "usable unknown (not measured)" in completed.stdout and
          "auto (free/usable VRAM not measured" in completed.stdout,
          "unknown free VRAM was not distinguished from measured availability: " + completed.stdout)
    check("usable 0 MiB" not in completed.stdout, "unknown free VRAM was presented as zero")

    clear_logs()
    completed = run(["--list-devices"], FAKE_COUNT="0", FAKE_TOTAL_MIB=12288,
                    FAKE_FREE_MIB=12000)
    check(completed.returncode == 0 and "No NVIDIA CUDA devices detected" in completed.stdout,
          "no-device listing wrong: " + completed.stdout)
    clear_logs()
    completed = run(["--run", "--pool", "127.0.0.1:14650", "--login", "CANARY"],
                    FAKE_COUNT="0", FAKE_TOTAL_MIB=12288, FAKE_FREE_MIB=12000)
    check(completed.returncode == 2 and "no NVIDIA CUDA device detected" in completed.stderr
          and not list(logdir.glob("*.json")),
          "no-device mining did not fail cleanly: " + completed.stderr)

    # TST_VRAM_CAP_MIB applies to effective usable VRAM.
    clear_logs()
    completed = run(["--list-devices"], FAKE_TOTAL_MIB=12288, FAKE_FREE_MIB=12000,
                    TST_VRAM_CAP_MIB=8000)
    check(completed.returncode == 0 and "usable 8000 MiB" in completed.stdout and
          "operator cap 8000 MiB" in completed.stdout and "8g eligible" in completed.stdout,
          "operator cap not reflected in device listing: " + completed.stdout)

    # Multi-device identity: admission must always follow fixed solver ordinal 0.
    clear_logs()
    completed = run(["--run", "--pool", "127.0.0.1:14650", "--login", "CANARY"],
                    FAKE_COUNT=2, FAKE_GPU0_TOTAL_MIB=8192, FAKE_GPU0_FREE_MIB=8000,
                    FAKE_GPU1_TOTAL_MIB=12288, FAKE_GPU1_FREE_MIB=12000,
                    FAKE_GPU0_NAME="Synthetic GPU Zero", FAKE_GPU1_NAME="Synthetic GPU One")
    check(completed.returncode == 0 and logged("tst-miner-8g") is not None,
          "admission used GPU 1 instead of fixed ordinal 0: " + completed.stderr)
    clear_logs()
    completed = run(["--list-devices"], FAKE_COUNT=2,
                    FAKE_GPU0_TOTAL_MIB=8192, FAKE_GPU0_FREE_MIB=8000,
                    FAKE_GPU1_TOTAL_MIB=12288, FAKE_GPU1_FREE_MIB=12000,
                    FAKE_GPU0_NAME="Synthetic GPU Zero", FAKE_GPU1_NAME="Synthetic GPU One")
    check(completed.returncode == 0 and "#0  Synthetic GPU Zero" in completed.stdout and
          "#1  Synthetic GPU One" in completed.stdout and
          "total 8192 MiB" in completed.stdout and "total 12288 MiB" in completed.stdout,
          "multi-device listing wrong: " + completed.stdout)

    clear_logs()
    completed = run(["--run", "--pool", "127.0.0.1:14650", "--login", "CANARY"],
                    FAKE_COUNT=2, FAKE_DEVICE_GET_FAIL_ORDINAL=0,
                    FAKE_GPU1_TOTAL_MIB=12288, FAKE_GPU1_FREE_MIB=12000)
    check(completed.returncode == 2 and "GPU 0 could not be discovered" in completed.stderr and
          not list(logdir.glob("*.json")),
          "failed GPU 0 discovery admitted GPU 1: " + completed.stderr)
    completed = run(["--list-devices"], FAKE_COUNT=2, FAKE_DEVICE_GET_FAIL_ORDINAL=0,
                    FAKE_GPU1_TOTAL_MIB=12288, FAKE_GPU1_FREE_MIB=12000)
    check(completed.returncode == 0 and "GPU 0 selection failed" in completed.stdout and
          "#1  Synthetic RTX Sentinel" in completed.stdout,
          "partial GPU 0 discovery listing wrong: " + completed.stdout)

    # Multiple devices with different architecture requirements: admission is
    # bound to GPU 0, while diagnostics/list-devices reports every GPU.
    clear_logs()
    completed = run(["--run", "--pool", "127.0.0.1:14650", "--login", "CANARY"],
                    FAKE_COUNT=2, FAKE_DRIVER_VERSION=13000,
                    FAKE_GPU0_CC_MAJOR=8, FAKE_GPU0_CC_MINOR=6,
                    FAKE_GPU1_CC_MAJOR=8, FAKE_GPU1_CC_MINOR=7,
                    FAKE_GPU0_TOTAL_MIB=12288, FAKE_GPU0_FREE_MIB=12000,
                    FAKE_GPU1_TOTAL_MIB=12288, FAKE_GPU1_FREE_MIB=12000)
    check(completed.returncode == 0 and logged("tst-miner-12g") is not None,
          "mixed-architecture GPU 0 native admission failed: " + completed.stderr)
    completed = run(["--list-devices"], FAKE_COUNT=2, FAKE_DRIVER_VERSION=13000,
                    FAKE_GPU0_CC_MAJOR=8, FAKE_GPU0_CC_MINOR=6,
                    FAKE_GPU1_CC_MAJOR=8, FAKE_GPU1_CC_MINOR=7,
                    FAKE_GPU0_TOTAL_MIB=12288, FAKE_GPU0_FREE_MIB=12000,
                    FAKE_GPU1_TOTAL_MIB=12288, FAKE_GPU1_FREE_MIB=12000)
    # Verify per-device statuses without relying on line ordering.
    check(completed.returncode == 0 and "#0" in completed.stdout and "#1" in completed.stdout,
          "mixed-architecture listing omitted a device: " + completed.stdout)
    normalized = " ".join(completed.stdout.split())
    check("kernel: Native sm_86" in normalized and "kernel: PTX fallback" in normalized and
          "PTX JIT requires CUDA 13.5 / API 13050" in normalized,
          "mixed-architecture per-GPU listing disagreement: " + completed.stdout)
    clear_logs()
    completed = run(["--run", "--pool", "127.0.0.1:14650", "--login", "CANARY"],
                    FAKE_COUNT=2, FAKE_DRIVER_VERSION=13000,
                    FAKE_GPU0_CC_MAJOR=8, FAKE_GPU0_CC_MINOR=7,
                    FAKE_GPU1_CC_MAJOR=8, FAKE_GPU1_CC_MINOR=6,
                    FAKE_GPU0_TOTAL_MIB=12288, FAKE_GPU0_FREE_MIB=12000,
                    FAKE_GPU1_TOTAL_MIB=12288, FAKE_GPU1_FREE_MIB=12000)
    check(completed.returncode == 2 and "GPU 0 sm_87" in completed.stderr and
          "PTX JIT requires CUDA 13.5 / API 13050" in completed.stderr and
          not list(logdir.glob("*.json")),
          "mixed-architecture GPU 0 PTX fallback was not rejected: " + completed.stderr)

    for extra, needle in (
        ({"FAKE_COUNT": "2", "FAKE_GPU0_ATTR_FAIL": "1",
          "FAKE_GPU1_TOTAL_MIB": "12288", "FAKE_GPU1_FREE_MIB": "12000"},
         "compute capability could not be measured"),
        ({"FAKE_COUNT": "2", "FAKE_GPU0_MEMINFO_FAIL": "1",
          "FAKE_GPU1_TOTAL_MIB": "12288", "FAKE_GPU1_FREE_MIB": "12000"},
         "VRAM could not be measured"),
        ({"FAKE_DRIVER_VERSION": "12040"}, "pre-R580 drivers are not supported"),
        ({"FAKE_DRIVER_VERSION": "12080"}, "pre-R580 drivers are not supported"),
        ({"FAKE_DRIVER_VERSION": "13005"}, "inconsistent"),
        ({"FAKE_DRIVER_VERSION": "0"}, "inconsistent"),
        ({"FAKE_DRIVER_VERSION": "-10"}, "inconsistent"),
        ({"FAKE_DRIVER_VERSION": "13000", "FAKE_CC_MAJOR": "8", "FAKE_CC_MINOR": "7"},
         "PTX JIT requires CUDA 13.5 / API 13050"),
        ({"FAKE_DRIVER_VERSION": "13010", "FAKE_CC_MAJOR": "8", "FAKE_CC_MINOR": "7"},
         "PTX JIT requires CUDA 13.5 / API 13050"),
        ({"FAKE_DRIVER_VERSION": "13020", "FAKE_CC_MAJOR": "8", "FAKE_CC_MINOR": "7"},
         "PTX JIT requires CUDA 13.5 / API 13050"),
        ({"FAKE_DRIVER_VERSION": "13030", "FAKE_CC_MAJOR": "8", "FAKE_CC_MINOR": "7"},
         "PTX JIT requires CUDA 13.5 / API 13050"),
        ({"FAKE_VERSION_FAIL": "1"}, "driver API version could not be measured"),
        ({"FAKE_CC_MAJOR": "8", "FAKE_CC_MINOR": "0"}, "requires compute capability >= 8.6"),
        ({"FAKE_ATTR_FAIL": "1"}, "compute capability could not be measured"),
    ):
        clear_logs()
        completed = run(["--run", "--pool", "127.0.0.1:14650", "--login", "CANARY"], **extra)
        check(completed.returncode == 2 and needle in completed.stderr and
              not list(logdir.glob("*.json")),
              f"device admission policy not enforced: {extra} {completed.stderr}")

    clear_logs()
    completed = run(["--run", "--pool", "127.0.0.1:14650", "--login", "CANARY"],
                    FAKE_CC_MAJOR=8, FAKE_CC_MINOR=7)
    check(completed.returncode == 0 and logged("tst-miner-12g") is not None and
          "PTX fallback" in completed.stderr and "unqualified" in completed.stderr,
          "PTX fallback architecture classification wrong: " + completed.stderr)
    clear_logs()
    completed = run(["--run", "--pool", "127.0.0.1:14650", "--login", "CANARY"],
                    FAKE_CC_MAJOR=9, FAKE_CC_MINOR=0)
    check(completed.returncode == 0 and logged("tst-miner-12g") is not None and
          "PTX fallback" in completed.stderr,
          "unsupported-minor architecture classification wrong: " + completed.stderr)

    # Capability-based CUDA 13.x minor-version compatibility: native cubins work
    # on API 13000/13010/13020/13050/future; older/newer pairings are compatibility-only.
    for api, cc_major, cc_minor, should_run in (
            (13000, 8, 6, True), (13010, 8, 6, True), (13020, 8, 6, True),
            (13050, 8, 6, True), (14000, 8, 6, True),
            (13000, 8, 9, True), (13010, 8, 9, True), (13020, 12, 0, True),
            (13000, 8, 7, False), (13010, 8, 7, False), (13030, 8, 7, False),
            (13050, 8, 7, True), (14000, 8, 7, True), (13050, 9, 0, True)):
        clear_logs()
        completed = run(["--run", "--pool", "127.0.0.1:14650", "--login", "CANARY"],
                        FAKE_DRIVER_VERSION=api, FAKE_CC_MAJOR=cc_major, FAKE_CC_MINOR=cc_minor)
        chosen = logged("tst-miner-12g")
        check((completed.returncode == 0 and chosen is not None) == should_run,
              f"driver/architecture compatibility admission wrong for API {api} sm_{cc_major}{cc_minor}: {completed.stderr}")
        if not should_run:
            check("PTX JIT requires CUDA 13.5 / API 13050" in completed.stderr and
                  not list(logdir.glob("*.json")),
                  "PTX fallback below 13050 did not explain missing JIT: " + completed.stderr)
        if should_run and api != 13050:
            check("compatibility-only" in completed.stderr and "not physically qualified" in completed.stderr,
                  "non-baseline compatible driver pairing was not labelled compatibility-only: " + completed.stderr)
        if should_run and (cc_major, cc_minor) == (8, 7):
            check("PTX JIT only" in completed.stderr,
                  "PTX fallback on API 13050+ not labelled PTX JIT only: " + completed.stderr)

    # Unavailable driver functions: required symbols fail closed; optional
    # identity probes warn but do not block safe single-GPU admission.
    clear_logs()
    completed = run(["--run", "--pool", "127.0.0.1:14650", "--login", "CANARY"],
                    TST_CUDA_DRIVER_LIB=str(no_version_driver))
    check(completed.returncode == 2 and "cuDriverGetVersion" in completed.stderr and
          not list(logdir.glob("*.json")),
          "missing required driver function did not fail closed: " + completed.stderr)
    clear_logs()
    completed = run(["--run", "--pool", "127.0.0.1:14650", "--login", "CANARY"],
                    TST_CUDA_DRIVER_LIB=str(no_ctx_driver))
    check(completed.returncode == 2 and "cuCtxGetCurrent" in completed.stderr and
          not list(logdir.glob("*.json")),
          "missing required cuCtxGetCurrent did not fail closed: " + completed.stderr)
    for label, symbol, library_path in (("uuid", "cuDeviceGetUuid", no_uuid_driver),
                                        ("pci", "cuDeviceGetPCIBusId", no_pci_driver)):
        clear_logs()
        completed = run(["--list-devices"], TST_CUDA_DRIVER_LIB=str(library_path),
                        FAKE_TOTAL_MIB=12288, FAKE_FREE_MIB=12000)
        check(completed.returncode == 0 and
              symbol in completed.stdout and "warning:" in completed.stdout and
              "compatibility: Eligible" in completed.stdout,
              f"missing optional driver function {label} was not reported: " + completed.stdout)
        clear_logs()
        completed = run(["--run", "--pool", "127.0.0.1:14650", "--login", "CANARY"],
                        TST_CUDA_DRIVER_LIB=str(library_path),
                        FAKE_TOTAL_MIB=12288, FAKE_FREE_MIB=12000)
        check(completed.returncode == 0 and logged("tst-miner-12g") is not None,
              f"missing optional driver function {label} blocked safe mining: " + completed.stderr)

    # Measured zero free VRAM is distinct from unknown memory.
    clear_logs()
    completed = run(["--list-devices"], FAKE_TOTAL_MIB=12288, FAKE_FREE_MIB=0)
    check(completed.returncode == 0 and "free 0 MiB" in completed.stdout and
          "usable 0 MiB" in completed.stdout and "free unknown" not in completed.stdout and
          "insufficient usable VRAM" in completed.stdout,
          "measured zero free VRAM was reported incorrectly: " + completed.stdout)
    clear_logs()
    completed = run(["--run", "--pool", "127.0.0.1:14650", "--login", "CANARY"],
                    FAKE_TOTAL_MIB=12288, FAKE_FREE_MIB=0)
    check(completed.returncode == 2 and "need 7168 MiB usable VRAM, have 0 MiB" in completed.stderr
          and not list(logdir.glob("*.json")),
          "measured zero free VRAM admission wrong: " + completed.stderr)

    # Probe cleanup and no driver initialization on control/help/config paths.
    call_log = root / "driver-calls.log"
    if call_log.exists():
        call_log.unlink()
    clear_logs()
    completed = run(["--list-devices"], FAKE_TOTAL_MIB=12288, FAKE_FREE_MIB=12000,
                    FAKE_CALL_LOG=str(call_log))
    calls = call_log.read_text().splitlines() if call_log.exists() else []
    check(completed.returncode == 0 and calls.count("init") == 1 and
          calls.count("retain 0") == 1 and calls.count("release 0") == 1 and
          calls.count("meminfo 0") == 1,
          "probe context cleanup or call sequence wrong: " + repr(calls))
    for control_args in (["--help"], ["--version"], ["--validate-config", "/tmp/example.json"]):
        if call_log.exists():
            call_log.unlink()
        clear_logs()
        completed = run(control_args, FAKE_TOTAL_MIB=12288, FAKE_FREE_MIB=12000,
                        FAKE_CALL_LOG=str(call_log))
        check(completed.returncode == 0, f"control path failed: {control_args} {completed.stderr}")
        check(not call_log.exists() or not call_log.read_text().strip(),
              f"control path initialized driver: {control_args}")
        check(not list(logdir.glob("tst-miner-*.json")),
              f"control path launched solver: {control_args}")

    # Credential canaries must not appear in launcher errors.
    canary_login = "CANARY_WALLET_launcher"
    canary_password = "CANARY_PASS_launcher"
    canary_config = root / "canary-invalid.json"
    write_config(canary_config, {
        "schema_version": 1,
        "defaults": {
            "pool": {"endpoints": ["127.0.0.1:14650"], "login": canary_login,
                     "password": canary_password},
            "worker": {"cpu_workers": 9},
        },
    })
    clear_logs()
    completed = run(["--run", "--config", str(canary_config)],
                    FAKE_TOTAL_MIB=12288, FAKE_FREE_MIB=12000)
    check(completed.returncode == 2 and "cpu_workers" in completed.stderr and
          canary_login not in completed.stderr and canary_password not in completed.stderr and
          canary_login not in completed.stdout and canary_password not in completed.stdout and
          not list(logdir.glob("*.json")),
          "launcher error leaked credential canary or started solver: " + completed.stderr)

    clear_logs()
    completed = run(["--run", "--pool", "127.0.0.1:14650", "--login", "CANARY",
                     "--pass", "FORWARD_WORKER_SECRET"],
                    FAKE_TOTAL_MIB=12288, FAKE_FREE_MIB=12000)
    chosen = logged("tst-miner-12g")
    check(completed.returncode == 0 and chosen is not None and
          "--pass" in chosen and "FORWARD_WORKER_SECRET" in chosen and
          "FORWARD_WORKER_SECRET" not in completed.stderr,
          "legacy credential forwarding semantics wrong: " + completed.stderr)

    # Driver discovery succeeds, but child runtime initialization fails: the
    # launcher must propagate the fail-closed child status without retry/fallback.
    clear_logs()
    completed = run(["--run", "--pool", "127.0.0.1:14650", "--login", "CANARY"],
                    FAKE_TOTAL_MIB=12288, FAKE_FREE_MIB=12000,
                    TST_FAKE_EXIT=4,
                    TST_FAKE_ERROR="CUDA device error: driver initialization failed: synthetic runtime init failure")
    check(completed.returncode == 4 and
          "driver initialization failed" in completed.stderr and
          len([p for p in logdir.glob("tst-miner-*.json") if not p.name.endswith(".env.json")]) == 1,
          "child runtime initialization failure not propagated fail-closed: " + completed.stderr)
    clear_logs()
    completed = run(["--run", "--pool", "127.0.0.1:14650", "--login", "CANARY"],
                    FAKE_TOTAL_MIB=12288, FAKE_FREE_MIB=12000,
                    TST_FAKE_EXIT=5,
                    TST_FAKE_ERROR="CUDA kernels unavailable (missing compatible native cubin or PTX JIT unsupported): synthetic")
    check(completed.returncode == 5 and
          "missing compatible native cubin or PTX JIT unsupported" in completed.stderr and
          len([p for p in logdir.glob("tst-miner-*.json") if not p.name.endswith(".env.json")]) == 1,
          "child missing native image/PTX failure not propagated fail-closed: " + completed.stderr)

    # Signal forwarding: the launcher must not leave the child running.
    clear_logs()
    marker = root / "term-marker"
    environment = dict(base)
    environment.update({"FAKE_FREE_MIB": "12000", "FAKE_TOTAL_MIB": "12288",
                        "TST_FAKE_WAIT": "1", "TST_TEST_MARKER": str(marker)})
    process = subprocess.Popen([str(launcher), "--run", "--pool", "127.0.0.1:14650",
                                "--login", "CANARY"], env=environment)
    try:
        deadline = time.time() + 5
        while time.time() < deadline and not (logdir / "tst-miner-12g.json").exists():
            time.sleep(0.05)
        check((logdir / "tst-miner-12g.json").exists(), "waiter solver did not start")
        process.send_signal(signal.SIGTERM)
        check(process.wait(timeout=5) == 143, "launcher did not report forwarded exit")
        check(marker.exists() and marker.read_text() == "15", "child did not receive SIGTERM")
    finally:
        if process.poll() is None:
            process.kill()
            process.wait()

print(f"PASS: {checks} launcher dispatch, config, device, layout, VRAM and signal assertions")
