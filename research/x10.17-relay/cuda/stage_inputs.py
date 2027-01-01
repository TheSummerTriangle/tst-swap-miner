#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Deterministic staging of public build inputs for DIST-001.

The TARI.Miner kernel base is third-party GPL-2.0-or-later / GPL-3.0-or-later
source. It is not copied whole into this repository. Instead, the pinned
upstream files are fetched from an immutable commit, every upstream file is
verified by SHA-256, and the recorded TST diffs are applied and verified against
the qualified derived hashes.

The Windows workspace base is the file selection of tst-miner commit
3545e39f43aa70b43258925b6c6ef57bb6705dae with Git's CRLF checkout convention applied.
It is staged from the vendored workspace-base/ snapshot when present, checked against
workspace-lock.json, and otherwise reconstructed from that commit through git archive. The two pinned
files are verified by SHA-256 before the V2-limit patch files are overlaid.
"""
import argparse
import contextlib
import hashlib
import io
import json
import os
import re
import shutil
import subprocess
import sys
sys.dont_write_bytecode = True
import tarfile
import tempfile
import urllib.request
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_DEFAULT = HERE.parents[2]
RP047_DEFAULT = REPO_DEFAULT / "research/x10.17-relay/rp047"
TARI_META_DEFAULT = REPO_DEFAULT / "third_party/tari-miner/UPSTREAM.json"
TARI_PATCH_DIR = REPO_DEFAULT / "third_party/tari-miner/patches"
WS_COMMIT = "3545e39f43aa70b43258925b6c6ef57bb6705dae"
# Verified snapshot of the files selected from WS_COMMIT, for repositories that lack that commit.
WS_SNAPSHOT = HERE / "workspace-base"
WS_BASE_PINS = {
    "src/cuda/solver.cpp": "07b141e9c013480c2408a60a070db59c48e70f63cb11c6c087352fb7b968a2c9",
    "include/tst/solver.hpp": "300e4101a42347799d1aa2558600a9ce54374f2b0cdb5b42646b8db052e714d2",
}
WS_V2_FILES = {
    "src/cuda/solver.cpp": "research/x10.17-relay/v2/solver.v2limit.cpp",
    "include/tst/solution_limit.hpp": "research/x10.17-relay/v2/solution_limit.hpp",
}
WS_V2_PINS = {
    "src/cuda/solver.cpp": "6043494b0ee3f52ada3cb51c71521642e94f0ba6ad8bb6578dce8952ad8d1df3",
    "include/tst/solution_limit.hpp": "6008d2030d01edad20da306c407ae5f649887aa0d9df6f009b08c36042a2bdd2",
}
HOST_POSIX = os.name == "posix"
RP047_FILES = {
    "build/CMakeLists.rp047.txt": "e9950df630a7ff939baa815a9a1167bccc19aabd4b048db413d3e3a65a09b275",
    "source/rp042_trc_schedule.h": "0b001cb6ca7a8cbacdb40b3f861b5b7a2dc11851796c1b17672ef4e5d5821eac",
    "source/rp042_seeda_kernel.orig.cu": "1258a0e80f9ab9d1a9f6c7f6cc7d21600f8e2533df5010a3de96c8b8e6414def",
    "source/rp044_seeda_tu.cu": "748e3e4b20a3b167bfe9f63f00c53e7c4ac8c7fdded0ee268a946f6dcff61d95",
    "source/rp044_seeda_checked_tu.cu": "f03cf26853f05555dff8c4ff47fe6d04df4dd924795f3805638dea10ed4b5b88",
    "source/rp043_msvc_compat.h": "c362991042215c6669b66fbd1a8d998caf6fa19b1100129681e1eb5f88f5bf3f",
    "source/x10_cycle_search.padfix.h": "6dececef8f1331fb6286384f29ebcf438a68265aca818929dc720e859d3425b5",
}

WS_INCLUDED_FILES = {"CMakeLists.txt", "LICENSE"}
WS_INCLUDED_PREFIXES = ("cmake/", "src/", "include/", "third_party/")
WS_LOCK_DEFAULT = HERE / "workspace-lock.json"


def sha_bytes(data):
    return hashlib.sha256(data).hexdigest()


def sha_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def verify_files(root, pins):
    record = {}
    ok = True
    for rel, expected in sorted(pins.items()):
        path = root / rel
        got = sha_file(path) if path.is_file() else None
        record[rel] = {"sha256": got, "expected": expected, "ok": got == expected}
        ok &= got == expected
    return ok, record


def apply_unified_patch(data, patch_text):
    """Apply one file's unified diff strictly (no fuzz/offset acceptance)."""
    original = data.decode("utf-8").splitlines(keepends=True)
    patch_lines = patch_text.splitlines()
    output = []
    index = 0
    pos = 0
    saw_hunk = False
    while index < len(patch_lines):
        line = patch_lines[index]
        if not line.startswith("@@"):
            index += 1
            continue
        saw_hunk = True
        match = re.match(r"@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@", line)
        if not match:
            raise ValueError("malformed hunk header: %r" % line)
        old_start = int(match.group(1))
        old_count = int(match.group(2)) if match.group(2) is not None else 1
        new_count = int(match.group(4)) if match.group(4) is not None else 1
        target = old_start - 1
        if target < pos or target > len(original):
            raise ValueError("hunk start outside source")
        output.extend(original[pos:target])
        pos = target
        index += 1
        consumed_old = 0
        produced_new = 0
        while index < len(patch_lines) and not patch_lines[index].startswith("@@"):
            item = patch_lines[index]
            if item.startswith("\\"):
                index += 1
                continue
            if item == "":
                # A context line containing nothing is written as a single space.
                raise ValueError("empty patch line inside hunk")
            tag = item[0]
            body = item[1:] + "\n"
            if tag == " ":
                if pos >= len(original) or original[pos].rstrip("\n") != body.rstrip("\n"):
                    raise ValueError("context mismatch at source line %d" % (pos + 1))
                output.append(original[pos])
                pos += 1
                consumed_old += 1
                produced_new += 1
            elif tag == "-":
                if pos >= len(original) or original[pos].rstrip("\n") != body.rstrip("\n"):
                    raise ValueError("removal mismatch at source line %d" % (pos + 1))
                pos += 1
                consumed_old += 1
            elif tag == "+":
                output.append(body)
                produced_new += 1
            else:
                raise ValueError("unsupported patch line: %r" % item[:40])
            index += 1
        if consumed_old != old_count or produced_new != new_count:
            raise ValueError("hunk line count mismatch: expected -%d +%d, got -%d +%d"
                             % (old_count, new_count, consumed_old, produced_new))
    if not saw_hunk:
        raise ValueError("patch has no hunks")
    output.extend(original[pos:])
    return "".join(output).encode("utf-8")


def load_tari_meta(meta_path=TARI_META_DEFAULT):
    meta = json.loads(Path(meta_path).read_text(encoding="utf-8"))
    files = {}
    for item in meta["files"]:
        rel = item["path"]
        if rel.startswith("/") or ".." in Path(rel).parts:
            raise ValueError("unsafe upstream path: %r" % rel)
        files[rel] = {"bytes": item["bytes"], "sha256": item["sha256"]}
    patches = {}
    for item in meta["patches"]:
        patches[item["file"]] = item
    return meta, files, patches


def _cache_file(cache_dir, rel):
    if cache_dir is None:
        return None
    return Path(cache_dir) / rel


def _read_upstream(raw_base, rel, expected, cache_dir, upstream_dir, timeout=60):
    if upstream_dir is not None:
        path = Path(upstream_dir) / rel
        data = path.read_bytes()
        if sha_bytes(data) != expected:
            raise ValueError("upstream file hash mismatch: %s" % rel)
        return data
    cache_path = _cache_file(cache_dir, rel)
    if cache_path is not None and cache_path.is_file():
        data = cache_path.read_bytes()
        if sha_bytes(data) == expected:
            return data
    url = raw_base + rel
    request = urllib.request.Request(url, headers={"User-Agent": "tst-miner-dist-inputs"})
    with urllib.request.urlopen(request, timeout=timeout) as response:
        data = response.read()
    got = sha_bytes(data)
    if got != expected:
        raise ValueError("downloaded upstream file hash mismatch: %s got %s expected %s"
                         % (rel, got, expected))
    if cache_path is not None:
        cache_path.parent.mkdir(parents=True, exist_ok=True)
        temp = cache_path.with_suffix(cache_path.suffix + ".tmp")
        temp.write_bytes(data)
        temp.replace(cache_path)
    return data


def stage_tari(dest, meta_path=TARI_META_DEFAULT, patch_dir=TARI_PATCH_DIR,
               cache_dir=None, upstream_dir=None):
    """Fetch, verify and patch the pinned TARI kernel base into *dest*."""
    meta, files, patches = load_tari_meta(meta_path)
    dest = Path(dest)
    if dest.exists():
        shutil.rmtree(dest)
    dest.mkdir(parents=True)
    raw_base = meta["upstream"]["raw_base"]
    record = {"upstream_commit": meta["upstream"]["commit"],
              "upstream": {}, "patches": {}, "derived": {}}
    for rel, spec in sorted(files.items()):
        data = _read_upstream(raw_base, rel, spec["sha256"], cache_dir, upstream_dir)
        if len(data) != spec["bytes"]:
            raise ValueError("upstream file length mismatch: %s" % rel)
        path = dest / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        record["upstream"][rel] = {"sha256": sha_bytes(data), "bytes": len(data), "ok": True}
    for name, item in sorted(patches.items()):
        patch_path = Path(patch_dir) / name
        patch_data = patch_path.read_bytes()
        got_patch = sha_bytes(patch_data)
        if got_patch != item["sha256"]:
            raise ValueError("patch hash mismatch: %s got %s" % (name, got_patch))
        target = item["target"]
        if target not in files:
            raise ValueError("patch target is not an upstream file: %s" % target)
        source = (dest / target).read_bytes()
        result = apply_unified_patch(source, patch_data.decode("utf-8"))
        if sha_bytes(result) != item["result_sha256"] or len(result) != item["result_bytes"]:
            raise ValueError("patched result mismatch: %s got %s (%d bytes)"
                             % (target, sha_bytes(result), len(result)))
        (dest / target).write_bytes(result)
        record["patches"][name] = {"sha256": got_patch, "target": target, "ok": True}
        record["derived"][target] = {"sha256": sha_bytes(result), "bytes": len(result),
                                     "source": "upstream+patch", "ok": True}
    return record


def _inventory_digest(records):
    lines = []
    for path in sorted(records):
        rec = records[path]
        lines.append("%s\t%04o\t%s\t%d\n" % (path, rec["mode"], rec["sha256"], rec["bytes"]))
    return sha_bytes("".join(lines).encode("utf-8"))


def _workspace_selected(name):
    return name in WS_INCLUDED_FILES or any(name.startswith(prefix) for prefix in WS_INCLUDED_PREFIXES)


def _copy_workspace_snapshot(dest):
    """Copy the vendored base into dest, checking every file against the pinned lock."""
    lock = json.loads((WS_LOCK_DEFAULT).read_text(encoding="utf-8"))
    expected = lock["base_files"]
    present = sorted(p.relative_to(WS_SNAPSHOT).as_posix() for p in WS_SNAPSHOT.rglob("*") if p.is_file())
    if present != sorted(expected):
        raise ValueError("workspace snapshot file set differs from the pinned lock")
    for rel, record in expected.items():
        data = (WS_SNAPSHOT / rel).read_bytes()
        if hashlib.sha256(data).hexdigest() != record["sha256"] or len(data) != record["bytes"]:
            raise ValueError("workspace snapshot file differs from the pinned lock: %s" % rel)
        path = dest / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        os.chmod(path, record["mode"])


def _materialize_workspace(dest, repo, commit, overlay_v2):
    repo = Path(repo)
    dest = Path(dest)
    if dest.exists():
        shutil.rmtree(dest)
    dest.mkdir(parents=True)
    if commit == WS_COMMIT and WS_SNAPSHOT.is_dir() and WS_LOCK_DEFAULT.is_file():
        # Prefer the pinned, sanitized workspace snapshot so public and private
        # clones stage byte-identical build inputs even when the historical
        # commit is present with different documentation bytes.
        _copy_workspace_snapshot(dest)
        archive = None
    else:
        archive = subprocess.run(
            ["git", "-C", str(repo), "archive", "--format=tar", commit],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        if archive.returncode:
            raise RuntimeError("git archive failed: " + archive.stderr.decode(errors="replace"))
    selected = []
    tar_stream = io.BytesIO(archive.stdout) if archive is not None else None
    with (tarfile.open(fileobj=tar_stream, mode="r:") if tar_stream is not None
          else contextlib.nullcontext()) as tar:
        if tar is None:
            tar_members = []
        else:
            tar_members = tar.getmembers()
        for member in tar_members:
            name = member.name
            if name.startswith("/") or ".." in Path(name).parts:
                raise ValueError("unsafe workspace archive member: %s" % name)
            if member.issym() or member.islnk():
                raise ValueError("unexpected link in workspace archive: %s" % name)
            if member.isdir():
                continue
            if not member.isfile():
                raise ValueError("unexpected member type in workspace archive: %s" % name)
            if not _workspace_selected(name):
                continue
            path = dest / name
            path.parent.mkdir(parents=True, exist_ok=True)
            data = tar.extractfile(member).read()
            if b"\x00" not in data[:8192]:
                data = _normalize_crlf(data)
            path.write_bytes(data)
            if member.mode & ~0o777:
                raise ValueError("reserved permission metadata in workspace archive: %s" % name)
            os.chmod(path, member.mode or 0o644)
            selected.append(name)
    ok, base_record = verify_files(dest, WS_BASE_PINS)
    if not ok:
        raise ValueError("workspace base pin mismatch: %s" % base_record)
    if overlay_v2:
        for target, source in WS_V2_FILES.items():
            data = (repo / source).read_bytes()
            path = dest / target
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
            os.chmod(path, 0o644)
        ok_v2, v2_record = verify_files(dest, WS_V2_PINS)
        if not ok_v2:
            raise ValueError("workspace V2 pin mismatch: %s" % v2_record)
    records = {}
    for path in sorted(dest.rglob("*")):
        rel = path.relative_to(dest).as_posix()
        if path.is_symlink():
            raise ValueError("unexpected symlink in workspace: %s" % rel)
        if not path.is_file():
            continue
        if not _workspace_selected(rel):
            raise ValueError("unexpected workspace file: %s" % rel)
        records[rel] = {"sha256": sha_file(path), "bytes": path.stat().st_size,
                        "mode": path.stat().st_mode & 0o777}
    return records, base_record, (v2_record if overlay_v2 else None)


def generate_workspace_lock(repo=REPO_DEFAULT, commit=WS_COMMIT, lock_path=WS_LOCK_DEFAULT):
    repo = Path(repo)
    with tempfile.TemporaryDirectory(prefix="tst-ws-lock-") as temporary:
        work = Path(temporary)
        base_records, _, _ = _materialize_workspace(work / "base", repo, commit, False)
        final_records, _, _ = _materialize_workspace(work / "final", repo, commit, True)
    lock = {
        "schema_version": 1,
        "repository": "TheSummerTriangle/tst-miner",
        "commit": commit,
        "included_files": sorted(WS_INCLUDED_FILES),
        "included_prefixes": list(WS_INCLUDED_PREFIXES),
        "excluded_non_build_paths": [
            "docs/", "tests/", "benchmarks/", "examples/", "apps/", "services/",
            "research/", ".github/", "AGENTS.md", "README.md", "ROADMAP.md",
            ".gitignore", "tools/", "src/README.md",
        ],
        "base_files": base_records,
        "final_files": final_records,
        "base_inventory_sha256": _inventory_digest(base_records),
        "final_inventory_sha256": _inventory_digest(final_records),
        "v2_overlay": {target: {"source": source, "sha256": WS_V2_PINS[target]}
                       for target, source in sorted(WS_V2_FILES.items())},
    }
    Path(lock_path).write_text(json.dumps(lock, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return lock


def load_workspace_lock(lock_path=WS_LOCK_DEFAULT):
    path = Path(lock_path)
    if not path.is_file():
        raise ValueError("missing pinned workspace lock: %s" % path)
    lock = json.loads(path.read_text(encoding="utf-8"))
    if lock.get("commit") != WS_COMMIT:
        raise ValueError("workspace lock commit mismatch")
    return lock


def verify_workspace_tree(root, overlay_v2=True, lock_path=WS_LOCK_DEFAULT):
    root = Path(root)
    lock = load_workspace_lock(lock_path)
    expected = lock["final_files"] if overlay_v2 else lock["base_files"]
    actual = {}
    for path in sorted(root.rglob("*")):
        rel = path.relative_to(root).as_posix()
        if path.is_symlink():
            raise ValueError("unexpected symlink in workspace tree: %s" % rel)
        if path.is_dir():
            continue
        if not path.is_file():
            raise ValueError("unexpected non-regular file in workspace tree: %s" % rel)
        if HOST_POSIX:
            raw_mode = path.stat().st_mode & 0o7777
            if raw_mode & ~0o777:
                raise ValueError("reserved permission metadata in workspace tree: %s (%04o)"
                                 % (rel, raw_mode))
            mode = raw_mode
        else:
            mode = int(expected[rel]["mode"]) if rel in expected else 0o644
            if mode < 0 or mode > 0o777:
                raise ValueError("non-canonical workspace mode metadata: %s" % rel)
        actual[rel] = {"sha256": sha_file(path), "bytes": path.stat().st_size,
                       "mode": mode}
    if set(actual) != set(expected):
        raise ValueError("workspace inventory mismatch: missing=%s unexpected=%s"
                         % (sorted(set(expected) - set(actual)),
                            sorted(set(actual) - set(expected))))
    for rel, want in expected.items():
        got = actual[rel]
        want_mode = want.get("mode")
        if isinstance(want_mode, bool) or not isinstance(want_mode, int) \
                or want_mode < 0 or want_mode > 0o777:
            raise ValueError("non-canonical workspace lock mode metadata: %s" % rel)
        if got["sha256"] != want["sha256"] or got["bytes"] != want["bytes"]:
            raise ValueError("workspace file hash/bytes mismatch: %s" % rel)
        if HOST_POSIX and got["mode"] != want_mode:
            raise ValueError("workspace file mode mismatch: %s got %04o expected %04o"
                             % (rel, got["mode"], want_mode))
    return {"commit": lock["commit"], "files": len(actual),
            "overlay_v2": bool(overlay_v2),
            "inventory_sha256": _inventory_digest(actual), "ok": True}


def verify_tari_tree(root, meta_path=TARI_META_DEFAULT, patch_dir=TARI_PATCH_DIR):
    root = Path(root)
    meta, files, patches = load_tari_meta(meta_path)
    actual = set()
    for path in sorted(root.rglob("*")):
        rel = path.relative_to(root).as_posix()
        if path.is_symlink():
            raise ValueError("unexpected symlink in TARI tree: %s" % rel)
        if path.is_file():
            actual.add(rel)
    if actual != set(files):
        raise ValueError("TARI tree inventory mismatch: missing=%s unexpected=%s"
                         % (sorted(set(files) - actual), sorted(actual - set(files))))
    patched_targets = {item["target"]: item for item in meta["patches"]}
    record = {"upstream_commit": meta["upstream"]["commit"],
              "upstream": {}, "patches": {}, "derived": {}}
    for rel, spec in sorted(files.items()):
        path = root / rel
        data = path.read_bytes()
        got = sha_bytes(data)
        if rel in patched_targets:
            item = patched_targets[rel]
            if got != item["result_sha256"] or len(data) != item["result_bytes"]:
                raise ValueError("derived TARI file mismatch: %s got %s" % (rel, got))
            record["derived"][rel] = {"sha256": got, "bytes": len(data),
                                      "source": "upstream+patch", "ok": True}
        elif got != spec["sha256"] or len(data) != spec["bytes"]:
            raise ValueError("upstream TARI file mismatch: %s got %s" % (rel, got))
        record["upstream"][rel] = {"sha256": spec["sha256"], "bytes": spec["bytes"], "ok": True}
    for name, item in sorted(patches.items()):
        patch_path = Path(patch_dir) / name
        patch_data = patch_path.read_bytes()
        got_patch = sha_bytes(patch_data)
        if got_patch != item["sha256"]:
            raise ValueError("patch hash mismatch: %s got %s" % (name, got_patch))
        record["patches"][name] = {"sha256": got_patch, "target": item["target"], "ok": True}
    return record


def verify_rp047(root=RP047_DEFAULT):
    ok, record = verify_files(Path(root), RP047_FILES)
    if not ok:
        raise ValueError("vendored RP-047 input mismatch")
    return record


def _normalize_crlf(data):
    return data.replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")


def stage_workspace(dest, repo=REPO_DEFAULT, commit=WS_COMMIT, overlay_v2=True,
                    lock_path=WS_LOCK_DEFAULT):
    """Reconstruct the pinned Windows workspace subset and verify its pinned inventory."""
    records, base_record, v2_record = _materialize_workspace(Path(dest), repo, commit, overlay_v2)
    verified = verify_workspace_tree(Path(dest), overlay_v2=overlay_v2, lock_path=lock_path)
    return {"commit": commit, "files": verified["files"],
            "inventory_sha256": verified["inventory_sha256"],
            "base": base_record, "v2_overlay": v2_record, "ok": True}


def _copy_tree_filtered(src, dst):
    def ignore(_directory, names):
        drop = {".git", "build", "out", "build-sentinel", "build-sentinel-sanitize",
                "dist", ".build-inputs", "__pycache__"}
        return [name for name in names if name in drop or name.startswith("build-")]
    shutil.copytree(src, dst, ignore=ignore, symlinks=False)


def stage_plan(repo=REPO_DEFAULT, tari_out=None, workspace_out=None,
               meta_path=TARI_META_DEFAULT, patch_dir=TARI_PATCH_DIR,
               cache_dir=None, upstream_dir=None, workspace_base_only=False):
    repo = Path(repo)
    report = {"rp047": verify_rp047(repo / "research/x10.17-relay/rp047")}
    if tari_out is not None:
        report["tari"] = stage_tari(tari_out, meta_path=meta_path, patch_dir=patch_dir,
                                    cache_dir=cache_dir, upstream_dir=upstream_dir)
    if workspace_out is not None:
        report["workspace"] = stage_workspace(workspace_out, repo=repo,
                                              overlay_v2=not workspace_base_only)
    return report


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, default=REPO_DEFAULT)
    parser.add_argument("--tari-out", type=Path)
    parser.add_argument("--workspace-out", type=Path)
    parser.add_argument("--workspace-base-only", action="store_true",
                        help="stage the workspace base without the V2-limit overlay")
    parser.add_argument("--tari-cache", type=Path,
                        default=Path(os.environ.get("TST_TARI_CACHE_DIR"))
                        if os.environ.get("TST_TARI_CACHE_DIR") else None)
    parser.add_argument("--upstream-dir", type=Path,
                        help="pre-fetched pinned TARI upstream tree for offline staging")
    parser.add_argument("--write-workspace-lock", type=Path,
                        help="write the pinned workspace inventory lock JSON")
    parser.add_argument("--verify-workspace", type=Path,
                        help="verify a workspace snapshot against the pinned lock")
    parser.add_argument("--workspace-overlay-v2", choices=("base", "final"), default="final")
    parser.add_argument("--verify-tari", type=Path,
                        help="verify a staged TARI tree against pinned upstream+patch hashes")
    parser.add_argument("--json-out", type=Path)
    args = parser.parse_args(argv)
    if args.write_workspace_lock:
        lock = generate_workspace_lock(repo=args.repo, lock_path=args.write_workspace_lock)
        print(json.dumps({"lock": str(args.write_workspace_lock),
                          "final_inventory_sha256": lock["final_inventory_sha256"],
                          "base_inventory_sha256": lock["base_inventory_sha256"]},
                         indent=2, sort_keys=True))
        return 0
    if args.verify_workspace:
        result = verify_workspace_tree(args.verify_workspace,
                                       overlay_v2=args.workspace_overlay_v2 == "final")
        print(json.dumps(result, indent=2, sort_keys=True))
        return 0
    if args.verify_tari:
        result = verify_tari_tree(args.verify_tari)
        if args.json_out:
            args.json_out.parent.mkdir(parents=True, exist_ok=True)
            args.json_out.write_text(json.dumps(result, indent=2, sort_keys=True) + "\n")
        print(json.dumps(result, indent=2, sort_keys=True))
        return 0
    report = stage_plan(repo=args.repo, tari_out=args.tari_out,
                        workspace_out=args.workspace_out, cache_dir=args.tari_cache,
                        upstream_dir=args.upstream_dir,
                        workspace_base_only=args.workspace_base_only)
    text = json.dumps(report, indent=2, sort_keys=True) + "\n"
    if args.json_out:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(text, encoding="utf-8")
    print(text, end="")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
