# SPDX-License-Identifier: GPL-3.0-or-later
"""Focused CPU-only presentation/notification/protocol-logging regression checks.

Exercises the real single-GPU session binary and the real Constellation session
with deterministic local protocol fixtures, synthetic CUDA discovery and mock
workers. No GPU, network endpoint, pool or rental is used.
"""
import errno
import http.client
import json
import os
import pathlib
import re
import socket
import subprocess
import sys
import tempfile
import threading
import time
if sys.platform != "win32":
    import pty
    import termios

single_program = str(pathlib.Path(sys.argv[1]).resolve())
constellation_runner = str(pathlib.Path(sys.argv[2]).resolve())
mock_worker = str(pathlib.Path(sys.argv[3]).resolve())
fixture = pathlib.Path(sys.argv[4]).resolve()
source_root = pathlib.Path(sys.argv[5]).resolve()
second_fixture = (pathlib.Path(sys.argv[6]).resolve() if len(sys.argv) > 6
                  else source_root / "tests/fixtures/swap-mainnet-16276122.txt")
fake_driver_arg = pathlib.Path(sys.argv[7]).resolve() if len(sys.argv) > 7 else None
header = fixture.read_text().splitlines()[0]
fixture_nonce = int(fixture.read_text().splitlines()[1])
checks = 0


def check(ok, why):
    global checks
    if not ok:
        raise AssertionError(why)
    checks += 1


def strip_ansi(text):
    text = re.sub(r"\x1b\][^\x07]*(?:\x07|\x1b\\)", "", text)
    return re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", text).replace("\r", "")


def assert_no_leaked_protocol_json(text, label, strict=False):
    plain = strip_ansi(text)
    if strict:
        check('{"event":' not in plain, f"{label}: raw protocol JSON substring leaked into human output")
    for raw_line in plain.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        if line.startswith("{"):
            try:
                document = json.loads(line)
            except Exception:
                continue
            if isinstance(document, dict) and "event" in document:
                raise AssertionError(f"{label}: leaked raw protocol event line: {line}")


class StandinPool:
    def __init__(self, outcome="accepted", auth_reject=False, reconnect=False):
        self.outcome = outcome
        self.auth_reject = auth_reject
        self.reconnect = reconnect
        self.listener = socket.socket()
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(4)
        self.listener.settimeout(0.1)
        self.port = self.listener.getsockname()[1]
        self.connections = 0
        self.submits = 0
        self.stop_event = threading.Event()
        self.active = []
        self.active_lock = threading.Lock()
        self.failure = None
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def serve(self):
        try:
            while not self.stop_event.is_set():
                try:
                    connection, _ = self.listener.accept()
                except socket.timeout:
                    continue
                except OSError:
                    if self.stop_event.is_set():
                        break
                    raise
                self.connections += 1
                number = self.connections
                with self.active_lock:
                    self.active.append(connection)
                threading.Thread(target=self.handle, args=(connection, number), daemon=True).start()
        except Exception as error:
            if not self.stop_event.is_set():
                self.failure = error

    def handle(self, connection, number):
        try:
            with connection, connection.makefile("rb") as stream:
                first = True
                while not self.stop_event.is_set():
                    try:
                        line = stream.readline()
                    except socket.timeout:
                        continue
                    if not line:
                        break
                    request = json.loads(line)
                    method = request["method"]
                    reply = {"jsonrpc": "2.0", "id": request["id"], "method": method}
                    if method == "login":
                        if self.auth_reject:
                            reply["error"] = {"code": -32001, "message": "fixture login rejected"}
                        else:
                            reply["result"] = "ok"
                    elif method == "getjobtemplate":
                        if self.reconnect and number == 1 and first:
                            first = False
                            connection.sendall(json.dumps(reply, separators=(",", ":")).encode() + b"\n")
                            break
                        reply["result"] = {
                            "algo": "cuckaroo", "edgebits": 29, "proofsize": 32,
                            "noncebytes": 4, "job_id": "fixture", "height": 16276124,
                            "difficulty": 1, "pre_pow": header,
                        }
                    elif method == "submit":
                        self.submits += 1
                        if self.outcome == "rejected":
                            reply["error"] = {"code": -32502, "message": "fixture reject"}
                        elif self.outcome == "stale":
                            reply["result"] = "stale"
                        else:
                            reply["result"] = "ok"
                    elif method == "keepalived":
                        reply["result"] = {"status": "KEEPALIVED"}
                    else:
                        reply["result"] = None
                    connection.sendall(json.dumps(reply, separators=(",", ":")).encode() + b"\n")
                    if self.reconnect and number == 1 and method == "login":
                        break
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass
        except OSError:
            if not self.stop_event.is_set():
                raise
        except Exception as error:
            if not self.stop_event.is_set():
                self.failure = error

    def __enter__(self):
        return self

    def __exit__(self, *ignored):
        self.stop_event.set()
        try:
            self.listener.close()
        except OSError:
            pass
        with self.active_lock:
            for connection in list(self.active):
                try:
                    connection.close()
                except OSError:
                    pass
        self.thread.join(timeout=4)
        check(not self.thread.is_alive(), "stand-in pool thread leaked")
        if self.failure:
            raise self.failure


class LoopbackPool:
    def __init__(self, submit_responses=None, auth_reject=False,
                 drop_first_after_login=False, gate_job_event=False):
        self.submit_responses = dict(submit_responses or {})
        self.auth_reject = auth_reject
        self.drop_first_after_login = drop_first_after_login
        self.gate = threading.Event() if gate_job_event else None
        self.listener = socket.socket()
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(4)
        self.listener.settimeout(0.1)
        self.port = self.listener.getsockname()[1]
        self.connections = 0
        self.submits = []
        self.stop_event = threading.Event()
        self.active = []
        self.active_lock = threading.Lock()
        self.failure = None
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def serve(self):
        try:
            while not self.stop_event.is_set():
                try:
                    connection, _ = self.listener.accept()
                except socket.timeout:
                    continue
                except OSError:
                    if self.stop_event.is_set():
                        break
                    raise
                self.connections += 1
                number = self.connections
                with self.active_lock:
                    self.active.append(connection)
                threading.Thread(target=self.handle, args=(connection, number), daemon=True).start()
        except Exception as error:
            if not self.stop_event.is_set():
                self.failure = error

    def handle(self, connection, number):
        try:
            with connection, connection.makefile("rb") as stream:
                while not self.stop_event.is_set():
                    try:
                        line = stream.readline()
                    except socket.timeout:
                        continue
                    if not line:
                        break
                    request = json.loads(line)
                    method = request["method"]
                    reply = {"jsonrpc": "2.0", "id": request["id"], "method": method}
                    if method == "login":
                        if self.auth_reject:
                            reply["error"] = {"code": -32001, "message": "fixture login rejected"}
                        else:
                            reply["result"] = "ok"
                    elif method == "getjobtemplate":
                        if self.gate is not None:
                            while not self.stop_event.is_set() and not self.gate.is_set():
                                time.sleep(0.01)
                        reply["result"] = {
                            "algo": "cuckaroo", "edgebits": 29, "proofsize": 32,
                            "noncebytes": 4, "job_id": "fixture", "height": 16276124,
                            "difficulty": 1, "pre_pow": header,
                        }
                    elif method == "submit":
                        params = request.get("params", {})
                        self.submits.append(params)
                        outcome = self.submit_responses.get(params.get("nonce"), "ok")
                        if outcome == "reject":
                            reply["error"] = {"code": -32502, "message": "fixture reject"}
                        elif outcome == "stale":
                            reply["result"] = "stale"
                        else:
                            reply["result"] = "ok"
                    elif method == "keepalived":
                        reply["result"] = {"status": "KEEPALIVED"}
                    else:
                        reply["result"] = None
                    connection.sendall(json.dumps(reply, separators=(",", ":")).encode() + b"\n")
                    if self.drop_first_after_login and number == 1 and method == "login":
                        break
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass
        except OSError:
            if not self.stop_event.is_set():
                raise
        except Exception as error:
            if not self.stop_event.is_set():
                self.failure = error

    def __enter__(self):
        return self

    def __exit__(self, *ignored):
        self.stop_event.set()
        try:
            self.listener.close()
        except OSError:
            pass
        with self.active_lock:
            for connection in list(self.active):
                try:
                    connection.close()
                except OSError:
                    pass
        self.thread.join(timeout=4)
        check(not self.thread.is_alive(), "loopback pool thread leaked")
        if self.failure:
            raise self.failure


def free_port():
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def http_json(port, path="/v1/telemetry"):
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=1.0)
    try:
        connection.request("GET", path, headers={"Host": f"127.0.0.1:{port}"})
        response = connection.getresponse()
        if response.status != 200:
            return None
        return json.loads(response.read().decode())
    finally:
        connection.close()


with tempfile.TemporaryDirectory(prefix="tst-presentation-") as temporary:
    root = pathlib.Path(temporary)
    if sys.platform == "win32":
        check(fake_driver_arg is not None and fake_driver_arg.is_file(),
              "native Windows synthetic CUDA driver DLL path is required")
        driver = fake_driver_arg
    else:
        driver_source = root / "synthetic_cuda_driver.c"
        driver_source.write_text((source_root / "tests/fixtures/synthetic_cuda_driver.c").read_text())
        driver = root / "libfakecuda.so"
        compiled = subprocess.run(["cc", "-shared", "-fPIC", "-O0", "-o", str(driver), str(driver_source)],
                                  capture_output=True, text=True)
        check(compiled.returncode == 0, "synthetic driver compile failed: " + compiled.stderr)

    clean_names = ("NO_COLOR", "TST_MINER_CONFIG", "TST_MINER_PROFILE", "TST_MINER_PREFERENCES",
                   "TST_CUDA_DRIVER_LIB", "TST_NVML_LIBRARY", "TST_CONSTELLATION_DEVICES",
                   "TST_CONSTELLATION_TEST_MONITOR_PORT", "TST_STANDIN_FAULT_ONCE")
    filtered_env = {k: v for k, v in os.environ.items() if k not in clean_names}

    def base_env(name):
        base = root / name
        env = dict(filtered_env)
        env.update({
            "HOME": str(base / "home"),
            "XDG_STATE_HOME": str(base / "state"),
            "XDG_CONFIG_HOME": str(base / "config"),
            "XDG_CACHE_HOME": str(base / "cache"),
            "APPDATA": str(base / "config"),
            "LOCALAPPDATA": str(base / "state"),
            "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
            "LANG": "C.UTF-8", "LC_ALL": "C.UTF-8",
        })
        for directory in ("home", "state", "config", "cache"):
            (base / directory).mkdir(parents=True, exist_ok=True)
        return env

    constellation_base = {
        "TST_CUDA_DRIVER_LIB": str(driver),
        "TST_NVML_LIBRARY": "/nonexistent/libnvidia-ml.so.1",
        "FAKE_COUNT": "2",
        "FAKE_DRIVER_VERSION": "13050",
        "FAKE_CC_MAJOR": "8", "FAKE_CC_MINOR": "6",
        "FAKE_GPU0_TOTAL_MIB": "12288", "FAKE_GPU0_FREE_MIB": "12000",
        "FAKE_GPU1_TOTAL_MIB": "12288", "FAKE_GPU1_FREE_MIB": "12000",
        "FAKE_GPU0_NAME": "Synthetic GPU Zero", "FAKE_GPU1_NAME": "Synthetic GPU One",
    }

    def run_single(label, args, extra_env=None, timeout=12, input_text=None):
        env = base_env("single-" + label)
        if extra_env:
            env.update(extra_env)
        return subprocess.run([single_program, *args], env=env, capture_output=True, text=True,
                              timeout=timeout, input=input_text)

    def single_args(port, *extra):
        values = ["--run", "--pool", f"127.0.0.1:{port}", "--login", "fixture",
                  "--report-interval-ms", "1000",
                  "--color", "never", "--unicode", "never"]
        if "--no-share-limit" not in extra and "--shares" not in extra:
            values += ["--shares", "1"]
        if "--duration-ms" not in extra:
            values += ["--duration-ms", "1800"]
        return [*values, *(item for item in extra if item != "--no-share-limit")]

    # 1. Existing default single-GPU session: human defaults suppress accepted/job
    # notifications, contain no raw protocol JSON, and keep rejected/stale visible.
    with StandinPool("accepted") as pool:
        result = run_single("human-default", single_args(pool.port, "--output", "human", "--no-watchdog"))
    check(result.returncode == 0, f"single human default failed: {result.stderr}")
    check(result.stdout == "", "single human default wrote stdout")
    plain = strip_ansi(result.stderr)
    check("TST Swap Miner" in plain and "EXIT" in plain, "single human default missing console output")
    check("\x1b[" not in result.stderr, "single human default leaked ANSI color")
    check(re.search(r"\bACCEPT\b", plain) is None, "single human default showed accepted notification")
    check(re.search(r"\bJOB\b", plain) is None, "single human default showed job notification")
    assert_no_leaked_protocol_json(result.stderr, "single human default", strict=True)

    with StandinPool("accepted") as pool:
        result = run_single("human-on", single_args(
            pool.port, "--output", "human", "--no-watchdog",
            "--accepted-notifications", "on", "--job-notifications", "on"))
    check(result.returncode == 0, f"single human notifications-on failed: {result.stderr}")
    plain = strip_ansi(result.stderr)
    check(re.search(r"\bACCEPT\b", plain) is not None, "single human notifications-on did not show ACCEPT")
    check(re.search(r"\bJOB\b", plain) is not None, "single human notifications-on did not show JOB")
    assert_no_leaked_protocol_json(result.stderr, "single human notifications-on", strict=True)

    for outcome, label in (("rejected", "REJECT"), ("stale", "STALE")):
        with StandinPool(outcome) as pool:
            result = run_single("human-" + outcome, single_args(pool.port, "--output", "human", "--no-watchdog"))
        check(result.returncode == 0, f"single human {outcome} failed: {result.stderr}")
        plain = strip_ansi(result.stderr)
        check(re.search(rf"\b{label}\b", plain) is not None, f"single human {outcome} event not visible")
        check(re.search(r"\bACCEPT\b", plain) is None, f"single human {outcome} leaked accepted event")
        assert_no_leaked_protocol_json(result.stderr, f"single human {outcome}", strict=True)

    with StandinPool("accepted") as pool:
        result = run_single("human-verbose", single_args(
            pool.port, "--output", "human", "--no-watchdog", "--verbosity", "verbose"))
    check(result.returncode == 0, f"single human verbose failed: {result.stderr}")
    check("DETAIL" in strip_ansi(result.stderr), "single human verbose lost DETAIL output")
    assert_no_leaked_protocol_json(result.stderr, "single human verbose", strict=False)

    with StandinPool("accepted") as pool:
        result = run_single("json", single_args(pool.port, "--output", "json", "--no-watchdog"))
    check(result.returncode == 0, f"single JSON failed: {result.stderr}")
    summary = json.loads(result.stdout.strip().splitlines()[-1])
    check(summary["dev_fee_percent"] == 0 and summary["submissions"] >= 1,
          f"single JSON summary changed: {summary}")
    lines = [line for line in result.stderr.splitlines() if line.strip()]
    frames = [json.loads(line) for line in lines if line.startswith("{")]
    extra = [line for line in lines if not line.startswith("{") and line != "dev_fee=0%"]
    check(not extra, f"single JSON output contaminated with non-protocol text: {extra}")
    kinds = [frame.get("event") for frame in frames]
    check("job" in kinds and "share_queued" in kinds and "share_result" in kinds and "stats" in kinds,
          f"single JSON missing protocol events: {kinds}")
    check("TST Swap Miner" not in result.stderr and "\x1b[" not in result.stderr,
          "single JSON output contaminated with human formatting")
    share = next(frame for frame in frames if frame.get("event") == "share_result")
    job = next(frame for frame in frames if frame.get("event") == "job")
    check(set(share) == {"event", "id", "outcome", "code", "message"}, f"JSON share schema changed: {share}")
    check(set(job) == {"event", "height", "job_id", "generation"}, f"JSON job schema changed: {job}")

    with StandinPool("accepted", reconnect=True) as pool:
        result = run_single("human-reconnect", single_args(
            pool.port, "--output", "human", "--no-watchdog", "--max-reconnects", "2"), timeout=15)
    check(result.returncode == 0, f"single human reconnect failed: {result.stderr}")
    plain = strip_ansi(result.stderr)
    check(pool.connections >= 2 and "NET" in plain and "Retry" in plain,
          "single human connection event not visible")
    assert_no_leaked_protocol_json(result.stderr, "single human reconnect", strict=True)

    with StandinPool("accepted", auth_reject=True) as pool:
        result = run_single("human-auth", single_args(
            pool.port, "--output", "human", "--no-watchdog", "--max-reconnects", "0"))
    plain = strip_ansi(result.stderr)
    check(result.returncode != 0 and "authentication_failed" in plain,
          f"single human authentication failure not visible: rc={result.returncode} {plain}")
    assert_no_leaked_protocol_json(result.stderr, "single human authentication", strict=True)

    # Supervised worker fault remains visible in human mode.
    marker = root / "single-fault.marker"
    with StandinPool("accepted") as pool:
        result = run_single("human-fault", [
            "--run", "--pool", f"127.0.0.1:{pool.port}", "--login", "fixture",
            "--duration-ms", "3500", "--report-interval-ms", "1000",
            "--color", "never", "--unicode", "never", "--output", "human"],
            extra_env={"TST_STANDIN_FAULT_ONCE": str(marker)}, timeout=20)
    check(result.returncode == 0 and marker.exists(), f"watchdog fault fixture failed: {result.stderr}")
    check(pool.connections >= 2, "watchdog restart did not reconnect")
    plain = strip_ansi(result.stderr)
    check("WATCH" in plain and "Restart" in plain, "watchdog fault event not visible in human mode")
    assert_no_leaked_protocol_json(result.stderr, "single human watchdog", strict=True)

    # Guardian configuration and events remain visible in human mode.
    guardian_dir = root / "single-guardian"
    guardian_dir.mkdir()
    with StandinPool("accepted") as pool:
        result = run_single("human-guardian", [
            "--run", "--pool", f"127.0.0.1:{pool.port}", "--login", "fixture",
            "--duration-ms", "1500", "--report-interval-ms", "1000", "--shares", "1",
            "--color", "never", "--unicode", "never", "--output", "human",
            "--guardian-dir", str(guardian_dir)], timeout=15)
    check(result.returncode == 0, f"single human guardian failed: {result.stderr}")
    plain = strip_ansi(result.stderr)
    check("GUARDIAN" in plain or "GUARD" in plain, "Guardian event not visible in human mode")
    assert_no_leaked_protocol_json(result.stderr, "single human guardian", strict=True)

    # Production session.cpp Constellation branch (explicit single-GPU selection)
    # reproduces F-01 on the audited source and must not leak raw protocol JSON.
    def write_constellation_config(path, pool_port, output):
        path.write_text(json.dumps({
            "schema_version": 1,
            "default_profile": "default",
            "defaults": {
                "pool": {"endpoints": [f"127.0.0.1:{pool_port}"], "login": "fixture",
                         "password": "x", "agent": "TST-Miner/Swap"},
                "session": {"coin": "xwp", "duration_ms": 1200, "max_reconnects": 0},
                "worker": {"cpu_workers": 1},
                "console": {"output": output, "color": "never", "unicode": "never",
                            "verbosity": "normal", "compact": False,
                            "accepted_notifications": False, "job_notifications": False,
                            "report_interval_ms": 1000, "summary_interval_ms": 10000},
                "device": {"index": 0, "uuid": "GPU-47505501-0000-0000-0000-000000000000",
                           "memory_layout": "auto"},
                "multi_gpu": {"enabled": False, "devices": []},
                "observatory": {"monitor_port": None, "telemetry_json": False,
                                "advanced_thermal": False},
            },
            "profiles": {"default": {}},
        }, indent=2) + "\n")

    single_constellation_env = {
        **constellation_base,
        "FAKE_COUNT": "1",
        "FAKE_GPU0_NAME": "Synthetic GPU Zero",
    }
    config_human = root / "single-constellation-human.json"
    with StandinPool("accepted") as pool:
        write_constellation_config(config_human, pool.port, "human")
        result = run_single("constellation-human-production", [
            "--run", "--config", str(config_human), "--profile", "default"],
            extra_env=single_constellation_env, timeout=20)
    check(result.returncode == 0, f"production Constellation human failed: {result.stderr}")
    check(result.stdout == "", "production Constellation human wrote stdout")
    plain = strip_ansi(result.stderr)
    check("Constellation" in plain and "EXIT" in plain,
          "production Constellation human missing console output")
    check(re.search(r"\bJOB\b", plain) is None and re.search(r"\bACCEPT\b", plain) is None,
          "production Constellation human showed disabled notifications")
    assert_no_leaked_protocol_json(result.stderr, "production Constellation human", strict=True)

    config_json = root / "single-constellation-json.json"
    with StandinPool("accepted") as pool:
        write_constellation_config(config_json, pool.port, "json")
        result = run_single("constellation-json-production", [
            "--run", "--config", str(config_json), "--profile", "default"],
            extra_env=single_constellation_env, timeout=20)
    check(result.returncode == 0, f"production Constellation JSON failed: {result.stderr}")
    final = json.loads(result.stdout.strip().splitlines()[-1])
    check(final["mode"] == "constellation" and final["devices"] == 1,
          f"production Constellation JSON summary changed: {final}")
    lines = [line for line in result.stderr.splitlines() if line.strip()]
    frames = [json.loads(line) for line in lines if line.startswith("{")]
    check(any(frame.get("event") == "job" for frame in frames),
          f"production Constellation JSON lost protocol events: {lines}")
    extra = [line for line in lines if not line.startswith("{") and line != "dev_fee=0%"]
    check(not extra, f"production Constellation JSON contaminated: {extra}")
    check("\x1b[" not in result.stderr and "TST Swap Miner" not in result.stderr,
          "production Constellation JSON contaminated with human formatting")

    # Observatory event storage and persistent statistics are not filtered by
    # human notification preferences.
    monitor_port = free_port()
    stats_path = root / "single-stats.json"
    with StandinPool("accepted") as pool:
        env = base_env("single-observatory")
        process = subprocess.Popen(
            [single_program, *single_args(pool.port, "--output", "human", "--no-watchdog",
                                          "--no-share-limit", "--duration-ms", "3000",
                                          "--monitor-port", str(monitor_port),
                                          "--persist-stats", "--stats-path", str(stats_path))],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        telemetry = None
        deadline = time.time() + 5
        while time.time() < deadline and process.poll() is None:
            try:
                document = http_json(monitor_port)
                if document and ((document.get("worker") or {}).get("shares") or {}).get("accepted", 0) >= 1:
                    telemetry = document
                    break
            except Exception:
                pass
            time.sleep(0.05)
        stdout, stderr = process.communicate(timeout=10)
    check(process.returncode == 0, f"single observatory run failed: {stderr}")
    check(telemetry is not None, "Observatory API did not retain accepted share counters")
    check(telemetry["worker"]["shares"]["accepted"] >= 1,
          "Observatory event/counter storage dropped accepted shares")
    check(stats_path.exists(), "persistent statistics file missing")
    persisted = json.loads(stats_path.read_text())
    check(persisted["lifetime"]["sessions"] == 1 and persisted["lifetime"]["accepted"] >= 1,
          f"persistent statistics lost accepted counts: {persisted}")
    assert_no_leaked_protocol_json(stderr, "single human observatory", strict=True)

    # MOCHA-006: the supervisor owns the Observatory API; the worker's startup banner must
    # report the same authoritative state instead of "Off".
    supervised_port = free_port()
    with StandinPool("accepted") as pool:
        env = base_env("single-observatory-supervised")
        process = subprocess.Popen(
            [single_program, *single_args(pool.port, "--output", "human", "--no-share-limit",
                                          "--duration-ms", "3000",
                                          "--monitor-port", str(supervised_port))],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        api_active = False
        deadline = time.time() + 6
        while time.time() < deadline and process.poll() is None and not api_active:
            try:
                api_active = bool(http_json(supervised_port))
            except Exception:
                time.sleep(0.05)
        stdout, stderr = process.communicate(timeout=15)
    check(process.returncode == 0, f"supervised observatory run failed: {stderr}")
    stderr = strip_ansi(stderr)
    check(api_active, "supervisor Observatory API was not active during the supervised run")
    check(re.search(r"Observatory\s+listening on 127\.0\.0\.1:%d" % supervised_port, stderr) is not None,
          f"worker banner disagrees with the active supervisor Observatory: {stderr[:1500]}")
    check(re.search(r"Observatory\s+disabled", stderr) is None,
          "worker banner reported Observatory disabled while the supervisor API was active")

    # 2. Constellation session (explicit single-GPU selection and synthetic multi-GPU).
    def runner_env(name, overrides=None):
        env = base_env("constellation-" + name)
        env.update(constellation_base)
        if overrides:
            env.update(overrides)
        return env

    def run_constellation(label, mode, overrides=None, timeout=20, pool_kwargs=None, expected_rc=0):
        state_dir = root / f"state-{label}"
        state_dir.mkdir(parents=True, exist_ok=True)
        result_path = root / f"result-{label}.json"
        with LoopbackPool(**(pool_kwargs or {})) as pool:
            env = runner_env(label, overrides)
            completed = subprocess.run(
                [constellation_runner, mock_worker, str(fixture), str(pool.port),
                 str(state_dir), str(result_path), mode, str(second_fixture)],
                capture_output=True, text=True, env=env, timeout=timeout)
            submits = list(pool.submits)
            connections = pool.connections
        check(result_path.exists(), f"{label}: result file missing: {completed.stderr}")
        result = json.loads(result_path.read_text())
        if completed.returncode != expected_rc:
            raise AssertionError(
                f"{label}: runner rc={completed.returncode} stderr={completed.stderr} result={result}")
        return completed, result, submits, connections

    human_common = {
        "TST_CONSTELLATION_TEST_OUTPUT": "human",
        "TST_CONSTELLATION_TEST_COLOR": "never",
        "TST_CONSTELLATION_TEST_UNICODE": "never",
        "TST_CONSTELLATION_TEST_VERBOSITY": "normal",
        "TST_CONSTELLATION_TEST_LEGACY_RAW_LOG": "1",
    }

    completed, result, submits, _ = run_constellation(
        "uuid-human-default", "uuid", human_common)
    check(result["accepted"] == 1 and len(submits) == 1, f"uuid human default wrong result: {result}")
    plain = strip_ansi(completed.stderr)
    check("Constellation" in plain and "EXIT" in plain, "uuid human console missing Constellation output")
    check(re.search(r"\bACCEPT\b", plain) is None and re.search(r"\bJOB\b", plain) is None,
          "uuid human default ignored notification defaults")
    assert_no_leaked_protocol_json(completed.stderr, "uuid human default", strict=True)

    completed, result, submits, _ = run_constellation(
        "uuid-human-on", "uuid",
        {**human_common, "TST_CONSTELLATION_TEST_ACCEPTED": "1", "TST_CONSTELLATION_TEST_JOBS": "1"})
    plain = strip_ansi(completed.stderr)
    check(re.search(r"\bACCEPT\b", plain) is not None, "uuid human notifications-on missing ACCEPT")
    check(re.search(r"\bJOB\b", plain) is not None, "uuid human notifications-on missing JOB")
    assert_no_leaked_protocol_json(completed.stderr, "uuid human notifications-on", strict=True)

    for outcome, label in (("reject", "REJECT"), ("stale", "STALE")):
        completed, result, submits, _ = run_constellation(
            "uuid-human-" + outcome, "uuid", human_common,
            pool_kwargs={"submit_responses": {fixture_nonce: outcome}})
        plain = strip_ansi(completed.stderr)
        check(re.search(rf"\b{label}\b", plain) is not None,
              f"uuid human {outcome} event not visible")
        check(re.search(r"\bACCEPT\b", plain) is None,
              f"uuid human {outcome} leaked accepted notification")
        assert_no_leaked_protocol_json(completed.stderr, f"uuid human {outcome}", strict=True)

    completed, result, submits, connections = run_constellation(
        "uuid-human-reconnect", "uuid",
        {**human_common, "TST_CONSTELLATION_TEST_MAX_RECONNECTS": "1",
         "TST_CONSTELLATION_TEST_DURATION_MS": "3000"},
        pool_kwargs={"drop_first_after_login": True})
    plain = strip_ansi(completed.stderr)
    check(connections >= 2 and "NET" in plain and "Retry" in plain,
          "Constellation connection event not visible in human mode")
    assert_no_leaked_protocol_json(completed.stderr, "uuid human reconnect", strict=True)

    state_dir = root / "state-uuid-auth"
    state_dir.mkdir()
    result_path = root / "result-uuid-auth.json"
    with LoopbackPool(auth_reject=True) as pool:
        completed = subprocess.run(
            [constellation_runner, mock_worker, str(fixture), str(pool.port),
             str(state_dir), str(result_path), "uuid", str(second_fixture)],
            capture_output=True, text=True, env=runner_env("uuid-auth", human_common), timeout=15)
    plain = strip_ansi(completed.stderr)
    check(completed.returncode != 0 and "authentication_failed" in plain,
          f"Constellation authentication failure not visible: rc={completed.returncode} {plain}")
    assert_no_leaked_protocol_json(completed.stderr, "uuid human auth", strict=True)

    # Synthetic multi-GPU Constellation: human filters, telemetry attribution.
    completed, result, submits, _ = run_constellation("multi-human-default", "multi", human_common)
    check(result["accepted"] == 1 and len(submits) == 1, f"multi human default wrong result: {result}")
    plain = strip_ansi(completed.stderr)
    check("Synthetic GPU Zero" in plain and "Synthetic GPU One" in plain,
          "multi human console missing both synthetic devices")
    check(re.search(r"\bACCEPT\b", plain) is None and re.search(r"\bJOB\b", plain) is None,
          "multi human default ignored notification defaults")
    assert_no_leaked_protocol_json(completed.stderr, "multi human default", strict=True)

    completed, result, submits, _ = run_constellation(
        "multi-human-on", "multi",
        {**human_common, "TST_CONSTELLATION_TEST_ACCEPTED": "1", "TST_CONSTELLATION_TEST_JOBS": "1"})
    plain = strip_ansi(completed.stderr)
    check(re.search(r"\bACCEPT\b", plain) is not None and re.search(r"\bJOB\b", plain) is not None,
          "multi human notifications-on missing filtered events")
    assert_no_leaked_protocol_json(completed.stderr, "multi human notifications-on", strict=True)

    # Human Constellation telemetry/attribution retained while notifications are off.
    multi_monitor = free_port()
    multi_state = root / "state-multi-observe"
    multi_state.mkdir()
    multi_result = root / "result-multi-observe.json"
    with LoopbackPool(submit_responses={fixture_nonce: "ok"}) as pool:
        env = runner_env("multi-observe", {
            **human_common,
            "TST_CONSTELLATION_TEST_MONITOR_PORT": str(multi_monitor),
            "TST_CONSTELLATION_TEST_DURATION_MS": "3500",
            "TST_CONSTELLATION_TEST_MAX_SUBMISSIONS": "4",
        })
        process = subprocess.Popen(
            [constellation_runner, mock_worker, str(fixture), str(pool.port),
             str(multi_state), str(multi_result), "multi", str(second_fixture)],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
        telemetry = None
        deadline = time.time() + 5
        while time.time() < deadline and process.poll() is None:
            try:
                document = http_json(multi_monitor)
                devices = (((document or {}).get("worker") or {}).get("devices") or [])
                if len(devices) == 2 and ((document.get("worker") or {}).get("shares") or {}).get("accepted", 0) >= 1:
                    telemetry = document
                    break
            except Exception:
                pass
            time.sleep(0.05)
        stdout, stderr = process.communicate(timeout=10)
    check(process.returncode == 0, f"multi observatory human run failed: {stderr}")
    check(telemetry is not None, "Constellation Observatory API lost per-device attribution in human mode")
    devices = {d["uuid"]: d for d in telemetry["worker"]["devices"]}
    check(len(devices) == 2, "Constellation Observatory API did not retain both devices")
    owning = devices["GPU-47505502-0000-0000-0000-000000000000"]["shares"]
    other = devices["GPU-47505501-0000-0000-0000-000000000000"]["shares"]
    check(owning.get("accepted", 0) >= 1 and owning.get("submitted", 0) >= 1 and
          other.get("accepted", 0) == 0 and other.get("submitted", 0) == 0,
          f"Constellation human share attribution changed: owning={owning} other={other}")
    assert_no_leaked_protocol_json(stderr, "multi human observatory", strict=True)

    # Guardian and fault events remain visible in Constellation human mode.
    completed, result, submits, _ = run_constellation(
        "guardian-human", "guardian", human_common, timeout=25, expected_rc=3)
    plain = strip_ansi(completed.stderr)
    check("GUARD" in plain, "Constellation Guardian event not visible in human mode")
    assert_no_leaked_protocol_json(completed.stderr, "guardian human", strict=True)

    # Machine-readable Constellation JSON keeps protocol events and schema.
    completed, result, submits, _ = run_constellation(
        "multi-json", "multi",
        {"TST_CONSTELLATION_TEST_OUTPUT": "json",
         "TST_CONSTELLATION_TEST_LEGACY_RAW_LOG": "1"})
    lines = [line for line in completed.stderr.splitlines() if line.strip()]
    frames = [json.loads(line) for line in lines if line.startswith("{")]
    extra = [line for line in lines if not line.startswith("{") and line != "dev_fee=0%"]
    check(not extra, f"Constellation JSON output contaminated with non-protocol text: {extra}")
    kinds = [frame.get("event") for frame in frames]
    check("job" in kinds and "share_queued" in kinds and "share_result" in kinds,
          f"Constellation JSON missing protocol events: {kinds}")
    check("TST Swap Miner" not in completed.stderr and "\x1b[" not in completed.stderr,
          "Constellation JSON output contaminated with human formatting")
    final = json.loads(completed.stdout.strip().splitlines()[-1])
    check(final["mode"] == "constellation" and final["devices"] == 2 and final["accepted"] == 1,
          f"Constellation JSON summary changed: {final}")
    share = next(frame for frame in frames if frame.get("event") == "share_result")
    check(set(share) == {"event", "id", "outcome", "code", "message"},
          f"Constellation JSON share schema changed: {share}")

    if sys.platform != "win32":
        # 3. Keyboard A/J toggles in Constellation human mode persist preferences and
        # gate the actual emitted notifications.
        prefs_path = root / "constellation-preferences.json"
        state_dir = root / "state-keyboard"
        state_dir.mkdir()
        result_path = root / "result-keyboard.json"
        with LoopbackPool(submit_responses={fixture_nonce: "ok"}, gate_job_event=True) as pool:
            env = runner_env("keyboard", {
                **human_common,
                "TST_CONSTELLATION_TEST_PREFERENCES": str(prefs_path),
                "TST_CONSTELLATION_TEST_DURATION_MS": "6000",
            })
            master, slave = pty.openpty()
            original_termios = termios.tcgetattr(slave)
            process = subprocess.Popen(
                [constellation_runner, mock_worker, str(fixture), str(pool.port),
                 str(state_dir), str(result_path), "uuid", str(second_fixture)],
                stdin=slave, stdout=slave, stderr=slave, env=env, close_fds=True)
            collected = bytearray()
            lock = threading.Lock()

            def read_master():
                while True:
                    try:
                        chunk = os.read(master, 4096)
                    except OSError as error:
                        if error.errno in (errno.EIO, errno.EBADF):
                            break
                        raise
                    if not chunk:
                        break
                    with lock:
                        collected.extend(chunk)

            reader = threading.Thread(target=read_master, daemon=True)
            reader.start()

            def output_text():
                with lock:
                    return collected.decode("utf-8", errors="replace")

            def wait_for(needle, timeout=5):
                deadline = time.monotonic() + timeout
                while time.monotonic() < deadline:
                    if needle in output_text():
                        return True
                    if process.poll() is not None:
                        return needle in output_text()
                    time.sleep(0.02)
                return False

            check(wait_for("TST Swap Miner"), "Constellation keyboard session did not start")
            os.write(master, b"A")
            check(wait_for("Accepted shares On"), "Constellation A toggle confirmation missing")
            os.write(master, b"J")
            check(wait_for("New jobs On"), "Constellation J toggle confirmation missing")
            os.write(master, b"V")
            check(wait_for("Verbosity verbose"), "Constellation V toggle confirmation missing")
            os.write(master, b"V")
            check(wait_for("Verbosity quiet"), "Constellation V quiet confirmation missing")
            os.write(master, b"V")
            check(wait_for("Verbosity normal"), "Constellation V normal confirmation missing")
            os.write(master, b"C")
            check(wait_for("Display compact"), "Constellation C compact confirmation missing")
            os.write(master, b"C")
            check(wait_for("Display detailed"), "Constellation C detailed confirmation missing")
            time.sleep(0.3)
            os.write(master, b"H")
            check(wait_for("Throughput diagnostics") and wait_for("Job diagnostics"),
                  "Constellation detailed H dashboard missing")
            pool.gate.set()
            check(wait_for("JOB", timeout=5), "Constellation J notification not emitted after toggle")
            check(wait_for("ACCEPT", timeout=5), "Constellation A notification not emitted after toggle")
            check(process.wait(timeout=8) == 0, "Constellation keyboard session did not exit cleanly")
            reader.join(timeout=2)
            restored_termios = termios.tcgetattr(slave)
            os.close(master)
            os.close(slave)
            text = collected.decode("utf-8", errors="replace")
        check(restored_termios == original_termios, "Constellation PTY terminal state was not restored")
        assert_no_leaked_protocol_json(text, "constellation keyboard", strict=True)
        check(prefs_path.exists(), "Constellation A/J toggles did not persist preferences")
        saved = json.loads(prefs_path.read_text())
        check(saved.get("accepted_notifications") is True and saved.get("job_notifications") is True and
              saved.get("compact") is False and saved.get("verbosity") == "normal",
              f"Constellation persisted preferences wrong: {saved}")


print(f"PASS: {checks} presentation, notification, protocol-logging and Attribution regression assertions")
