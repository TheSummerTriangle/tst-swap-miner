# SPDX-License-Identifier: GPL-3.0-or-later
"""Historical telemetry and persistent statistics across sessions and watchdog restarts."""
import http.client
import json
import os
import pathlib
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time

program, fixture = sys.argv[1:]
header = pathlib.Path(fixture).read_text().splitlines()[0]
checks = 0


def check(ok, why):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(why)


def address():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def get_json(port, path):
    client = http.client.HTTPConnection("127.0.0.1", port, timeout=2)
    try:
        client.request("GET", path)
        response = client.getresponse()
        body = response.read()
        if response.status != 200:
            raise OSError(f"status {response.status}")
        return json.loads(body), body
    finally:
        client.close()


def wait_for(port, predicate, timeout=8):
    until = time.monotonic() + timeout
    last = None
    while time.monotonic() < until:
        try:
            data, raw = get_json(port, "/v1/telemetry")
            last = data
            if predicate(data):
                return data
        except (OSError, ValueError):
            pass
        time.sleep(0.05)
    raise AssertionError(f"timed out waiting for telemetry; last={last}")


class PoolServer:
    def __init__(self, expected=1):
        self.expected = expected
        self.listener = socket.socket()
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(4)
        self.listener.settimeout(0.2)
        self.port = self.listener.getsockname()[1]
        self.connections = 0
        self.stop_event = threading.Event()
        self.failure = None
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def serve(self):
        while not self.stop_event.is_set() and self.connections < self.expected:
            try:
                connection, _ = self.listener.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            self.connections += 1
            threading.Thread(target=self.handle, args=(connection,), daemon=True).start()

    def handle(self, connection):
        try:
            with connection, connection.makefile("rb") as stream:
                connection.settimeout(5)
                while not self.stop_event.is_set():
                    line = stream.readline()
                    if not line:
                        break
                    request = json.loads(line)
                    method = request["method"]
                    if method == "login":
                        result = "ok"
                    elif method == "getjobtemplate":
                        result = {"algo": "cuckaroo", "edgebits": 29, "proofsize": 32,
                                  "noncebytes": 4, "job_id": "fixture", "height": 16276124,
                                  "difficulty": 1, "pre_pow": header}
                    elif method == "submit":
                        result = "ok"
                    else:
                        result = None
                    connection.sendall(json.dumps({"jsonrpc": "2.0", "id": request["id"],
                                                   "method": method, "result": result}).encode() + b"\n")
        except Exception as error:
            if not self.stop_event.is_set() and not isinstance(error, socket.timeout):
                self.failure = error

    def close(self):
        self.stop_event.set()
        try:
            self.listener.close()
        except OSError:
            pass
        self.thread.join(timeout=4)
        if self.failure:
            raise self.failure


base = pathlib.Path(tempfile.mkdtemp(prefix="tst-history-cli-"))
try:
    env = {k: v for k, v in os.environ.items()
           if k not in ("NO_COLOR", "TST_MINER_CONFIG", "TST_MINER_PROFILE", "TST_MINER_PREFERENCES",
                        "TST_STANDIN_FAULT_ONCE")}
    env["HOME"] = str(base / "home")
    env["XDG_CONFIG_HOME"] = str(base / "config")
    env["XDG_STATE_HOME"] = str(base / "state")
    env["APPDATA"] = str(base / "config")
    env["LOCALAPPDATA"] = str(base / "state")
    pathlib.Path(env["HOME"]).mkdir(parents=True, exist_ok=True)
    pathlib.Path(env["APPDATA"]).mkdir(parents=True, exist_ok=True)
    pathlib.Path(env["LOCALAPPDATA"]).mkdir(parents=True, exist_ok=True)
    stats_path = base / "state" / "statistics.json"

    def config_for(server, duration_ms):
        path = base / "mine.json"
        path.write_text(json.dumps({
            "schema_version": 1,
            "default_profile": "default",
            "defaults": {
                "pool": {"endpoints": [f"127.0.0.1:{server.port}"], "login": "fixture",
                         "password": "fixture-pass"},
                "session": {"duration_ms": duration_ms, "max_reconnects": 1},
                "watchdog": {"enabled": True, "timeout_ms": 30000, "max_restarts": 2},
                "console": {"output": "json", "verbosity": "normal"},
                "statistics": {"persist": True, "path": str(stats_path), "history_enabled": True,
                               "history_interval_ms": 1000, "history_retention_ms": 60000,
                               "history_max_samples": 64, "electricity_rate_per_kwh": 0.2,
                               "currency": "USD"}
            },
            "profiles": {"default": {}}
        }))
        return path

    # Session 1: watchdog restart, deduplicated attempt and history accounting.
    marker = base / "restart-marker"
    server = PoolServer(expected=2)
    port = address()
    config_path = config_for(server, 5200)
    restart_env = dict(env)
    restart_env["TST_STANDIN_FAULT_ONCE"] = str(marker)
    proc = subprocess.Popen(
        [program, "--config", str(config_path), "--run", "--duration-ms", "5200",
         "--report-interval-ms", "1000", "--monitor-port", str(port)],
        env=restart_env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        telemetry = wait_for(port, lambda t: t.get("worker") and
                             t["worker"]["shares"]["accepted"] >= 1)
        check(telemetry["integrations"]["pool"]["read_only_status_api"] == "unavailable",
              "pool integration boundary visible")
        deadline = time.monotonic() + 5
        history = None
        while time.monotonic() < deadline:
            try:
                history, _ = get_json(port, "/v1/history")
                if history.get("enabled") and history.get("samples"):
                    break
            except (OSError, ValueError):
                pass
            time.sleep(0.1)
        check(history is not None and history["enabled"] and len(history["samples"]) >= 1,
              "live history available")
        check(history["coverage"]["missing_energy_samples"] == len(history["samples"]) and
              history["electricity"]["energy_complete"] is False and
              history["electricity"]["estimated_cost"] is None and
              history["electricity"]["rate_configured"] is True,
              "missing energy coverage and null cost")
        stats_live, _ = get_json(port, "/v1/statistics")
        check(stats_live["open_session"] is not None, "open session visible")
        stdout, stderr = proc.communicate(timeout=14)
        check(proc.returncode == 0, f"session 1 failed: {proc.returncode} {stderr}")
        check(marker.exists() and server.connections == 2, "watchdog restart occurred")
        report = json.loads(stdout)
        check(report["accepted"] == 1, "final worker report preserved")
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)
        server.close()

    stats = json.loads(stats_path.read_text())
    check(stats["schema_version"] == 1 and stats["lifetime"]["sessions"] == 1 and
          stats["sessions"][0]["attempts"] == 2 and stats["lifetime"]["accepted"] == 2 and
          stats["open_session"] is None, "restart statistics deduplicated")
    history = stats["history"]
    check(history["schema_version"] == 1 and len(history["samples"]) > 0, "history persisted")
    accepted_values = [s["accepted"] for s in history["samples"] if s["accepted"] is not None]
    check(accepted_values and max(accepted_values) == 2 and
          all(a <= b for a, b in zip(accepted_values, accepted_values[1:])),
          "history counters not double counted across restart")
    check(all(not s["energy_complete"] and s["energy_joules"] is None and
              s["energy_delta_joules"] is None for s in history["samples"]),
          "history missing energy remains null")
    check(history["electricity"]["energy_complete"] is False and
          history["electricity"]["estimated_cost"] is None, "persisted cost stays null")
    check(str(stats_path) not in stats_path.read_text(), "statistics excludes its own path")

    # Session 2: history continuity across a full session boundary.
    server = PoolServer(expected=1)
    port = address()
    config_path = config_for(server, 2600)
    proc = subprocess.Popen(
        [program, "--config", str(config_path), "--run", "--duration-ms", "2600",
         "--report-interval-ms", "1000", "--monitor-port", str(port)],
        env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        wait_for(port, lambda t: t.get("worker") and t["worker"]["shares"]["accepted"] >= 1)
        history_live, history_raw = get_json(port, "/v1/history")
        stats_live, stats_raw = get_json(port, "/v1/statistics")
        export_live, export_raw = get_json(port, "/v1/export.json")
        check(history_live["coverage"]["samples"] == len(history_live["samples"]) and
              len(history_live["samples"]) >= len(history["samples"]),
              "history continues across sessions")
        check(stats_live["lifetime"]["sessions"] == 1 and stats_live["open_session"] is not None,
              "second session open before finalization")
        check(export_live["schema_version"] == 1 and export_live["read_only"] is True and
              "history" in export_live and "statistics" in export_live, "JSON export from live session")
        for raw in (history_raw, stats_raw, export_raw):
            check(str(stats_path).encode() not in raw, "API export excludes stats path")
            check(b"fixture-pass" not in raw, "API export excludes pool password")
        stdout, stderr = proc.communicate(timeout=12)
        check(proc.returncode == 0, f"session 2 failed: {proc.returncode} {stderr}")
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)
        server.close()

    stats2 = json.loads(stats_path.read_text())
    check(stats2["lifetime"]["sessions"] == 2 and stats2["lifetime"]["accepted"] == 3 and
          stats2["open_session"] is None, "second session lifetime totals")
    history2 = stats2["history"]
    sessions = history2["coverage"]["sessions"]
    check(len(sessions) >= 2, "history coverage records multiple sessions")
    check(any(s["session_id"] == stats2["sessions"][0]["id"] for s in history2["samples"]) and
          any(s["session_id"] == stats2["sessions"][1]["id"] for s in history2["samples"]),
          "history samples span sessions")
    check(history2["coverage"]["downsampled"] is False, "bounded history not downsampled at small size")

    # Direct (no-watchdog, no-monitor-port) history still samples asynchronously.
    direct_stats = base / "state" / "direct-statistics.json"
    server = PoolServer(expected=1)
    config_path = base / "direct.json"
    config_path.write_text(json.dumps({
        "schema_version": 1, "default_profile": "default",
        "defaults": {
            "pool": {"endpoints": [f"127.0.0.1:{server.port}"], "login": "fixture",
                     "password": "fixture-pass"},
            "session": {"duration_ms": 2600, "max_reconnects": 1},
            "console": {"output": "json", "verbosity": "normal"},
            "statistics": {"persist": True, "path": str(direct_stats), "history_enabled": True,
                           "history_interval_ms": 1000, "history_retention_ms": 60000,
                           "history_max_samples": 64}
        },
        "profiles": {"default": {}}
    }))
    result = subprocess.run([program, "--config", str(config_path), "--run",
                             "--duration-ms", "2600", "--no-watchdog"],
                            env=env, capture_output=True, text=True, timeout=10)
    server.close()
    check(result.returncode == 0, f"direct history run failed: {result.returncode} {result.stderr}")
    direct_record = json.loads(direct_stats.read_text())
    check(len(direct_record["history"]["samples"]) >= 1, "direct mode history sampled without monitor port")
    check(direct_record["lifetime"]["sessions"] == 1 and direct_record["lifetime"]["accepted"] == 1,
          "direct mode statistics finalized")
    print(f"PASS: {checks} history continuity, restart dedupe, coverage and export assertions")
finally:
    shutil.rmtree(base, ignore_errors=True)
