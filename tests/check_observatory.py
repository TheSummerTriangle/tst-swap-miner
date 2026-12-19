# SPDX-License-Identifier: GPL-3.0-or-later
"""Loopback-only API lifecycle and compatibility checks with an inert solver."""
import concurrent.futures
import http.client
import json
import pathlib
import socket
import subprocess
import sys
import tempfile
import time

program, fixture = sys.argv[1:]
header = pathlib.Path(fixture).read_text().splitlines()[0]


def address():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def get(port, method="GET", path="/v1/telemetry", headers=None):
    client = http.client.HTTPConnection("127.0.0.1", port, timeout=2)
    try:
        client.request(method, path, headers=headers or {})
        response = client.getresponse()
        return response.status, response.read(), response.getheader("Cache-Control")
    finally:
        client.close()


def wait_until(pred, timeout=4):
    until = time.monotonic() + timeout
    while time.monotonic() < until:
        value = pred()
        if value:
            return value
        time.sleep(0.04)
    raise AssertionError("timed out waiting for telemetry state")


def snapshot(port, state=None):
    try:
        code, body, cache = get(port)
    except OSError:
        return None
    assert code == 200 and cache == "no-store"
    data = json.loads(body)
    assert data["schema_version"] == 1
    return data if not state or data["guardian"]["state"] == state else None


def negotiate(listener, label):
    connection = listener.accept()[0]
    connection.settimeout(3)
    with connection.makefile("rb") as stream:
        for method, result in [
            ("login", "ok"),
            ("getjobtemplate", {"algo": "cuckaroo", "edgebits": 29, "proofsize": 32,
                                "noncebytes": 4, "job_id": label, "height": 16276124,
                                "difficulty": 1, "pre_pow": header}),
            ("submit", "ok"),
        ]:
            request = json.loads(stream.readline())
            assert request["method"] == method
            connection.sendall(json.dumps({"jsonrpc": "2.0", "id": request["id"], "method": method,
                                            "result": result}).encode() + b"\n")
    return connection


def live(port):
    data = snapshot(port)
    if data and data["worker"] and data["worker"]["shares"]["accepted"]:
        return data


def cleanup(proc):
    if proc.poll() is None:
        proc.kill()
        proc.wait(timeout=5)


with tempfile.TemporaryDirectory() as guardian, socket.socket() as pool:
    pool.bind(("127.0.0.1", 0))
    pool.listen(2)
    pool.settimeout(5)
    port = address()
    run = [program, "--run", "--pool", f"127.0.0.1:{pool.getsockname()[1]}",
           "--login", "private-fixture-worker", "--pass", "private-test-value",
           "--output", "json", "--monitor-port", str(port), "--telemetry-json",
           "--guardian-dir", guardian, "--duration-ms", "7000", "--report-interval-ms", "1000"]
    stdout_capture = tempfile.TemporaryFile(mode="w+b")
    stderr_capture = tempfile.TemporaryFile(mode="w+b")
    with subprocess.Popen(run, stdout=stdout_capture, stderr=stderr_capture) as proc:
        try:
            with negotiate(pool, "first") as first:
                data = wait_until(lambda: live(port))
                worker = data["worker"]
                assert data["watchdog"]["enabled"] and data["guardian"]["state"] == "armed"
                assert data["session"]["worker_active"] and data["session"]["worker_fresh"]
                try:
                    with socket.create_connection(("127.0.0.2", port), timeout=1):
                        raise AssertionError("monitoring listener accepted another loopback address")
                except OSError:
                    pass
                assert worker["pool"]["state"] == "active"
                assert worker["pool"]["last_share_round_trip_ms"] is not None
                assert worker["throughput"]["solver"]["completed"] >= worker["throughput"]["useful"]["completed"] > 0
                assert worker["throughput"]["rolling_seconds"] > 0
                assert worker["devices"][0]["name"] == "Fixture RTX 3080"
                assert worker["devices"][0]["power_watts"] is None and worker["boards"]["energy_joules"] is None
                device = worker["devices"][0]
                assert "fan_speed_percent" in device and "fan_count" in device and "fans" in device
                assert "fan_speed" in device["sensor_status"] and "fan_count" in device["sensor_status"]
                if device["fan_count"] is None:
                    assert device["fans"] is None
                assert "fans" not in worker["boards"] and "speed_rpm" not in worker["boards"]
                assert "private-fixture-worker" not in json.dumps(data) and "private-test-value" not in json.dumps(data)
                assert get(port, "HEAD")[0:2] == (200, b"")
                assert get(port, "HEAD", "/unknown")[0:2] == (404, b"")
                assert get(port, "POST")[0] == 405
                assert get(port, path="/v2/telemetry")[0] == 404
                assert get(port, headers={"Origin": "https://invalid.example"})[0] == 403
                assert get(port, headers={"Host": f"invalid.example:{port}"})[0] == 403
                # One stalled requester expires and never blocks mining.
                with socket.create_connection(("127.0.0.1", port), timeout=2) as slow:
                    slow.sendall(b"GET ")
                    with concurrent.futures.ThreadPoolExecutor(max_workers=1) as executor:
                        assert executor.submit(get, port).result(timeout=2)[0] == 200
                directory = next(pathlib.Path(guardian).glob("guardian-*"))
                marker = directory / "pause"
                marker.touch()
                paused = wait_until(lambda: snapshot(port, "paused"))
                assert paused["session"]["state"] == "paused"
                # Wait for the old worker to release the connection.
                assert first.recv(2) == b""
                marker.unlink()
            with negotiate(pool, "second"):
                def resumed():
                    sample = live(port)
                    return sample if sample and sample["watchdog"]["restarts"] == 1 else None

                data = wait_until(resumed)
                assert data["session"]["worker_active"]
                assert data["session"]["aggregate"]["accepted"] == 2
            proc.wait(timeout=8)
            stdout_capture.seek(0)
            stderr_capture.seek(0)
            stdout = stdout_capture.read().decode("utf-8", errors="replace")
            stderr = stderr_capture.read().decode("utf-8", errors="replace")
            assert proc.returncode == 0, (stdout, stderr)
            summaries = [json.loads(line) for line in stdout.splitlines() if line.startswith("{")]
            assert summaries[-1]["accepted"] == 1 and summaries[-1]["reason"] == "duration_limit"
            frames = [json.loads(line) for line in stderr.splitlines() if line.startswith("{")]
            assert any(frame.get("event") == "telemetry" and frame["schema_version"] == 1 for frame in frames)
            assert any(frame.get("event") == "stats" and "graphs_completed" in frame for frame in frames)
        finally:
            cleanup(proc)
            stdout_capture.close()
            stderr_capture.close()

port = address()
with socket.socket() as held:
    held.bind(("127.0.0.1", port))
    held.listen(1)
    conflict = subprocess.run(
        [program, "--run", "--port", "44444", "--monitor-port", str(port)],
        capture_output=True, text=True, timeout=4,
    )
    assert conflict.returncode == 2 and "cannot bind monitoring API" in conflict.stderr

invalid = subprocess.run([program, "--run", "--port", "44444", "--monitor-port", "0"],
                         capture_output=True, timeout=4)
assert invalid.returncode == 2
print("PASS: localhost API, monitored worker replacement, null sensors and legacy JSON")
