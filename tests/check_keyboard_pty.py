# SPDX-License-Identifier: GPL-3.0-or-later
"""PTY-driven interactive keyboard controls, pause/resume and terminal restoration."""
import errno
import json
import os
import pathlib
import pty
import signal
import socket
import subprocess
import sys
import tempfile
import termios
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


class PoolServer:
    def __init__(self):
        self.listener = socket.socket()
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(4)
        self.listener.settimeout(0.1)
        self.port = self.listener.getsockname()[1]
        self.connections = 0
        self.active = 0
        self.requests = 0
        self.stop_event = threading.Event()
        self.failure = None
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def handle(self, connection):
        self.connections += 1
        self.active += 1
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
            if not self.stop_event.is_set():
                self.failure = error
        finally:
            self.active -= 1

    def serve(self):
        try:
            while not self.stop_event.is_set():
                try:
                    connection, _ = self.listener.accept()
                except socket.timeout:
                    continue
                threading.Thread(target=self.handle, args=(connection,), daemon=True).start()
        except Exception as error:
            if not self.stop_event.is_set():
                self.failure = error

    def wait_connections(self, count, timeout=5):
        until = time.monotonic() + timeout
        while time.monotonic() < until:
            if self.connections >= count:
                return True
            time.sleep(0.02)
        return False

    def close(self):
        self.stop_event.set()
        self.listener.close()
        self.thread.join(timeout=3)
        if self.failure:
            raise self.failure


class PtyReader:
    def __init__(self, master):
        self.master = master
        self.data = bytearray()
        self.lock = threading.Lock()
        self.thread = threading.Thread(target=self.read, daemon=True)
        self.thread.start()

    def read(self):
        try:
            while True:
                chunk = os.read(self.master, 4096)
                if not chunk:
                    break
                with self.lock:
                    self.data.extend(chunk)
        except OSError as error:
            if error.errno not in (errno.EIO, errno.EBADF):
                raise

    def text(self):
        with self.lock:
            return self.data.decode(errors="replace")

    def wait(self, needle, timeout=5):
        until = time.monotonic() + timeout
        while time.monotonic() < until:
            if needle in self.text():
                return True
            time.sleep(0.02)
        return False

    def join(self):
        self.thread.join(timeout=2)


base = pathlib.Path(tempfile.mkdtemp(prefix="tst-keyboard-"))
env = {k: v for k, v in os.environ.items()
       if k not in ("NO_COLOR", "TST_MINER_CONFIG", "TST_MINER_PROFILE", "TST_MINER_PREFERENCES")}
env["HOME"] = str(base / "home")
env["XDG_CONFIG_HOME"] = str(base / "config")
env["XDG_STATE_HOME"] = str(base / "state")
(base / "home").mkdir(parents=True, exist_ok=True)


def start_pty(server, extra):
    master, slave = pty.openpty()
    original = termios.tcgetattr(slave)
    reader = PtyReader(master)
    args = [program, "--run", "--pool", f"127.0.0.1:{server.port}",
            "--login", "fixture", "--duration-ms", "7000", "--report-interval-ms", "1000",
            "--color", "never", "--unicode", "never", *extra]
    proc = subprocess.Popen(args, stdin=slave, stdout=slave, stderr=slave,
                            env=env, close_fds=True)
    return proc, master, slave, original, reader


try:
    server = PoolServer()
    try:
        proc, master, slave, original, reader = start_pty(server, [])
        check(reader.wait("TST Swap Miner", timeout=4), "human PTY session did not start")
        check(server.wait_connections(1), f"pool worker did not connect (poll={proc.poll()}, failure={server.failure}, port={server.port}, output={reader.text()!r})")
        check(reader.wait("GPU 0", timeout=5), "first GPU telemetry did not appear")
        check(reader.wait("GPU 0", timeout=5), "first GPU telemetry did not appear")
        # Keyboard raw mode is active while the parent session runs.
        active = termios.tcgetattr(slave)
        check(not (active[3] & (termios.ICANON | termios.ECHO)),
              "terminal did not enter nonblocking raw/cbreak mode")
        #[H] overview dashboard
        os.write(master, b"?")
        check(reader.wait("Accepted shares", timeout=3), "help panel missing")
        check(reader.wait("Overview", timeout=3), "help panel missing Overview label")
        os.write(master, b"H")
        check(reader.wait("Current rate", timeout=3) and reader.wait("Connection", timeout=3),
              "H dashboard missing")
        os.write(master, b"G")
        check(reader.wait("GPU 0", timeout=3) and reader.wait("Ampere", timeout=3), "G panel missing")
        os.write(master, b"e")
        check(reader.wait("ENERGY", timeout=3) and reader.wait("Session Energy", timeout=3) and
              reader.wait("Device energy", timeout=3), "E panel missing")
        os.write(master, b"S")
        check(reader.wait("SHARES", timeout=3) and reader.wait("Verified", timeout=3), "S panel missing")
        os.write(master, b"N")
        check(reader.wait("NETWORK", timeout=3) and reader.wait("Pool", timeout=3), "N panel missing")
        os.write(master, b"T")
        check(reader.wait("ENGINE", timeout=3) and reader.wait("Tuning", timeout=3), "T panel missing")
        # [A] turns accepted-share notifications on and persists the preference.
        os.write(master, b"A")
        check(reader.wait("Accepted shares On", timeout=3), "accepted-share toggle confirmation missing")
        # [J] turns new-job notifications on and persists the preference.
        os.write(master, b"J")
        check(reader.wait("New jobs On", timeout=3), "job toggle confirmation missing")
        # [V] cycles verbosity; [C] toggles compact/detailed display.
        os.write(master, b"V")
        check(reader.wait("Verbosity verbose", timeout=3), "verbosity toggle confirmation missing")
        os.write(master, b"C")
        check(reader.wait("Display detailed", timeout=3), "compact toggle confirmation missing")
        os.write(master, b"H")
        check(reader.wait("Throughput diagnostics", timeout=3) and
              reader.wait("Job diagnostics", timeout=3), "detailed H dashboard missing")
        deadline = time.monotonic() + 3
        prefs = base / "config" / "tst-swap-miner" / "preferences.json"
        while time.monotonic() < deadline and not prefs.exists():
            time.sleep(0.05)
        check(prefs.exists(), "interactive preferences were not persisted")
        saved = json.loads(prefs.read_text())
        check(saved.get("accepted_notifications") is True and saved.get("job_notifications") is True and
              saved.get("compact") is False and saved.get("verbosity") == "verbose",
              "interactive preferences did not retain console toggles")
        # [P] pauses through the supervisor gate, closing the worker connection.
        os.write(master, b"P")
        check(reader.wait("Operator pause requested", timeout=3), "pause control message missing")
        until = time.monotonic() + 3
        while time.monotonic() < until and server.active != 0:
            time.sleep(0.05)
        check(server.active == 0, "worker connection stayed active after pause")
        time.sleep(0.4)
        check(server.connections == 1, "worker restarted while operator paused")
        # [R] resumes via supervisor restart; a thermal pause could not be overridden here.
        os.write(master, b"R")
        check(reader.wait("Operator resume requested", timeout=3), "resume control message missing")
        check(server.wait_connections(2, timeout=5), "worker did not resume after R")
        # [Q] graceful shutdown restores the terminal.
        os.write(master, b"Q")
        check(proc.wait(timeout=6) == 130, "Q did not perform graceful cancellation")
        reader.join()
        restored = termios.tcgetattr(slave)
        check(restored == original, "terminal state was not restored after Q")
        check("CONTROL" in reader.text(), "session control event missing")
        check("EXIT" in reader.text(), "graceful shutdown session summary missing")
        os.close(master)
        os.close(slave)
    finally:
        server.close()

    # SIGINT interruption also restores terminal state.
    server = PoolServer()
    try:
        proc, master, slave, original, reader = start_pty(server, [])
        check(reader.wait("TST Swap Miner", timeout=4), "second PTY session did not start")
        check(server.wait_connections(1), "second worker did not connect")
        proc.send_signal(signal.SIGINT)
        check(proc.wait(timeout=6) == 130, "SIGINT did not cancel supervised session")
        reader.join()
        check(termios.tcgetattr(slave) == original, "terminal state was not restored after SIGINT")
        os.close(master)
        os.close(slave)
    finally:
        server.close()

    # Machine-readable JSON on a terminal disables keyboard handling (Q/P ignored).
    server = PoolServer()
    try:
        master, slave = pty.openpty()
        original = termios.tcgetattr(slave)
        reader = PtyReader(master)
        args = [program, "--run", "--pool", f"127.0.0.1:{server.port}",
                "--login", "fixture", "--duration-ms", "900", "--output", "json",
                "--no-watchdog"]
        proc = subprocess.Popen(args, stdin=slave, stdout=slave, stderr=slave, env=env, close_fds=True)
        check(server.wait_connections(1), "JSON worker did not connect")
        os.write(master, b"Q")
        os.write(master, b"P")
        check(proc.wait(timeout=6) == 0, "JSON output run was interrupted by keyboard input")
        reader.join()
        text = reader.text()
        check("Interactive keys" not in text and "CONTROL" not in text,
              "keyboard controls activated for JSON output")
        check(termios.tcgetattr(slave) == original, "JSON output changed terminal state")
        os.close(master)
        os.close(slave)
    finally:
        server.close()

    print(f"PASS: {checks} PTY keyboard control, pause/resume, JSON-disable and restoration assertions")
finally:
    import shutil
    shutil.rmtree(base, ignore_errors=True)
