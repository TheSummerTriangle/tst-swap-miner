# SPDX-License-Identifier: GPL-3.0-or-later
"""Collect MOCHA-003 STARLIGHT console, panel, setup and diagnostics previews.

The previews are rendered by the CPU-only test harness with synthetic data.
They never contact a GPU, driver, pool, node, wallet or user configuration.
"""
import html
import os
import pathlib
import re
import subprocess
import sys

program = pathlib.Path(sys.argv[1])
output = pathlib.Path(sys.argv[2])
before = pathlib.Path(sys.argv[3]) if len(sys.argv) > 3 else None
html_out = pathlib.Path(sys.argv[4]) if len(sys.argv) > 4 else None
output.mkdir(parents=True, exist_ok=True)
SGR = re.compile(r"\x1b\[([0-9;]*)m")


def run(args, ascii_only=False):
    env = dict(os.environ)
    if ascii_only:
        env["TST_PREVIEW_ASCII"] = "1"
    else:
        env.pop("TST_PREVIEW_ASCII", None)
    return subprocess.run([str(program), *args], capture_output=True, check=True,
                          env=env).stdout.decode()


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


def add(title, args, name, ascii_only=False):
    text = run(args, ascii_only)
    (output / name).write_text(text)
    files.append(name)
    sections.append((title, text))


def add_scenario(kind, width, count=None, ascii_too=False):
    args = ["--preview", kind, str(width)]
    if count:
        args.append(str(count))
    add(f"{kind} - {width} columns{'' if not count else f' - {count} devices'}",
        args, f"{kind}-{width}{'-' + str(count) if count else ''}.ansi")
    if ascii_too:
        add(f"{kind} - {width} columns{'' if not count else f' - {count} devices'} ASCII/colorless",
            args, f"{kind}-{width}{'-' + str(count) if count else ''}.txt", ascii_only=True)


def add_panel(key, label, width, scenario="single", ascii_too=False):
    args = ["--preview-panel", key, str(width), scenario]
    suffix = "" if scenario == "single" else f"-{scenario}"
    add(f"{label} panel - {width} columns ({scenario})",
        args, f"panel-{label.lower()}{suffix}-{width}.ansi")
    if ascii_too:
        add(f"{label} panel - {width} columns ASCII/colorless ({scenario})",
            args + ["ascii"], f"panel-{label.lower()}{suffix}-{width}.txt", ascii_only=True)


def add_setup(state, width, ascii_too=False):
    add(f"Setup - {state} - {width} columns",
        ["--preview-setup", state, str(width)], f"setup-{state}-{width}.ansi")
    if ascii_too:
        add(f"Setup - {state} - {width} columns ASCII/colorless",
            ["--preview-setup", state, str(width), "ascii"], f"setup-{state}-{width}.txt",
            ascii_only=True)


def add_diagnostics(state, width, ascii_too=False):
    add(f"Diagnostics - {state} - {width} columns",
        ["--preview-diagnostics", state, str(width)], f"diagnostics-{state}-{width}.ansi")
    if ascii_too:
        add(f"Diagnostics - {state} - {width} columns ASCII/colorless",
            ["--preview-diagnostics", state, str(width), "ascii"], f"diagnostics-{state}-{width}.txt",
            ascii_only=True)


# Width sweep across the supported terminal sizes.
for width in (32, 40, 60, 80, 120):
    ascii_too = width in (40, 80)
    add_scenario("routine", width, ascii_too=ascii_too)
    add_scenario("summary", width, ascii_too=ascii_too)
    add_scenario("multi-routine", width, 2)
    add_scenario("multi-summary", width, 2)
    add_panel("G", "gpu", width, ascii_too=ascii_too)
    add_setup("compat", width, ascii_too=ascii_too)
    add_diagnostics("compat", width, ascii_too=ascii_too)

# 1/2/4/8 device coverage.
for count in (1, 2, 4, 8):
    add_scenario("routine", 80, count, ascii_too=count == 8)
    add_scenario("summary", 80, count, ascii_too=count == 8)
for count in (4, 8):
    add_scenario("routine", 40, count)
    add_scenario("summary", 40, count)

# Compact/detailed modes.
add_scenario("compact-routine", 80, 1)
add_scenario("compact-routine", 80, 2)
add_scenario("compact-summary", 80, 1)
add_scenario("compact-summary", 80, 2)
add_scenario("compact-routine", 40, 1, ascii_too=True)

# Startup, events and interactive panels.
for width in (32, 40, 80, 120):
    add_scenario("banner", width, ascii_too=width in (40, 80))
for width in (40, 80):
    add(f"Events and notifications - {width} columns", ["--preview-events", str(width)],
        f"events-{width}.ansi")
add("Events and notifications - 60 columns ASCII/colorless",
    ["--preview-events", "60", "ascii"], "events-60.txt", ascii_only=True)

for key, label in (("H", "performance"), ("G", "gpu"), ("E", "energy"), ("S", "shares"),
                   ("N", "network"), ("T", "engine"), ("?", "help")):
    for width in (40, 80):
        add_panel(key, label, width)
    add(f"{label.title()} panel - 60 columns ASCII/colorless",
        ["--preview-panel", key, "60", "single", "ascii"],
        f"panel-{label}-60.txt", ascii_only=True)
add_panel("G", "gpu", 60, "multi")

# Missing sensors, partial energy, thermal pause and worker recovery.
add_scenario("missing-routine", 40, 1)
add_scenario("missing-summary", 80, 1)
add_panel("G", "gpu", 60, "missing", ascii_too=True)
add_panel("G", "gpu", 60, "fans", ascii_too=True)
add_scenario("partial-routine", 40, 2)
add_scenario("partial-summary", 40, 2)
add_scenario("partial-summary", 80, 2, ascii_too=True)
add_panel("G", "gpu", 60, "partial", ascii_too=True)
add_panel("E", "energy", 60, "partial")
add_scenario("thermal-routine", 40, 1)
add_scenario("thermal-summary", 80, 1)
add_panel("G", "gpu", 60, "thermal")
add_scenario("recovery-routine", 40, 1)
add_scenario("recovery-summary", 80, 1)
add_panel("G", "gpu", 60, "recovery")

# Setup and diagnostics compatibility states.
for width in (40, 60, 80):
    add_setup("welcome", width)
    add_setup("review", width)
    add_setup("unsupported", width)
    add_setup("compat", width, ascii_too=width == 60)
    add_diagnostics("unsupported", width)
    add_diagnostics("compat", width, ascii_too=width == 60)
for state in ("error", "cancel", "cancelled", "success"):
    add_setup(state, 60, ascii_too=True)

if html_out is not None:
    before_sections = []
    if before is not None and before.exists():
        for path in sorted(before.glob("*.ansi")):
            before_sections.append((path.stem, path.read_text()))
    style = """
body{background:#11111b;color:#cdd6f4;font-family:system-ui,sans-serif;margin:0;padding:32px}
h1{color:#cba6f7;font-weight:600} h2{color:#89b4fa;font-size:15px;margin:28px 0 8px}
h3{color:#a6e3a1;font-size:13px;margin:22px 0 6px}
pre.terminal{background:#1e1e2e;border:1px solid #313244;border-radius:10px;padding:16px;
  overflow-x:auto;font:12px/1.45 "JetBrains Mono","SFMono-Regular",Consolas,monospace;
  box-shadow:0 8px 24px rgba(0,0,0,.25);white-space:pre;max-width:1400px}
.note{color:#7f849c;max-width:1000px;line-height:1.5}
.two{display:grid;grid-template-columns:repeat(auto-fit,minmax(360px,1fr));gap:18px}
"""
    doc = ['<!doctype html><html lang="en"><head><meta charset="utf-8">',
           '<title>TST Swap Miner MOCHA-003 STARLIGHT previews</title>',
           f'<style>{style}</style></head><body>',
           '<h1>TST Swap Miner - MOCHA-003 STARLIGHT previews</h1>',
           '<p class="note">Generated from the CPU-only console harness with synthetic telemetry. '
           'No GPU, driver, pool, node or user configuration was contacted. Before frames are from '
           'frozen RC-001 <code>9599fbddc0e3a8318c3e62351ddadafa25649aec</code>; after frames are from '
           'the presentation source branch.</p>']
    if before_sections:
        doc.append('<h1>Before (RC-001)</h1>')
        for title, text in before_sections:
            doc.append(f'<h2>{html.escape(title)}</h2><pre class="terminal">{html_preview(text)}</pre>')
    doc.append('<h1>After (MOCHA-003 STARLIGHT)</h1>')
    for title, text in sections:
        doc.append(f'<h2>{html.escape(title)}</h2><pre class="terminal">{html_preview(text)}</pre>')
    doc.append('</body></html>\n')
    html_out.write_text("\n".join(doc))

print(f"wrote {len(files)} previews to {output}" + (f" and {html_out}" if html_out else ""))
