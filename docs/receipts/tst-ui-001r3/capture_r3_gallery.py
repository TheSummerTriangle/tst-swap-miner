#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Capture TST-UI-001R3 audit-remediation gallery from built local executables.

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
        title = f"TSTUI001R3-{os.getpid()}-{SCREENSHOT_COUNTER}-{destination.stem}"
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


def mp_snapshot(name, mutate):
    s = json.loads(json.dumps(BASE))
    s["generated_unix_ms"] = int(time.time() * 1000)
    s["uptime_ms"] = 5 * 3600 * 1000 + 8 * 60 * 1000 + 7000
    s["network"]["difficulty"] = "8"
    s["network"]["height"] = 16330435
    s["graphrate"]["estimated_average"] = 13.82
    s["graphrate"]["credited_average"] = 13.82
    s["graphrate"]["rolling_average"] = 13.88
    s["daemon"].update(state="ready", connected=True, synchronized=True, status_fresh=True,
                       template_available=True, template_fresh=True, tip_authorized=True,
                       daemon_offline=False, observed_height=16330435,
                       target_height=16330435, rpc_latency_last_ns=1800000, last_error="")
    mutate(s)
    path = pathlib.Path(tempfile.mkdtemp(prefix="tst-ui-001r3-snap-")) / f"{name}.json"
    path.write_text(json.dumps(s, indent=2) + "\n")
    return path


def grouped(s):
    # Nonzero, large counters: the Overview must group from 10,000 upward.
    s["pool"].update(accepted_shares=1234567, rejected_shares=12345, stale_shares=9999,
                     duplicate_submissions=10000)
    s["blocks"].update(confirmed_blocks=10001, matured_blocks=123456, orphaned_blocks=9999)


def latency_boundary(s):
    s["daemon"]["rpc_latency_last_ns"] = 5000000   # exactly 5 ms: healthy (green)


def check_width(raw, width, key):
    text = raw_text(raw)
    for line in text.splitlines():
        if len(line) > width:
            raise RuntimeError(f"{key} exceeds width {width}: {len(line)} columns")


with tempfile.TemporaryDirectory(prefix="tst-ui-001r3-gallery-") as temporary:
    root = pathlib.Path(temporary)
    big = mp_snapshot("grouped", grouped)
    edge = mp_snapshot("latency-5ms", latency_boundary)
    for width in WIDTHS:
        wdir = RAWDIR / str(width)
        wdir.mkdir(parents=True, exist_ok=True)
        panes = {}

        def save_pane(key, label, raw):
            check_width(raw, width, key)
            (wdir / f"{key}.ansi").write_bytes(raw)
            (wdir / f"{key}.txt").write_text(raw_text(raw) + "\n")
            png = root / "pane-png" / str(width) / f"{key}.png"
            screenshot(raw, width, png)
            panes[key] = (label, png)

        def miner(key, label, kind):
            raw = run_pty([args.miner_preview, "--preview-dashboard", kind, str(width)], width)
            save_pane(key, label, raw)

        def mp(key, label, snapshot, panel, detailed=False):
            command = [args.mp_console, "--snapshot", snapshot, "--panel", panel,
                       "--width", str(width), "--color", "always", "--unicode", "always",
                       "--no-preferences"]
            if detailed:
                command.append("--detailed")
            save_pane(key, label, run_pty(command, width))

        miner("miner-multi-hot", "Miner multi-GPU: GPU 0 core 85 C >= limit 80 C (red); 7200/1800 J = 2.00/0.50 Wh",
              "multi-hot")
        miner("miner-multi-warn", "Miner multi-GPU: GPU 0 core 76 C in warning band (yellow)", "multi-warn-compact")
        miner("miner-multi-ok", "Miner multi-GPU: cores below warning band (green)", "multi-ok-compact")
        miner("miner-exit-lost", "Miner exit: device_lost (failure, red)", "exit-lost")
        miner("miner-exit-limit", "Miner exit: duration_limit (normal, neutral)", "exit-limit")
        mp("mp-overview-grouped-compact", "MicroPool Overview compact: grouped counters", big, "H")
        mp("mp-overview-grouped-detailed", "MicroPool Overview detailed: grouped counters", big, "H", True)
        mp("mp-network-latency-5ms", "MicroPool Network: RPC latency exactly 5 ms (healthy)", edge, "N")
        compose([panes["miner-multi-hot"], panes["miner-multi-warn"], panes["miner-multi-ok"],
                 panes["miner-exit-lost"], panes["miner-exit-limit"]],
                OUT / f"miner-r3-{width}.png", columns=2,
                title=f"TST-UI-001R3 Miner · nonzero energy, Guardian core colors, exit states · {width} columns")
        compose([panes["mp-overview-grouped-compact"], panes["mp-overview-grouped-detailed"],
                 panes["mp-network-latency-5ms"]],
                OUT / f"micropool-r3-{width}.png", columns=2,
                title=f"TST-UI-001R3 MicroPool · grouped counters, latency boundary · {width} columns")
        print(f"captured width {width}")

checksums = []
for path in sorted(OUT.glob("*.png")):
    checksums.append(f"{hashlib.sha256(path.read_bytes()).hexdigest()}  {path.name}")
(OUT / "SHA256SUMS").write_text("\n".join(checksums) + "\n")
print(f"wrote R3 gallery to {OUT}")
