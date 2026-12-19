# SPDX-License-Identifier: GPL-3.0-or-later
"""Render Mocha 2.3 setup and diagnostics previews from the CPU display harness."""
import html
import pathlib
import re
import subprocess
import sys

program = pathlib.Path(sys.argv[1])
output = pathlib.Path(sys.argv[2])
output.mkdir(parents=True, exist_ok=True)
SGR = re.compile(r"\x1b\[([0-9;]*)m")


def run(args):
    return subprocess.run([str(program), *args], capture_output=True, check=True).stdout.decode()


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


sections = []
files = []


def add(title, args, name):
    text = run(args)
    (output / name).write_text(text)
    files.append(name)
    sections.append(f"<h2>{html.escape(title)}</h2><pre class=\"terminal\">{html_preview(text)}</pre>")


for state, label in (("welcome", "Welcome and compatibility"),
                     ("error", "Validation error and correction"),
                     ("review", "Configuration review"),
                     ("cancel", "Cancel confirmation"),
                     ("cancelled", "Cancellation state"),
                     ("success", "Successful completion and startup command")):
    for width in (40, 60):
        add(f"Setup - {label} - {width} columns", ["--preview-setup", state, str(width)],
            f"mocha23-setup-{state}-{width}.ansi")
    for width in (40, 60):
        add(f"Setup - {label} - {width} columns ASCII/colorless",
            ["--preview-setup", state, str(width), "ascii"],
            f"mocha23-setup-{state}-{width}.txt")

for width in (40, 60, 80):
    add(f"Diagnostics - {width} columns", ["--preview-diagnostics", "full", str(width)],
        f"mocha23-diagnostics-{width}.ansi")
for width in (40, 60):
    add(f"Diagnostics - {width} columns ASCII/colorless",
        ["--preview-diagnostics", "full", str(width), "ascii"],
        f"mocha23-diagnostics-{width}.txt")

document = """<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<title>TST Miner Mocha 2.3 setup and diagnostics previews</title>
<style>
body{background:#11111b;color:#cdd6f4;font-family:system-ui,sans-serif;margin:0;padding:32px}
h1{color:#cba6f7;font-weight:600} h2{color:#89b4fa;font-size:15px;margin:30px 0 8px}
pre.terminal{background:#1e1e2e;border:1px solid #313244;border-radius:10px;padding:18px;
  overflow-x:auto;font:13px/1.45 "JetBrains Mono","SFMono-Regular",Consolas,monospace;
  box-shadow:0 8px 24px rgba(0,0,0,.25);white-space:pre-wrap;max-width:1200px}
.note{color:#7f849c;max-width:900px;line-height:1.5}
</style></head><body>
<h1>TST Miner - Mocha 2.3 setup and diagnostics previews</h1>
<p class="note">Generated from the CPU-only display harness with synthetic states. The
same renderer draws the interactive wizard and the diagnostics report. Previews include
error, cancellation and successful completion states at 40/60/80 columns plus ASCII/colorless
fallbacks. No GPU, driver, pool, node, coordinator or user configuration was contacted.</p>
""" + "\n".join(sections) + "</body></html>\n"
(output / "mocha-2.3.html").write_text(document)
print(f"wrote {len(files)} previews and mocha-2.3.html to {output}")
