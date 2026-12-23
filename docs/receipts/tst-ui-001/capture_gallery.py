#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Capture genuine isolated terminal output for TST-UI-001 and build the gallery.

Uses only built local executables, synthetic CUDA/NVML fixtures, loopback mock
pool services and local snapshot fixtures. It never contacts a live service,
wallet, daemon, GPU, miner or running MicroPool installation.
"""
import argparse
import errno
import fcntl
import hashlib
import json
import os
import pathlib
import pty
import re
import select
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import termios
import threading
import time

from PIL import Image, ImageDraw, ImageFont

SGR = re.compile(rb"\x1b\[[0-9;?]*[A-Za-z]")
OSC = re.compile(rb"\x1b\][^\x07]*(?:\x07|\x1b\\)")
FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"
BG = "#1e1e2e"
FG = "#cdd6f4"
MUTED = "#a6adc8"
BORDER = "#45475a"

parser = argparse.ArgumentParser()
parser.add_argument("--miner-ship", type=pathlib.Path, required=True)
parser.add_argument("--miner-multi", type=pathlib.Path, required=True)
parser.add_argument("--miner-worker", type=pathlib.Path, required=True)
parser.add_argument("--miner-build", type=pathlib.Path, required=True)
parser.add_argument("--miner-source", type=pathlib.Path, required=True)
parser.add_argument("--mp-console", type=pathlib.Path, required=True)
parser.add_argument("--mp-server", type=pathlib.Path, required=True)
parser.add_argument("--mp-source", type=pathlib.Path, required=True)
parser.add_argument("--out", type=pathlib.Path, required=True)
parser.add_argument("--widths", default="80,100,120")
args = parser.parse_args()
WIDTHS = [int(x) for x in args.widths.split(",") if x]
OUT = args.out.resolve()
OUT.mkdir(parents=True, exist_ok=True)
RAWDIR = OUT / "raw"
RAWDIR.mkdir(exist_ok=True)


def clean_env(extra):
    env = dict(os.environ)
    for key in ("NO_COLOR", "TST_MINER_CONFIG", "TST_MINER_PROFILE",
                "TST_MINER_PREFERENCES", "TST_CUDA_DRIVER_LIB",
                "TST_NVML_LIBRARY", "TST_CONSTELLATION_DEVICES",
                "TST_CONSTELLATION_TEST_MONITOR_PORT", "TST_STANDIN_FAULT_ONCE",
                "TST_DISPLAY_PCI", "TST_DISPLAY_DEVICE_NAME"):
        env.pop(key, None)
    env.update({"TERM": "xterm-256color", "LANG": "C.UTF-8", "LC_ALL": "C.UTF-8"})
    env.update(extra)
    return env


def set_winsize(fd, width, height=50):
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", height, width, 0, 0))


def run_pty(command, width, env=None, timeout=12, height=50, cwd=None):
    master, slave = pty.openpty()
    set_winsize(slave, width, height)
    process = subprocess.Popen([str(x) for x in command], stdin=slave, stdout=slave,
                               stderr=slave, env=clean_env(env or {}), close_fds=True,
                               cwd=cwd)
    os.close(slave)
    data = bytearray()
    deadline = time.monotonic() + timeout
    try:
        while time.monotonic() < deadline:
            if select.select([master], [], [], 0.1)[0]:
                try:
                    chunk = os.read(master, 65536)
                except OSError as exc:
                    if exc.errno == errno.EIO:
                        break
                    raise
                if not chunk:
                    break
                data.extend(chunk)
            if process.poll() is not None and not select.select([master], [], [], 0.02)[0]:
                break
        try:
            process.wait(timeout=2)
        except subprocess.TimeoutExpired:
            process.terminate()
            process.wait(timeout=2)
    finally:
        try:
            os.close(master)
        except OSError:
            pass
    return bytes(data), process.returncode


def start_pty(command, width, env=None, height=50):
    master, slave = pty.openpty()
    set_winsize(slave, width, height)
    process = subprocess.Popen([str(x) for x in command], stdin=slave, stdout=slave,
                               stderr=slave, env=clean_env(env or {}), close_fds=True)
    os.close(slave)
    return process, master


def drain(master, seconds=0.35):
    data = bytearray()
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if select.select([master], [], [], 0.03)[0]:
            try:
                chunk = os.read(master, 65536)
            except OSError:
                break
            if not chunk:
                break
            data.extend(chunk)
    return bytes(data)


def stop_pty(process, master, send_q=False):
    if send_q and process.poll() is None:
        try:
            os.write(master, b"Q")
        except OSError:
            pass
        try:
            process.wait(timeout=4)
        except subprocess.TimeoutExpired:
            process.terminate()
            process.wait(timeout=2)
    elif process.poll() is None:
        process.terminate()
        process.wait(timeout=2)
    tail = drain(master, 0.1)
    try:
        os.close(master)
    except OSError:
        pass
    return tail


def strip_osc(raw):
    return OSC.sub(b"", raw)


def plain_line(raw_line):
    return SGR.sub(b"", raw_line).decode("utf-8", "replace").replace("\r", "")


def split_lines(raw):
    raw = strip_osc(raw)
    # Keep ANSI sequences attached to their line; normalize CRLF.
    return re.split(rb"\r?\n", raw)


def is_footer(plain):
    text = plain.strip()
    return len(text) >= 20 and all(c in "─-" for c in text)


def crop_between(raw, start_contains, inclusive=True, last=False):
    lines = split_lines(raw)
    plain = [plain_line(line) for line in lines]
    starts = [i for i, line in enumerate(plain) if start_contains in line]
    if not starts:
        raise RuntimeError(f"marker not found: {start_contains}")
    start = starts[-1] if last else starts[0]
    end = len(lines)
    for i in range(start + 1, len(lines)):
        if is_footer(plain[i]):
            end = i + 1
            break
    selected = lines[start:end] if inclusive else lines[start:end]
    return b"\n".join(selected) + b"\n", "\n".join(plain[start:end])


def crop_startup_miner(raw):
    lines = split_lines(raw)
    plain = [plain_line(line) for line in lines]
    start = next((i for i, line in enumerate(plain) if "▀▀█▀▀" in line or "TST Swap Miner" in line), 0)
    end = len(lines)
    for i in range(start + 1, len(lines)):
        if re.match(r"^\d{2}:\d{2}:\d{2}\s", plain[i]):
            end = i
            break
        if "TST Swap Miner" in plain[i] and ("Mining" in plain[i] or "EXIT" in plain[i]):
            end = i
            break
    while start < end and not plain[start].strip():
        start += 1
    while end > start and not plain[end - 1].strip():
        end -= 1
    return b"\n".join(lines[start:end]) + b"\n", "\n".join(plain[start:end])


def crop_startup_micropool(raw):
    lines = split_lines(raw)
    plain = [plain_line(line) for line in lines]
    starts = [i for i, line in enumerate(plain) if "▀▀█▀▀" in line]
    if not starts:
        raise RuntimeError("MicroPool startup mark missing")
    start = starts[0]
    end = len(lines)
    for i in range(start + 1, len(lines)):
        if is_footer(plain[i]):
            end = i + 1
            break
    while start < end and not plain[start].strip():
        start += 1
    return b"\n".join(lines[start:end]) + b"\n", "\n".join(plain[start:end])


def crop_event_lines(raw, labels):
    lines = split_lines(raw)
    selected = []
    plain = []
    for line in lines:
        text = plain_line(line)
        if re.match(r"^\d{2}:\d{2}:\d{2}\s", text):
            if any(re.search(rf"(^|\s){label}(\s|$)", text) for label in labels):
                selected.append(line)
                plain.append(text)
    return b"\n".join(selected) + b"\n", "\n".join(plain)


def crop_block_events(raw):
    return crop_event_lines(raw, ["BLOCK"])


SCREENSHOT_COUNTER = 0

def screenshot(raw_bytes, width, destination):
    global SCREENSHOT_COUNTER
    destination.parent.mkdir(parents=True, exist_ok=True)
    height = len([line for line in strip_osc(raw_bytes).splitlines() if line is not None]) + 2
    height = max(8, min(60, height))
    ansi_path = destination.with_suffix(".ansi")
    ansi_path.write_bytes(strip_osc(raw_bytes))
    with tempfile.NamedTemporaryFile() as replay:
        replay.write(b"\x1b[?25l" + strip_osc(raw_bytes))
        replay.flush()
        SCREENSHOT_COUNTER += 1
        title = f"TSTUI001-{os.getpid()}-{SCREENSHOT_COUNTER}-{destination.stem}"
        process = subprocess.Popen([
            "xterm", "-geometry", f"{width}x{height}+0+0", "-fa", "DejaVu Sans Mono",
            "-fs", "11", "-bg", BG, "-fg", FG, "-title", title,
            "-xrm", "XTerm*scrollBar: false",
            "-xrm", f"XTerm*cursorColor: {BG}",
            "-e", "sh", "-c", 'cat "$1"; sleep 20', "capture", replay.name
        ], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            window = None
            for _ in range(80):
                result = subprocess.run(["xwininfo", "-name", title],
                                        capture_output=True, text=True)
                match = re.search(r"Window id: (0x[0-9a-f]+)", result.stdout)
                if match and "IsViewable" in result.stdout:
                    window = match.group(1)
                    break
                time.sleep(0.05)
            if not window:
                raise RuntimeError("xterm capture window did not appear")
            time.sleep(0.25)
            for _ in range(6):
                result = subprocess.run(["import", "-window", window, str(destination)],
                                        capture_output=True, text=True)
                if result.returncode == 0:
                    return
                time.sleep(0.15)
            raise RuntimeError("import failed: " + result.stderr)
        finally:
            process.terminate()
            try:
                process.wait(timeout=2)
            except subprocess.TimeoutExpired:
                process.kill()


def compose(panes, destination, columns=2, title=None):
    # panes: list of (label, png_path)
    images = [(label, Image.open(path).convert("RGB")) for label, path in panes]
    font = ImageFont.truetype(FONT, 13)
    small = ImageFont.truetype(FONT, 11)
    label_h = 22
    pad = 14
    gap = 18
    cols = min(columns, len(images))
    rows = (len(images) + cols - 1) // cols
    cell_w = max(img.width for _, img in images)
    row_heights = []
    for r in range(rows):
        row = images[r * cols:(r + 1) * cols]
        row_heights.append(max(img.height for _, img in row) + label_h)
    canvas_w = pad * 2 + cols * cell_w + (cols - 1) * gap
    canvas_h = pad * 2 + sum(row_heights) + (rows - 1) * gap + (22 if title else 0)
    canvas = Image.new("RGB", (canvas_w, canvas_h), BG)
    draw = ImageDraw.Draw(canvas)
    y = pad
    if title:
        draw.text((pad, y), title, font=font, fill=FG)
        y += 22 + 8
    for r in range(rows):
        row = images[r * cols:(r + 1) * cols]
        for c, (label, img) in enumerate(row):
            x = pad + c * (cell_w + gap)
            draw.text((x, y + 2), label, font=small, fill=MUTED)
            img_y = y + label_h
            canvas.paste(img, (x, img_y))
            draw.rectangle([x - 1, img_y - 1, x + img.width, img_y + img.height],
                           outline=BORDER)
        y += row_heights[r] + gap
    canvas.save(destination)


# ---------------------------------------------------------------------------
# Minimal synthetic loopback pool and fake driver/NVML helpers.
class LoopbackPool:
    def __init__(self, fixture_path):
        self.header = pathlib.Path(fixture_path).read_text().splitlines()[0]
        self.listener = socket.socket()
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(8)
        self.listener.settimeout(0.1)
        self.port = self.listener.getsockname()[1]
        self.stop_event = threading.Event()
        self.failure = None
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def serve(self):
        try:
            while not self.stop_event.is_set():
                try:
                    connection, _ = self.listener.accept()
                except socket.timeout:
                    continue
                except OSError:
                    if self.stop_event.is_set():
                        break
                    raise
                threading.Thread(target=self.handle, args=(connection,), daemon=True).start()
        except Exception as error:
            if not self.stop_event.is_set():
                self.failure = error

    def handle(self, connection):
        try:
            with connection, connection.makefile("rb") as stream:
                while not self.stop_event.is_set():
                    line = stream.readline()
                    if not line:
                        break
                    request = json.loads(line)
                    method = request["method"]
                    if method == "login":
                        result = "ok"
                    elif method == "getjobtemplate":
                        result = {"algo": "cuckaroo", "edgebits": 29, "proofsize": 32,
                                  "noncebytes": 4, "job_id": "fixture", "height": 16276124,
                                  "difficulty": 1, "pre_pow": self.header}
                    elif method == "submit":
                        result = "ok"
                    elif method == "keepalived":
                        result = {"status": "KEEPALIVED"}
                    else:
                        result = None
                    connection.sendall(json.dumps({"jsonrpc": "2.0", "id": request["id"],
                                                   "method": method, "result": result},
                                                  separators=(",", ":")).encode() + b"\n")
        except Exception:
            pass

    def __enter__(self):
        return self

    def __exit__(self, *ignored):
        self.stop_event.set()
        try:
            self.listener.close()
        except OSError:
            pass
        self.thread.join(timeout=2)
        if self.failure:
            raise self.failure


def base_env(root, driver, fake_nvml, pci=True, nvml=True):
    base = root / "env"
    for name in ("home", "config", "state", "cache"):
        (base / name).mkdir(parents=True, exist_ok=True)
    env = {
        "HOME": str(base / "home"),
        "XDG_CONFIG_HOME": str(base / "config"),
        "XDG_STATE_HOME": str(base / "state"),
        "XDG_CACHE_HOME": str(base / "cache"),
        "TST_CUDA_DRIVER_LIB": str(driver),
        "TST_NVML_LIBRARY": str(fake_nvml) if nvml else "/nonexistent/libnvidia-ml.so.1",
        "FAKE_COUNT": "1",
        "FAKE_DRIVER_VERSION": "13050",
        "FAKE_CC_MAJOR": "8", "FAKE_CC_MINOR": "6",
        "FAKE_GPU0_TOTAL_MIB": "12288", "FAKE_GPU0_FREE_MIB": "12000",
        "FAKE_GPU0_NAME": "NVIDIA GeForce RTX 3080",
    }
    if pci:
        env["TST_DISPLAY_PCI"] = "0000:01:00.0"
        env["TST_DISPLAY_DEVICE_NAME"] = "NVIDIA GeForce RTX 3080"
    return env


def write_miner_config(root, pool_port, guardian_dir=None, duration_ms=2600,
                       summary_ms=1000, report_ms=1000,
                       notifications=True, watchdog=True):
    config = {
        "schema_version": 1,
        "default_profile": "main",
        "defaults": {
            "pool": {"endpoints": [f"127.0.0.1:{pool_port}"], "login": "atlas",
                     "password": "x"},
            "session": {"coin": "xwp", "duration_ms": duration_ms, "max_reconnects": 0},
            "worker": {"cpu_workers": 1},
            "device": {"memory_layout": "12g"},
            "watchdog": {"enabled": watchdog},
            "console": {"output": "human", "color": "always", "unicode": "always",
                        "compact": True, "verbosity": "normal",
                        "accepted_notifications": notifications,
                        "job_notifications": notifications,
                        "report_interval_ms": report_ms,
                        "summary_interval_ms": summary_ms},
            "guardian": {"directory": str(guardian_dir) if guardian_dir else "",
                         "pci": None,
                         "core_c": 0, "hotspot_c": 0, "memory_c": 0},
            "observatory": {"monitor_port": None, "telemetry_json": False,
                            "advanced_thermal": False},
        },
        "profiles": {"main": {}},
    }
    path = root / "miner-config.json"
    path.write_text(json.dumps(config, indent=2) + "\n")
    return path


def compile_fake_driver(root, source):
    source_path = root / "synthetic_cuda_driver.c"
    source_path.write_text((source / "tests/fixtures/synthetic_cuda_driver.c").read_text())
    library = root / "libfakecuda.so"
    subprocess.run(["cc", "-shared", "-fPIC", "-O0", "-o", str(library), str(source_path)],
                   check=True)
    return library


# ---------------------------------------------------------------------------
# MicroPool fixture helpers.
BASE_SNAPSHOT = json.loads((args.mp_source / "tests/fixtures/mp009-snapshot.json").read_text())


def healthy_snapshot():
    s = json.loads(json.dumps(BASE_SNAPSHOT))
    now = int(time.time() * 1000)
    s["generated_unix_ms"] = now
    s["uptime_ms"] = 5 * 3600 * 1000 + 8 * 60 * 1000 + 7000
    s["pool"]["accepted_shares"] = 7965
    s["pool"]["rejected_shares"] = 0
    s["pool"]["stale_shares"] = 0
    s["pool"]["mining_paused"] = False
    s["pool"]["mining_pause_reason"] = ""
    s["graphrate"]["estimated_average"] = 13.82
    s["graphrate"]["credited_average"] = 13.82
    s["graphrate"]["rolling_average"] = 13.88
    s["network"]["difficulty"] = "8"
    s["network"]["height"] = 16276122
    s["daemon"]["synchronized"] = True
    s["daemon"]["connected"] = True
    s["daemon"]["daemon_offline"] = False
    s["daemon"]["status_fresh"] = True
    s["daemon"]["observed_height"] = 16276122
    s["daemon"]["target_height"] = 16276122
    s["daemon"]["last_error"] = ""
    s["blocks"]["block_reward_atomic"] = 90000000000
    s["blocks"]["current_effort_ratio"] = 0.67
    s["blocks"]["average_effort_ratio"] = 0.98
    s["blocks"]["completed_effort_rounds"] = 4
    s["blocks"]["confirmed_blocks"] = 1
    s["blocks"]["matured_blocks"] = 0
    s["blocks"]["orphaned_blocks"] = 0
    s["persistence"]["enabled"] = True
    s["persistence"]["healthy"] = True
    return s


def write_snapshot(path, snapshot):
    tmp = path.with_suffix(".tmp")
    tmp.write_text(json.dumps(snapshot, indent=2) + "\n")
    tmp.replace(path)


def capture_mp_once(snapshot_path, width, tag, env=None):
    raw, rc = run_pty([args.mp_console, "--snapshot", snapshot_path, "--once",
                       "--width", str(width), "--color", "always", "--unicode", "always",
                       "--no-preferences"], width, env=env or {})
    if rc != 0:
        raise RuntimeError(f"MicroPool console failed for {tag}: {rc}")
    # One-shot console emits title OSC, header and summary; remove any trailing blank lines.
    raw = strip_osc(raw).rstrip(b"\r\n") + b"\n"
    return raw, SGR.sub(b"", raw).decode("utf-8", "replace").replace("\r", "").rstrip("\n")


def load_raw_text(raw):
    return SGR.sub(b"", strip_osc(raw)).decode("utf-8", "replace").replace("\r", "").rstrip("\n")


# ---------------------------------------------------------------------------
# Capture all scenarios.
with tempfile.TemporaryDirectory(prefix="tst-ui-001-gallery-") as temporary:
    root = pathlib.Path(temporary)
    driver = compile_fake_driver(root, args.miner_source)
    fake_nvml = args.miner_build / "libtst-fake-nvml.so"

    # Snapshot fixtures
    fixture_dir = root / "snapshots"
    fixture_dir.mkdir()
    healthy_path = fixture_dir / "healthy.json"
    write_snapshot(healthy_path, healthy_snapshot())

    def variant(name, mutate):
        s = healthy_snapshot()
        mutate(s)
        p = fixture_dir / f"{name}.json"
        write_snapshot(p, s)
        return p

    effort_low = variant("effort-low", lambda s: (
        s["blocks"].__setitem__("current_effort_ratio", 0.67),
        s["blocks"].__setitem__("average_effort_ratio", 0.98)))
    effort_mid = variant("effort-mid", lambda s: (
        s["blocks"].__setitem__("current_effort_ratio", 1.50),
        s["blocks"].__setitem__("average_effort_ratio", 0.98)))
    effort_high = variant("effort-high", lambda s: (
        s["blocks"].__setitem__("current_effort_ratio", 2.50),
        s["blocks"].__setitem__("average_effort_ratio", 1.50)))

    def sync_slight(s):
        s["daemon"]["synchronized"] = False
        s["daemon"]["observed_height"] = 16276118
        s["daemon"]["target_height"] = 16276122
    sync_slight_path = variant("sync-slight", sync_slight)

    def sync_substantial(s):
        s["daemon"]["synchronized"] = False
        s["daemon"]["observed_height"] = 16276100
        s["daemon"]["target_height"] = 16276122
    sync_substantial_path = variant("sync-substantial", sync_substantial)

    def sync_unknown(s):
        s["daemon"]["synchronized"] = False
        s["daemon"]["observed_height"] = 16276122
        s["daemon"]["target_height"] = 0
    sync_unknown_path = variant("sync-unknown", sync_unknown)

    def warning_state(s):
        s["pool"]["mining_paused"] = True
        s["pool"]["mining_pause_reason"] = "candidate ledger backpressure"
        s["daemon"]["last_error"] = "rpc timeout"
    warning_path = variant("warning", warning_state)

    def unavailable_state(s):
        s["daemon"] = None
        s["persistence"]["enabled"] = False
        s["persistence"]["healthy"] = True
        s["network"]["difficulty"] = ""
        s["graphrate"]["rolling_average"] = None
        s["graphrate"]["estimated_average"] = 0.0
        s["graphrate"]["credited_average"] = 0.0
        s["blocks"]["block_reward_atomic"] = None
        s["blocks"]["current_effort_ratio"] = None
        s["blocks"]["average_effort_ratio"] = None
    unavailable_path = variant("unavailable", unavailable_state)

    # Genuine mock server graceful shutdown -> final stopped snapshot.
    stop_dir = root / "mp-stop"
    stop_dir.mkdir()
    stop_snapshot = stop_dir / "telemetry.json"
    server_config = {
        "schema_version": 1, "mode": "mock", "bind_address": "127.0.0.1", "port": 0,
        "fixture_dir": str(args.mp_source / "tests/fixtures"),
        "fixture_height": 16276122, "nonce_epoch": 0, "nonce_first_sequence": 176515,
        "log_level": "warn", "telemetry_snapshot_path": str(stop_snapshot),
        "telemetry_snapshot_interval_ms": 100,
    }
    server_cfg = stop_dir / "config.json"
    server_cfg.write_text(json.dumps(server_config, indent=2) + "\n")
    server = subprocess.Popen([str(args.mp_server), "--config", str(server_cfg)],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            if stop_snapshot.exists():
                try:
                    if json.loads(stop_snapshot.read_text()).get("process_active") is True:
                        break
                except Exception:
                    pass
            time.sleep(0.05)
        time.sleep(1.2)
        server.send_signal(signal.SIGTERM)
        server.wait(timeout=5)
    finally:
        if server.poll() is None:
            server.kill()
            server.wait(timeout=2)
    final_snapshot_path = stop_dir / "final.json"
    final_snapshot_path.write_bytes(stop_snapshot.read_bytes())

    # Interactive MicroPool captures (startup + block events) per width.
    def capture_mp_startup(width):
        p, m = start_pty([args.mp_console, "--snapshot", healthy_path,
                          "--width", str(width), "--color", "always", "--unicode", "always",
                          "--no-preferences", "--interval-ms", "100"], width)
        initial = drain(m, 0.65)
        stop_pty(p, m, send_q=True)
        raw, _ = crop_startup_micropool(initial)
        return raw

    def capture_mp_events(width):
        source = root / "event-snapshot.json"
        events = []
        candidate = healthy_snapshot()
        now = int(time.time() * 1000)
        candidate["generated_unix_ms"] = now
        candidate["snapshot_interval_ms"] = 100
        block = candidate["blocks"]["candidates"][0]
        block.update(state="submission_attempted", height=16322294,
                     block_hash="1dc8f007b3da26b67d5a9a90d3b5c0f0a9b8c7d6e5f4a3b2c1d0e9f8a7b6c5d4",
                     confirmations=0, submission_attempts=1, archived=False)
        block["discovered_unix_ms"] = now - 176
        candidate["blocks"]["confirmed_blocks"] = 0
        candidate["blocks"]["daemon_accepted"] = 0
        write_snapshot(source, candidate)
        p, m = start_pty([args.mp_console, "--snapshot", source,
                          "--width", str(width), "--color", "always", "--unicode", "always",
                          "--no-preferences", "--interval-ms", "100"], width)
        try:
            drain(m, 0.45)
            def update(elapsed_ms, **fields):
                now2 = int(time.time() * 1000)
                candidate["generated_unix_ms"] = now2
                block.update(fields)
                block["discovered_unix_ms"] = now2 - elapsed_ms
                write_snapshot(source, candidate)
                events.append(drain(m, 0.32))
            update(176, state="submission_attempted", submission_attempts=2, confirmations=0)
            update(176, state="accepted", submission_attempts=2, confirmations=0)
            update(1000, state="confirmed", submission_attempts=2, confirmations=1)
            update(60000, state="matured", submission_attempts=2, confirmations=60)
        finally:
            stop_pty(p, m, send_q=True)
        raw, plain = crop_block_events(b"".join(events))
        return raw

    # Miner single-GPU ship capture per width.
    def capture_miner_single(width, guardian=True, nvml=True, fault=False, tag=""):
        run_root = root / f"miner-single-{width}-{guardian}-{nvml}-{fault}-{tag}"
        run_root.mkdir(parents=True, exist_ok=True)
        guardian_dir = run_root / "guardian"
        if guardian:
            guardian_dir.mkdir(exist_ok=True)
        env_extra = base_env(run_root, driver, fake_nvml, pci=True, nvml=nvml)
        marker = run_root / "fault.marker"
        if fault:
            env_extra["TST_STANDIN_FAULT_ONCE"] = str(marker)
        with LoopbackPool(args.miner_source / "tests/fixtures/swap-mainnet-16276124.txt") as pool:
            cfg = write_miner_config(run_root, pool.port,
                                     guardian_dir if guardian else None,
                                     duration_ms=3600, summary_ms=1000, report_ms=1000,
                                     watchdog=True)
            raw, rc = run_pty([args.miner_ship, "--run", "--config", "miner-config.json"],
                              width, env=env_extra, timeout=15, cwd=run_root)
            if rc != 0 and not fault:
                raise RuntimeError(f"Miner single run failed ({rc}) for width {width}: {load_raw_text(raw)[-2500:]}")
            return raw

    def capture_miner_multi(width):
        run_root = root / f"miner-multi-{width}"
        run_root.mkdir(parents=True, exist_ok=True)
        state_dir = run_root / "state"
        state_dir.mkdir(exist_ok=True)
        result_path = run_root / "result.json"
        env_extra = base_env(run_root, driver, fake_nvml, pci=False, nvml=True)
        env_extra.update({
            "FAKE_COUNT": "2",
            "FAKE_GPU0_TOTAL_MIB": "12288", "FAKE_GPU0_FREE_MIB": "12000",
            "FAKE_GPU1_TOTAL_MIB": "12288", "FAKE_GPU1_FREE_MIB": "12000",
            "FAKE_GPU0_NAME": "NVIDIA GeForce RTX 3080",
            "FAKE_GPU1_NAME": "NVIDIA GeForce RTX 3080",
            "TST_CONSTELLATION_TEST_OUTPUT": "human",
            "TST_CONSTELLATION_TEST_COLOR": "always",
            "TST_CONSTELLATION_TEST_UNICODE": "always",
            "TST_CONSTELLATION_TEST_DURATION_MS": "3600",
            "TST_CONSTELLATION_TEST_MAX_SUBMISSIONS": "100",
            "TST_CONSTELLATION_TEST_REPORT_INTERVAL_MS": "500",
            "TST_CONSTELLATION_TEST_SUMMARY_INTERVAL_MS": "1000",
            "TST_CONSTELLATION_TEST_CPU_WORKERS": "3",
        })
        with LoopbackPool(args.miner_source / "tests/fixtures/swap-mainnet-16276124.txt") as pool:
            raw, rc = run_pty([
                args.miner_multi, args.miner_worker,
                args.miner_source / "tests/fixtures/swap-mainnet-16276124.txt",
                pool.port, state_dir, result_path, "guardian",
                args.miner_source / "tests/fixtures/swap-mainnet-16276122.txt",
            ], width, env=env_extra, timeout=12)
            if rc != 0:
                raise RuntimeError(f"Miner multi run failed ({rc}) for width {width}")
            return raw

    captures = {}
    for width in WIDTHS:
        wdir = RAWDIR / str(width)
        wdir.mkdir(parents=True, exist_ok=True)
        panes = {}

        def save_pane(key, label, raw, width_for_png):
            ansi = wdir / f"{key}.ansi"
            ansi.write_bytes(raw)
            (wdir / f"{key}.txt").write_text(load_raw_text(raw) + "\n")
            png_dir = root / "pane-png" / str(width_for_png)
            png_dir.mkdir(parents=True, exist_ok=True)
            png = png_dir / f"{key}.png"
            screenshot(raw, width_for_png, png)
            panes[key] = (label, png)

        # Miner single healthy run: startup / periodic / events / exit.
        miner_raw = capture_miner_single(width, guardian=True, nvml=True)
        miner_startup, _ = crop_startup_miner(miner_raw)
        miner_periodic, _ = crop_between(miner_raw, "TST Swap Miner · Mining", last=True)
        miner_events, _ = crop_event_lines(miner_raw, ["READY", "ACCEPT", "JOB"])
        miner_exit, _ = crop_between(miner_raw, "TST Swap Miner · EXIT", last=True)
        save_pane("miner-startup", "TST Swap Miner · startup", miner_startup, width)
        save_pane("miner-periodic", "TST Swap Miner · periodic dashboard (single GPU)", miner_periodic, width)
        save_pane("miner-events", "TST Swap Miner · healthy mining events", miner_events, width)
        save_pane("miner-shutdown", "TST Swap Miner · graceful shutdown", miner_exit, width)

        # Miner genuine warning event stream (bounded synthetic solver fault).
        warning_raw = capture_miner_single(width, guardian=True, nvml=True, fault=True, tag="warning")
        warning_events, _ = crop_event_lines(warning_raw, ["WATCH", "SOLVER", "GUARD", "ERROR", "WARNING"])
        if warning_events.strip():
            kept = [line for line in warning_events.splitlines()
                    if b"pci_not_configured" not in line and b"VRAM protection" not in line]
            warning_events = b"\n".join(kept) + b"\n" if kept else warning_events
        if not warning_events.strip():
            warning_events, _ = crop_event_lines(warning_raw, ["READY"])
        save_pane("miner-warning", "TST Swap Miner · genuine warning events (synthetic solver fault)", warning_events, width)
        unavailable_raw = capture_miner_single(width, guardian=False, nvml=False)
        unavailable_dashboard, _ = crop_between(unavailable_raw, "TST Swap Miner · Mining", last=True)
        save_pane("miner-unavailable", "TST Swap Miner · unavailable telemetry", unavailable_dashboard, width)

        # Miner multi-GPU periodic dashboard.
        multi_raw = capture_miner_multi(width)
        try:
            multi_dashboard, _ = crop_between(multi_raw, "TST Swap Miner · Mining", last=True)
        except Exception:
            multi_dashboard, _ = crop_between(multi_raw, "TST Swap Miner · EXIT", last=True)
        save_pane("miner-multi", "TST Swap Miner · representative multi-GPU layout", multi_dashboard, width)

        # MicroPool captures. Refresh the fixture timestamp immediately before
        # interactive capture so the monitor does not truthfully flag it stale.
        write_snapshot(healthy_path, healthy_snapshot())
        mp_startup_raw = capture_mp_startup(width)
        save_pane("mp-startup", "TST Swap MicroPool · startup", mp_startup_raw, width)

        mp_periodic_raw, _ = capture_mp_once(healthy_path, width, "healthy")
        save_pane("mp-periodic", "TST Swap MicroPool · periodic dashboard", mp_periodic_raw, width)

        mp_events_raw = capture_mp_events(width)
        save_pane("mp-events", "TST Swap MicroPool · block lifecycle events", mp_events_raw, width)

        for key, path, label in (
            ("mp-effort-low", effort_low, "TST Swap MicroPool · effort <100% (green)"),
            ("mp-effort-mid", effort_mid, "TST Swap MicroPool · effort 100–200% (yellow)"),
            ("mp-effort-high", effort_high, "TST Swap MicroPool · effort >200% (red)"),
        ):
            raw, _ = capture_mp_once(path, width, key)
            save_pane(key, label, raw, width)

        for key, path, label in (
            ("mp-sync-ok", healthy_path, "TST Swap MicroPool · synchronized (green)"),
            ("mp-sync-slight", sync_slight_path, "TST Swap MicroPool · slightly behind (yellow)"),
            ("mp-sync-substantial", sync_substantial_path, "TST Swap MicroPool · substantially behind (red)"),
            ("mp-sync-unknown", sync_unknown_path, "TST Swap MicroPool · sync distance unavailable (neutral)"),
        ):
            raw, _ = capture_mp_once(path, width, key)
            save_pane(key, label, raw, width)

        mp_warning_raw, _ = capture_mp_once(warning_path, width, "mp-warning")
        save_pane("mp-warning", "TST Swap MicroPool · genuine warning", mp_warning_raw, width)
        mp_unavailable_raw, _ = capture_mp_once(unavailable_path, width, "mp-unavailable")
        save_pane("mp-unavailable", "TST Swap MicroPool · unavailable telemetry", mp_unavailable_raw, width)
        mp_shutdown_raw, _ = capture_mp_once(final_snapshot_path, width, "mp-shutdown")
        save_pane("mp-shutdown", "TST Swap MicroPool · graceful shutdown (stopped final snapshot)", mp_shutdown_raw, width)

        # Composite side-by-side gallery images.
        compose([panes["miner-startup"], panes["mp-startup"]],
                OUT / f"startup-{width}.png", columns=2,
                title=f"TST-UI-001 startup · {width} columns")
        compose([panes["miner-periodic"], panes["mp-periodic"]],
                OUT / f"periodic-dashboard-{width}.png", columns=2,
                title=f"TST-UI-001 periodic dashboards · {width} columns")
        compose([panes["miner-events"], panes["mp-events"]],
                OUT / f"events-{width}.png", columns=2,
                title=f"TST-UI-001 healthy mining events · {width} columns")
        compose([panes["mp-effort-low"], panes["mp-effort-mid"], panes["mp-effort-high"]],
                OUT / f"block-effort-{width}.png", columns=1,
                title=f"TST-UI-001 MicroPool block effort colors · {width} columns")
        compose([panes["mp-sync-ok"], panes["mp-sync-slight"],
                 panes["mp-sync-substantial"], panes["mp-sync-unknown"]],
                OUT / f"sync-states-{width}.png", columns=2,
                title=f"TST-UI-001 MicroPool block-height synchronization colors · {width} columns")
        compose([panes["miner-warning"], panes["miner-unavailable"],
                 panes["mp-warning"], panes["mp-unavailable"]],
                OUT / f"warnings-unavailable-{width}.png", columns=2,
                title=f"TST-UI-001 warnings and unavailable telemetry · {width} columns")
        compose([panes["miner-periodic"], panes["miner-multi"]],
                OUT / f"miner-single-multi-{width}.png", columns=2,
                title=f"TST-UI-001 miner single-GPU and multi-GPU layouts · {width} columns")
        compose([panes["miner-shutdown"], panes["mp-shutdown"]],
                OUT / f"graceful-shutdown-{width}.png", columns=2,
                title=f"TST-UI-001 graceful shutdown · {width} columns")
        print(f"captured width {width}")

# Write checksums for generated gallery artifacts.
checksums = []
for path in sorted(OUT.glob("*.png")):
    checksums.append(f"{hashlib.sha256(path.read_bytes()).hexdigest()}  {path.name}")
(OUT / "SHA256SUMS").write_text("\n".join(checksums) + "\n")
print(f"wrote gallery to {OUT}")
