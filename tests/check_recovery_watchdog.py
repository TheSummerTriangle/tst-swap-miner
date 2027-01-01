# SPDX-License-Identifier: GPL-3.0-or-later
"""Watchdog and finite failover through the release CLI and its supervisor.

Loopback only, CPU stand-in pipeline. TST_STANDIN_HANG makes the first pipeline
attempt never return, which is what a wedged device call looks like.
"""
import json
import os
import pathlib
import socket
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from miner_rel_002_loopback import parse_events, validate_exhaustion

program, fixture = sys.argv[1:]
header = pathlib.Path(fixture).read_text().splitlines()[0]
CHECKS = 0


def check(ok, why):
    global CHECKS
    CHECKS += 1
    if not ok:
        raise AssertionError(why)


class Pool:
    """script(number, conn, stream) handles the numbered connection."""

    def __init__(self, script):
        self.script = script
        self.connections = 0
        self.listener = socket.socket()
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(8)
        self.listener.settimeout(.1)
        self.address = f"127.0.0.1:{self.listener.getsockname()[1]}"
        self.stop = threading.Event()
        self.thread = threading.Thread(target=self.serve, daemon=True)

    def serve(self):
        while not self.stop.is_set():
            try:
                conn, _ = self.listener.accept()
            except OSError:
                continue
            self.connections += 1
            with conn, conn.makefile("rb") as stream:
                conn.settimeout(3)
                try:
                    self.script(self.connections, conn, stream)
                except (OSError, ValueError):
                    pass

    def __enter__(self):
        self.thread.start()
        return self

    def __exit__(self, *unused):
        self.stop.set()
        self.thread.join(timeout=5)
        self.listener.close()


def reply(conn, stream, result, error=None):
    request = json.loads(stream.readline())
    conn.sendall(json.dumps({"jsonrpc": "2.0", "id": request["id"], "method": request["method"],
                             "result": result, "error": error}).encode() + b"\n")


def give_job(conn, stream):
    reply(conn, stream, "ok")
    reply(conn, stream, {"algo": "cuckaroo", "edgebits": 29, "proofsize": 32, "noncebytes": 4,
                         "job_id": "fixture", "height": 16276124, "difficulty": 1,
                         "pre_pow": header})


def close_at_once(number, conn, stream):
    pass


def run(pools, extra, hang=False):
    with tempfile.TemporaryDirectory() as temp:
        root = pathlib.Path(temp)
        env = {k: v for k, v in os.environ.items() if not k.startswith("TST_") and k != "NO_COLOR"}
        env.update(HOME=temp, XDG_CONFIG_HOME=str(root / "config"), XDG_STATE_HOME=str(root / "state"),
                   XDG_DATA_HOME=str(root / "data"), APPDATA=str(root / "config"),
                   LOCALAPPDATA=str(root / "state"))
        if hang:
            env["TST_STANDIN_HANG"] = str(root / "hung-once")
        command = [program, "--run", "--login", "fixture", "--output", "json", "--color", "never"]
        for pool in pools:
            command += ["--pool", pool.address]
        started = time.monotonic()
        lines, hang_times = [], []

        def drain(stream):
            for line in stream:
                if '"event":"watchdog","action":"hang"' in line:
                    hang_times.append(time.monotonic() - started)
                lines.append(line)

        with subprocess.Popen(command + extra, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              text=True, errors="replace", env=env, cwd=temp) as process:
            readers = [threading.Thread(target=drain, args=(s,), daemon=True)
                       for s in (process.stdout, process.stderr)]
            for reader in readers:
                reader.start()
            try:
                code = process.wait(timeout=40)
            finally:
                process.kill()
            for reader in readers:
                reader.join(timeout=5)
        hung = (root / "hung-once").exists()
    return code, "".join(lines), hung, time.monotonic() - started, hang_times


def events(text, action):
    return text.count(f'"event":"watchdog","action":"{action}"')


def hung_attempt_is_detected(label, later):
    def script(number, conn, stream):
        if number == 1:
            give_job(conn, stream)
            time.sleep(.5)  # the attempt starts, then the session is lost
        else:
            later(number, conn, stream)

    with Pool(script) as pool:
        _, text, hung, _, hang_times = run(
            [pool], ["--watchdog-timeout-ms", "2000", "--duration-ms", "10000"], hang=True)
        connections = pool.connections
    check(hung, f"{label}: the attempt never hung: {text[-2000:]}")
    check(connections >= 4, f"{label}: pool did not keep accepting reconnects: {connections}")
    # The session also stops beating once its duration ends and it cannot join
    # the attempt, so only a detection well before that counts.
    check(len(hang_times) == 1 and hang_times[0] < 7,
          f"{label}: hung attempt concealed by reconnects ({connections} connections, "
          f"hang events at {[round(t, 1) for t in hang_times]} s): {text[-1500:]}")


def capacity(number, conn, stream):
    reply(conn, stream, None, {"code": -32508, "message": "capacity"})


hung_attempt_is_detected("accept-then-close", close_at_once)
hung_attempt_is_detected("accept-then-capacity", capacity)


def healthy_flap(number, conn, stream):
    give_job(conn, stream)
    time.sleep(.3)


with Pool(healthy_flap) as flapping:
    _, text, _, _, _ = run([flapping], ["--watchdog-timeout-ms", "2000", "--duration-ms", "7000"])
    check(flapping.connections >= 4, f"healthy flap: too few reconnects: {flapping.connections}")
    check(events(text, "hang") == 0 and events(text, "restart") == 0,
          f"healthy flap: watchdog restarted a working miner: {text[-2000:]}")

# A finite limit ends the whole supervised session once every pool has used its
# initial connection and retries; the watchdog must not start the budgets over.
for limit in (0, 2):
    with Pool(close_at_once) as primary, Pool(close_at_once) as backup:
        code, text, _, elapsed, _ = run([primary, backup],
                                     ["--max-reconnects", str(limit), "--duration-ms", "20000"])
        counts = (primary.connections, backup.connections)
    check(counts == (limit + 1, limit + 1), f"limit {limit}: connections per pool {counts}: {text[-2000:]}")
    check(code == 3 and events(text, "restart") == 0 and elapsed < 15,
          f"limit {limit}: exit={code} restarts={events(text, 'restart')} elapsed={elapsed:.1f}")


def mine(number, conn, stream):
    give_job(conn, stream)
    while stream.readline():
        pass


with Pool(close_at_once) as primary, Pool(mine) as backup:
    _, text, _, _, _ = run([primary, backup], ["--max-reconnects", "2", "--duration-ms", "3000"])
    check(primary.connections == 3 and backup.connections == 1 and '"reason":"duration_limit"' in text,
          f"ordered failover: {primary.connections}/{backup.connections}: {text[-2000:]}")

# The hardware gate's exhaustion rules, applied to the real supervisor and
# Guardian records: two solver recoveries, then a terminal stop.
with Pool(mine) as pool, tempfile.TemporaryDirectory() as temp:
    env = {k: v for k, v in os.environ.items() if not k.startswith("TST_")}
    env.update(HOME=temp, XDG_CONFIG_HOME=temp, XDG_STATE_HOME=temp, XDG_DATA_HOME=temp,
               APPDATA=temp, LOCALAPPDATA=temp, TST_STANDIN_EXHAUST="1")
    result = subprocess.run(
        [program, "--run", "--login", "fixture", "--output", "json", "--color", "never",
         "--pool", pool.address, "--guardian-dir", temp, "--duration-ms", "60000"],
        capture_output=True, text=True, errors="replace", env=env, cwd=temp, timeout=50)
    guardian, health = parse_events(result.stderr)
    validate_exhaustion(result.returncode, guardian, health)
    check(pool.connections == 3 and events(result.stderr, "solver_recovery") == 2 and
          events(result.stderr, "recovery_failed") == 1,
          f"exhaustion: {pool.connections} connections: {result.stderr[-2000:]}")

print(f"check_recovery_watchdog: {CHECKS} checks passed")
