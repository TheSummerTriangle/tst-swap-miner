#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Documentation checks (from SHOWCASE-001): links, anchors, assets, index coverage and claim discipline.

Usage: python3 -I docs/showcase-001/check_showcase.py   (from any directory; exits non-zero on failure)
Checks local files only. No network access, build or GPU use.
"""
import pathlib
import re
import struct
import sys
import xml.etree.ElementTree as ET

ROOT = pathlib.Path(__file__).resolve().parents[2]
fails, notes = [], []

GUIDES = ["INSTALLATION", "QUICK-START", "CONFIGURATION", "HARDWARE", "THERMAL-PROTECTION",
          "TROUBLESHOOTING", "MICROPOOL", "README"]
PAGES = [ROOT / "README.md"] + [ROOT / "docs" / f"{g}.md" for g in GUIDES] + [
    ROOT / "docs/CONSOLE.md", ROOT / "docs/BENCHMARKS.md"]
NEW_TEXT = [ROOT / "README.md"] + [ROOT / "docs" / f"{g}.md" for g in GUIDES if g != "CONFIGURATION"]


def slug(h):
    h = re.sub(r"[`*_]", "", h.strip().lower())
    h = re.sub(r"[^\w\- ]", "", h, flags=re.U)
    return h.replace(" ", "-")


def anchors(path):
    return {slug(m.group(1)) for m in re.finditer(r"^#{1,6}\s+(.*)$", path.read_text(encoding="utf-8"), re.M)}


def strip_code(text):
    return re.sub(r"```.*?```", "", text, flags=re.S)


def links(text):
    text = strip_code(text)
    for m in re.finditer(r"\]\(([^)\s]+)\)", text):
        yield m.group(1)
    for m in re.finditer(r'(?:href|src)="([^"]+)"', text):
        yield m.group(1)


# 1. links and anchors
count = 0
for f in PAGES:
    if not f.exists():
        fails.append(f"missing page {f.relative_to(ROOT)}")
        continue
    for target in links(f.read_text(encoding="utf-8")):
        if re.match(r"(https?:|mailto:)", target):
            continue
        count += 1
        path, _, frag = target.partition("#")
        dest = (f.parent / path).resolve() if path else f
        if not dest.exists():
            fails.append(f"{f.relative_to(ROOT)}: missing target {target}")
        elif frag and dest.suffix == ".md" and slug(frag) not in anchors(dest):
            fails.append(f"{f.relative_to(ROOT)}: missing anchor {target}")
notes.append(f"{count} local links and anchors checked in {len(PAGES)} pages")

# 2. index coverage
index = (ROOT / "docs/README.md").read_text(encoding="utf-8")
for p in sorted((ROOT / "docs").glob("*.md")):
    if p.name != "README.md" and f"({p.name}" not in index:
        fails.append(f"docs/README.md does not index {p.name}")
notes.append("every docs/*.md is reachable from the index")

# 3. assets: present, well-formed, light, with alt text
LIMITS = {"banner.svg": 120_000, "mark.svg": 8_000, "wordmark-miner.svg": 120_000, "wordmark-micropool.svg": 120_000, "console.png": 400_000, "social-preview.png": 400_000}
assets = ROOT / "docs/assets/showcase"
for name, limit in LIMITS.items():
    p = assets / name
    if not p.exists():
        fails.append(f"missing asset {name}")
        continue
    size = p.stat().st_size
    if size > limit:
        fails.append(f"{name} is {size} bytes, over {limit}")
    if name.endswith(".svg"):
        try:
            root = ET.fromstring(p.read_bytes())
        except ET.ParseError as e:
            fails.append(f"{name} is not well-formed XML: {e}")
            continue
        if "<text" in p.read_text(encoding="utf-8"):
            fails.append(f"{name} contains live <text>; wordmark must be outlined so it renders without fonts")
        if not any(c.tag.endswith("title") for c in root):
            fails.append(f"{name} has no <title>") if name == "banner.svg" else None
    else:
        data = p.read_bytes()
        if data[:8] != b"\x89PNG\r\n\x1a\n":
            fails.append(f"{name} is not a PNG")
        else:
            w, h = struct.unpack(">II", data[16:24])
            notes.append(f"{name}: {w}x{h}, {size // 1024} KiB")
            if name == "social-preview.png" and (w, h) != (1280, 640):
                fails.append("social-preview.png must be 1280x640")
for f in PAGES[:1]:
    text = f.read_text(encoding="utf-8")
    for m in re.finditer(r"<img\b[^>]*>", text):
        if not re.search(r'\balt="[^"]*"', m.group(0)):
            fails.append(f"README image without alt attribute: {m.group(0)[:70]}")
        elif 'alt=""' in m.group(0) and "mark.svg" not in m.group(0):
            fails.append(f"README image with empty alt: {m.group(0)[:70]}")
notes.append("assets present, well-formed, within size limits; README images have alt text")

# 4. claim discipline
readme = (ROOT / "README.md").read_text(encoding="utf-8")
front = strip_code(readme)
every = {f: f.read_text(encoding="utf-8") for f in NEW_TEXT if f.exists()}
rules = [
    (r"(?i)\b(fastest|best|highest[- ]performing|outperform\w*|faster than|beats?)\b", "superiority wording"),
    (r"(?i)\bsupports? (all|every|any) (nvidia|gpu)", "unqualified hardware claim"),
    (r"(?i)\b(works? with|compatible with) (all|any|every) (public )?pools?", "unqualified pool claim"),
    (r"releases/latest/download", "unversioned latest release-asset link"),
    (r"(?i)\broadmap\b", "public roadmap reference"),
    (r"(?i)TODO|FIXME|lorem ipsum", "placeholder text"),
    (r"(?i)public pools? (has|have) not been qualified|not yet been verified in a native", "retired disclaimer"),
    (r"/home/|C:\\Users|\b192\.168\.|\b10\.\d+\.\d+\.\d+\b", "personal path or private address"),
    (r"[\U0001F300-\U0001FAFF\u2600-\u27BF]", "emoji"),
    (r"img\.shields\.io|badge", "badge"),
]
for f, text in every.items():
    body = text if f.name != "README.md" or f.parent != ROOT else text
    for pat, why in rules:
        if f.name == "GITHUB-SETTINGS.md" and why in ("public roadmap reference", "unversioned latest release-asset link", "badge"):
            continue
        if f.name == "README.md" and f.parent.name == "showcase-001" and why in ("public roadmap reference", "badge"):
            continue
        for m in re.finditer(pat, strip_code(body) if why != "personal path or private address" else body):
            fails.append(f"{f.relative_to(ROOT)}: {why}: {m.group(0)!r}")
RELEASE = "https://github.com/TheSummerTriangle/tst-swap-miner/releases"
tag_match = re.search(re.escape(RELEASE) + r"/tag/(v[0-9A-Za-z._-]+)", readme)
TAG = tag_match.group(1) if tag_match else "__missing__"
if not tag_match:
    fails.append("README missing current release page link")
version_match = re.search(
    r'version\s*=\s*"([^"]+)"',
    (ROOT / "include/tst/version.hpp").read_text(encoding="utf-8"),
)
VERSION = version_match.group(1) if version_match else "__missing__"
if not version_match:
    fails.append("version.hpp missing version string")
required = [
    (r"(?i)zero developer fee", "zero-fee statement"), (r"GPL-3\.0-or-later", "license"),
    (r"RTX 3080", "qualified hardware"), (r"(?i)Early Access release is published", "published-release disclosure"),
    (r"R580", "driver requirement"), (r"glibc 2\.35", "glibc requirement"),
    (r"(?i)no comparison with other miners", "no-comparison statement"),
    (r"(?i)played through natively on the reference RTX 3080", "Windows playtest statement"),
    (r"\*\*Windows \(PowerShell\)\*\*", "separate Windows command block"),
    (r"(?i)not involved|no GPU, pool or wallet", "console image provenance"),
    (r"docs/INSTALLATION\.md", "installation link"), (r"docs/MICROPOOL\.md", "MicroPool link"),
    (r"(?i)tst-(swap-)?miner-win64\.zip", "Windows package name"), (r"(?i)tst-(swap-)?miner-linux-x86_64\.tar\.zst", "Linux package name"),
    (re.escape(f"{RELEASE}/download/{TAG}/tst-swap-miner-linux-x86_64.tar.zst"), "Linux direct download"),
    (re.escape(f"{RELEASE}/download/{TAG}/tst-swap-miner-win64.zip"), "Windows direct download"),
    (re.escape(f"{RELEASE}/download/{TAG}/SHA256SUMS"), "checksum link"),
    (re.escape(f"{RELEASE}/download/{TAG}/tst-swap-miner-provenance.zip"), "provenance ZIP link"),
    (re.escape(f"{RELEASE}/download/{TAG}/tst-miner-corresponding-source.tar.zst"), "corresponding source link"),
    (re.escape(f"{RELEASE}/tag/{TAG}"), "release page link"),
    (re.escape(VERSION), "Early Access version"),
]
for pat, what in required:
    if not re.search(pat, readme):
        fails.append(f"README missing {what}")
# performance figures must match the retained status and benchmark tables
status = (ROOT / "docs/archive/DEVELOPMENT-STATUS.md").read_text(encoding="utf-8")
benchmarks = (ROOT / "docs/BENCHMARKS.md").read_text(encoding="utf-8")
for shown, source in (("15.52", "15.51838"), ("15.44", "15.441463"),
                      ("282 / 0", "282 / 0"), ("145 / 0", "145 / 0")):
    if shown not in readme or source not in status:
        fails.append(f"performance figure {shown} not matched to DEVELOPMENT-STATUS ({source})")
for historical in ("15.6088", "304 / 0", "15.51838", "282 / 0", "15.441463", "145 / 0"):
    if historical not in status or historical not in benchmarks:
        fails.append(f"historical performance figure {historical} missing from status/benchmark records")
if "15.61 g/s" in readme or "304 / 0" in readme:
    fails.append("README must show one benchmark per operating system")
notes.append("claim-discipline rules applied; README shows one result per OS and complete history is preserved")

# 4b. benchmark charts, table and README summary are generated from docs/benchmarks/results.csv
import subprocess
gen = subprocess.run([sys.executable, "-I", str(ROOT / "docs/benchmarks/make_benchmarks.py"), "--check"], capture_output=True, text=True)
if gen.returncode != 0:
    fails.append("benchmark outputs out of date: " + gen.stdout.strip().replace("\n", "; "))
notes.append("benchmark charts, table and README summary match docs/benchmarks/results.csv")

# 5. no roadmap or agent guidance in front-door navigation
for f in (ROOT / "README.md", ROOT / "docs/README.md"):
    t = f.read_text(encoding="utf-8")
    for bad in ("ROADMAP.md", "AGENTS.md"):
        if bad in t:
            fails.append(f"{f.relative_to(ROOT)} links {bad}")
notes.append("no roadmap or agent guidance in README or the docs index")

# 6. Windows README template: raw string, no literal tab, every .\ path intact
src = (ROOT / "research/x10.17-relay/cuda/ship_package.py").read_text(encoding="utf-8")
i = src.find('README_WINDOWS = r"""')
if i < 0:
    fails.append("README_WINDOWS is not a raw string")
else:
    body = src[i + len('README_WINDOWS = r"""'):src.index('"""', i + 25)]
    rendered = body  # raw string: escapes are literal
    if "\t" in rendered:
        fails.append("README_WINDOWS contains a literal tab")
    if re.search(r"(?<![\\\w])\.\s*st-(miner|cli)\.exe", rendered):
        fails.append("README_WINDOWS has a mangled .\\tst-* path")
    if rendered.count(".\\tst-swap-miner.exe") < 5 or ".\\tst-cli.exe" not in rendered:
        fails.append("README_WINDOWS executable-prefix paths missing")
notes.append("Windows README template renders .\\tst-swap-miner.exe correctly")

print("\n".join("ok   " + n for n in notes))
if fails:
    print("\n".join("FAIL " + x for x in fails))
    sys.exit(1)
print("PASS")
