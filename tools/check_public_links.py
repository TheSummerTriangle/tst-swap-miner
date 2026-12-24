#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Validate public documentation links and release references.

Checks every Markdown file for broken relative links and anchors, verifies that
public release URLs use the current tag declared in README.md, checks required
download, provenance and companion-product links, and with --online verifies
the GitHub release tag and assets. Standard library only; no build or GPU use.

Usage:
    python3 -I tools/check_public_links.py [--online]
"""
from __future__ import annotations

import argparse
import json
import os
import pathlib
import re
import sys
import urllib.error
import urllib.parse
import urllib.request

ROOT = pathlib.Path(__file__).resolve().parents[1]
REPO = "TheSummerTriangle/tst-swap-miner"
COMPANION = "https://github.com/TheSummerTriangle/tst-swap-micropool"
PRODUCT = "TST Swap Miner"
RELEASE_BASE = f"https://github.com/{REPO}/releases"
ASSETS = {
    "Linux package": "tst-swap-miner-linux-x86_64.tar.zst",
    "Windows package": "tst-swap-miner-win64.zip",
    "checksums": "SHA256SUMS",
    "provenance archive": "tst-swap-miner-provenance.zip",
    "corresponding source": "tst-miner-corresponding-source.tar.zst",
}
HISTORICAL_PREFIXES = ("docs/archive/", "docs/receipts/", "research/")

INLINE_LINK = re.compile(r"!?\[[^\]]*\]\(([^)\s]+)(?:\s+\"[^\"]*\")?\)")
HTML_LINK = re.compile(r'(?:href|src)="([^"]+)"')
HEADING = re.compile(r"^(#{1,6})\s+(.*?)\s*#*\s*$")


def slugify(text: str) -> str:
    text = re.sub(r"[`*_]", "", text.strip().lower())
    text = re.sub(r"<[^>]+>", "", text)
    text = re.sub(r"[^\w\- ]", "", text, flags=re.U)
    return text.replace(" ", "-")


def headings(path: pathlib.Path) -> set[str]:
    found: set[str] = set()
    counts: dict[str, int] = {}
    in_code = False
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        if line.strip().startswith("```"):
            in_code = not in_code
            continue
        if in_code:
            continue
        match = HEADING.match(line)
        if not match:
            continue
        base = slugify(match.group(2))
        if base in counts:
            counts[base] += 1
            found.add(f"{base}-{counts[base]}")
        else:
            counts[base] = 0
            found.add(base)
    return found


def strip_code(text: str) -> str:
    text = re.sub(r"```.*?```", "", text, flags=re.S)
    return re.sub(r"`[^`]*`", "", text)


def extract_links(text: str) -> list[str]:
    text = strip_code(text)
    links = [m.group(1) for m in INLINE_LINK.finditer(text)]
    links.extend(m.group(1) for m in HTML_LINK.finditer(text))
    return links


def github_api(url: str) -> dict:
    headers = {
        "Accept": "application/vnd.github+json",
        "User-Agent": "tst-public-link-check",
    }
    token = os.environ.get("GITHUB_TOKEN") or os.environ.get("GH_TOKEN")
    if token:
        headers["Authorization"] = f"Bearer {token}"
    request = urllib.request.Request(url, headers=headers)
    with urllib.request.urlopen(request, timeout=30) as response:
        return json.load(response)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--online",
        action="store_true",
        help="verify the release tag and assets through the GitHub API",
    )
    args = parser.parse_args()

    fails: list[str] = []
    notes: list[str] = []
    md_files = sorted(
        path for path in ROOT.rglob("*.md") if ".git" not in path.parts
    )
    heading_cache: dict[pathlib.Path, set[str]] = {}

    def anchors(path: pathlib.Path) -> set[str]:
        if path not in heading_cache:
            heading_cache[path] = headings(path)
        return heading_cache[path]

    link_count = 0
    release_tags: set[str] = set()
    referenced_assets: set[str] = set()

    for path in md_files:
        rel = path.relative_to(ROOT).as_posix()
        text = path.read_text(encoding="utf-8", errors="replace")
        for link in extract_links(text):
            if link.startswith(("mailto:", "tel:")):
                continue
            if link.startswith("#"):
                link_count += 1
                if link[1:] and link[1:] not in anchors(path):
                    fails.append(f"{rel}: missing anchor {link}")
                continue
            if link.startswith(("http://", "https://")):
                parsed = urllib.parse.urlparse(link)
                prefix = f"/{REPO}/"
                raw_prefix = f"/{REPO}/main/"
                if parsed.netloc == "github.com" and parsed.path.startswith(prefix):
                    rest = parsed.path[len(prefix):]
                    if rest.startswith("blob/main/") or rest.startswith("tree/main/"):
                        target = rest.split("/", 2)[2]
                        local = ROOT / urllib.parse.unquote(target)
                        if not local.exists():
                            fails.append(f"{rel}: missing GitHub path {link}")
                        elif parsed.fragment and local.suffix == ".md":
                            if parsed.fragment not in anchors(local):
                                fails.append(f"{rel}: missing anchor {link}")
                    elif rest.startswith("releases/tag/"):
                        release_tags.add(rest.split("/", 2)[2])
                    elif rest.startswith("releases/download/"):
                        parts = rest.split("/")
                        if len(parts) >= 4:
                            release_tags.add(parts[2])
                            referenced_assets.add(parts[3])
                elif (
                    parsed.netloc == "raw.githubusercontent.com"
                    and parsed.path.startswith(raw_prefix)
                ):
                    target = parsed.path[len(raw_prefix):]
                    if not (ROOT / urllib.parse.unquote(target)).exists():
                        fails.append(f"{rel}: missing raw path {link}")
                if "releases/latest/download" in link and not rel.startswith(
                    HISTORICAL_PREFIXES
                ):
                    fails.append(f"{rel}: unversioned latest release-asset link")
                continue
            link_count += 1
            target, _, fragment = link.partition("#")
            target = urllib.parse.unquote(target)
            destination = (
                (path.parent / target).resolve() if target else path
            )
            if not destination.exists():
                fails.append(f"{rel}: missing target {link}")
            elif fragment and destination.suffix == ".md":
                if fragment not in anchors(destination):
                    fails.append(f"{rel}: missing anchor {link}")

    notes.append(f"{link_count} local links and anchors checked in {len(md_files)} Markdown files")

    readme_path = ROOT / "README.md"
    readme = readme_path.read_text(encoding="utf-8")
    readme_tags = set(
        re.findall(
            re.escape(RELEASE_BASE) + r"/tag/([A-Za-z0-9._-]+)", readme
        )
    )
    if len(readme_tags) != 1:
        fails.append(
            f"README.md must declare exactly one current release tag (found {sorted(readme_tags)})"
        )
    current_tag = next(iter(readme_tags)) if len(readme_tags) == 1 else ""
    if current_tag:
        for label, asset in ASSETS.items():
            url = f"{RELEASE_BASE}/download/{current_tag}/{asset}"
            if url not in readme:
                fails.append(f"README.md missing {label} link: {url}")
        if COMPANION not in readme:
            fails.append("README.md missing companion-product link")
        for guide in ("docs/INSTALLATION.md", "docs/QUICK-START.md"):
            if guide not in readme:
                fails.append(f"README.md missing {guide} link")
        notes.append(f"current release tag from README.md: {current_tag}")

        for path in md_files:
            rel = path.relative_to(ROOT).as_posix()
            if rel.startswith(HISTORICAL_PREFIXES):
                continue
            text = path.read_text(encoding="utf-8", errors="replace")
            for tag in re.findall(
                re.escape(RELEASE_BASE) + r"/(?:tag|download)/([A-Za-z0-9._-]+)",
                text,
            ):
                if tag != current_tag:
                    fails.append(f"{rel}: outdated release tag {tag} (current {current_tag})")
            for asset in re.findall(
                re.escape(RELEASE_BASE)
                + r"/download/"
                + re.escape(current_tag)
                + r"/([A-Za-z0-9._-]+)",
                text,
            ):
                referenced_assets.add(asset)

        if args.online:
            api_url = f"https://api.github.com/repos/{REPO}/releases/tags/{current_tag}"
            try:
                release = github_api(api_url)
            except urllib.error.HTTPError as error:
                fails.append(f"GitHub release {current_tag} not found: HTTP {error.code}")
            except (urllib.error.URLError, TimeoutError) as error:
                fails.append(f"GitHub release check failed: {error}")
            else:
                if release.get("tag_name") != current_tag:
                    fails.append(
                        f"GitHub release tag mismatch: {release.get('tag_name')} != {current_tag}"
                    )
                if release.get("draft"):
                    fails.append(f"GitHub release {current_tag} is still a draft")
                expected_prerelease = bool(re.search(r"-(early-access|alpha|beta|rc)", current_tag))
                if bool(release.get("prerelease")) != expected_prerelease:
                    fails.append(
                        f"GitHub release {current_tag} prerelease={release.get('prerelease')}, "
                        f"expected {expected_prerelease}"
                    )
                assets = {asset["name"] for asset in release.get("assets", [])}
                for label, asset in ASSETS.items():
                    if asset not in assets:
                        fails.append(f"GitHub release {current_tag} missing {label}: {asset}")
                for asset in sorted(referenced_assets):
                    if asset not in assets:
                        fails.append(
                            f"GitHub release {current_tag} missing referenced asset: {asset}"
                        )
                notes.append(
                    f"GitHub release {current_tag} verified with {len(assets)} assets"
                )

    print(f"{PRODUCT} public link check")
    for note in notes:
        print(f"ok   {note}")
    if fails:
        for fail in fails:
            print(f"FAIL {fail}")
        return 1
    print("PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
