#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Capture TST-UI-001R1 secondary-panel gallery from built local executables.

Uses isolated synthetic snapshots and the built CPU-only console preview
executable. Never contacts a live service, daemon, miner, wallet, GPU or
MicroPool instance.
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
import struct
import subprocess
import tempfile
import termios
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
parser.add_argument("--miner-preview", type=pathlib.Path, required=True)
parser.add_argument("--mp-console", type=pathlib.Path, required=True)
parser.add_argument("--mp-source", type=pathlib.Path, required=True)
parser.add_argument("--out", type=pathlib.Path, required=True)
parser.add_argument("--widths", default="80,100,120")
args = parser.parse_args()
WIDTHS = [int(x) for x in args.widths.split(",") if x]
OUT = args.out.resolve()
OUT.mkdir(parents=True, exist_ok=True)
RAWDIR = OUT / "raw"
RAWDIR.mkdir(exist_ok=True)


def clean_env():
    env = dict(os.environ)
    for key in ("NO_COLOR", "TST_MINER_CONFIG", "TST_MINER_PROFILE",
                "TST_MINER_PREFERENCES", "TST_CUDA_DRIVER_LIB", "TST_NVML_LIBRARY"):
        env.pop(key, None)
    env.update({"TERM": "xterm-256color", "LANG": "C.UTF-8", "LC_ALL": "C.UTF-8"})
    return env


def run_pty(command, width, timeout=10, height=60):
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", height, width, 0, 0))
    process = subprocess.Popen([str(x) for x in command], stdin=slave, stdout=slave,
                               stderr=slave, env=clean_env(), close_fds=True)
    os.close(slave)
    data = bytearray()
    deadline = time.monotonic() + timeout
    try:
        while time.monotonic() < deadline:
            if select.select([master], [], [], 0.05)[0]:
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
    if process.returncode != 0:
        raise RuntimeError(f"command failed ({process.returncode}): {command}")
    raw = OSC.sub(b"", bytes(data)).replace(b"\r\n", b"\n")
    # Drop trailing blank output lines while preserving ANSI spans.
    lines = raw.split(b"\n")
    while lines and not SGR.sub(b"", lines[-1]).strip():
        lines.pop()
    return b"\n".join(lines) + b"\n"


def raw_text(raw):
    return SGR.sub(b"", raw).decode("utf-8", "replace").rstrip("\n")


SCREENSHOT_COUNTER = 0


def screenshot(raw, width, destination):
    global SCREENSHOT_COUNTER
    destination.parent.mkdir(parents=True, exist_ok=True)
    lines = raw.splitlines()
    height = max(8, min(60, len(lines) + 2))
    with tempfile.NamedTemporaryFile() as replay:
        replay.write(b"\x1b[?25l" + raw)
        replay.flush()
        SCREENSHOT_COUNTER += 1
        title = f"TSTUI001R1-{os.getpid()}-{SCREENSHOT_COUNTER}-{destination.stem}"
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


BASE = json.loads((args.mp_source / "tests/fixtures/mp009-snapshot.json").read_text())


def snapshot(name, mutate):
    s = json.loads(json.dumps(BASE))
    now = int(time.time() * 1000)
    s["generated_unix_ms"] = now
    s["uptime_ms"] = 5 * 3600 * 1000 + 8 * 60 * 1000 + 7000
    s["network"]["difficulty"] = "8"
    s["network"]["height"] = 16330435
    s["graphrate"]["estimated_average"] = 13.82
    s["graphrate"]["credited_average"] = 13.82
    s["graphrate"]["rolling_average"] = 13.88
    s["daemon"].update(state="ready", connected=True, synchronized=True,
                       status_fresh=True, template_available=True,
                       template_fresh=True, tip_authorized=True,
                       daemon_offline=False, observed_height=16330435,
                       target_height=16330435, rpc_latency_last_ns=1800000,
                       last_error="")
    mutate(s)
    path = pathlib.Path(tempfile.mkdtemp(prefix="tst-ui-001r1-snap-")) / f"{name}.json"
    path.write_text(json.dumps(s, indent=2) + "\n")
    return path


with tempfile.TemporaryDirectory(prefix="tst-ui-001r1-gallery-") as temporary:
    root = pathlib.Path(temporary)
    healthy = snapshot("healthy", lambda s: None)

    def degraded(s):
        s["daemon"]["state"] = "degraded"
        s["daemon"]["template_fresh"] = False
        s["daemon"]["rpc_latency_last_ns"] = 12000000

    def failed(s):
        s["daemon"]["state"] = "ready"
        s["daemon"]["synchronized"] = False
        s["daemon"]["tip_authorized"] = False
        s["daemon"]["observed_height"] = 16330300
        s["daemon"]["target_height"] = 16330435
        s["daemon"]["rpc_latency_last_ns"] = 60000000
        s["network"]["height"] = 16330300

    def missing(s):
        s["daemon"] = None
        s["network"]["difficulty"] = ""
        s["network"]["height"] = None
        s["graphrate"]["estimated_average"] = 0.0
        s["graphrate"]["credited_average"] = 0.0
        s["graphrate"]["rolling_average"] = None

    degraded_path = snapshot("degraded", degraded)
    failed_path = snapshot("failed", failed)
    missing_path = snapshot("missing", missing)

    for width in WIDTHS:
        wdir = RAWDIR / str(width)
        wdir.mkdir(parents=True, exist_ok=True)
        panes = {}

        def save_pane(key, label, raw):
            (wdir / f"{key}.ansi").write_bytes(raw)
            (wdir / f"{key}.txt").write_text(raw_text(raw) + "\n")
            png = root / "pane-png" / str(width) / f"{key}.png"
            screenshot(raw, width, png)
            panes[key] = (label, png)

        def miner_panel(key, label, scenario):
            raw = run_pty([args.miner_preview, "--preview-panel", "E", str(width), scenario], width)
            save_pane(key, label, raw)

        def mp_panel(key, label, path, detailed=False):
            command = [args.mp_console, "--snapshot", path, "--panel", "N",
                       "--width", str(width), "--color", "always", "--unicode", "always",
                       "--no-preferences"]
            if detailed:
                command.append("--detailed")
            raw = run_pty(command, width)
            save_pane(key, label, raw)

        miner_panel("miner-energy-single", "TST Swap Miner · Energy · compact single GPU",
                    "single-compact")
        miner_panel("miner-energy-multi", "TST Swap Miner · Energy · compact multi GPU",
                    "multi-compact")
        miner_panel("miner-energy-detailed", "TST Swap Miner · Energy · detailed mode",
                    "single")
        mp_panel("mp-network-healthy", "TST Swap MicroPool · Network · healthy", healthy)
        mp_panel("mp-network-degraded", "TST Swap MicroPool · Network · degraded / elevated latency",
                 degraded_path)
        mp_panel("mp-network-failed", "TST Swap MicroPool · Network · substantial lag / failure",
                 failed_path)
        mp_panel("mp-network-missing", "TST Swap MicroPool · Network · missing telemetry",
                 missing_path)
        mp_panel("mp-network-detailed", "TST Swap MicroPool · Network · detailed mode",
                 healthy, detailed=True)
        raw_h_compact = run_pty([args.miner_preview, "--preview-panel", "H", str(width),
                                 "single-compact"], width)
        save_pane("miner-h-compact", "TST Swap Miner · Performance · compact", raw_h_compact)
        raw_h_detailed = run_pty([args.miner_preview, "--preview-panel", "H", str(width),
                                  "single"], width)
        save_pane("miner-h-detailed", "TST Swap Miner · Performance · detailed", raw_h_detailed)

        compose([panes["miner-energy-single"], panes["miner-energy-multi"]],
                OUT / f"energy-compact-single-multi-{width}.png", columns=2,
                title=f"TST-UI-001R1 Miner Energy · compact single and multi-GPU · {width} columns")
        compose([panes["mp-network-healthy"], panes["mp-network-degraded"],
                 panes["mp-network-failed"], panes["mp-network-missing"]],
                OUT / f"network-states-{width}.png", columns=2,
                title=f"TST-UI-001R1 MicroPool Network · healthy, degraded, lag/failure and missing · {width} columns")
        compose([panes["miner-energy-detailed"], panes["mp-network-detailed"]],
                OUT / f"detailed-mode-{width}.png", columns=2,
                title=f"TST-UI-001R1 detailed mode · {width} columns")
        compose([panes["miner-h-compact"], panes["miner-h-detailed"]],
                OUT / f"miner-performance-review-{width}.png", columns=2,
                title=f"TST-UI-001R1 Miner Performance panel compact/detailed review · {width} columns")
        print(f"captured width {width}")

checksums = []
for path in sorted(OUT.glob("*.png")):
    checksums.append(f"{hashlib.sha256(path.read_bytes()).hexdigest()}  {path.name}")
(OUT / "SHA256SUMS").write_text("\n".join(checksums) + "\n")
print(f"wrote R1 gallery to {OUT}")
