# SPDX-License-Identifier: GPL-3.0-or-later
"""Multi-device workers must survive a long pool outage (loopback, no GPU)."""
import json
import os
import pathlib
import socket
import subprocess
import sys
import tempfile
import threading
import time

runner, worker, fixture, second_fixture, source_root = sys.argv[1:6]
fake_driver = pathlib.Path(sys.argv[6]) if len(sys.argv) > 6 else None
headers = [pathlib.Path(p).read_text().splitlines()[0] for p in (fixture, second_fixture)]


def check(ok, why):
    if not ok:
        raise AssertionError(why)


def listen(port):
    listener = socket.socket()
    if os.name != "nt":
        listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("127.0.0.1", port))
    listener.listen(2)
    listener.settimeout(15)
    return listener


def serve(conn, header):
    try:
        for line in conn.makefile("rb"):
            request = json.loads(line)
            result = {"algo": "cuckaroo", "edgebits": 29, "proofsize": 32, "noncebytes": 4,
                      "job_id": "fixture", "height": 16276124, "difficulty": 1,
                      "pre_pow": header} if request["method"] == "getjobtemplate" else "ok"
            conn.sendall((json.dumps({"jsonrpc": "2.0", "id": request["id"],
                                      "method": request["method"], "result": result,
                                      "error": None}) + "\n").encode())
    except (OSError, ValueError):
        pass


def session(listener, header):
    conn, _ = listener.accept()
    threading.Thread(target=serve, args=(conn, header), daemon=True).start()
    return conn


with tempfile.TemporaryDirectory(prefix="tst-constellation-outage-") as temporary:
    root = pathlib.Path(temporary)
    (root / "state").mkdir()
    if fake_driver is None:
        fake_driver = root / "libfakecuda.so"
        subprocess.run(["cc", "-shared", "-fPIC", "-O0", "-o", str(fake_driver),
                        str(pathlib.Path(source_root) / "tests/fixtures/synthetic_cuda_driver.c")],
                       check=True)
    starts = root / "starts"
    env = {k: v for k, v in os.environ.items() if not k.startswith("TST_") and k != "NO_COLOR"}
    env.update(HOME=temporary, XDG_STATE_HOME=str(root / "state"), XDG_CONFIG_HOME=str(root / "config"),
               APPDATA=str(root / "config"), LOCALAPPDATA=str(root / "state"),
               TST_CUDA_DRIVER_LIB=str(fake_driver), TST_NVML_LIBRARY="/nonexistent/libnvidia-ml.so.1",
               TST_OUTAGE_WORKER_LOG=str(starts), TST_CONSTELLATION_TEST_DURATION_MS="22000",
               FAKE_COUNT="2", FAKE_DRIVER_VERSION="13050", FAKE_CC_MAJOR="8", FAKE_CC_MINOR="6",
               FAKE_GPU0_TOTAL_MIB="12288", FAKE_GPU0_FREE_MIB="12000",
               FAKE_GPU1_TOTAL_MIB="12288", FAKE_GPU1_FREE_MIB="12000",
               FAKE_GPU0_NAME="Synthetic GPU Zero", FAKE_GPU1_NAME="Synthetic GPU One")
    listener = listen(0)
    port = listener.getsockname()[1]
    with open(root / "log", "wb") as log:
        process = subprocess.Popen(
            [runner, worker, fixture, str(port), str(root / "state"), str(root / "result.json"),
             "resume-outage", second_fixture], stdout=log, stderr=log, env=env)
        try:
            conn = session(listener, headers[0])
            time.sleep(1.5)
            listener.close()  # connections are refused from here
            conn.shutdown(socket.SHUT_RDWR)
            conn.close()
            time.sleep(12)
            listener = listen(port)
            session(listener, headers[1])
            process.wait(timeout=30)
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
            listener.close()
    output = (root / "log").read_text(errors="replace")
    check(process.returncode == 0, f"runner rc={process.returncode}: {output[-2000:]}")
    result = json.loads((root / "result.json").read_text())
    started = starts.read_text().count("start")
    check(started == 2, f"workers were lost during the outage and replaced: {started} process starts")
    check(result.get("jobs") == 2 and result.get("graphs_completed", 0) > 0,
          f"mining did not resume after the outage: {result}")

print("check_constellation_outage: passed")
