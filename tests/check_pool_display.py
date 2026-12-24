# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the release CLI and output negotiation with a CPU stand-in."""
import errno
import json
import os
import pathlib
import socket
import subprocess
import sys
import tempfile
import threading

program, fixture = sys.argv[1:]
header = pathlib.Path(fixture).read_text().splitlines()[0]


def exchange(conn, result):
    with conn, conn.makefile("rb") as stream:
        conn.settimeout(3)

        def reply(method, data, error=None):
            request = json.loads(stream.readline())
            assert request["method"] == method, request["method"]
            conn.sendall(json.dumps({"jsonrpc": "2.0", "id": request["id"], "method": method,
                                     "result": data, "error": error}).encode() + b"\n")

        reply("login", "ok")
        reply("getjobtemplate", {"algo": "cuckaroo", "edgebits": 29, "proofsize": 32,
                                 "noncebytes": 4, "job_id": "fixture", "height": 16276124,
                                 "difficulty": 1, "pre_pow": header})
        if result == "rejected":
            reply("submit", None, {"code": -32502, "message": "fixture reject\x1b[31m"})
        else:
            assert result == "accepted"
            reply("submit", "ok")
        assert not stream.readline()


def run(extra=(), result="accepted", interactive=False, supervise=False, no_color=False):
    output, failure = [], []
    terminal = None
    if interactive:
        import pty
        terminal = pty.openpty()
    env = {k: v for k, v in os.environ.items() if k != "NO_COLOR"}
    if no_color:
        env["NO_COLOR"] = "1"

    def read_pty(handle):
        try:
            while data := os.read(handle, 8192):
                output.append(data)
        except OSError as error:
            if error.errno != errno.EIO:
                failure.append(error)
        finally:
            os.close(handle)

    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.settimeout(5)
        listener.listen(1)
        args = [program, "--run", "--pool", f"127.0.0.1:{listener.getsockname()[1]}",
                "--login", "fixture", "--duration-ms", "1200", "--report-interval-ms", "1000"]
        if not supervise:
            args.append("--no-watchdog")
        args.extend(extra)
        target = terminal[1] if terminal else subprocess.PIPE
        with subprocess.Popen(args, stdout=target, stderr=target, env=env) as proc:
            if terminal:
                os.close(terminal[1])
                reader = threading.Thread(target=read_pty, args=(terminal[0],), daemon=True)
                reader.start()
            try:
                exchange(listener.accept()[0], result)
                stdout, stderr = proc.communicate(timeout=5)
                if terminal:
                    reader.join(timeout=2)
                    assert not reader.is_alive() and not failure, failure
                    stderr = b"".join(output)
                    stdout = b""
                assert proc.returncode == 0, (stdout, stderr)
                return stdout.decode(), stderr.decode()
            finally:
                if proc.poll() is None:
                    proc.kill()


def machine(stdout, stderr):
    summary = json.loads(stdout)
    assert summary["reason"] == "duration_limit" and summary["accepted"] == 1
    records = [json.loads(line) for line in stderr.splitlines() if line.startswith("{")]
    assert [row["kind"] for row in records if row["event"] == "stats"] == ["periodic", "exit"], records
    share = next(row for row in records if row["event"] == "share_result")
    assert set(share) == {"event", "id", "outcome", "code", "message"}, share
    job = next(row for row in records if row["event"] == "job")
    assert set(job) == {"event", "height", "job_id", "generation"}, job
    assert "\x1b[" not in stderr and "TST Swap Miner" not in stderr


def human(stdout, stderr):
    assert not stdout
    for phrase in ("TST Swap Miner", "Fixture RTX 3080", "sm_86", "12G layout", "3 CPU workers", "worker fixture",
                   "dev fee 0%", "Current rate", "Average rate", "Efficiency", "Energy", "EXIT"):
        assert phrase in stderr, (phrase, stderr)


machine(*run())
machine(*run(("--output", "json", "--color", "always"), supervise=True))
stdout, stderr = run(("--output", "human", "--color", "never", "--accepted-notifications", "on"))
human(stdout, stderr)
assert "ACCEPT" in stderr and "\x1b[" not in stderr
stdout, stderr = run(("--output", "human", "--color", "always", "--accepted-notifications", "on"), result="rejected")
assert "REJECT" in stderr and "\x1b[38;2;243;139;168m" in stderr
assert "fixture reject?[31m" in stderr
stdout, stderr = run(("--output", "human", "--color", "never", "--verbosity", "quiet"))
assert "EXIT" in stderr and "ACCEPT" not in stderr and "STATS" not in stderr
if sys.platform != "win32":
    human(*run(("--color", "never"), interactive=True))
    stdout, stderr = run(("--output", "human"), interactive=True, no_color=True)
    assert not stdout and "TST Swap Miner" in stderr and "\x1b[" not in stderr, stderr
    machine(*run(("--output", "json")))
with tempfile.TemporaryDirectory() as directory:
    stdout, stderr = run(("--output", "json", "--guardian-dir", directory), supervise=True)
    assert json.loads(stdout)["accepted"] == 1
    journal = next(pathlib.Path(directory).glob("guardian-*/diagnostics.jsonl"))
    records = [json.loads(line) for line in journal.read_text().splitlines()]
    assert records[-1]["action"] == "exit" and records[-1]["accepted"] == 1
    assert records[-1]["reason"] == "duration_limit" and records[-1]["graphs_completed"] > 0
    assert "guardian_dir=" in stderr

for flag, value in (("--output", "table"), ("--color", "all"), ("--verbosity", "loud"),
                    ("--report-interval-ms", "999")):
    rc = subprocess.run([program, "--run", "--port", "44444", flag, value],
                        capture_output=True, timeout=4).returncode
    assert rc == 2, (flag, value, rc)
print("PASS: production display, color, verbosity, and redirected JSON")
