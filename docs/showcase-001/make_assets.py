# SPDX-License-Identifier: GPL-3.0-or-later
"""Regenerate the brand assets in docs/assets/showcase/ (BRAND-001 identity).

Usage: python3 -I docs/showcase-001/make_assets.py [--console-binary PATH]

Outputs
  banner.svg               README banner
  mark.svg                 square mark
  wordmark-miner.svg       TST Swap Miner lockup
  wordmark-micropool.svg   TST Swap MicroPool lockup
  social-preview.png       1280x640 repository social preview
  console.png              2x capture of the Mocha console renderer (needs --console-binary)

The TST lettering is drawn on a 5x5 grid with one-cell strokes. The terminal logo in
src/cli/pool_display.cpp is the same grid rendered with half-block characters, so the
mark is identical on GitHub and in the console. Flat Catppuccin Mocha Blue (#89b4fa), no
imagery. Wordmark text: Inter Display (SIL OFL 1.1), converted to outlines.
Requires: inkscape, rsvg-convert; google-chrome and magick for console.png.
"""
import argparse
import html
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

OUT = Path(__file__).resolve().parent.parent / "assets" / "showcase"

# Catppuccin Mocha
CRUST, MANTLE, BASE = "#11111b", "#181825", "#1e1e2e"
SURF0, SURF1 = "#313244", "#45475a"
OVER1, SUB0, TEXT, BLUE = "#7f849c", "#a6adc8", "#cdd6f4", "#89b4fa"

# T and S on a 5x5 grid (the S has two clipped corners): (x, y, w, h) cells. Letters sit 6 cells apart, so TST is 17 x 5.
T = [(0, 0, 5, 1), (2, 1, 1, 4)]
S = [(0, 0, 4, 1), (0, 1, 1, 1), (0, 2, 5, 1), (4, 3, 1, 1), (1, 4, 4, 1)]  # top-right and bottom-left corners clipped, so it cannot read as a 5
MARK_W, MARK_H = 17, 5


def glyph_path():
    e = 0.02  # tiny overlap so abutting cells never show a seam
    parts = []
    for ox, letter in ((0, T), (6, S), (12, T)):
        for x, y, w, h in letter:
            parts.append(f"M{ox + x - e:g} {y - e:g}h{w + 2 * e:g}v{h + 2 * e:g}h{-(w + 2 * e):g}z")
    return "".join(parts)


def glyph(x, y, unit, color):
    return f'<path transform="translate({x} {y}) scale({unit})" fill="{color}" d="{glyph_path()}"/>'


def lockup(width, height, unit, name, name_size, rx, border=True):
    """TST mark plus product name, vertically centered, flat on Mocha Base."""
    gh = MARK_H * unit
    top = (height - gh) / 2
    left = round(height * 0.31)
    text_x = left + MARK_W * unit + round(unit * 3)
    baseline = top + gh
    frame = (f'<rect x="0.75" y="0.75" width="{width - 1.5}" height="{height - 1.5}" rx="{rx - 0.5}" '
             f'fill="none" stroke="{SURF0}" stroke-width="1.5"/>') if border else ""
    return f"""<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {width} {height}" width="{width}" height="{height}" role="img" aria-labelledby="t">
  <title id="t">TST {name}</title>
  <!-- SPDX-License-Identifier: GPL-3.0-or-later. Original artwork. Palette: Catppuccin Mocha. -->
  <rect width="{width}" height="{height}" rx="{rx}" fill="{BASE}"/>
  {glyph(left, top, unit, BLUE)}
  <text x="{text_x:g}" y="{baseline:g}" font-family="Inter Display" font-weight="600" font-size="{name_size}" letter-spacing="{-name_size * 0.02:g}" fill="{TEXT}">{name}</text>
  {frame}
</svg>
"""


def banner_svg():
    return lockup(1280, 320, 18, "Swap Miner", 124, 18)


def wordmark_miner_svg():
    return lockup(800, 200, 11, "Swap Miner", 78, 14)


def wordmark_micropool_svg():
    return lockup(900, 200, 11, "Swap MicroPool", 78, 14)


def mark_svg():
    unit = 2.7
    w, h = MARK_W * unit, MARK_H * unit
    return f"""<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64" width="64" height="64" role="img" aria-label="TST mark">
  <!-- SPDX-License-Identifier: GPL-3.0-or-later. Original artwork. Palette: Catppuccin Mocha. -->
  <rect width="64" height="64" rx="14" fill="{BLUE}"/>
  {glyph(round((64 - w) / 2, 2), round((64 - h) / 2, 2), unit, CRUST)}
</svg>
"""


def social_svg():
    w, h, unit = 1280, 640, 20
    gh = MARK_H * unit
    left = 120
    top = 205
    text = (f'<text x="{left + MARK_W * unit + 60}" y="{top + gh}" font-family="Inter Display" font-weight="600" '
            f'font-size="116" letter-spacing="-2.3" fill="{TEXT}">Swap Miner</text>'
            f'<text x="{left}" y="{top + gh + 120}" font-family="Inter" font-weight="400" font-size="36" '
            f'fill="{SUB0}">Swap (XWP) mining for NVIDIA GPUs. Zero developer fee.</text>')
    return f"""<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} {h}" width="{w}" height="{h}">
  <!-- SPDX-License-Identifier: GPL-3.0-or-later. Original artwork. Palette: Catppuccin Mocha. -->
  <rect width="{w}" height="{h}" fill="{BASE}"/>
  <rect y="{h - 14}" width="{w}" height="14" fill="{BLUE}"/>
  {glyph(left, top, unit, BLUE)}
  {text}
</svg>
"""


def to_outlines(svg_text, name):
    with tempfile.TemporaryDirectory() as tmp:
        src, dst = Path(tmp) / f"{name}-src.svg", Path(tmp) / f"{name}.svg"
        src.write_text(svg_text)
        subprocess.run(["inkscape", str(src), "--export-text-to-path", "--export-plain-svg",
                        f"--export-filename={dst}"], check=True, capture_output=True)
        return dst.read_text()


def slim(svg_text):
    """Drop Inkscape metadata and fold whitespace so the file diffs cleanly."""
    svg_text = re.sub(r"<\?xml[^>]*\?>\s*", "", svg_text)
    svg_text = re.sub(r"<metadata.*?</metadata>", "", svg_text, flags=re.S)
    svg_text = re.sub(r"\s(inkscape|sodipodi):[a-z\-]+=\"[^\"]*\"", "", svg_text)
    svg_text = re.sub(r"<sodipodi:namedview.*?/>", "", svg_text, flags=re.S)
    svg_text = re.sub(r'\sxmlns:(inkscape|sodipodi|dc|cc|rdf)="[^"]*"', "", svg_text)
    return re.sub(r"\n\s*\n+", "\n", svg_text).strip() + "\n"


# ---- console image --------------------------------------------------------

SGR = re.compile(r"\x1b\[([0-9;]*)m")


def ansi_to_html(text):
    out, pos, fg, bold = [], 0, None, False

    def emit(chunk):
        if not chunk:
            return
        chunk = html.escape(chunk)
        style = (f"color:{fg};" if fg else "") + ("font-weight:700;" if bold else "")
        out.append(f'<span style="{style}">{chunk}</span>' if style else chunk)

    for m in SGR.finditer(text):
        emit(text[pos:m.start()])
        codes = [c for c in m.group(1).split(";") if c] or ["0"]
        i = 0
        while i < len(codes):
            c = codes[i]
            if c == "0":
                fg, bold = None, False
            elif c == "1":
                bold = True
            elif c == "39":
                fg = None
            elif c == "38" and codes[i + 1:i + 2] == ["2"] and len(codes) >= i + 5:
                fg = "#%02x%02x%02x" % tuple(int(v) for v in codes[i + 2:i + 5])
                i += 4
            i += 1
        pos = m.end()
    emit(text[pos:])
    return "".join(out)


def mark_rows(html_text):
    """Set the TST mark rows solid (no gap between block rows); terminals draw them that way."""
    out = []
    for line in html_text.split("\n"):
        out.append(f'<span class="mk">{line}</span>' if ("▀" in line or "█" in line) and len(out) < 8 else line)
    return "\n".join(out)


def render_console(binary, out_png):
    def run(*args):
        env = dict(os.environ)
        env.pop("TST_PREVIEW_ASCII", None)
        return subprocess.run([binary, *args], capture_output=True, check=True, env=env).stdout.decode()

    banner = run("--preview", "banner", "100").rstrip("\n")
    routine = run("--preview", "routine", "100").rstrip("\n")
    events = run("--preview-events", "100").splitlines()
    accept = next(line for line in events if "ACCEPT" in SGR.sub("", line))
    panel = run("--preview-panel", "G", "100", "single").rstrip("\n")
    body = "\n\n".join([banner, routine + "\n" + accept, panel])
    page = f"""<!doctype html><meta charset="utf-8"><style>
html,body{{margin:0;background:transparent}}
.win{{display:inline-block;background:{BASE};border-radius:12px;overflow:hidden;border:1px solid {SURF0}}}
.bar{{height:34px;background:{MANTLE};display:flex;align-items:center;padding:0 14px;gap:8px;border-bottom:1px solid {SURF0}}}
.dot{{width:11px;height:11px;border-radius:50%;background:{SURF1}}}
.ttl{{margin-left:10px;color:{OVER1};font:12px 'Inter',sans-serif}}
span.mk{{display:inline-block;line-height:1.3;height:1.3em;vertical-align:top}}
pre{{margin:0;padding:18px 22px 22px;color:{TEXT};font:14px/1.42 'JetBrainsMonoNerdFontMono','JetBrains Mono','DejaVu Sans Mono',monospace;white-space:pre}}
</style><div class="win"><div class="bar"><i class="dot"></i><i class="dot"></i><i class="dot"></i><span class="ttl">TST Swap Miner · fixture preview</span></div>
<pre>{mark_rows(ansi_to_html(body))}</pre></div>"""
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "console.html"
        src.write_text(page)
        shot = Path(tmp) / "raw.png"
        subprocess.run(
            ["google-chrome", "--headless=new", "--no-sandbox", "--disable-gpu", "--hide-scrollbars",
             "--default-background-color=00000000", "--force-device-scale-factor=2",
             "--window-size=1000,1300",
             f"--screenshot={shot}", f"file://{src}"], check=True, capture_output=True)
        subprocess.run(["magick", str(shot), "-trim", "+repage", "-strip", "-colors", "128", str(out_png)], check=True)
    return body


def rasterize(svg_path, png_path):
    subprocess.run(["rsvg-convert", str(svg_path), "-o", str(png_path)], check=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--console-binary")
    args = ap.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "banner.svg").write_text(slim(to_outlines(banner_svg(), "banner")))
    (OUT / "wordmark-miner.svg").write_text(slim(to_outlines(wordmark_miner_svg(), "wm")))
    (OUT / "wordmark-micropool.svg").write_text(slim(to_outlines(wordmark_micropool_svg(), "wp")))
    (OUT / "mark.svg").write_text(mark_svg())
    with tempfile.TemporaryDirectory() as tmp:
        soc = Path(tmp) / "social.svg"
        soc.write_text(to_outlines(social_svg(), "social"))
        rasterize(soc, OUT / "social-preview.png")
    if args.console_binary:
        render_console(args.console_binary, OUT / "console.png")
    print("wrote", OUT)


if __name__ == "__main__":
    sys.exit(main())
