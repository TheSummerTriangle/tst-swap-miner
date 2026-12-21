#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Independent Linux x86_64 release build from a Git clone or from an extracted
# verified corresponding-source archive (no .git, no network source staging).
set -euo pipefail
export PYTHONDONTWRITEBYTECODE=1
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
SOURCE_DATE_EPOCH="${SOURCE_DATE_EPOCH:-1733961600}"
IMAGE="${TST_BUILD_IMAGE:-tst-miner-build:cuda13.5-ubuntu22.04}"
DIST="${TST_RELEASE_DIR:-$ROOT/dist}"
ARCHIVE_ROOT=""
if [ ! -d "$ROOT/.git" ] && [ -f "$ROOT/../MANIFEST.json" ]; then
  ARCHIVE_ROOT="$(cd "$ROOT/.." && pwd)"
fi
if [ -n "$ARCHIVE_ROOT" ]; then
  SOURCE_COMMIT="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["source_commit"])' "$ARCHIVE_ROOT/MANIFEST.json")"
else
  if [ "${TST_ALLOW_DIRTY:-0}" != "1" ] && [ -n "$(git status --porcelain --untracked-files=no)" ]; then
    echo "error: tracked source tree is dirty; commit or set TST_ALLOW_DIRTY=1" >&2
    exit 2
  fi
  SOURCE_COMMIT="$(git rev-parse HEAD)"
fi
if [ -e "$DIST" ]; then
  echo "error: output directory already exists: $DIST" >&2
  echo "       remove it or set TST_RELEASE_DIR to a fresh path" >&2
  exit 2
fi
command -v podman >/dev/null || { echo "error: podman is required" >&2; exit 2; }
command -v python3 >/dev/null || { echo "error: python3 is required" >&2; exit 2; }
command -v zstd >/dev/null || { echo "error: zstd is required" >&2; exit 2; }

WORK="$(mktemp -d "${TMPDIR:-/tmp}/tst-dist-work.XXXXXX")"
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT

if [ -n "$ARCHIVE_ROOT" ]; then
  echo "[1/6] verifying bundled corresponding-source archive inventory"
  python3 "$ROOT/tools/verify-source-archive.py" --extracted-root "$ARCHIVE_ROOT" \
    --json-out "$WORK/source-verify.json" >/dev/null
  TARI_MOUNT="$ARCHIVE_ROOT/third_party-derived/tari-r39d"
  python3 - "$ROOT" "$ARCHIVE_ROOT" "$WORK/inputs.json" <<'PY2'
import importlib.util, json, sys
from pathlib import Path
root, archive, out = Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3])
spec = importlib.util.spec_from_file_location("si", root / "research/x10.17-relay/cuda/stage_inputs.py")
si = importlib.util.module_from_spec(spec); spec.loader.exec_module(si)
lock = json.loads((root / "research/x10.17-relay/cuda/workspace-lock.json").read_text())
base = {p: {"sha256": lock["base_files"][p]["sha256"], "expected": e, "ok": True}
        for p, e in si.WS_BASE_PINS.items()}
v2 = {p: {"sha256": lock["final_files"][p]["sha256"], "expected": e, "ok": True}
      for p, e in si.WS_V2_PINS.items()}
report = {
    "rp047": si.verify_rp047(root / "research/x10.17-relay/rp047"),
    "tari": si.verify_tari_tree(archive / "third_party-derived/tari-r39d",
                                meta_path=root / "third_party/tari-miner/UPSTREAM.json",
                                patch_dir=root / "third_party/tari-miner/patches"),
    "workspace": {"commit": si.WS_COMMIT, "files": len(lock["final_files"]),
                  "inventory_sha256": lock["final_inventory_sha256"],
                  "base": base, "v2_overlay": v2, "ok": True},
}
out.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n")
PY2
else
  echo "[1/6] staging pinned public inputs (TARI upstream + patches, workspace)"
  STAGE_ARGS=(--repo "$ROOT" --tari-out "$WORK/tari-r39d"
              --workspace-out "$WORK/ws-base" --json-out "$WORK/inputs.json")
  [ -n "${TST_TARI_CACHE_DIR:-}" ] && STAGE_ARGS+=(--tari-cache "$TST_TARI_CACHE_DIR")
  [ -n "${TST_TARI_UPSTREAM_DIR:-}" ] && STAGE_ARGS+=(--upstream-dir "$TST_TARI_UPSTREAM_DIR")
  python3 "$ROOT/research/x10.17-relay/cuda/stage_inputs.py" "${STAGE_ARGS[@]}" >/dev/null
  TARI_MOUNT="$WORK/tari-r39d"
fi

echo "[2/6] preparing pinned container image: $IMAGE"
if [ "${TST_SKIP_IMAGE_BUILD:-0}" = "1" ]; then
  podman image inspect "$IMAGE" >/dev/null
else
  podman build -t "$IMAGE" \
    -f "$ROOT/research/x10.17-relay/cuda/linux-build.Containerfile" "$ROOT"
fi

OUT="$WORK/out"
mkdir -p "$OUT"
run_build() {
  local mode="$1" name="$2"
  echo "[3/6] building $name ($mode) in clean container"
  podman run --rm \
    -v "$ROOT:/build/ws:ro" \
    -v "$TARI_MOUNT:/build/inputs/tari-r39d:ro" \
    -v "$OUT:/build/out" \
    -e "SOURCE_DATE_EPOCH=$SOURCE_DATE_EPOCH" \
    -e "TST_BUILD_IMAGE=$IMAGE" \
    "$IMAGE" \
    python3 /build/ws/research/x10.17-relay/cuda/ship_build_linux.py \
      --repo /build/ws \
      --rp047 /build/ws/research/x10.17-relay/rp047 \
      --tari /build/inputs/tari-r39d \
      --ws /build/ws \
      --source-commit "$SOURCE_COMMIT" \
      --out "/build/out/$name" \
      --stage /build/tst-stage \
      --mode "$mode" >"$WORK/$name.log" 2>&1 || {
        cat "$WORK/$name.log" >&2
        return 1
      }
}
run_build track-a reference
run_build pool pool12
run_build mem8-pool pool8

mkdir -p "$DIST"
echo "[4/6] packaging deterministic Linux archive"
podman run --rm \
  -v "$ROOT:/build/ws:ro" \
  -v "$OUT:/build/out:ro" \
  -v "$DIST:/build/dist" \
  -e "SOURCE_DATE_EPOCH=$SOURCE_DATE_EPOCH" \
  -e "TST_BUILD_IMAGE=$IMAGE" \
  "$IMAGE" \
  python3 /build/ws/research/x10.17-relay/cuda/ship_package_linux.py \
    --reference /build/out/reference \
    --pool12 /build/out/pool12 \
    --pool8 /build/out/pool8 \
    --output /build/dist/tst-swap-miner-linux-x86_64.tar.zst \
    >"$WORK/package.log" 2>&1 || { cat "$WORK/package.log" >&2; exit 1; }

echo "[4b/6] verifying recovery and VRAM feature markers in packaged binaries"
python3 "$ROOT/tools/verify-release-features.py" \
  --linux-package "$DIST/tst-swap-miner-linux-x86_64.tar.zst" \
  --json "$DIST/feature-marker-verification.json" >/dev/null

echo "[5/6] verifying qualified CUDA image identities"
podman run --rm \
  -v "$ROOT:/build/ws:ro" \
  -v "$OUT:/build/out:ro" \
  -v "$DIST:/build/dist" \
  "$IMAGE" \
  python3 /build/ws/tools/verify-cuda-identity.py \
    --reference /build/out/reference/track-a/tst_x10_swap \
    --pool12 /build/out/pool12/pool/tst_x10_swap \
    --pool8 /build/out/pool8/mem8-pool/tst_x10_swap \
    --cuobjdump /usr/local/cuda/bin/cuobjdump \
    --qualification /build/ws/research/x10.17-relay/LINUX-QUALIFICATION.json \
    --sass-compare /build/ws/research/x10.17-relay/LINUX-SASS-COMPARE.json \
    --json-out /build/dist/cuda-identity.json >"$WORK/cuda.log" 2>&1 || {
      cat "$WORK/cuda.log" >&2
      exit 1
    }

echo "[6/6] writing corresponding-source archive and checksums"
if [ -n "$ARCHIVE_ROOT" ]; then
  if [ -f "$ARCHIVE_ROOT/tst-miner-corresponding-source.tar.zst" ]; then
    cp "$ARCHIVE_ROOT/tst-miner-corresponding-source.tar.zst" \
       "$DIST/tst-miner-corresponding-source.tar.zst"
  else
    python3 "$ROOT/tools/repack-source-archive.py" \
      --extracted-root "$ARCHIVE_ROOT" \
      --output "$DIST/tst-miner-corresponding-source.tar.zst" >/dev/null
  fi
  cp "$ARCHIVE_ROOT/MANIFEST.json" \
     "$DIST/corresponding-source.manifest.json"
  cp "$WORK/source-verify.json" "$DIST/source-archive-verification.json"
else
  python3 "$ROOT/tools/make_source_archive.py" \
    --repo "$ROOT" \
    --tari "$WORK/tari-r39d" \
    --workspace "$WORK/ws-base" \
    --output "$DIST/tst-miner-corresponding-source.tar.zst" \
    --manifest-output "$DIST/corresponding-source.manifest.json" \
    --source-date-epoch "$SOURCE_DATE_EPOCH" >/dev/null
  python3 "$ROOT/tools/verify-source-archive.py" \
    --archive "$DIST/tst-miner-corresponding-source.tar.zst" \
    --manifest "$DIST/corresponding-source.manifest.json" \
    --json-out "$DIST/source-archive-verification.json" >/dev/null
fi

python3 - "$ROOT" "$DIST" "$OUT" "$WORK" "$SOURCE_DATE_EPOCH" <<'PY'
import hashlib, json, sys
from pathlib import Path
root, dist, out, work, epoch = (Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3]),
                                Path(sys.argv[4]), int(sys.argv[5]))
def sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for c in iter(lambda: f.read(1 << 20), b""):
            h.update(c)
    return h.hexdigest()
ref = json.loads((out / "reference" / "ship-build-linux.json").read_text())
inputs_data = json.loads((work / "inputs.json").read_text())
def build_summary(name):
    data = json.loads((out / name / "ship-build-linux.json").read_text())
    return {
        "mode": data.get("mode"), "tag": data.get("tag"),
        "exe_sha256": data.get("exe", {}).get("sha256"),
        "exe_bytes": data.get("exe", {}).get("bytes"),
        "elf_fatbin": data.get("elf_fatbin"),
        "cuda_images": data.get("cuda_images"),
        "sass_sha256": data.get("sass_sha256"),
    }
package_path = dist / "tst-swap-miner-linux-x86_64.tar.zst"
source_path = dist / "tst-miner-corresponding-source.tar.zst"
source_commit = ref.get("tst_miner_commit")
if source_commit != json.loads((dist / "corresponding-source.manifest.json").read_text()).get("source_commit"):
    raise SystemExit("package/source commit mismatch during receipt")
receipt = {
    "schema_version": 1,
    "campaign": "DIST-001B",
    "product": "TST Swap Miner",
    "version": "2.3.0-early-access",
    "source_commit": source_commit,
    "source_date_epoch": epoch,
    "source_archive_build": not (Path(root) / ".git").is_dir(),
    "base_image": ref.get("base_image"),
    "containerfile_sha256": ref.get("containerfile_sha256"),
    "toolchain": ref.get("toolchain"),
    "input_provenance": inputs_data,
    "builds": {name: build_summary(name) for name in ("reference", "pool12", "pool8")},
    "package": {"file": package_path.name, "sha256": sha(package_path),
                "bytes": package_path.stat().st_size},
    "corresponding_source": {"file": source_path.name, "sha256": sha(source_path),
                             "bytes": source_path.stat().st_size},
    "qualification_boundary": {
        "Linux CPU/package verification": "see dist verification",
        "native Windows build/runtime": "NOT RUN",
        "physical RTX 30/40/50 Linux/Windows": "NOT RUN / BLOCKED",
        "public pool and endurance": "NOT RUN / BLOCKED",
    },
}
(dist / "build-receipt.json").write_text(json.dumps(receipt, indent=2, sort_keys=True) + "\n")
files = sorted(p.name for p in dist.iterdir() if p.is_file() and p.name != "SHA256SUMS")
(dist / "SHA256SUMS").write_text(
    "".join("%s  %s\n" % (sha(dist / name), name) for name in files))
PY

echo "release outputs:"
ls -l "$DIST"
echo "SHA256SUMS:"
cat "$DIST/SHA256SUMS"
