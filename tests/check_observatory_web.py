# SPDX-License-Identifier: GPL-3.0-or-later
"""Observatory 2.0 embedded dashboard, API, history, export and security checks."""
import http.client
import json
import math
import pathlib
import socket
import subprocess
import sys
import tempfile
import time

program = sys.argv[1]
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


def request(port, method="GET", path="/v1/telemetry", headers=None, body=None, timeout=3):
    client = http.client.HTTPConnection("127.0.0.1", port, timeout=timeout)
    try:
        client.request(method, path, headers=headers or {}, body=body)
        response = client.getresponse()
        data = response.read()
        return response.status, dict(response.getheaders()), data
    finally:
        client.close()


def raw_request(port, payload, timeout=3):
    with socket.create_connection(("127.0.0.1", port), timeout=timeout) as sock:
        sock.settimeout(timeout)
        sock.sendall(payload)
        chunks = []
        while True:
            try:
                chunk = sock.recv(65536)
            except socket.timeout:
                break
            if not chunk:
                break
            chunks.append(chunk)
            if sum(len(c) for c in chunks) > 1_000_000:
                break
        return b"".join(chunks)


def start_standin(extra=()):
    port = address()
    stats = pathlib.Path(tempfile.mkdtemp(prefix="tst-obs-web-")) / "statistics.json"
    args = [program, "--port", str(port), "--stats", str(stats), "--electricity", "0.25",
            "--currency", "USD", *extra]
    proc = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    until = time.monotonic() + 5
    while time.monotonic() < until:
        if proc.poll() is not None:
            out, err = proc.communicate(timeout=2)
            raise AssertionError(f"standin exited early: {out} {err}")
        try:
            status, _, _ = request(port, "GET", "/v1/telemetry", timeout=1)
            if status == 200:
                return proc, port, stats
        except OSError:
            time.sleep(0.03)
    proc.kill()
    raise AssertionError("standin did not start")


def stop_standin(proc):
    if proc.poll() is None:
        proc.kill()
    proc.wait(timeout=5)


def json_body(port, path):
    status, headers, data = request(port, "GET", path)
    check(status == 200, f"{path} status {status}")
    return json.loads(data), headers, data


def wait_node(port, predicate, timeout=6):
    until = time.monotonic() + timeout
    while time.monotonic() < until:
        try:
            data, _, _ = json_body(port, "/v1/telemetry")
            if predicate(data):
                return data
        except (OSError, AssertionError, ValueError):
            pass
        time.sleep(0.05)
    raise AssertionError("timed out waiting for node/telemetry condition")


# Primary run: 4 devices, history downsampling, synthetic node, electricity rate.
proc, port, stats_path = start_standin(["--devices", "4", "--history-samples", "100", "--node"])
try:
    status, headers, html_bytes = request(port, "GET", "/")
    check(status == 200, "dashboard HTML status")
    check(headers.get("Content-Type", "").startswith("text/html"), "dashboard content type")
    check(headers.get("Cache-Control") == "no-store", "dashboard cache control")
    check("default-src 'none'" in headers.get("Content-Security-Policy", "") and
          "script-src 'self'" in headers.get("Content-Security-Policy", ""), "dashboard CSP")
    check(headers.get("X-Content-Type-Options") == "nosniff", "nosniff header")
    check(headers.get("X-Frame-Options") == "DENY", "frame header")
    check(headers.get("Referrer-Policy") == "no-referrer", "referrer header")
    check("Access-Control-Allow-Origin" not in headers, "no CORS header")
    check(headers.get("X-Min-Poll-Interval-Ms") == "1000", "polling bound header")
    html = html_bytes.decode()
    for marker in ("TST Observatory", "chart-rate", "chart-power", "chart-temp", "chart-eff",
                   "devices", "sessions-body", "blocks-body", "/app.css", "/app.js",
                   "export.csv", "export.json", "coordinator"):
        check(marker in html, f"dashboard HTML marker {marker}")
    check('src="http' not in html and 'href="http' not in html and "https://" not in html,
          "dashboard HTML has no external assets")

    for asset, content_type in (("/app.css", "text/css"), ("/app.js", "text/javascript"),
                                ("/favicon.svg", "image/svg+xml")):
        code, asset_headers, asset_body = request(port, "GET", asset)
        check(code == 200 and asset_headers.get("Content-Type", "").startswith(content_type),
              f"asset {asset} type")
        text = asset_body.decode()
        check("https://" not in text and "http://" not in text.replace("http://www.w3.org/2000/svg", ""),
              f"asset {asset} has no external URLs")
        if asset == "/app.css":
            check("url(http" not in text and "@import" not in text, "css has no remote imports")
        if asset == "/app.js":
            check("'/v1/telemetry'" in text and "setInterval(tick, POLL_MS)" in text,
                  "dashboard JS uses local polling")
        code, head_headers, head_body = request(port, "HEAD", asset)
        check(code == 200 and head_body == b"" and int(head_headers.get("Content-Length", "0")) > 0,
              f"HEAD {asset}")

    telemetry, telemetry_headers, telemetry_raw = json_body(port, "/v1/telemetry")
    check(telemetry["schema_version"] == 1 and telemetry_headers.get("Cache-Control") == "no-store",
          "telemetry envelope")
    check(len(telemetry["worker"]["devices"]) == 4, "4-device telemetry")
    fan_devices = telemetry["worker"]["devices"]
    check(all(device["fan_count"] == 1 and len(device["fans"]) == 1 and
              device["fans"][0]["speed_rpm"] == 2000.0 + i * 10.0 and
              device["fan_speed_percent"] == 70.0 + i
              for i, device in enumerate(fan_devices)),
          "per-device fan attribution in web API")
    check(telemetry["worker"]["boards"]["fan_speed_percent"] is None and
          telemetry["worker"]["boards"]["fan_count"] is None and
          "fans" not in telemetry["worker"]["boards"],
          "multi-GPU web API board fan fields not aggregated")
    check(telemetry["miner"]["profile"] == "fixture-profile" and
          telemetry["miner"]["engine"] == "sch1" and telemetry["miner"]["memory_layout"] == "12g",
          "profile/engine/layout metadata")
    check(telemetry["integrations"]["pool"]["read_only_status_api"] == "unavailable",
          "pool read-only API marked unavailable")
    check(telemetry["integrations"]["block_semantics"]["block_candidates"] == "unavailable",
          "block candidates not fabricated")
    check(telemetry["node"]["enabled"] is True and telemetry["node"]["available"] is True and
          telemetry["node"]["height"] == 12346 and len(telemetry["node"]["blocks"]["observed"]) == 2,
          "node integration in Observatory")
    check(telemetry["node"]["blocks"]["candidates"]["status"] == "unavailable",
          "node candidate status unavailable")
    check("private-" not in telemetry_raw.decode() and str(stats_path) not in telemetry_raw.decode(),
          "telemetry excludes secrets/paths")

    history, _, history_raw = json_body(port, "/v1/history")
    check(history["schema_version"] == 1 and history["enabled"] is True, "history enabled")
    check(0 < len(history["samples"]) <= 64, "history bounded")
    check(history["coverage"]["samples"] == len(history["samples"]), "history coverage count")
    check(history["coverage"]["missing_energy_samples"] == 0, "history energy coverage")
    check(history["electricity"]["rate_configured"] is True and
          abs(history["electricity"]["rate_per_kwh"] - 0.25) < 1e-9 and
          history["electricity"]["currency"] == "USD" and
          history["electricity"]["energy_complete"] is True, "electricity metadata")
    delta_sum = sum(s["energy_delta_joules"] for s in history["samples"]
                    if s["energy_delta_joules"] is not None)
    expected_cost = delta_sum / 3600000.0 * 0.25
    check(abs(history["electricity"]["energy_joules"] - delta_sum) < 1e-3 and
          abs(history["electricity"]["estimated_cost"] - expected_cost) < 1e-9,
          "electricity cost calculation")
    check(all("energy_complete" in s and "devices" in s for s in history["samples"]),
          "history sample schema")
    check(str(stats_path) not in history_raw.decode(), "history excludes stats path")

    statistics, _, statistics_raw = json_body(port, "/v1/statistics")
    check(statistics["schema_version"] == 1 and statistics["lifetime"]["sessions"] == 1 and
          len(statistics["sessions"]) == 1 and statistics["open_session"] is not None,
          "statistics sessions and open session")
    check("history" in statistics and statistics["history"]["schema_version"] == 1,
          "statistics extends existing record with history")
    check(str(stats_path) not in statistics_raw.decode(), "statistics excludes stats path")

    code, csv_headers, csv_body = request(port, "GET", "/v1/export.csv")
    csv_text = csv_body.decode()
    check(code == 200 and csv_headers.get("Content-Type", "").startswith("text/csv") and
          "attachment" in csv_headers.get("Content-Disposition", ""), "CSV export headers")
    check(csv_text.splitlines()[0].startswith("t_unix_ms,session_id") and
          len(csv_text.splitlines()) == len(history["samples"]) + 1, "CSV export rows")
    code, export_headers, export_body = request(port, "GET", "/v1/export.json")
    exported = json.loads(export_body)
    check(code == 200 and exported["schema_version"] == 1 and exported["read_only"] is True and
          exported["telemetry"]["schema_version"] == 1 and
          len(exported["history"]["samples"]) == len(history["samples"]) and
          exported["statistics"]["schema_version"] == 1, "JSON export contents")

    coordinator, _, coordinator_raw = json_body(port, "/v1/coordinator")
    check(coordinator["schema_version"] == 1 and coordinator["contract"] == "tst-miner-coordinator-v1" and
          coordinator["read_only"] is True, "coordinator contract")
    check(coordinator["host"]["id"] == "fixture-host-01" and
          coordinator["capabilities"]["stable_host_identity"] is True and
          coordinator["capabilities"]["node_integration"] is True and
          coordinator["capabilities"]["history"] is True, "coordinator capabilities")
    check(len(coordinator["devices"]) == 4 and coordinator["aggregate"]["device_count"] == 4,
          "coordinator N-device contract")
    check(coordinator["ownership"]["research_active"] is None and
          coordinator["ownership"]["coordinator_lease"] is None, "coordinator ownership visibility")
    check(coordinator["engine"]["qualification"] == "implemented-qualified-single-GPU",
          "coordinator engine qualification")
    check("telemetry_worker_snapshot" not in coordinator["unavailable"] and
          "node_integration" not in coordinator["unavailable"], "coordinator availability list")
    check(str(stats_path) not in coordinator_raw.decode(), "coordinator excludes stats path")

    # Read-only methods, origin/host trust, body limits and malformed requests.
    for method in ("POST", "PUT", "DELETE", "PATCH"):
        code, method_headers, _ = request(port, method, "/v1/telemetry")
        check(code == 405 and method_headers.get("Allow") == "GET, HEAD", f"{method} rejected")
    check(request(port, "GET", "/v2/telemetry")[0] == 404, "unknown API version")
    check(request(port, "GET", "/unknown")[0] == 404, "unknown resource")
    check(request(port, "GET", "/v1/telemetry", headers={"Origin": "https://invalid.example"})[0] == 403,
          "origin refused")
    check(request(port, "GET", "/v1/telemetry", headers={"Host": "invalid.example"})[0] == 403,
          "non-loopback host refused")
    check(request(port, "GET", "/v1/telemetry", headers={"Content-Length": "1"}, body=b"x")[0] == 400,
          "request body refused")
    check(request(port, "GET", "/v1/telemetry", headers={"Transfer-Encoding": "chunked"})[0] == 400,
          "transfer encoding refused")
    check(raw_request(port, b"GET /v1/telemetry HTTP/1.0\r\nHost: 127.0.0.1:%d\r\n\r\n" % port).startswith(b"HTTP/1.1 400"),
          "HTTP/1.0 refused")
    check(raw_request(port, b"GET /v1/telemetry HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nbadheader\r\n\r\n" % port).startswith(b"HTTP/1.1 400"),
          "malformed header refused")
    many_headers = b"GET /v1/telemetry HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n" % port + b"".join(
        b"X-Test-%d: v\r\n" % i for i in range(70)) + b"\r\n"
    check(raw_request(port, many_headers).startswith(b"HTTP/1.1 400"), "header count bounded")
    # Stalled/oversized request expires and does not block the next request.
    with socket.create_connection(("127.0.0.1", port), timeout=2) as slow:
        slow.sendall(b"GET " + b"x" * 5000)
        deadline = time.monotonic() + 2
        while time.monotonic() < deadline:
            try:
                code, _, _ = request(port, "GET", "/v1/telemetry", timeout=2)
                if code == 200:
                    break
            except OSError:
                pass
            time.sleep(0.05)
        else:
            raise AssertionError("stalled request blocked API")
    code, head_headers, head_body = request(port, "HEAD", "/v1/telemetry")
    check(code == 200 and head_body == b"" and int(head_headers.get("Content-Length", "0")) > 1000,
          "HEAD telemetry")
finally:
    stop_standin(proc)

# Simulated 1/2/4/8-device snapshots.
for count in (1, 2, 4, 8):
    proc, port, _ = start_standin(["--devices", str(count), "--history-samples", "3"])
    try:
        telemetry, _, _ = json_body(port, "/v1/telemetry")
        coordinator, _, _ = json_body(port, "/v1/coordinator")
        check(len(telemetry["worker"]["devices"]) == count, f"{count}-device telemetry")
        check(len(coordinator["devices"]) == count and coordinator["aggregate"]["device_count"] == count,
              f"{count}-device coordinator")
        check(request(port, "GET", "/")[0] == 200, f"{count}-device dashboard")
    finally:
        stop_standin(proc)

# Stale, missing and empty telemetry.
proc, port, _ = start_standin(["--devices", "2", "--mode", "stale"])
try:
    telemetry, _, _ = json_body(port, "/v1/telemetry")
    check(telemetry["session"]["worker_fresh"] is False, "stale session freshness")
    check(telemetry["worker"]["devices"][1]["sampled_unix_ms"] < telemetry["worker"]["devices"][0]["sampled_unix_ms"],
          "stale device timestamp preserved")
    coordinator, _, _ = json_body(port, "/v1/coordinator")
    check(coordinator["freshness"]["stale"] is True and coordinator["freshness"]["fresh"] is False and
          coordinator["devices"][0]["fresh"] is False, "coordinator stale freshness")
finally:
    stop_standin(proc)

proc, port, _ = start_standin(["--devices", "2", "--mode", "missing"])
try:
    telemetry, _, _ = json_body(port, "/v1/telemetry")
    device = telemetry["worker"]["devices"][1]
    check(device["state"] == "unavailable" and device["power_watts"] is None and
          device["core_temperature_c"] is None and device["rolling_useful_graphs_per_joule"] is None and
          device["fan_speed_percent"] is None and device["fan_count"] is None and
          device["fans"] is None,
          "missing telemetry remains null")
    coordinator, _, _ = json_body(port, "/v1/coordinator")
    check(coordinator["devices"][1]["power_watts"] is None and
          coordinator["devices"][1]["core_temperature_c"] is None,
          "coordinator preserves missing values")
finally:
    stop_standin(proc)

proc, port, _ = start_standin(["--devices", "2", "--mode", "empty"])
try:
    telemetry, _, _ = json_body(port, "/v1/telemetry")
    check(telemetry["worker"] is None and telemetry["session"]["worker_active"] is False,
          "empty telemetry envelope")
    coordinator, _, _ = json_body(port, "/v1/coordinator")
    check(coordinator["devices"] == [] and
          "telemetry_worker_snapshot" in coordinator["unavailable"],
          "coordinator empty telemetry")
    check(request(port, "GET", "/")[0] == 200, "dashboard handles empty telemetry")
finally:
    stop_standin(proc)

print(f"PASS: {checks} Observatory 2.0 web, API, history, export, security and multi-device assertions")
