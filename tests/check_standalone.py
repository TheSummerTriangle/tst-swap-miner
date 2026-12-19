# SPDX-License-Identifier: GPL-3.0-or-later
"""CPU-only standalone release smoke test.

Runs the public entry path with only --pool/--login/--pass against a local
mock pool, validates no-mining configuration commands, and checks that the
packaged documentation states the real runtime boundary. No GPU, external
pool, node, coordinator, lease or research service is contacted.
"""
import json
import pathlib
import socket
import subprocess
import sys
import tempfile
import threading

program, fixture, source = sys.argv[1:]
source = pathlib.Path(source)
fixture = pathlib.Path(fixture)
header = fixture.read_text().splitlines()[0]
checks = 0


def check(ok, why):
    global checks
    if not ok:
        raise AssertionError(why)
    checks += 1


def exchange(conn):
    with conn, conn.makefile("rb") as stream:
        conn.settimeout(4)

        def reply(method, data, error=None):
            request = json.loads(stream.readline())
            assert request["method"] == method, request["method"]
            conn.sendall(json.dumps({"jsonrpc": "2.0", "id": request["id"], "method": method,
                                     "result": data, "error": error}).encode() + b"\n")

        reply("login", "ok")
        reply("getjobtemplate", {"algo": "cuckaroo", "edgebits": 29, "proofsize": 32,
                                 "noncebytes": 4, "job_id": "standalone", "height": 16276124,
                                 "difficulty": 1, "pre_pow": header})
        reply("submit", "ok")
        assert not stream.readline()


def run(args, **kw):
    return subprocess.run([program, *args], capture_output=True, text=True, timeout=20, **kw)


def public_run():
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.settimeout(5)
        listener.listen(1)
        port = listener.getsockname()[1]
        result = {}

        def serve():
            try:
                exchange(listener.accept()[0])
                result["ok"] = True
            except Exception as error:  # pragma: no cover - surfaced below
                result["error"] = error

        server = threading.Thread(target=serve, daemon=True)
        server.start()
        completed = run(["--run", "--pool", f"127.0.0.1:{port}", "--login", "WALLET",
                         "--pass", "x", "--duration-ms", "900", "--output", "json"])
        server.join(timeout=4)
        listener.close()
        return completed, result


with tempfile.TemporaryDirectory() as temporary:
    temporary = pathlib.Path(temporary)

    helped = run(["--help"])
    check(helped.returncode == 0 and "--run --pool HOST:PORT" in helped.stdout,
          "public --help does not show the standalone entry point")

    generated = temporary / "config.json"
    check(run(["--generate-config", str(generated), "--force"]).returncode == 0 and generated.exists(),
          "configuration template generation failed")
    validated = run(["--validate-config", str(generated)])
    check(validated.returncode == 0 and "configuration valid" in validated.stdout,
          "generated configuration does not validate without mining")
    profiles = run(["--list-profiles", "--config", str(generated)])
    check(profiles.returncode == 0 and "default" in profiles.stdout,
          "profile listing failed")

    completed, server = public_run()
    check(server.get("ok"), f"mock pool exchange failed: {server.get('error')}")
    check(completed.returncode == 0, f"public command failed: {completed.returncode} {completed.stderr}")
    report = json.loads(completed.stdout)
    check(report["reason"] == "duration_limit" and report["accepted"] == 1,
          "public command did not mine the mock job")
    lowered = (completed.stdout + completed.stderr).lower()
    for forbidden in ("coordinator", "lease", "micro pool", "micropool"):
        check(forbidden not in lowered, f"public run unexpectedly referenced {forbidden}")
    check("dev_fee=0%" in completed.stderr, "zero-fee statement missing from machine output")

    for config in (source / "examples/config").glob("*.json"):
        text = config.read_text()
        for forbidden in ("192.168.", "172.16.", "10.0.0.", "lease", "tst-gpu", "token"):
            check(forbidden not in text, f"example {config.name} contains private marker {forbidden}")

    linux_package = (source / "research/x10.17-relay/cuda/ship_package_linux.py").read_text()
    for phrase in ("No CUDA toolkit", "No local Swap node", "coordinator", "TST_VRAM_CAP_MIB",
                   "GPU board energy"):
        check(phrase in linux_package, f"Linux package README lost standalone statement: {phrase}")
    windows_package = (source / "research/x10.17-relay/cuda/ship_package.py").read_text()
    for phrase in ("README_WINDOWS", "No CUDA toolkit", "coordinator", "README-WINDOWS"):
        check(phrase in windows_package, f"Windows package README lost standalone statement: {phrase}")
    audit = (source / "docs/STANDALONE.md").read_text()
    for phrase in ("Internal watchdog heartbeat versus research heartbeat", "Release blockers",
                   "reported separately from total system electricity"):
        check(phrase in audit, f"standalone audit missing: {phrase}")

print(f"PASS: {checks} CPU-only standalone release assertions; loopback only")
