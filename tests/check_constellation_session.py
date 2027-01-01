# SPDX-License-Identifier: GPL-3.0-or-later
"""CPU-only multi-device Constellation production-path integration checks.

Uses the real C2 RuntimeSupervisor IPC/ownership/proof/canonical-duplicate path,
a real OS mock worker process, a synthetic libcuda probe driver and a loopback
Swap protocol fixture. No GPU, network, pool or rental is used.
"""
import http.client
import json
import os
import pathlib
import re
import shlex
import socket
import subprocess
import sys
import tempfile
import threading
import time

runner = str(pathlib.Path(sys.argv[1]).resolve())
mock_worker = str(pathlib.Path(sys.argv[2]).resolve())
fixture = pathlib.Path(sys.argv[3]).resolve()
source_root = pathlib.Path(sys.argv[4]).resolve()
second_fixture = (pathlib.Path(sys.argv[5]).resolve() if len(sys.argv) > 5
                  else source_root / "tests/fixtures/swap-mainnet-16276122.txt")
fake_driver_arg = pathlib.Path(sys.argv[6]).resolve() if len(sys.argv) > 6 else None
header = fixture.read_text().splitlines()[0]
fixture_nonce = int(fixture.read_text().splitlines()[1])
second_nonce = int(second_fixture.read_text().splitlines()[1])
checks = 0


def check(ok, why):
    global checks
    if not ok:
        raise AssertionError(why)
    checks += 1


class LoopbackPool:
    def __init__(self, drop_after_first_job=False, reconnect_difficulty=None,
                 submit_responses=None, churn_ready=None, burst_jobs=0,
                 burst_ready=None, pause_first_job=False,
                 stale_then_push=False, refuse_connections=0, auth_reject=False,
                 login_capacity=0):
        self.drop_after_first_job = drop_after_first_job
        self.reconnect_difficulty = reconnect_difficulty
        self.submit_responses = dict(submit_responses or {})
        self.dropped = False
        self.churn_ready = churn_ready
        self.churn_jobs = 0
        self.pause_first_job = pause_first_job
        self.pause_done = False
        self.stale_then_push = stale_then_push
        self.stale_pushed = False
        self.stale_sent = threading.Event()
        self.stale_push_gate = threading.Event()
        self.refuse_connections = refuse_connections
        self.refused = 0
        self.auth_reject = auth_reject
        self.login_capacity = login_capacity
        self.login_capacity_remaining = login_capacity
        self.connections = 0
        self.accept_times = []
        self.burst_jobs = burst_jobs
        self.burst_sent = 0
        self.burst_ready = burst_ready
        self.listener = socket.socket()
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(2)
        self.listener.settimeout(0.1)
        self.port = self.listener.getsockname()[1]
        self.stop_event = threading.Event()
        self.submits = []
        self.failure = None
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def make_job(self, job_id="fixture"):
        difficulty = 1
        if self.dropped and self.reconnect_difficulty is not None:
            difficulty = self.reconnect_difficulty
        return {"algo": "cuckaroo", "edgebits": 29, "proofsize": 32,
                "noncebytes": 4, "job_id": job_id,
                "height": 16276124, "difficulty": difficulty,
                "pre_pow": header}

    def serve(self):
        try:
            deadline = time.time() + 12
            while not self.stop_event.is_set() and time.time() < deadline:
                try:
                    connection, _ = self.listener.accept()
                except socket.timeout:
                    continue
                except OSError:
                    if self.stop_event.is_set():
                        break
                    raise
                self.connections += 1
                self.accept_times.append(time.monotonic())
                if self.refused < self.refuse_connections:
                    self.refused += 1
                    connection.close()
                    continue
                with connection, connection.makefile("rb") as stream:
                    connection.settimeout(5)
                    try:
                        while not self.stop_event.is_set():
                            line = stream.readline()
                            if not line:
                                break
                            request = json.loads(line)
                            method = request["method"]
                            error = None
                            pause_reply = False
                            if (method == "getjobtemplate" and self.pause_first_job and
                                    not self.pause_done):
                                self.pause_done = True
                                pause_reply = True
                                result = None
                                error = {"code": -32506, "message": "no job available"}
                            elif method == "login" and self.login_capacity_remaining > 0:
                                self.login_capacity_remaining -= 1
                                result = None
                                error = {"code": -32508, "message": "session limit or identity capacity exhausted"}
                            elif method == "login" and self.auth_reject:
                                result = None
                                error = {"code": -32504, "message": "invalid login"}
                            elif method == "login" and not self.churn_ready:
                                result = "ok"
                            elif method in ("login", "getjobtemplate"):
                                result = self.make_job()
                            elif method == "submit":
                                params = request.get("params", {})
                                self.submits.append(params)
                                outcome = self.submit_responses.get(params.get("nonce"), "ok")
                                if outcome == "reject":
                                    result = None
                                    error = {"code": -32502, "message": "synthetic wrong hash"}
                                elif outcome == "stale":
                                    result = "stale"
                                else:
                                    result = "ok"
                            elif method == "keepalived":
                                result = {"status": "KEEPALIVED"}
                            else:
                                result = None
                            reply = {"jsonrpc": "2.0", "id": request["id"], "method": method}
                            if method == "login" and self.churn_ready:
                                # Job-on-login enables live protocol keepalives.
                                reply["method"] = "getjobtemplate"
                            if error is not None:
                                reply["error"] = error
                            else:
                                reply["result"] = result
                            connection.sendall(json.dumps(reply).encode() + b"\n")
                            if pause_reply:
                                time.sleep(0.15)
                                push = {"jsonrpc": "2.o", "id": "Stratum",
                                        "method": "getjobtemplate",
                                        "result": self.make_job("fixture-resume")}
                                connection.sendall(json.dumps(push).encode() + b"\n")
                            if (method == "submit" and outcome == "stale" and
                                    self.stale_then_push and not self.stale_pushed):
                                self.stale_pushed = True
                                self.stale_sent.set()
                                self.stale_push_gate.wait(timeout=4)
                                push = {"jsonrpc": "2.o", "id": "Stratum",
                                        "method": "getjobtemplate",
                                        "result": self.make_job("fixture-fresh")}
                                connection.sendall(json.dumps(push).encode() + b"\n")
                            if method == "keepalived" and self.churn_ready:
                                if self.churn_ready(self.churn_jobs) and self.churn_jobs < 2:
                                    self.churn_jobs += 1
                                    job = {"algo": "cuckaroo", "edgebits": 29, "proofsize": 32,
                                           "noncebytes": 4, "job_id": f"churn-{self.churn_jobs}",
                                           "height": 16276124 + self.churn_jobs, "difficulty": 1,
                                           "pre_pow": header[:-8] + f"{self.churn_jobs:08x}"}
                                    push = {"jsonrpc": "2.0", "id": "Stratum", "method": "job",
                                            "params": job}
                                    connection.sendall(json.dumps(push).encode() + b"\n")
                            if (method == "keepalived" and self.burst_jobs and
                                    self.burst_sent < self.burst_jobs and
                                    (self.burst_ready is None or
                                     self.burst_ready(self.burst_sent))):
                                for job_number in range(self.burst_sent + 1,
                                                        self.burst_jobs + 1):
                                    job = {"algo": "cuckaroo", "edgebits": 29, "proofsize": 32,
                                           "noncebytes": 4,
                                           "job_id": f"burst-{job_number}",
                                           "height": 16276124 + job_number, "difficulty": 1,
                                           "pre_pow": header[:-8] + f"{job_number:08x}"}
                                    push = {"jsonrpc": "2.0", "id": "Stratum",
                                            "method": "job", "params": job}
                                    connection.sendall(json.dumps(push).encode() + b"\n")
                                    self.burst_sent += 1
                            if (method == "getjobtemplate" and self.drop_after_first_job and
                                    not self.dropped):
                                self.dropped = True
                                break
                    except (ConnectionResetError, ConnectionAbortedError, BrokenPipeError):
                        pass
        except Exception as error:
            self.failure = error

    def __enter__(self):
        return self

    def __exit__(self, *ignored):
        self.stop_event.set()
        self.listener.close()
        self.thread.join(timeout=4)
        check(not self.thread.is_alive(), "loopback pool thread leaked")
        if self.failure:
            raise self.failure


with tempfile.TemporaryDirectory(prefix="tst-constellation-session-") as temporary:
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
    filtered_env = {k: v for k, v in os.environ.items()
                    if k not in ("NO_COLOR", "TST_MINER_CONFIG", "TST_MINER_PROFILE",
                                 "TST_MINER_PREFERENCES", "TST_CUDA_DRIVER_LIB",
                                 "TST_NVML_LIBRARY", "TST_CONSTELLATION_DEVICES",
                                 "TST_CONSTELLATION_TEST_MONITOR_PORT")}
    base_env = dict(filtered_env)
    base_env.update({
        "HOME": str(root / "home"),
        "XDG_STATE_HOME": str(root / "state"),
        "XDG_CONFIG_HOME": str(root / "config"),
        "APPDATA": str(root / "config"),
        "LOCALAPPDATA": str(root / "state"),
        "TST_CUDA_DRIVER_LIB": str(driver),
        "TST_NVML_LIBRARY": "/nonexistent/libnvidia-ml.so.1",
        "FAKE_COUNT": "2",
        "FAKE_DRIVER_VERSION": "13050",
        "FAKE_CC_MAJOR": "8", "FAKE_CC_MINOR": "6",
        "FAKE_GPU0_TOTAL_MIB": "12288", "FAKE_GPU0_FREE_MIB": "12000",
        "FAKE_GPU1_TOTAL_MIB": "12288", "FAKE_GPU1_FREE_MIB": "12000",
        "FAKE_GPU0_NAME": "Synthetic GPU Zero", "FAKE_GPU1_NAME": "Synthetic GPU One",
        "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
        "LANG": "C.UTF-8", "LC_ALL": "C.UTF-8",
    })
    (root / "home").mkdir()
    (root / "config").mkdir()
    (root / "state").mkdir()

    def run_case(label, mode, state_dir, expect_submit, expect_rc=0, env_overrides=None,
                 pool_kwargs=None):
        state_dir.mkdir(parents=True, exist_ok=True)
        result_path = root / f"result-{label}.json"
        with LoopbackPool(**(pool_kwargs or {})) as pool:
            env = dict(base_env)
            if env_overrides:
                env.update(env_overrides)
            completed = subprocess.run(
                [runner, mock_worker, str(fixture), str(pool.port), str(state_dir),
                 str(result_path), mode, str(second_fixture)],
                capture_output=True, text=True, env=env, timeout=20)
            submits = list(pool.submits)
        check(result_path.exists(), f"{label}: result file missing: {completed.stderr}")
        result = json.loads(result_path.read_text())
        if completed.returncode != expect_rc:
            raise AssertionError(f"{label}: runner rc={completed.returncode} stderr={completed.stderr} result={result}")
        check(completed.returncode == expect_rc, f"{label}: unexpected exit code")
        if expect_submit:
            check(len(submits) == 1, f"{label}: expected exactly one pool submission, got {len(submits)}")
            check(submits[0].get("nonce") == fixture_nonce,
                  f"{label}: submitted nonce differs from fixture: {submits[0]}")
            check(result["accepted"] == 1 and result["submissions"] == 1,
                  f"{label}: accepted/submitted counters wrong: {result}")
        else:
            check(len(submits) == 0, f"{label}: stale/duplicate proof was submitted: {submits}")
        state_file = state_dir / "constellation.state"
        check(state_file.exists(), f"{label}: durable constellation state missing")
        text = state_file.read_text()
        check("TST-CONSTELLATION-C2-STATE" in text and "c1_begin" in text,
              f"{label}: state file format invalid")
        workers = {}
        for line in text.splitlines():
            if line.startswith("worker "):
                tokens = shlex.split(line)
                workers[tokens[1]] = tokens
        return result, submits, text, workers

    multi_state = root / "state-multi"
    result, submits, text, workers = run_case("multi", "multi", multi_state, True)
    check(len(workers) == 2, f"multi: expected two admitted devices, got {len(workers)}")
    id_a = "cuda:GPU-47505501-0000-0000-0000-000000000000"
    id_b = "cuda:GPU-47505502-0000-0000-0000-000000000000"
    check(id_a in workers and id_b in workers, "multi: stable UUID device IDs missing")
    check(workers[id_a][25] == "1" and workers[id_b][25] == "1",
          "multi: per-device graph heartbeat not recorded for both GPUs")
    check(workers[id_a][27] == "0" and workers[id_b][27] == "1",
          "multi: proof attribution did not bind to the owning nonce class")
    proof_lines = [line for line in text.splitlines() if line.startswith("proof ")]
    check(len(proof_lines) == 1 and f" {fixture_nonce} " in proof_lines[0],
          "multi: canonical proof ledger missing accepted proof")
    check(result["graphs_completed"] >= 2, "multi: aggregate graph telemetry incomplete")
    check(result["solutions"] >= 1, "multi: verified solution counter missing")

    dup_state = root / "state-duplicate"
    _, _, dup_text, _ = run_case("duplicate", "duplicate", dup_state, True)
    dup_proofs = [line for line in dup_text.splitlines() if line.startswith("proof ")]
    check(len(dup_proofs) == 1, "duplicate: duplicate worker candidate changed proof ledger count")

    # A restart with the same durable state must recover devices, preserve the
    # canonical proof ledger and reject replayed identical proofs (zero submits).
    result_recovered, submits_recovered, recovered_text, recovered_workers = run_case(
        "recovery", "multi", multi_state, False)
    check(len(recovered_workers) == 2, "recovery: devices not recovered/re-admitted")
    check(len([line for line in recovered_text.splitlines() if line.startswith("proof ")]) == 1,
          "recovery: canonical proof ledger not preserved")
    check(result_recovered.get("reason") in ("duration_limit", "graph_limit"),
          f"recovery: unexpected termination reason {result_recovered}")

    # Live read-only Observatory HTTP endpoint receives per-device and aggregate
    # telemetry from the multi-device supervisor path.
    probe_socket = socket.socket()
    probe_socket.bind(("127.0.0.1", 0))
    monitor_port = probe_socket.getsockname()[1]
    probe_socket.close()
    obs_state = root / "state-observatory"
    obs_state.mkdir(parents=True, exist_ok=True)
    result_path = root / "result-observatory.json"
    with LoopbackPool() as pool:
        env = dict(base_env)
        env["TST_CONSTELLATION_TEST_MONITOR_PORT"] = str(monitor_port)
        process = subprocess.Popen(
            [runner, mock_worker, str(fixture), str(pool.port), str(obs_state),
             str(result_path), "observatory"],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
        telemetry = None
        deadline = time.time() + 6
        while time.time() < deadline and process.poll() is None:
            try:
                connection = http.client.HTTPConnection("127.0.0.1", monitor_port, timeout=0.5)
                connection.request("GET", "/v1/telemetry",
                                   headers={"Host": f"127.0.0.1:{monitor_port}"})
                response = connection.getresponse()
                if response.status == 200:
                    document = json.loads(response.read().decode())
                    devices = ((document.get("worker") or {}).get("devices") or [])
                    if len(devices) == 2 and all(
                            (d.get("throughput") or {}).get("useful", {}).get("completed", 0) >= 1
                            for d in devices):
                        telemetry = document
                        connection.close()
                        break
                connection.close()
            except Exception:
                pass
            time.sleep(0.1)
        connection_rc = process.wait(timeout=10)
        stderr = process.stderr.read()
    check(connection_rc == 0, f"observatory session failed rc={connection_rc}: {stderr}")
    check(telemetry is not None, "live Observatory API never exposed per-device progress")
    worker = telemetry.get("worker") or {}
    check(len(worker.get("devices", [])) == 2, "Observatory API missing two device entries")
    check(all(d.get("state") in ("active", "idle", "runtime_unavailable", "temporarily_unavailable")
              for d in worker["devices"]),
          "Observatory per-device state invalid")
    check(all(d.get("availability") == "runtime_unavailable" for d in worker["devices"]),
          "Observatory per-device telemetry availability missing")
    check(all(d.get("guardian_state") == "disabled" for d in worker["devices"]),
          "Observatory per-device guardian state missing")
    check(sum((d.get("throughput") or {}).get("useful", {}).get("completed", 0)
              for d in worker["devices"]) >= 2,
          "Observatory per-device graph counters missing")

    # Advance only after every device has reported the current assignment's
    # graph. This makes the three-job sequence independent of worker timing.
    for mode, device_count in (("uuid", 1), ("observatory", 2)):
        for output_mode in ("json", "human"):
            label = f"churn-{mode}-{output_mode}"
            with socket.socket() as probe:
                probe.bind(("127.0.0.1", 0))
                churn_port = probe.getsockname()[1]
            samples = {}

            def churn_ready(job_index):
                if job_index in samples:
                    return True
                connection = http.client.HTTPConnection("127.0.0.1", churn_port, timeout=0.5)
                try:
                    connection.request("GET", "/v1/telemetry",
                                       headers={"Host": f"127.0.0.1:{churn_port}"})
                    response = connection.getresponse()
                    if response.status != 200:
                        return False
                    document = json.loads(response.read()).get("worker") or {}
                    devices = document.get("devices") or []
                    if (document.get("graph_counts") or {}).get("completed") != device_count * (job_index + 1):
                        return False
                    if len(devices) != device_count or any(
                            (d["throughput"]["solver"] or {}).get("completed", 0) != job_index + 1
                            for d in devices):
                        return False
                    samples[job_index] = document
                    return True
                except (OSError, http.client.HTTPException):
                    return False
                finally:
                    connection.close()

            env = dict(base_env, TST_CONSTELLATION_TEST_MONITOR_PORT=str(churn_port),
                       TST_CONSTELLATION_TEST_WORKER_MODE="accounting-churn",
                       TST_CONSTELLATION_TEST_DURATION_MS="5000",
                       TST_CONSTELLATION_TEST_OUTPUT=output_mode)
            result_path = root / f"result-{label}.json"
            with LoopbackPool(churn_ready=churn_ready) as pool:
                completed = subprocess.run(
                    [runner, mock_worker, str(fixture), str(pool.port), str(root / label),
                     str(result_path), mode, str(second_fixture)],
                    capture_output=True, text=True, env=env, timeout=20)
                check(pool.churn_jobs == 2 and set(samples) == {0, 1, 2},
                      f"{label}: three-job progress incomplete: {list(samples)}; "
                      f"rc={completed.returncode}, stdout={completed.stdout}, stderr={completed.stderr}")
                check(not pool.submits, f"{label}: unexpected share submission")
            check(completed.returncode == 0, f"{label}: {completed.stderr}")
            for job_index, document in samples.items():
                total = device_count * (job_index + 1)
                counts = document["graph_counts"]
                check(counts["completed"] == counts["useful_current_job"] == total and
                      counts["stale_completed"] == 0 and counts["discarded"] == device_count * job_index and
                      counts["started"] == total + counts["discarded"],
                      f"{label}: job {job_index} accounting: {counts}")
                useful = document["throughput"]["useful"]
                check(abs(useful["cumulative_graphs_per_second"] - total / document["uptime_seconds"]) < 0.001,
                      f"{label}: aggregate cumulative rate inconsistent")
                for device in document["devices"]:
                    counts = device["graph_counts"]
                    check(counts["completed"] == counts["useful_current_job"] == job_index + 1 and
                          counts["stale_completed"] == 0 and counts["discarded"] == job_index,
                          f"{label}: per-device classification inconsistent: {counts}")
                    useful = device["throughput"]["useful"]
                    check(useful["completed"] == job_index + 1 and
                          abs(useful["cumulative_graphs_per_second"] - (job_index + 1) / document["uptime_seconds"]) < 0.001,
                          f"{label}: per-device cumulative useful count/rate inconsistent: {useful}")
            result = json.loads(result_path.read_text())
            total = device_count * 3
            check(result["graphs_completed"] == result["useful_graphs_completed"] == total and
                  result["stale_graphs"] == 0 and result["discarded_graphs"] == device_count * 2,
                  f"{label}: final report inconsistent: {result}")
            if output_mode == "json":
                summary = json.loads(completed.stdout.strip().splitlines()[-1])
                check(all(summary[field] == result[field] for field in
                          ("graphs_completed", "useful_graphs_completed", "stale_graphs", "discarded_graphs")),
                      f"{label}: JSON summary differs from final report: {summary}")
            else:
                # TST-UI-001: the shared dashboard carries `EXIT` in its header rule and
                # reports the aggregate `Graphs` / `Average rate` rows beneath it; the
                # aggregate block precedes any per-device `GPU N` block.
                exit_text = completed.stderr.rsplit("EXIT", 1)[-1]
                graphs = re.search(r"\bGraphs\s+([0-9,]+)\b", exit_text)
                rate = re.search(r"\bAverage rate\s+([0-9.]+) g/s", exit_text)
                check(graphs is not None and rate is not None and
                      int(graphs[1].replace(",", "")) == total and
                      abs(float(rate[1]) - total / result["elapsed_seconds"]) <= 0.01,
                      f"{label}: EXIT useful count/rate inconsistent: {exit_text}")

    # Per-device Guardian monitors independently pause each GPU when thermal
    # sensors are unavailable; the session continues safely and journals both.
    guardian_state = root / "state-guardian"
    _, _, _, guardian_workers = run_case("guardian", "guardian", guardian_state, False, expect_rc=3)
    check(len(guardian_workers) == 2 and
          all(row[15] == "3" for row in guardian_workers.values()),
          f"Guardian did not pause both devices independently: {guardian_workers}")
    journals = list(guardian_state.glob("guardian/constellation-*/diagnostics.jsonl"))
    check(len(journals) == 1, "Guardian diagnostics journal missing")
    journal_text = journals[0].read_text()
    check(journal_text.count("guardian_pause") >= 2 and id_a in journal_text and id_b in journal_text,
          "Guardian journal did not record per-device pauses")
    check(journal_text.count("vram_protection") >= 2 and
          '"state":"unavailable"' in journal_text,
          "Guardian journal did not record per-device VRAM protection states")

    # Live Observatory API must expose per-device VRAM protection attribution
    # and an accurate aggregate state instead of a permanent checking state.
    vram_state = root / "state-guardian-vram"
    vram_state.mkdir(parents=True, exist_ok=True)
    probe_socket = socket.socket()
    probe_socket.bind(("127.0.0.1", 0))
    vram_monitor_port = probe_socket.getsockname()[1]
    probe_socket.close()
    vram_result = root / "result-guardian-vram.json"
    with LoopbackPool() as pool:
        env = dict(base_env)
        env["TST_CONSTELLATION_TEST_MONITOR_PORT"] = str(vram_monitor_port)
        env["TST_CONSTELLATION_TEST_DURATION_MS"] = "3000"
        process = subprocess.Popen(
            [runner, mock_worker, str(fixture), str(pool.port), str(vram_state),
             str(vram_result), "guardian", str(second_fixture)],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
        vram_telemetry = None
        deadline = time.time() + 6
        while time.time() < deadline and process.poll() is None:
            try:
                connection = http.client.HTTPConnection("127.0.0.1", vram_monitor_port, timeout=0.5)
                connection.request("GET", "/v1/telemetry",
                                   headers={"Host": f"127.0.0.1:{vram_monitor_port}"})
                response = connection.getresponse()
                if response.status == 200:
                    document = json.loads(response.read().decode())
                    devices = ((document.get("worker") or {}).get("devices") or [])
                    root_vram = ((document.get("guardian") or {}).get("vram_protection") or {})
                    if (len(devices) == 2 and
                            all((d.get("vram_protection") or {}).get("state") not in (None, "checking")
                                for d in devices) and
                            root_vram.get("state") not in (None, "checking")):
                        vram_telemetry = document
                        connection.close()
                        break
                connection.close()
            except Exception:
                pass
            time.sleep(0.1)
        vram_rc = process.wait(timeout=10)
        vram_stderr = process.stderr.read()
    check(vram_rc == 3, f"guardian-vram: runner rc={vram_rc} stderr={vram_stderr}")
    check(vram_telemetry is not None, "guardian-vram: per-device VRAM protection status never appeared")
    root_vram = ((vram_telemetry.get("guardian") or {}).get("vram_protection") or {})
    check(root_vram.get("state") == "unavailable" and
          root_vram.get("reason") == "runtime_unavailable",
          f"guardian-vram: aggregate VRAM state wrong: {root_vram}")
    entries = root_vram.get("devices") or []
    check(len(entries) == 2 and
          {entry.get("uuid") for entry in entries} == {
              "GPU-47505501-0000-0000-0000-000000000000",
              "GPU-47505502-0000-0000-0000-000000000000"} and
          {entry.get("pci") for entry in entries} == {"0000:01:00.0", "0000:02:00.0"} and
          all(entry.get("state") == "unavailable" and
              entry.get("reason") == "runtime_unavailable" for entry in entries),
          f"guardian-vram: aggregate device attribution wrong: {entries}")
    devices = (vram_telemetry.get("worker") or {}).get("devices") or []
    check(len(devices) == 2 and all(
        (device.get("vram_protection") or {}).get("state") == "unavailable" and
        (device.get("vram_protection") or {}).get("reason") == "runtime_unavailable" and
        device.get("pci") and device.get("uuid") for device in devices),
        f"guardian-vram: per-device VRAM protection missing: {devices}")

    # Pool disconnect followed by Guardian pause, then reconnect: the pool
    # authority release must not resume a device still restricted by Guardian.
    guardian_reconnect_state = root / "state-guardian-reconnect"
    with LoopbackPool(drop_after_first_job=True) as pool:
        env = dict(base_env)
        result_path = root / "result-guardian-reconnect.json"
        completed = subprocess.run(
            [runner, mock_worker, str(fixture), str(pool.port), str(guardian_reconnect_state),
             str(result_path), "guardian-reconnect"],
            capture_output=True, text=True, env=env, timeout=20)
        submits = list(pool.submits)
    check(completed.returncode == 3,
          f"guardian-reconnect: runner rc={completed.returncode} stderr={completed.stderr}")
    check(len(submits) == 0, f"guardian-reconnect: Guardian-paused device submitted after reconnect: {submits}")
    result = json.loads(result_path.read_text())
    check(result["accepted"] == 0 and result["submissions"] == 0,
          f"guardian-reconnect: accepted/submitted wrong: {result}")
    state_text = (guardian_reconnect_state / "constellation.state").read_text()
    workers = {}
    for line in state_text.splitlines():
        if line.startswith("worker "):
            tokens = shlex.split(line)
            workers[tokens[1]] = tokens
    check(len(workers) == 2 and all(row[15] == "3" for row in workers.values()),
          f"guardian-reconnect: device not paused after reconnect: {workers}")

    # Durable recovery must preserve operator and Guardian restrictions that
    # were persisted by a prior supervisor process (no silent mining).
    recovery_restricted_state = root / "state-recover-restricted"
    _, _, restricted_text, restricted_workers = run_case(
        "recover-restricted", "recover-restricted", recovery_restricted_state,
        False, expect_rc=3)
    check(len(restricted_workers) == 2 and
          all(row[15] == "3" for row in restricted_workers.values()),
          f"recover-restricted: persisted pause restrictions not preserved: {restricted_workers}")
    restriction_masks = {}
    for line in restricted_text.splitlines():
        if line.startswith("restriction "):
            tokens = shlex.split(line)
            restriction_masks[tokens[1]] = int(tokens[2])
    check(len(restriction_masks) == 2 and
          all((mask & 3) == 3 for mask in restriction_masks.values()),
          f"recover-restricted: persisted restriction rows missing: {restriction_masks}")

    # Same-header reconnect with changed difficulty must fail closed and never
    # submit a proof verified against the stale difficulty.
    difficulty_state = root / "state-same-header-difficulty"
    difficulty_state.mkdir(parents=True, exist_ok=True)
    difficulty_result = root / "result-same-header-difficulty.json"
    with LoopbackPool(drop_after_first_job=True, reconnect_difficulty=2) as pool:
        env = dict(base_env)
        completed = subprocess.run(
            [runner, mock_worker, str(fixture), str(pool.port), str(difficulty_state),
             str(difficulty_result), "same-header-difficulty", str(second_fixture)],
            capture_output=True, text=True, env=env, timeout=20)
        difficulty_submits = list(pool.submits)
    check(completed.returncode == 3,
          f"same-header-difficulty: runner rc={completed.returncode} stderr={completed.stderr}")
    check(len(difficulty_submits) == 0,
          f"same-header-difficulty: ambiguous difficulty submitted: {difficulty_submits}")
    difficulty_report = json.loads(difficulty_result.read_text())
    check(difficulty_report.get("reason") == "reconnect_limit",
          f"same-header-difficulty: unexpected reason {difficulty_report}")
    check(difficulty_report.get("accepted") == 0 and difficulty_report.get("submissions") == 0,
          f"same-header-difficulty: accepted/submitted wrong: {difficulty_report}")

    # Per-device share attribution through the live Observatory API.

    def run_attribution(label, responses):
        probe_socket = socket.socket()
        probe_socket.bind(("127.0.0.1", 0))
        monitor_port = probe_socket.getsockname()[1]
        probe_socket.close()
        attr_state = root / f"state-{label}"
        attr_state.mkdir(parents=True, exist_ok=True)
        attr_result = root / f"result-{label}.json"
        with LoopbackPool(submit_responses=responses) as pool:
            env = dict(base_env)
            env["TST_CONSTELLATION_TEST_MONITOR_PORT"] = str(monitor_port)
            process = subprocess.Popen(
                [runner, mock_worker, str(fixture), str(pool.port), str(attr_state),
                 str(attr_result), "attribution", str(second_fixture)],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
            telemetry = None
            deadline = time.time() + 6
            while time.time() < deadline and process.poll() is None:
                try:
                    connection = http.client.HTTPConnection("127.0.0.1", monitor_port, timeout=0.5)
                    connection.request("GET", "/v1/telemetry",
                                       headers={"Host": f"127.0.0.1:{monitor_port}"})
                    response = connection.getresponse()
                    if response.status == 200:
                        document = json.loads(response.read().decode())
                        devices = ((document.get("worker") or {}).get("devices") or [])
                        shares = [d.get("shares") for d in devices]
                        if len(devices) == 2 and all(isinstance(s, dict) for s in shares) and any(
                                s.get("verified_solutions", 0) >= 1 and
                                (s.get("accepted", 0) + s.get("rejected", 0) +
                                 s.get("stale", 0)) >= 1 for s in shares):
                            telemetry = document
                            connection.close()
                            break
                    connection.close()
                except Exception:
                    pass
                time.sleep(0.1)
            return_code = process.wait(timeout=10)
            stderr = process.stderr.read()
        check(return_code == 0,
              f"{label}: attribution session failed rc={return_code}: {stderr}")
        check(telemetry is not None, f"{label}: live per-device shares never observed")
        worker = telemetry.get("worker") or {}
        devices = {d.get("uuid"): d for d in worker.get("devices", [])}
        check(set(devices) == {
            "GPU-47505501-0000-0000-0000-000000000000",
            "GPU-47505502-0000-0000-0000-000000000000"},
            f"{label}: per-device share attribution missing device: {list(devices)}")
        expected_execution_state = ("paused" if responses.get(fixture_nonce) == "stale"
                                    else "active")
        check(all(d.get("execution_state") == expected_execution_state for d in devices.values()),
              f"{label}: effective execution state wrong: {devices}")
        share_a = devices[id_a.replace("cuda:", "")]["shares"]
        share_b = devices[id_b.replace("cuda:", "")]["shares"]
        # Fixture 16276124 belongs to residue class 2 (device B): only that
        # device may own the candidate and its pool outcome.
        check(share_a.get("accepted") == 0 and share_a.get("rejected", 0) == 0 and
              share_a.get("stale", 0) == 0 and share_a.get("submitted", 0) == 0 and
              share_a.get("pending", 0) == 0 and share_a.get("verified_solutions", 0) == 0,
              f"{label}: non-owning device shares polluted: {share_a}")
        check(share_b.get("verified_solutions") >= 1 and share_b.get("candidates") >= 1,
              f"{label}: owning device proof attribution missing: {share_b}")
        check(share_b.get("submitted") == 1 and share_b.get("pending") == 0,
              f"{label}: owning device submitted/pending wrong: {share_b}")
        if responses.get(fixture_nonce) == "ok":
            check(share_b.get("accepted") == 1 and share_b.get("rejected", 0) == 0 and
                  share_b.get("stale", 0) == 0,
                  f"{label}: accepted share not attributed to owning device: {share_b}")
        elif responses.get(fixture_nonce) == "reject":
            check(share_b.get("rejected") == 1 and share_b.get("accepted", 0) == 0 and
                  share_b.get("stale", 0) == 0,
                  f"{label}: rejected share not attributed to owning device: {share_b}")
        else:
            check(share_b.get("stale") == 1 and share_b.get("accepted", 0) == 0 and
                  share_b.get("rejected", 0) == 0,
                  f"{label}: stale share not attributed to owning device: {share_b}")
        pool_shares = worker.get("shares") or {}
        check(pool_shares.get("submitted") == 1 and pool_shares.get("verified_solutions") == 1,
              f"{label}: pool share totals wrong: {pool_shares}")
        expected_outcome = responses.get(fixture_nonce, "ok")
        expected_key = {"ok": "accepted", "reject": "rejected", "stale": "stale"}[expected_outcome]
        check(pool_shares.get(expected_key) == 1,
              f"{label}: pool outcome wrong: {pool_shares}")
        check(worker.get("pool", {}).get("pending_submissions") == 0,
              f"{label}: pool pending submissions wrong: {worker.get('pool')}")
        for device in worker.get("devices", []):
            throughput = device.get("throughput") or {}
            check((throughput.get("solver") or {}).get("completed", 0) >= 1 and
                  (throughput.get("useful") or {}).get("completed", 0) >= 1,
                  f"{label}: per-device graph counts missing: {device}")
            counts = device.get("graph_counts") or {}
            check(counts.get("completed", 0) >= 1 and counts.get("useful_current_job", 0) >= 1,
                  f"{label}: per-device graph_counts missing: {device}")

    run_attribution("attribution-accept", {fixture_nonce: "ok"})
    run_attribution("attribution-reject", {fixture_nonce: "reject"})
    run_attribution("attribution-stale", {fixture_nonce: "stale"})

    resume_outage_state = root / "state-resume-outage"
    result_outage, _, _, _ = run_case(
        "resume-outage", "resume-outage", resume_outage_state, True,
        pool_kwargs={"refuse_connections": 3})
    check(result_outage.get("connections", 0) >= 4 and result_outage.get("reconnects", 0) >= 3 and
          result_outage.get("jobs") == 1,
          f"resume-outage: default reconnect did not recover: {result_outage}")

    outage_limit_state = root / "state-resume-outage-limit"
    result_limit, _, _, _ = run_case(
        "resume-outage-limit", "resume-outage", outage_limit_state, False, expect_rc=3,
        env_overrides={"TST_CONSTELLATION_TEST_MAX_RECONNECTS": "2"},
        pool_kwargs={"refuse_connections": 10})
    check(result_limit.get("reason") == "reconnect_limit" and
          result_limit.get("connections") == 3 and result_limit.get("reconnects") == 2,
          f"resume-outage-limit: explicit finite reconnect limit not respected: {result_limit}")

    # Each pool keeps its own finite budget, even when the limit is below the
    # failover threshold.
    with LoopbackPool(refuse_connections=10) as backup:
        result_pools, _, _, _ = run_case(
            "resume-outage-backup", "resume-outage", root / "state-resume-outage-backup", False,
            expect_rc=3, env_overrides={"TST_CONSTELLATION_TEST_MAX_RECONNECTS": "2",
                                        "TST_CONSTELLATION_TEST_BACKUP_PORT": str(backup.port)},
            pool_kwargs={"refuse_connections": 10})
        backup_connections = backup.connections
    check(result_pools.get("reason") == "reconnect_limit" and backup_connections == 3 and
          result_pools.get("connections") == 6 and result_pools.get("reconnects") == 4,
          f"resume-outage-backup: per-pool budgets not honored: {backup_connections} {result_pools}")

    outage_auth_state = root / "state-resume-outage-auth"
    result_auth, _, _, _ = run_case(
        "resume-outage-auth", "resume-outage", outage_auth_state, False, expect_rc=3,
        pool_kwargs={"auth_reject": True})
    check(result_auth.get("reason") == "authentication_failed" and
          result_auth.get("connections") == 1 and result_auth.get("reconnects") == 0,
          f"resume-outage-auth: invalid credentials retried: {result_auth}")

    capacity_state = root / "state-resume-outage-capacity"
    result_capacity, _, _, _ = run_case(
        "resume-outage-capacity", "resume-outage", capacity_state, True,
        pool_kwargs={"login_capacity": 2})
    check(result_capacity.get("reconnects", 0) >= 2 and
          result_capacity.get("connections", 0) >= 3 and
          result_capacity.get("jobs") == 1 and
          result_capacity.get("authentication_failures") == 0,
          f"resume-outage-capacity: login capacity did not recover: {result_capacity}")

    resume_pause_state = root / "state-resume-pause"
    result_pause, submits_pause, _, _ = run_case(
        "resume-pause", "resume-pause", resume_pause_state, True,
        pool_kwargs={"pause_first_job": True})
    check(result_pause.get("jobs") == 1 and result_pause.get("graphs_completed", 0) >= 2,
          f"resume-pause: fresh job did not resume multi-GPU work: {result_pause}")

    resume_stale_state = root / "state-resume-stale"
    resume_stale_state.mkdir(parents=True, exist_ok=True)
    resume_stale_result = root / "result-resume-stale.json"
    with LoopbackPool(submit_responses={fixture_nonce: "stale"},
                      stale_then_push=True) as pool:
        env = dict(base_env)
        process = subprocess.Popen(
            [runner, mock_worker, str(fixture), str(pool.port), str(resume_stale_state),
             str(resume_stale_result), "resume-stale", str(second_fixture)],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
        try:
            check(pool.stale_sent.wait(5), "resume-stale: stale response never observed")
            time.sleep(0.2)
            stale_text = (resume_stale_state / "constellation.state").read_text()
            stale_workers = {}
            stale_masks = {}
            for line in stale_text.splitlines():
                if line.startswith("worker "):
                    tokens = shlex.split(line)
                    stale_workers[tokens[1]] = tokens
                elif line.startswith("restriction "):
                    tokens = shlex.split(line)
                    stale_masks[tokens[1]] = int(tokens[2])
            check(len(stale_workers) == 2 and len(stale_masks) == 2 and
                  all(mask & 4 for mask in stale_masks.values()) and
                  all(row[15] == "3" for row in stale_workers.values()),
                  f"resume-stale: devices not paused on current stale: {stale_workers} {stale_masks}")
            stale_graphs = {key: row[25] for key, row in stale_workers.items()}
            time.sleep(0.15)
            steady_text = (resume_stale_state / "constellation.state").read_text()
            steady_graphs = {}
            for line in steady_text.splitlines():
                if line.startswith("worker "):
                    tokens = shlex.split(line)
                    steady_graphs[tokens[1]] = tokens[25]
            check(steady_graphs == stale_graphs,
                  f"resume-stale: new graphs started while work invalidated: {stale_graphs} -> {steady_graphs}")
            pool.stale_push_gate.set()
            time.sleep(0.2)
            resumed_text = (resume_stale_state / "constellation.state").read_text()
            resumed_masks = {}
            resumed_workers = {}
            for line in resumed_text.splitlines():
                if line.startswith("worker "):
                    tokens = shlex.split(line)
                    resumed_workers[tokens[1]] = tokens
                elif line.startswith("restriction "):
                    tokens = shlex.split(line)
                    resumed_masks[tokens[1]] = int(tokens[2])
            check(all(not (mask & 4) for mask in resumed_masks.values()) and
                  len(resumed_workers) == 2 and
                  all(row[15] == "2" for row in resumed_workers.values()),
                  f"resume-stale: fresh job did not resume devices: {resumed_workers} {resumed_masks}")
            stdout, stderr = process.communicate(timeout=10)
            check(process.returncode == 0,
                  f"resume-stale: process failed rc={process.returncode}: {stdout} {stderr}")
            result_stale = json.loads(resume_stale_result.read_text())
            check(result_stale.get("pool_stale") == 1 and result_stale.get("submissions") == 1 and
                  result_stale.get("accepted") == 0 and result_stale.get("jobs") == 2,
                  f"resume-stale: unexpected result: {result_stale}")
        finally:
            pool.stale_push_gate.set()
            if process.poll() is None:
                process.kill()
                process.wait()

    # Mixed 8G/12G layouts and launcher-resolved stable device identity contract.
    mixed_state = root / "state-mixed"
    _, _, mixed_text, mixed_workers = run_case(
        "mixed", "multi", mixed_state, True,
        env_overrides={
            "FAKE_GPU1_TOTAL_MIB": "8192", "FAKE_GPU1_FREE_MIB": "8000",
            "TST_CONSTELLATION_DEVICES":
                "GPU-47505501-0000-0000-0000-000000000000:12g,"
                "GPU-47505502-0000-0000-0000-000000000000:8g",
        })
    check(len(mixed_workers) == 2 and mixed_workers[id_a][10] == "1" and
          mixed_workers[id_b][10] == "0",
          f"mixed: per-device 12G/8G layout wrong: {mixed_workers}")
    check("launcher constellation=on" not in mixed_text,
          "mixed: unexpected launcher marker in state")

    mismatch_state = root / "state-resolved-mismatch"
    mismatch_state.mkdir(parents=True, exist_ok=True)
    mismatch_result = root / "result-resolved-mismatch.json"
    with LoopbackPool() as pool:
        env = dict(base_env)
        env["TST_CONSTELLATION_DEVICES"] = (
            "GPU-47505501-0000-0000-0000-000000000000:12g,"
            "GPU-47505501-0000-0000-0000-000000000000:12g")
        completed = subprocess.run(
            [runner, mock_worker, str(fixture), str(pool.port), str(mismatch_state),
             str(mismatch_result), "multi", str(second_fixture)],
            capture_output=True, text=True, env=env, timeout=20)
    check(completed.returncode != 0 and
          ("duplicate" in completed.stderr or "count" in completed.stderr),
          f"resolved device selection mismatch accepted: rc={completed.returncode} {completed.stderr}")

    uuid_state = root / "state-uuid"
    _, _, uuid_text, uuid_workers = run_case("uuid", "uuid", uuid_state, True)
    check(list(uuid_workers) == [id_b], f"uuid: explicit UUID selection wrong: {list(uuid_workers)}")
    index_state = root / "state-index"
    _, _, _, index_workers = run_case("index", "index", index_state, True)
    check(list(index_workers) == [id_b], f"index: explicit non-default ordinal selection wrong: {list(index_workers)}")
    uuid8g_state = root / "state-uuid8g"
    _, _, _, uuid8g_workers = run_case("uuid8g", "uuid8g", uuid8g_state, True)
    check(list(uuid8g_workers) == [id_b] and uuid8g_workers[id_b][10] == "0",
          f"uuid8g: explicit compact layout on 12 GB card wrong: {uuid8g_workers}")

    # Rapid consecutive pool jobs after queued worker telemetry: late heartbeats
    # are expected telemetry, stale candidates are rejected before proof
    # verification, and no superseded-work candidate reaches the pool.
    stale_state = root / "state-stale-telemetry"
    stale_state.mkdir(parents=True, exist_ok=True)
    stale_result = root / "result-stale-telemetry.json"
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        stale_port = probe.getsockname()[1]

    def stale_ready(job_index):
        connection = http.client.HTTPConnection("127.0.0.1", stale_port, timeout=0.5)
        try:
            connection.request("GET", "/v1/telemetry",
                               headers={"Host": f"127.0.0.1:{stale_port}"})
            response = connection.getresponse()
            if response.status != 200:
                return False
            document = json.loads(response.read()).get("worker") or {}
            return (document.get("graph_counts") or {}).get("completed", 0) >= 1
        except (OSError, http.client.HTTPException):
            return False
        finally:
            connection.close()

    with LoopbackPool(burst_jobs=2, churn_ready=lambda _: False,
                      burst_ready=stale_ready) as pool:
        env = dict(base_env)
        env.update({
            "TST_CONSTELLATION_TEST_MONITOR_PORT": str(stale_port),
            "TST_CONSTELLATION_TEST_WORKER_MODE": "previous-epoch-candidate",
            "TST_CONSTELLATION_TEST_DURATION_MS": "2200",
        })
        completed = subprocess.run(
            [runner, mock_worker, str(fixture), str(pool.port), str(stale_state),
             str(stale_result), "stale-telemetry", str(second_fixture)],
            capture_output=True, text=True, env=env, timeout=20)
        stale_submits = list(pool.submits)
    check(completed.returncode == 0,
          f"stale-telemetry: runner rc={completed.returncode} stderr={completed.stderr}")
    check(not stale_submits,
          f"stale-telemetry: superseded candidate was submitted to pool: {stale_submits}")
    stale_report = json.loads(stale_result.read_text())
    check(stale_report.get("accepted") == 0 and stale_report.get("submissions") == 0,
          f"stale-telemetry: accepted/submitted counters wrong: {stale_report}")
    stale_journals = list(stale_state.glob("guardian/constellation-*/diagnostics.jsonl"))
    check(len(stale_journals) == 1,
          f"stale-telemetry: diagnostics journal missing: {stale_journals}")
    stale_entries = [json.loads(line) for line in stale_journals[0].read_text().splitlines()
                     if line.strip()]
    stale_rejections = [entry for entry in stale_entries
                        if entry.get("action") == "candidate_rejected"]
    check(len(stale_rejections) >= 1, "stale-telemetry: stale candidate rejection missing")
    for entry in stale_rejections:
        check(entry.get("detail") in {
            "late_epoch", "epoch_mismatch", "stale_header",
            "stale_job_generation", "stale_attempt"},
            f"stale-telemetry: rejection misclassified: {entry}")
        check(str(entry.get("device_id", "")).startswith("cuda:"),
              f"stale-telemetry: rejection device attribution wrong: {entry}")
        check(entry.get("detail") != "endpoints do not match",
              f"stale-telemetry: endpoint mismatch persisted: {entry}")
    check(not any("endpoints do not match" in json.dumps(entry) or
                  "missing_proof_or_pre_pow" in json.dumps(entry)
                  for entry in stale_entries),
          "stale-telemetry: stale candidate reached proof verification")
    check(sum(entry.get("action") == "epoch_started" for entry in stale_entries) >= 3,
          f"stale-telemetry: rapid epoch transitions incomplete: {stale_entries}")
    check(any(entry.get("action") == "worker" and
              entry.get("detail", "").startswith("heartbeat_late_epoch_ignored:")
              for entry in stale_entries),
          "stale-telemetry: expected late-epoch heartbeat not recorded")

print(f"PASS: {checks} Constellation production-path multi-device integration assertions; CPU/loopback only")
