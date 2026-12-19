# SPDX-License-Identifier: GPL-3.0-or-later
"""Optional read-only Swap node integration, disconnect/recovery and block semantics."""
import http.client
import http.server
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
                return data, raw
        except (OSError, ValueError):
            pass
        time.sleep(0.05)
    raise AssertionError(f"timed out waiting for telemetry condition; last={last}")


class PoolServer:
    def __init__(self):
        self.listener = socket.socket()
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(4)
        self.listener.settimeout(0.2)
        self.port = self.listener.getsockname()[1]
        self.connections = 0
        self.requests = 0
        self.stop_event = threading.Event()
        self.failure = None
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def handle(self, connection):
        self.connections += 1
        try:
            with connection, connection.makefile("rb") as stream:
                connection.settimeout(5)
                while not self.stop_event.is_set():
                    line = stream.readline()
                    if not line:
                        break
                    request = json.loads(line)
                    self.requests += 1
                    method = request["method"]
                    if method == "login":
                        result = "ok"
                    elif method == "getjobtemplate":
                        result = {"algo": "cuckaroo", "edgebits": 29, "proofsize": 32,
                                  "noncebytes": 4, "job_id": "fixture", "height": 16276124,
                                  "difficulty": 1, "pre_pow": header}
                    elif method == "submit":
                        result = "ok"
                    elif method == "keepalived":
                        result = {"status": "KEEPALIVED"}
                    else:
                        result = None
                    connection.sendall(json.dumps({"jsonrpc": "2.0", "id": request["id"],
                                                   "method": method, "result": result}).encode() + b"\n")
        except Exception as error:
            if not self.stop_event.is_set() and not isinstance(error, socket.timeout):
                self.failure = error

    def serve(self):
        while not self.stop_event.is_set():
            try:
                connection, _ = self.listener.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            threading.Thread(target=self.handle, args=(connection,), daemon=True).start()

    def close(self):
        self.stop_event.set()
        try:
            self.listener.close()
        except OSError:
            pass
        self.thread.join(timeout=3)
        if self.failure:
            raise self.failure


class NodeState:
    def __init__(self, height=100):
        self.lock = threading.Lock()
        self.height = height
        self.top_hash = f"hash-{height - 1}"
        self.target_height = height
        self.difficulty = 2
        self.nettype = "mainnet"
        self.version = "3.4.1"
        self.headers = {height - 1: {
            "height": height - 1,
            "hash": self.top_hash,
            "timestamp": 1700000000 + height,
            "difficulty": 2,
            "wide_difficulty": "0x2",
            "difficulty_top64": 0,
            "orphan_status": False,
            "pow_hash": "",
            "major_version": 11,
            "minor_version": 11,
            "reward": 100,
        }}

    def advance(self, height):
        with self.lock:
            self.height = height
            self.target_height = height
            self.top_hash = f"hash-{height - 1}"
            self.headers[height - 1] = {
                "height": height - 1,
                "hash": self.top_hash,
                "timestamp": 1700000000 + height,
                "difficulty": 2,
                "wide_difficulty": "0x2",
                "difficulty_top64": 0,
                "orphan_status": False,
                "pow_hash": "",
                "major_version": 11,
                "minor_version": 11,
                "reward": 100,
            }


class NodeServer:
    def __init__(self, port, state):
        self.port = port
        self.state = state
        outer = self

        class Handler(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *args):
                pass

            def do_POST(self):
                length = int(self.headers.get("Content-Length", "0"))
                request = json.loads(self.rfile.read(length))
                method = request.get("method")
                with outer.state.lock:
                    if method == "get_info":
                        result = {
                            "status": "OK",
                            "height": outer.state.height,
                            "target_height": outer.state.target_height,
                            "difficulty": outer.state.difficulty,
                            "wide_difficulty": "0x2",
                            "difficulty_top64": 0,
                            "tx_count": 10,
                            "tx_pool_size": 0,
                            "alt_blocks_count": 0,
                            "outgoing_connections_count": 3,
                            "incoming_connections_count": 1,
                            "nettype": outer.state.nettype,
                            "version": outer.state.version,
                            "top_block_hash": outer.state.top_hash,
                            "offline": False,
                        }
                    elif method == "get_last_block_header":
                        top_height = outer.state.height - 1
                        result = {"status": "OK", "block_header": outer.state.headers[top_height]}
                    else:
                        result = None
                if result is None:
                    payload = {"jsonrpc": "2.0", "id": request.get("id"),
                               "error": {"code": -32601, "message": "method not found"}}
                else:
                    payload = {"jsonrpc": "2.0", "id": request.get("id"), "result": result}
                body = json.dumps(payload).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

        self.httpd = http.server.ThreadingHTTPServer(("127.0.0.1", port), Handler)
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)
        self.thread.start()

    def close(self):
        self.httpd.shutdown()
        self.httpd.server_close()
        self.thread.join(timeout=3)


base = pathlib.Path(tempfile.mkdtemp(prefix="tst-node-integration-"))
try:
    env = {k: v for k, v in os.environ.items()
           if k not in ("NO_COLOR", "TST_MINER_CONFIG", "TST_MINER_PROFILE", "TST_MINER_PREFERENCES")}
    env["HOME"] = str(base / "home")
    env["XDG_CONFIG_HOME"] = str(base / "config")
    env["XDG_STATE_HOME"] = str(base / "state")
    env["APPDATA"] = str(base / "config")
    env["LOCALAPPDATA"] = str(base / "state")
    pathlib.Path(env["HOME"]).mkdir(parents=True, exist_ok=True)
    pathlib.Path(env["APPDATA"]).mkdir(parents=True, exist_ok=True)
    pathlib.Path(env["LOCALAPPDATA"]).mkdir(parents=True, exist_ok=True)

    # Configuration validation: narrow local scope and explicit opt-in.
    def validate(name, defaults, expected_rc, needle=""):
        path = base / f"config-{name}.json"
        path.write_text(json.dumps({"schema_version": 1, "default_profile": "default",
                                    "defaults": defaults, "profiles": {"default": {}}}))
        result = subprocess.run([program, "--validate-config", str(path)], env=env,
                                capture_output=True, text=True, timeout=5)
        check(result.returncode == expected_rc, f"{name}: rc {result.returncode} {result.stderr}")
        if needle:
            check(needle in result.stderr or needle in result.stdout, f"{name}: expected {needle!r}")

    validate("public", {"node": {"enabled": True, "endpoint": "http://8.8.8.8:19950"}}, 2, "loopback")
    validate("private-deny", {"node": {"enabled": True, "endpoint": "http://192.168.1.50:19950"}}, 2, "allow_lan")
    validate("private-allow", {"node": {"enabled": True, "endpoint": "http://192.168.1.50:19950", "allow_lan": True}}, 0)
    validate("https", {"node": {"enabled": True, "endpoint": "https://127.0.0.1:19950"}}, 2, "http://")
    validate("credentials", {"node": {"enabled": True, "endpoint": "http://user:pass@127.0.0.1:19950"}}, 2, "credentials")
    validate("query", {"node": {"enabled": True, "endpoint": "http://127.0.0.1:19950?x=1"}}, 2, "query")
    validate("missing-endpoint", {"node": {"enabled": True}}, 2, "requires an endpoint")
    validate("history-without-persist", {"statistics": {"history_enabled": True}}, 2, "statistics.persist")
    validate("bad-rate", {"statistics": {"electricity_rate_per_kwh": -1}}, 2, "must be between")
    validate("bad-host-id", {"coordinator": {"host_id": "bad host"}}, 2, "coordinator.host_id")
    validate("bad-role", {"coordinator": {"role": "operator"}}, 2, "expected one of mining, research, mixed")
    validate("default-node-off", {}, 0)

    node_port = address()
    node_state = NodeState(100)
    node_server = NodeServer(node_port, node_state)
    pool = PoolServer()
    port = address()
    stats_path = base / "state" / "statistics.json"
    config_path = base / "mine.json"
    config_path.write_text(json.dumps({
        "schema_version": 1,
        "default_profile": "default",
        "defaults": {
            "pool": {"endpoints": [f"127.0.0.1:{pool.port}"], "login": "fixture",
                     "password": "fixture-pass"},
            "session": {"duration_ms": 9000, "max_reconnects": 1},
            "watchdog": {"enabled": True, "timeout_ms": 30000, "max_restarts": 2},
            "observatory": {"monitor_port": None, "telemetry_json": False},
            "console": {"output": "json", "verbosity": "normal"},
            "statistics": {"persist": True, "path": str(stats_path), "history_enabled": True,
                           "history_interval_ms": 1000, "history_retention_ms": 60000,
                           "history_max_samples": 64, "electricity_rate_per_kwh": 0.2,
                           "currency": "USD"},
            "node": {"enabled": True, "endpoint": f"http://127.0.0.1:{node_port}",
                     "poll_interval_ms": 1000, "allow_lan": False,
                     "confirmation_threshold": 2},
            "coordinator": {"host_id": "node-test-host", "role": "mining"}
        },
        "profiles": {"default": {}}
    }))
    args = [program, "--config", str(config_path), "--run", "--duration-ms", "9000",
            "--monitor-port", str(port), "--report-interval-ms", "1000"]
    proc = subprocess.Popen(args, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        telemetry, raw = wait_for(port, lambda t: t.get("node", {}).get("available") is True and
                                  t.get("worker") is not None)
        node = telemetry["node"]
        check(node["enabled"] is True and node["state"] == "synced" and node["height"] == 100 and
              node["target_height"] == 100 and node["network"]["nettype"] == "mainnet" and
              node["difficulty"] == "0x2", "node identity, sync, height and difficulty")
        check(f"127.0.0.1:{node_port}" not in raw.decode(), "node endpoint is not exposed")
        check(telemetry["integrations"]["block_semantics"]["block_candidates"] == "unavailable" and
              telemetry["node"]["blocks"]["candidates"]["status"] == "unavailable",
              "block candidates unavailable")
        check(telemetry["integrations"]["pool"]["read_only_status_api"] == "unavailable" and
              telemetry["node"]["pool_integration"]["status"] == "unavailable",
              "MicroPool read-only API explicitly unavailable")
        observed = telemetry["node"]["blocks"]["observed"]
        check(any(b["height"] == 99 and b["confirmations"] == 1 and not b["confirmed"] for b in observed),
              "initial observed node block confirmations")
        check(telemetry["worker"]["shares"]["verified_solutions"] >= telemetry["worker"]["shares"]["accepted"],
              "local proofs and pool-accepted shares remain distinct")
        coordinator, coordinator_raw = get_json(port, "/v1/coordinator")
        check(coordinator["capabilities"]["node_integration"] is True and
              coordinator["node"]["available"] is True and
              "node_integration" not in coordinator["unavailable"], "coordinator sees node integration")
        check(f"127.0.0.1:{node_port}" not in coordinator_raw.decode(), "coordinator excludes node endpoint")

        node_state.advance(101)
        telemetry, _ = wait_for(port, lambda t: t.get("node", {}).get("height") == 101 and
                                t["node"]["blocks"]["node_accepted"]["observed_total"] >= 2)
        observed = {b["height"]: b for b in telemetry["node"]["blocks"]["observed"]}
        check(observed[99]["confirmations"] == 2 and observed[99]["confirmed"] is True and
              observed[100]["confirmations"] == 1 and observed[100]["confirmed"] is False,
              "subsequent confirmations and threshold")
        check(telemetry["node"]["blocks"]["node_accepted"]["attribution"] == "unavailable",
              "node block attribution not fabricated")

        node_server.close()
        telemetry, _ = wait_for(port, lambda t: t.get("node", {}).get("available") is False and
                                t["node"].get("state") == "unreachable", timeout=6)
        check(telemetry["node"]["fresh"] is False and telemetry["node"]["stale"] is True and
              telemetry["node"]["consecutive_failures"] >= 1 and
              telemetry["node"]["last_error"] in ("connection_refused", "connect_failed", "connect_timeout",
                                                  "receive_timeout", "send_failed", "http_status"),
              "node disconnection recorded")
        check(telemetry["node"]["height"] == 101, "last known node height retained as stale")
        check(telemetry["session"]["worker_active"] is True, "mining remains active during node outage")

        node_state.advance(103)
        node_server = NodeServer(node_port, node_state)
        telemetry, _ = wait_for(port, lambda t: t.get("node", {}).get("available") is True and
                                t["node"].get("height") == 103 and
                                t["node"].get("recoveries", 0) >= 1, timeout=8)
        check(telemetry["node"]["state"] == "synced" and telemetry["node"]["consecutive_failures"] == 0 and
              telemetry["node"]["fresh"] is True and telemetry["node"]["stale"] is False,
              "node recovery state")
        observed = {b["height"]: b for b in telemetry["node"]["blocks"]["observed"]}
        check(observed[102]["confirmations"] == 1 and observed[99]["confirmations"] == 4,
              "confirmations continue after recovery")

        stdout, stderr = proc.communicate(timeout=12)
        check(proc.returncode == 0, f"miner exit code {proc.returncode}: {stderr}")
        report = json.loads(stdout)
        check(report["accepted"] >= 1, "pool mining continued through node outage")
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)
        try:
            node_server.close()
        except Exception:
            pass
        pool.close()
    print(f"PASS: {checks} node integration, disconnect/recovery, block semantics and validation assertions")
finally:
    shutil.rmtree(base, ignore_errors=True)
