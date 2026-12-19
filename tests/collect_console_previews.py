# SPDX-License-Identifier: GPL-3.0-or-later
"""Collect ANSI/ASCII console previews from the CPU-only console test binary."""
import html
import os
import pathlib
import re
import subprocess
import sys

program = pathlib.Path(sys.argv[1])
output = pathlib.Path(sys.argv[2])
output.mkdir(parents=True, exist_ok=True)
SGR = re.compile(r"\x1b\[([0-9;]*)m")


def run(args, ascii_only=False):
    env = dict(os.environ)
    if ascii_only:
        env["TST_PREVIEW_ASCII"] = "1"
    else:
        env.pop("TST_PREVIEW_ASCII", None)
    return subprocess.run([str(program), *args], capture_output=True, check=True, env=env).stdout.decode()


def html_preview(text):
    rendered, pos, fg = [], 0, None
    for match in SGR.finditer(text):
        segment = html.escape(text[pos:match.start()])
        if segment:
            rendered.append(f'<span style="color:{fg}">{segment}</span>' if fg else segment)
        codes = [c for c in match.group(1).split(";") if c]
        if codes[:1] == ["38"] and codes[1:2] == ["2"] and len(codes) >= 5:
            r, g, b = (int(c) for c in codes[2:5])
            fg = f"#{r:02x}{g:02x}{b:02x}"
        elif codes in (["0"], ["39"], []):
            fg = None
        pos = match.end()
    tail = html.escape(text[pos:])
    if tail:
        rendered.append(f'<span style="color:{fg}">{tail}</span>' if fg else tail)
    return "".join(rendered)


panels = [("H", "Performance"), ("G", "GPU"), ("E", "Energy"), ("S", "Shares"),
          ("N", "Network"), ("T", "Engine"), ("?", "Help")]
sections = []
files = []


def add(title, args, name, ascii_only=False):
    text = run(args, ascii_only)
    path = output / name
    path.write_text(text)
    files.append(name)
    sections.append(f"<h2>{html.escape(title)}</h2><pre class=\"terminal\">{html_preview(text)}</pre>")


add("Banner - 80 columns", ["--preview", "banner", "80"], "banner-80.ansi")
add("Single GPU routine - 80 columns", ["--preview", "routine", "80"], "routine-80.ansi")
add("Single GPU session - 80 columns", ["--preview", "summary", "80"], "summary-80.ansi")
add("Two GPU routine - 100 columns", ["--preview", "multi-routine", "100"], "multi-routine-100.ansi")
add("Two GPU session - 100 columns", ["--preview", "multi-summary", "100"], "multi-summary-100.ansi")
add("Events and notifications - 60 columns", ["--preview-events", "60"], "events-60.ansi")
for key, label in panels:
    for width in (40, 60, 80):
        add(f"{label} panel - {width} columns", ["--preview-panel", key, str(width)],
            f"panel-{label.lower()}-{width}.ansi")
    add(f"{label} panel - 60 columns ASCII/colorless",
        ["--preview-panel", key, "60", "single", "ascii"],
        f"panel-{label.lower()}-60.txt", ascii_only=True)
add("Two GPU details - 80 columns", ["--preview-panel", "G", "80", "multi"],
    "panel-gpu-80-multi.ansi")
add("Single GPU session - ASCII/colorless", ["--preview", "summary", "80"],
    "summary-80.txt", ascii_only=True)
add("Banner - ASCII/colorless", ["--preview", "banner", "80"],
    "banner-80.txt", ascii_only=True)

document = """<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<title>TST Miner Mocha 2.2 console previews</title>
<style>
body{background:#11111b;color:#cdd6f4;font-family:system-ui,sans-serif;margin:0;padding:32px}
h1{color:#cba6f7;font-weight:600} h2{color:#89b4fa;font-size:15px;margin:30px 0 8px}
pre.terminal{background:#1e1e2e;border:1px solid #313244;border-radius:10px;padding:18px;
  overflow-x:auto;font:13px/1.45 "JetBrains Mono","SFMono-Regular",Consolas,monospace;
  box-shadow:0 8px 24px rgba(0,0,0,.25);white-space:pre-wrap;max-width:1200px}
.note{color:#7f849c;max-width:900px;line-height:1.5}
</style></head><body>
<h1>TST Miner - Mocha 2.2 console previews</h1>
<p class="note">Generated from the CPU-only console test binary with synthetic telemetry.
These are the exact ANSI spans emitted by the console, including every interactive panel
at 40, 60 and 80 columns, ASCII/colorless fallbacks, notification events and single/multi-GPU
layouts. No GPU, pool, node or coordinator was contacted.</p>
""" + "\n".join(sections) + "</body></html>\n"
(output / "mocha-2.2.html").write_text(document)
print(f"wrote {len(files)} ANSI/ASCII previews and mocha-2.2.html to {output}")
