# SPDX-License-Identifier: GPL-3.0-or-later
"""Deterministic real-process test of the solver worker IPC adapter.

The worker uses the production CUDA identity verifier against the synthetic
libcuda fixture; no real driver, GPU, network or pool is touched.
"""
import json
import os
import pathlib
import select
import subprocess
import sys
import tempfile
import time

worker = str(pathlib.Path(sys.argv[1]).resolve())
fixture = pathlib.Path(sys.argv[2]).resolve()
source_root = pathlib.Path(sys.argv[3]).resolve()
pre_pow = fixture.read_text().splitlines()[0]
checks = 0


def check(ok, why):
    global checks
    if not ok:
        raise AssertionError(why)
    checks += 1


def send(process, message):
    process.stdin.write((json.dumps(message, separators=(",", ":")) + "\n").encode())
    process.stdin.flush()


def read_line(process, timeout=3.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        ready, _, _ = select.select([process.stdout], [], [], 0.05)
        if ready:
            line = process.stdout.readline()
            if not line:
                return None
            return json.loads(line.decode())
    return None


def finish(process, timeout=3.0):
    deadline = time.time() + timeout
    while time.time() < deadline and process.poll() is None:
        time.sleep(0.05)
    return process.poll()


with tempfile.TemporaryDirectory(prefix="tst-constellation-worker-") as temporary:
    root = pathlib.Path(temporary)
    driver_source = root / "synthetic_cuda_driver.c"
    driver_source.write_text((source_root / "tests/fixtures/synthetic_cuda_driver.c").read_text())
    driver = root / "libfakecuda.so"
    compiled = subprocess.run(
        ["cc", "-shared", "-fPIC", "-O0", "-o", str(driver), str(driver_source)],
        capture_output=True, text=True)
    check(compiled.returncode == 0, "synthetic driver compile failed: " + compiled.stderr)

    gpu_uuid = "GPU-47505502-0000-0000-0000-000000000000"
    gpu_pci = "0000:02:00.0"
    device_id = "cuda:" + gpu_uuid
    base_env = {
        "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
        "HOME": str(root / "home"),
        "LANG": "C.UTF-8", "LC_ALL": "C.UTF-8",
        "TST_CUDA_DRIVER_LIB": str(driver),
        "FAKE_COUNT": "2",
        "FAKE_DRIVER_VERSION": "13050",
        "FAKE_GPU0_TOTAL_MIB": "12288", "FAKE_GPU0_FREE_MIB": "12000",
        "FAKE_GPU1_TOTAL_MIB": "12288", "FAKE_GPU1_FREE_MIB": "12000",
        "CUDA_VISIBLE_DEVICES": gpu_uuid,
    }
    (root / "home").mkdir()

    def spawn(extra_args, env=None, visible=None):
        environment = dict(base_env)
        if env:
            environment.update(env)
        if visible is not None:
            environment["CUDA_VISIBLE_DEVICES"] = visible
        arguments = [
            worker, "--constellation-worker", "--worker-layout", "standard",
            "--device-id", device_id, "--device-uuid", gpu_uuid,
            "--device-pci", gpu_pci, "--worker-token", "token-test",
            "--attempt", "2", "--cpu-workers", "1", "--device-layout", "standard",
            "--liveness-interval-ms", "80",
        ] + list(extra_args)
        return subprocess.Popen(arguments, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE, env=environment, bufsize=0)

    # Positive production identity verification + full IPC lifecycle.
    process = spawn([])
    try:
        hello = read_line(process)
        check(hello is not None and hello.get("type") == "hello" and
              hello.get("device_id") == device_id and hello.get("uuid") == gpu_uuid and
              hello.get("worker_token") == "token-test" and hello.get("attempt") == 2 and
              hello.get("pid", 0) > 0, "worker hello frame missing or malformed")
        send(process, {
            "schema_version": 1, "type": "assign", "device_id": device_id,
            "worker_token": "token-test", "header_hash": "header-fixture",
            "pre_pow_hex": pre_pow, "epoch": 1, "job_generation": 1, "attempt": 2,
            "first": 1, "stride": 5, "limit": 1000, "next_nonce": 1})
        heartbeat = None
        deadline = time.time() + 3
        while time.time() < deadline:
            message = read_line(process, 0.5)
            if message is None:
                continue
            check(message.get("type") in ("heartbeat", "liveness", "candidate"),
                  f"unexpected stdout frame from real worker adapter: {message}")
            if message.get("type") == "heartbeat":
                check(message.get("worker_token") == "token-test",
                      "progress heartbeat missing worker token")
                heartbeat = message
                break
        check(heartbeat is not None and heartbeat.get("epoch") == 1 and
              heartbeat.get("attempt") == 2 and heartbeat.get("graphs_completed", 0) >= 1 and
              heartbeat.get("next_nonce") == 6,
              f"worker heartbeat/cursor frame wrong: {heartbeat}")
        # A stale pause without the current token must not pause the worker.
        send(process, {"schema_version": 1, "type": "pause", "device_id": device_id,
                       "worker_token": "stale-token"})
        send(process, {"schema_version": 1, "type": "pause", "device_id": device_id,
                       "worker_token": "token-test"})
        time.sleep(0.12)
        liveness_during_pause = 0
        pause_deadline = time.time() + 0.45
        while time.time() < pause_deadline and liveness_during_pause == 0:
            message = read_line(process, 0.12)
            if message is None:
                continue
            check(message.get("type") == "liveness",
                  f"paused worker published progress/candidate frame: {message}")
            check(message.get("device_id") == device_id and
                  message.get("worker_token") == "token-test",
                  f"liveness frame missing worker identity: {message}")
            liveness_during_pause += 1
        check(liveness_during_pause >= 1,
              "healthy paused worker stopped bounded liveness reporting")
        send(process, {"schema_version": 1, "type": "resume", "device_id": device_id,
                       "worker_token": "token-test"})
        resumed = None
        deadline = time.time() + 3
        while time.time() < deadline:
            message = read_line(process, 0.5)
            if message is None:
                continue
            check(message.get("type") in ("heartbeat", "liveness", "candidate"),
                  "unexpected frame after resume")
            if message.get("type") == "heartbeat":
                resumed = message
                break
        check(resumed is not None and resumed.get("next_nonce", 0) >= 11,
              f"worker did not resume cursor progression: {resumed}")
        send(process, {"schema_version": 1, "type": "stop", "device_id": device_id,
                       "worker_token": "token-test"})
        process.stdin.close()
        check(finish(process) == 0,
              f"worker did not stop cleanly: rc={process.poll()} stderr={process.stderr.read().decode(errors='replace')}")
    finally:
        if process.poll() is None:
            process.kill()
            process.wait()
        for stream in (process.stdin, process.stdout, process.stderr):
            try:
                stream.close()
            except Exception:
                pass

    # Wrong process-local GPU UUID must fail closed before hello.
    wrong = spawn([], visible="GPU-47505501-0000-0000-0000-000000000000")
    try:
        fault = read_line(wrong)
        check(fault is not None and fault.get("type") == "fault" and
              fault.get("code") == "device_identity_mismatch" and
              fault.get("device_id") == device_id and
              fault.get("worker_token") == "token-test",
              f"worker identity mismatch did not emit fault: {fault}")
        rc = finish(wrong)
        check(rc != 0, "worker identity mismatch exited successfully")
    finally:
        if wrong.poll() is None:
            wrong.kill()
            wrong.wait()
        for stream in (wrong.stdin, wrong.stdout, wrong.stderr):
            try:
                stream.close()
            except Exception:
                pass

    # Wrong PCI identity must fail closed.
    wrong_pci = subprocess.Popen(
        [worker, "--constellation-worker", "--worker-layout", "standard",
         "--device-id", device_id, "--device-uuid", gpu_uuid,
         "--device-pci", "0000:01:00.0", "--worker-token", "token-test",
         "--attempt", "2", "--cpu-workers", "1", "--device-layout", "standard"],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        env=base_env, bufsize=0)
    try:
        fault = read_line(wrong_pci)
        check(fault is not None and fault.get("type") == "fault" and
              fault.get("code") == "device_identity_mismatch",
              f"worker PCI mismatch did not emit fault: {fault}")
        check(finish(wrong_pci) != 0, "worker PCI mismatch exited successfully")
    finally:
        if wrong_pci.poll() is None:
            wrong_pci.kill()
            wrong_pci.wait()
        for stream in (wrong_pci.stdin, wrong_pci.stdout, wrong_pci.stderr):
            try:
                stream.close()
            except Exception:
                pass

    # Multi-GPU isolation failure (CUDA_VISIBLE_DEVICES not honored / absent)
    # must fail closed instead of guessing process-local ordinal 0.
    multi = spawn([], env={"CUDA_VISIBLE_DEVICES": "0,1"})
    try:
        fault = read_line(multi)
        check(fault is not None and fault.get("type") == "fault" and
              fault.get("code") == "device_identity_mismatch" and
              "isolation" in fault.get("message", ""),
              f"missing worker isolation did not fail closed: {fault}")
        check(finish(multi) != 0, "worker isolation failure exited successfully")
    finally:
        if multi.poll() is None:
            multi.kill()
            multi.wait()
        for stream in (multi.stdin, multi.stdout, multi.stderr):
            try:
                stream.close()
            except Exception:
                pass

    # Assignment token/device mismatch must not mutate worker lifecycle state.
    mismatch = spawn([])
    try:
        hello = read_line(mismatch)
        check(hello is not None and hello.get("type") == "hello",
              "identity-mismatch worker test did not handshake")
        send(mismatch, {
            "schema_version": 1, "type": "assign", "device_id": device_id,
            "worker_token": "wrong-token", "header_hash": "header-fixture",
            "pre_pow_hex": pre_pow, "epoch": 1, "job_generation": 1, "attempt": 2,
            "first": 1, "stride": 5, "limit": 1000, "next_nonce": 1})
        fault = read_line(mismatch)
        check(fault is not None and fault.get("type") == "fault" and
              fault.get("code") == "assign_identity_mismatch",
              f"assignment token mismatch did not emit fault: {fault}")
        check(finish(mismatch) != 0, "assignment token mismatch exited successfully")
    finally:
        if mismatch.poll() is None:
            mismatch.kill()
            mismatch.wait()
        for stream in (mismatch.stdin, mismatch.stdout, mismatch.stderr):
            try:
                stream.close()
            except Exception:
                pass

print(f"PASS: {checks} real-process Constellation worker IPC adapter assertions")
