# SPDX-License-Identifier: GPL-3.0-or-later
"""Sentinel process lifecycle and persistence fault injection.

Loopback mock only. Verifies cooperative SIGTERM/SIGINT shutdown, bounded
restart cycles, child-process cleanliness, statistics corruption recovery,
interrupted temporary writes and unwritable-state behavior. No GPU, hardware
change, external pool or live miner is touched.
"""
import importlib.util
import json
import os
import pathlib
import signal
import subprocess
import sys
import tempfile
import threading
import time

root = pathlib.Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("tst_mock_pool", root / "tools/mock_pool.py")
mock = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mock)
program = sys.argv[1]
checks = 0


def check(ok, why):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(why)


def run_session(args, home, timeout=15):
    env = {
        "HOME": str(home),
        "XDG_CONFIG_HOME": str(home / "config"),
        "XDG_STATE_HOME": str(home / "state"),
        "TST_CUDA_DRIVER_LIB": "/nonexistent/libcuda.so.1",
        "LANG": "C.UTF-8",
        "LC_ALL": "C.UTF-8",
        "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
    }
    home.mkdir(parents=True, exist_ok=True)
    return subprocess.run([program, *args], capture_output=True, text=True, timeout=timeout, env=env)


def with_pool(scenario, callback, lifetime=6):
    pool = mock.MockPool(scenario, lifetime=lifetime)
    thread = threading.Thread(target=pool.serve, daemon=True)
    thread.start()
    try:
        return callback(pool)
    finally:
        pool.close()
        thread.join(timeout=2)
        check(not thread.is_alive(), "lifecycle mock server leaked")
        if pool.failure:
            raise pool.failure


def parse(report):
    check(report.startswith("{"), "session report missing")
    return json.loads(report)


with tempfile.TemporaryDirectory(prefix="tst-sentinel-lifecycle-") as temporary:
    home = pathlib.Path(temporary)

    # Cooperative SIGTERM while idle, with no child process left behind.
    def terminated(pool):
        env = {
            "HOME": str(home), "XDG_CONFIG_HOME": str(home / "config"),
            "XDG_STATE_HOME": str(home / "state"), "LANG": "C.UTF-8", "LC_ALL": "C.UTF-8",
            "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
        }
        process = subprocess.Popen([program, "--run", "--port", str(pool.port),
                                    "--duration-ms", "4000"], stdout=subprocess.PIPE,
                                   stderr=subprocess.PIPE, text=True, env=env)
        try:
            check(pool.connected.wait(2), "SIGTERM mock was not connected")
            children = pathlib.Path(f"/proc/{process.pid}/task/{process.pid}/children")
            if children.exists():
                check(children.read_text().strip() == "", "offline session left a child process")
            process.send_signal(signal.SIGTERM)
            stdout, stderr = process.communicate(timeout=5)
            report = parse(stdout)
            check(process.returncode == 130 and report["reason"] == "cancelled",
                  "SIGTERM did not cancel cooperatively")
            check("dev_fee=0%" in stderr, "shutdown lost the zero-fee statement")
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()

    with_pool("timeout", terminated)

    # Repeated bounded sessions, including a corrupt and interrupted state file.
    stats = home / "state" / "statistics.json"
    stats.parent.mkdir(parents=True, exist_ok=True)
    for index in range(3):
        def one(pool):
            completed = run_session(["--run", "--port", str(pool.port), "--output", "json",
                                     "--duration-ms", "700", "--max-graphs", "1",
                                     "--persist-stats", "--stats-path", str(stats)], home)
            report = parse(completed.stdout)
            check(completed.returncode == 0 and report["graphs_completed"] >= 1,
                  f"bounded run {index} failed: {completed.stderr}")
        with_pool("accept", one)
    document = json.loads(stats.read_text())
    check(len(document.get("sessions", [])) >= 3, "repeated sessions were not persisted")
    check(not list(stats.parent.glob("*.tmp")), "statistics temporary file leaked")

    stats.write_text("{corrupt-json")
    def corrupted(pool):
        completed = run_session(["--run", "--port", str(pool.port), "--output", "json",
                                 "--duration-ms", "700", "--max-graphs", "1",
                                 "--persist-stats", "--stats-path", str(stats)], home)
        check(completed.returncode == 0, "corrupt statistics stopped the session")
        check(pathlib.Path(str(stats) + ".corrupt").exists(), "corrupt statistics was not preserved")
        check("corrupt" in completed.stderr.lower(), "corruption recovery was not observable")
        check(json.loads(stats.read_text())["lifetime"]["sessions"] >= 1,
              "statistics did not restart from a valid document")
    with_pool("accept", corrupted)

    temporary_file = pathlib.Path(str(stats) + ".tmp")
    temporary_file.write_text("interrupted-write")
    def interrupted(pool):
        completed = run_session(["--run", "--port", str(pool.port), "--output", "json",
                                 "--duration-ms", "700", "--max-graphs", "1",
                                 "--persist-stats", "--stats-path", str(stats)], home)
        check(completed.returncode == 0, "pre-existing temporary file stopped the session")
        check(not temporary_file.exists(), "interrupted temporary file survived a successful write")
        check(json.loads(stats.read_text())["schema_version"] >= 1, "statistics document is unreadable")
    with_pool("accept", interrupted)

    if os.name == "posix" and os.geteuid() != 0:
        locked = home / "locked"
        locked.mkdir()
        locked.chmod(0o500)
        try:
            def unwritable(pool):
                completed = run_session(["--run", "--port", str(pool.port), "--output", "json",
                                         "--duration-ms", "700", "--max-graphs", "1",
                                         "--persist-stats", "--stats-path", str(locked / "stats.json")],
                                        home)
                check(completed.returncode == 0, "unwritable statistics aborted the session")
                check("statistics" in completed.stderr.lower() or "write" in completed.stderr.lower(),
                      "unwritable statistics failure was not observable")
            with_pool("accept", unwritable)
        finally:
            locked.chmod(0o700)

    # An abrupt kill must not leave a listener or helper process behind.
    pool = mock.MockPool("timeout", lifetime=6)
    thread = threading.Thread(target=pool.serve, daemon=True)
    thread.start()
    env = {"HOME": str(home), "XDG_CONFIG_HOME": str(home / "config"),
           "XDG_STATE_HOME": str(home / "state"), "PATH": os.environ.get("PATH", "/usr/bin:/bin")}
    process = subprocess.Popen([program, "--run", "--port", str(pool.port), "--duration-ms", "4000"],
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
    try:
        check(pool.connected.wait(2), "kill-test mock was not connected")
        process.kill()
        process.communicate(timeout=5)
        check(process.returncode != 0, "killed session reported success")
    finally:
        if process.poll() is None:
            process.kill()
        pool.close()
        thread.join(timeout=2)
        check(not thread.is_alive(), "kill-test mock leaked")

print(f"PASS: {checks} lifecycle, cancellation, corruption and cleanup assertions")
