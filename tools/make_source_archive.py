#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build the deterministic complete corresponding-source archive.

The archive contains:
  * tst-miner/              committed source at the release commit (from git archive HEAD)
  * third_party-derived/    pinned TARI.Miner upstream tree with TST patches applied
  * workspace/rp023-base/   pinned public workspace source snapshot (locked inventory)
  * MANIFEST.json + SHA256SUMS (self-excluding metadata)

Private historical documentation is excluded or sanitized for the public export;
required source and license/notice files are never removed or rewritten.
"""
import argparse
import hashlib
import importlib.util
import io
import json
import subprocess
import sys
sys.dont_write_bytecode = True
import tarfile
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_DEFAULT = HERE.parents[0]
sys.path.insert(0, str(HERE))
import distribution_archive as da  # noqa: E402
import privacy_export  # noqa: E402

STAGE_INPUTS = (HERE.parents[0] / "research/x10.17-relay/cuda/stage_inputs.py")
SHIP_BUILD = (HERE.parents[0] / "research/x10.17-relay/cuda/ship_build.py")
EXCLUDED_REPO_PREFIXES = ("docs/receipts/",)
EXCLUDED_REPO_FILES = {"docs/PRODUCTION-HANDOFF.md"}
ARCHIVED_INVENTORY = "tst-miner/docs/build-input-inventory.json"


def reconcile_archived_inventory(inventory_bytes, entries, original_lookup):
    """Make the archived build-input inventory describe the public archive.

    Repository provenance (original hashes/bytes) is retained in
    ``repo_sha256``/``repo_bytes``; ``sha256``/``bytes`` describe the bytes that
    actually exist in this archive. Excluded files keep their repository
    provenance and are marked ``archive_export=excluded``.
    """
    document = json.loads(inventory_bytes.decode("utf-8"))
    for entry in document.get("inputs", []):
        for record in entry.get("files", []):
            repo_path = record.get("repo_path")
            if not repo_path:
                continue
            original = original_lookup(repo_path)
            if original is None and record.get("archive_export") == "excluded":
                continue   # evidence kept only in the original development repository
            if original is None:
                raise SystemExit("build-input inventory references missing repository file: %s"
                                 % repo_path)
            original_sha = da.sha_bytes(original)
            arc = "tst-miner/" + repo_path
            if arc in entries:
                archived = entries[arc]
                if archived == original:
                    for key in ("repo_sha256", "repo_bytes", "archive_export"):
                        record.pop(key, None)
                    record["sha256"] = original_sha
                    record["bytes"] = len(original)
                else:
                    record["repo_sha256"] = original_sha
                    record["repo_bytes"] = len(original)
                    record["sha256"] = da.sha_bytes(archived)
                    record["bytes"] = len(archived)
                    record["archive_export"] = "sanitized"
            else:
                record["repo_sha256"] = original_sha
                record["repo_bytes"] = len(original)
                record["sha256"] = original_sha
                record["bytes"] = len(original)
                record["archive_export"] = "excluded"
    return (json.dumps(document, indent=2, ensure_ascii=False) + "\n").encode("utf-8")


def load_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def role_for(name):
    lower = name.lower()
    base = Path(lower).name
    if base.startswith("license") or "notice" in base or base == "license.txt":
        return "license-notice"
    if lower.endswith(".patch"):
        return "patch"
    if ("containerfile" in base or base.startswith("cmakelists")
            or lower.endswith(".cmake")
            or (lower.endswith(".txt") and "requirements" in lower)
            or base.endswith(".sh") or base.endswith(".ps1")):
        return "build-configuration"
    if lower.endswith(".md") or lower.endswith(".html") or lower.endswith(".txt"):
        return "documentation"
    if "/tests/" in "/" + lower or lower.startswith("tst-miner/tests/"):
        return "test"
    if base in ("manifest.json", "sha256sums"):
        return "manifest"
    if lower.endswith((".c", ".cc", ".cpp", ".cu", ".cuh", ".h", ".hpp", ".inc", ".py")):
        return "source-or-script"
    return "configuration-or-data"


def license_for(name):
    lower = name.lower()
    if "/third_party/yyjson/" in lower or lower.endswith("/yyjson.c") or lower.endswith("/yyjson.h"):
        return "MIT"
    if "/third_party/swap-c29/" in lower and "blake2" in Path(lower).name:
        return "CC0-1.0"
    if "/third_party/swap-c29/" in lower:
        return "Swap BSD-style (per third_party/licenses/Swap-BSD.txt)"
    if "third_party-derived/tari-r39d/third_party/cuckoo/src/crypto/blake2" in lower:
        return "CC0-1.0"
    if "third_party-derived/tari-r39d/third_party/cuckoo/" in lower:
        return "GPL-2.0-or-later (Tromp/cuckoo alternative)"
    if "third_party-derived/tari-r39d/third_party/cuckoo/license.txt" in lower:
        return "GPL-2.0-or-later / FAIR MINING notice text"
    if "third_party-derived/tari-r39d/" in lower and Path(lower).name in ("mean_c29.cu", "graph.hpp", "compress.hpp"):
        return "GPL-2.0-or-later (Tromp/Vadura derivation)"
    if "third_party-derived/tari-r39d/" in lower and Path(lower).name in ("license", "third_party_notices.md"):
        return "GPL-3.0-or-later text / notices"
    if "third_party-derived/tari-r39d/" in lower:
        return "GPL-3.0-or-later (TARI.Miner root) / inherited GPL-2.0-or-later"
    if lower.startswith("tst-miner/research/x10.17-relay/rp047/source/"):
        if lower.endswith("rp044_seeda_tu.cu"):
            return "GPL-3.0-or-later (TST original)"
        return "GPL-2.0-or-later (TST original derivation)"
    if lower.startswith("tst-miner/third_party/tari-miner/patches/"):
        return "GPL-2.0-or-later diff against pinned TARI/Tromp source"
    if lower.startswith("tst-miner/third_party/licenses/"):
        return "license text"
    if (lower.startswith("tst-miner/src/cuda/")
            or lower.endswith("/cpu_reference.cpp")
            or lower.startswith("tst-miner/include/tst/detail/cuda_algorithm")):
        return "GPL-2.0-or-later / GPL-3.0-or-later (Tromp-derived or TST original)"
    return "GPL-3.0-or-later"


def origin_for(name, commit, tari_commit, ws_commit, modified_tari, v2_overlay, sanitized_docs):
    if name.startswith("tst-miner/"):
        origin = "tst-miner@%s" % commit
        if name in sanitized_docs:
            origin += " (sanitized public documentation export)"
        return origin
    if name.startswith("third_party-derived/tari-r39d/"):
        rel = name.split("third_party-derived/tari-r39d/", 1)[1]
        base = "ket4min-susan/TARI.Miner@%s" % tari_commit
        return base + (" + TST patch" if rel in modified_tari else "")
    if name.startswith("workspace/rp023-base/"):
        rel = name.split("workspace/rp023-base/", 1)[1]
        base = "tst-miner@%s (pinned public workspace, CRLF checkout)" % ws_commit
        return base + (" + V2-limit overlay" if rel in v2_overlay else "")
    return "generated metadata"


def _mode_int(mode):
    return int(mode, 8) if isinstance(mode, str) else int(mode)


def workspace_inventory_digest(records):
    lines = []
    for rel in sorted(records):
        rec = records[rel]
        lines.append("%s\t%04o\t%s\t%d\n"
                     % (rel, _mode_int(rec["mode"]), rec["sha256"], rec["bytes"]))
    return da.sha_bytes("".join(lines).encode("utf-8"))


def tree_inventory_digest(metadata, prefix):
    lines = []
    for name in sorted(metadata):
        if not name.startswith(prefix):
            continue
        rec = metadata[name]
        lines.append("%s\t%04o\t%s\t%d\n"
                     % (name, _mode_int(rec["mode"]), rec["sha256"], rec["bytes"]))
    return da.sha_bytes("".join(lines).encode("utf-8"))


def file_list(prefixes):
    result = []
    for prefix in prefixes:
        if isinstance(prefix, str):
            result.append(prefix)
        else:
            result.extend(prefix)
    return result


def build_coverage(stage_inputs, meta, lock, commit, ws_commit, tari_commit):
    ship = load_module("tst_ship_build_for_coverage", SHIP_BUILD)
    rp047 = [f"tst-miner/research/x10.17-relay/rp047/{p}"
             for p in sorted(stage_inputs.RP047_FILES)]
    tari = [f"third_party-derived/tari-r39d/{item['path']}" for item in meta["files"]]
    workspace = [f"workspace/rp023-base/{p}" for p in sorted(lock["final_files"])]
    v2 = [f"tst-miner/{p}" for p in sorted(stage_inputs.WS_V2_FILES.values())]
    recipes = [
        "tst-miner/CMakeLists.txt",
        "tst-miner/cmake/EmbedPtx.cmake",
        "tst-miner/research/x10.17-relay/cuda/ship_build.py",
        "tst-miner/research/x10.17-relay/cuda/ship_build_linux.py",
        "tst-miner/research/x10.17-relay/cuda/ship_package.py",
        "tst-miner/research/x10.17-relay/cuda/ship_package_linux.py",
        "tst-miner/research/x10.17-relay/cuda/stage_inputs.py",
        "tst-miner/research/x10.17-relay/cuda/linux-build.Containerfile",
        "tst-miner/research/x10.17-relay/cuda/workspace-lock.json",
        "tst-miner/research/x10.17-relay/check_alias_gating.py",
        "tst-miner/research/x10.17-relay/reference/dship2/swap_sm86.relay.cu",
        "tst-miner/research/x10.17-relay/reference/dship2/mean_c29.relay.cu",
        "tst-miner/research/x10.17-relay/reference/track-a/swap_sm86.relay.cu",
        "tst-miner/research/x10.17-relay/reference/track-a/mean_c29.relay.cu",
        "tst-miner/research/x10.17-relay/reference/track-a/tail_pipeline.hpp",
        "tst-miner/tools/build-release.sh",
        "tst-miner/tools/build-release.ps1",
        "tst-miner/tools/verify-release.py",
        "tst-miner/tools/verify-cuda-identity.py",
        "tst-miner/tools/verify-source-archive.py",
        "tst-miner/tools/make_source_archive.py",
        "tst-miner/tools/repack-source-archive.py",
        "tst-miner/tools/distribution_archive.py",
        "tst-miner/tools/privacy_export.py",
    ]
    relay_common = [
        "tst-miner/research/x10.17-relay/cuda/alias_rules.h",
        "tst-miner/research/x10.17-relay/cuda/alias_trim.cuh",
        "tst-miner/research/x10.17-relay/cuda/alias_finisher.hpp",
        "tst-miner/research/x10.17-relay/cuda/mean_c29.relay.cu",
        "tst-miner/research/x10.17-relay/cuda/swap_sm86.relay.cu",
        "tst-miner/research/x10.17-relay/tail_pipeline.hpp",
        "tst-miner/research/x10.17-relay/cuda/selftest_fixtures.hpp",
    ]
    pool_inputs = ["tst-miner/" + p for p in ship.POOL_REPO_INPUTS]
    pool_extra = [
        "tst-miner/research/x10.17-relay/cuda/swap_sm86.relay.cu",
        "tst-miner/research/x10.17-relay/tail_pipeline.hpp",
        "tst-miner/research/x10.17-relay/cuda/mean_c29.relay.cu",
        "tst-miner/research/x10.17-relay/cuda/mean_c29.mem8.relay.cu",
        "tst-miner/research/x10.17-relay/cuda/alias_rules.h",
        "tst-miner/research/x10.17-relay/cuda/alias_trim.cuh",
        "tst-miner/research/x10.17-relay/cuda/alias_finisher.hpp",
        "tst-miner/research/x10.17-relay/cuda/selftest_fixtures.hpp",
        "tst-miner/research/x10.17-relay/cuda/swap_sm86.relay.cu",
        "tst-miner/src/consensus/cuckaroo29s.cpp",
        "tst-miner/src/consensus/text.cpp",
        "tst-miner/src/consensus/cycle.hpp",
        "tst-miner/include/tst/cuckaroo29s.hpp",
    ]
    pool_llvm = pool_extra + [
        "tst-miner/research/x10.17-relay/cuda/ship_build_linux.py",
        "tst-miner/research/x10.17-relay/cuda/ship_package_linux.py",
        "tst-miner/research/x10.17-relay/cuda/linux-build.Containerfile",
    ]
    cli_sources = [
        "tst-miner/CMakeLists.txt", "tst-miner/cmake/EmbedPtx.cmake",
        "tst-miner/src/cli/session.cpp", "tst-miner/src/cli/pool_display.cpp",
        "tst-miner/src/cli/pool_display.hpp", "tst-miner/src/cli/console_panels.cpp",
        "tst-miner/src/cli/console_panels.hpp", "tst-miner/src/cli/console_style.hpp",
        "tst-miner/src/cli/keyboard.cpp", "tst-miner/src/cli/keyboard.hpp",
        "tst-miner/src/cli/stats_store.cpp", "tst-miner/src/cli/stats_store.hpp",
        "tst-miner/src/cli/pool_telemetry.cpp", "tst-miner/src/cli/pool_telemetry.hpp",
        "tst-miner/src/cli/aurel_thermal.cpp", "tst-miner/src/cli/aurel_thermal.hpp",
        "tst-miner/src/cli/aurel_installer.cpp", "tst-miner/src/cli/aurel_installer.hpp",
        "tst-miner/src/cli/aurel_installer_context.hpp",
        "tst-miner/src/cli/nvapi_abi.hpp",
        "tst-miner/src/cli/energy_accounting.cpp", "tst-miner/src/cli/energy_accounting.hpp",
        "tst-miner/src/cli/nvml_abi.hpp",
        "tst-miner/src/cli/guardian.cpp", "tst-miner/src/cli/guardian.hpp",
        "tst-miner/src/cli/observatory.cpp", "tst-miner/src/cli/observatory.hpp",
        "tst-miner/src/cli/monitor_api.cpp", "tst-miner/src/cli/monitor_api.hpp",
        "tst-miner/src/cli/dashboard_assets.cpp", "tst-miner/src/cli/dashboard_assets.hpp",
        "tst-miner/src/cli/node_monitor.cpp", "tst-miner/src/cli/node_monitor.hpp",
        "tst-miner/src/cli/coordinator.cpp", "tst-miner/src/cli/coordinator.hpp",
        "tst-miner/src/cli/setup_wizard.cpp", "tst-miner/src/cli/setup_wizard.hpp",
        "tst-miner/src/cli/diagnostics.cpp", "tst-miner/src/cli/diagnostics.hpp",
        "tst-miner/src/cli/hardware.cpp", "tst-miner/src/cli/hardware.hpp",
        "tst-miner/src/cli/sha256.cpp", "tst-miner/src/cli/sha256.hpp",
        "tst-miner/src/cli/constellation_session.cpp", "tst-miner/src/cli/constellation_session.hpp",
        "tst-miner/src/constellation/supervisor.cpp", "tst-miner/src/constellation/c2_ipc.cpp",
        "tst-miner/src/constellation/c2_process.cpp", "tst-miner/src/constellation/c2_runtime.cpp",
        "tst-miner/src/constellation/constellation_worker.cpp",
        "tst-miner/src/config/config.cpp", "tst-miner/src/stratum/client.cpp",
        "tst-miner/src/stratum/protocol.cpp", "tst-miner/src/stratum/json.hpp",
        "tst-miner/src/stratum/supervisor.cpp", "tst-miner/src/stratum/swap_pool_dialect.cpp",
        "tst-miner/src/stratum/pool_dialect.hpp", "tst-miner/src/stratum/coin_plugin.cpp",
        "tst-miner/src/consensus/coin.cpp", "tst-miner/src/consensus/cuckaroo29s.cpp",
        "tst-miner/src/consensus/text.cpp", "tst-miner/src/consensus/cycle.hpp",
        "tst-miner/src/solver/cpu_reference.cpp",
        "tst-miner/src/cuda/backend.cpp", "tst-miner/src/cuda/native.cpp",
        "tst-miner/src/cuda/solver.cpp", "tst-miner/include/tst/solver.hpp",
        "tst-miner/include/tst/stratum.hpp", "tst-miner/include/tst/supervisor.hpp",
        "tst-miner/include/tst/productive_health.hpp",
        "tst-miner/include/tst/config.hpp", "tst-miner/include/tst/naming.hpp", "tst-miner/include/tst/cli_contract.hpp",
        "tst-miner/include/tst/coin.hpp", "tst-miner/include/tst/coin_registry.hpp",
        "tst-miner/include/tst/cuckaroo29s.hpp", "tst-miner/include/tst/cuda.hpp",
        "tst-miner/include/tst/cuda_execution.hpp", "tst-miner/include/tst/version.hpp",
        "tst-miner/include/tst/memory_admission.hpp",
        "tst-miner/include/tst/hardware_discovery.hpp",
        "tst-miner/include/tst/launcher_dispatch.hpp",
        "tst-miner/include/tst/device_selection.hpp",
        "tst-miner/include/tst/constellation.hpp",
        "tst-miner/include/tst/constellation_c2.hpp",
        "tst-miner/include/tst/constellation_worker.hpp",
        "tst-miner/third_party/yyjson/yyjson.c", "tst-miner/third_party/yyjson/yyjson.h",
        "tst-miner/third_party/yyjson/LICENSE",
        "tst-miner/third_party/swap-c29/blake2b-ref.c",
        "tst-miner/third_party/swap-c29/blake2.h",
        "tst-miner/third_party/swap-c29/blake2-impl.h",
        "tst-miner/third_party/sw-c29/cuckaroo29s.cpp",
        "tst-miner/third_party/swap-c29/cuckaroo29s.cpp",
        "tst-miner/third_party/swap-c29/cuckaroo29s.h",
        "tst-miner/third_party/swap-c29/difficulty64.inc",
        "tst-miner/third_party/swap-c29/hashing_blob.inc",
        "tst-miner/third_party/swap-c29/int-util.h",
        "tst-miner/third_party/swap-c29/portable_endian.h",
        "tst-miner/third_party/licenses/CC0-1.0.txt",
        "tst-miner/third_party/licenses/Swap-BSD.txt",
        "tst-miner/third_party/licenses/Tromp-LICENSE.txt",
    ]
    cli_sources.remove("tst-miner/third_party/sw-c29/cuckaroo29s.cpp")
    launcher_linux = [
        "tst-miner/research/x10.17-relay/cuda/ship_launcher_linux.cpp",
        "tst-miner/src/cli/hardware.cpp", "tst-miner/src/config/config.cpp",
        "tst-miner/src/cli/sha256.cpp",
        "tst-miner/include/tst/coin_registry.hpp",
        "tst-miner/include/tst/hardware_discovery.hpp",
        "tst-miner/include/tst/launcher_dispatch.hpp",
        "tst-miner/include/tst/device_selection.hpp",
        "tst-miner/include/tst/memory_admission.hpp",
        "tst-miner/include/tst/version.hpp",
        "tst-miner/include/tst/config.hpp", "tst-miner/include/tst/naming.hpp",
        "tst-miner/include/tst/cli_contract.hpp",
        "tst-miner/include/tst/stratum.hpp",
        "tst-miner/include/tst/productive_health.hpp",
        "tst-miner/third_party/yyjson/yyjson.c",
        "tst-miner/third_party/yyjson/yyjson.h",
    ]
    launcher_windows = [
        "tst-miner/research/x10.17-relay/cuda/ship_launcher.cpp",
        "tst-miner/src/cli/hardware.cpp", "tst-miner/src/config/config.cpp",
        "tst-miner/src/cli/sha256.cpp",
        "tst-miner/include/tst/coin_registry.hpp",
        "tst-miner/include/tst/hardware_discovery.hpp",
        "tst-miner/include/tst/launcher_dispatch.hpp",
        "tst-miner/include/tst/device_selection.hpp",
        "tst-miner/include/tst/memory_admission.hpp",
        "tst-miner/include/tst/version.hpp",
        "tst-miner/include/tst/config.hpp", "tst-miner/include/tst/naming.hpp",
        "tst-miner/include/tst/cli_contract.hpp",
        "tst-miner/include/tst/stratum.hpp",
        "tst-miner/include/tst/productive_health.hpp",
        "tst-miner/third_party/yyjson/yyjson.c",
        "tst-miner/third_party/yyjson/yyjson.h",
    ]
    common_workspace = workspace + v2 + rp047 + tari + recipes
    pool_common = common_workspace + pool_inputs + pool_extra + [
        "tst-miner/research/x10.17-relay/cuda/mean_c29.mem8.relay.cu",
    ]
    ref_sources = common_workspace + relay_common + [
        "tst-miner/research/x10.17-relay/reference/track-a/swap_sm86.relay.cu",
        "tst-miner/research/x10.17-relay/reference/track-a/tail_pipeline.hpp",
    ]
    coverage = {
        "linux:tst-swap-miner": sorted(set(recipes + launcher_linux)),
        "linux:tst-miner": sorted(set(recipes + launcher_linux)),   # compatibility copy, same inputs
        "linux:tst-miner-12g": sorted(set(pool_common + pool_llvm)),
        "linux:tst-miner-8g": sorted(set(pool_common + pool_llvm)),
        "linux:track-a-reference": sorted(set(ref_sources + [
            "tst-miner/research/x10.17-relay/cuda/ship_build_linux.py",
            "tst-miner/research/x10.17-relay/cuda/ship_package_linux.py",
            "tst-miner/research/x10.17-relay/cuda/linux-build.Containerfile",
        ])),
        "linux:tst-cli": sorted(set(recipes + cli_sources)),
        "linux:tst-verify": sorted(set(recipes + [
            "tst-miner/src/cli/verify.cpp", "tst-miner/src/consensus/cuckaroo29s.cpp",
            "tst-miner/src/consensus/text.cpp", "tst-miner/src/consensus/coin.cpp",
            "tst-miner/include/tst/cuckaroo29s.hpp", "tst-miner/include/tst/coin.hpp",
            "tst-miner/third_party/swap-c29/blake2b-ref.c",
            "tst-miner/third_party/swap-c29/blake2.h",
            "tst-miner/third_party/swap-c29/blake2-impl.h",
            "tst-miner/third_party/swap-c29/cuckaroo29s.cpp",
            "tst-miner/third_party/swap-c29/cuckaroo29s.h",
            "tst-miner/third_party/swap-c29/difficulty64.inc",
            "tst-miner/third_party/swap-c29/hashing_blob.inc",
            "tst-miner/third_party/swap-c29/int-util.h",
            "tst-miner/third_party/swap-c29/portable_endian.h",
        ])),
        "linux:tst-solve": sorted(set(recipes + [
            "tst-miner/src/cli/solve.cpp", "tst-miner/src/solver/cpu_reference.cpp",
            "tst-miner/src/consensus/cuckaroo29s.cpp", "tst-miner/src/consensus/text.cpp",
            "tst-miner/src/consensus/coin.cpp", "tst-miner/include/tst/solver.hpp",
            "tst-miner/include/tst/cuckaroo29s.hpp", "tst-miner/include/tst/coin.hpp",
            "tst-miner/third_party/swap-c29/blake2b-ref.c",
            "tst-miner/third_party/swap-c29/blake2.h",
            "tst-miner/third_party/swap-c29/blake2-impl.h",
            "tst-miner/third_party/swap-c29/cuckaroo29s.h",
            "tst-miner/third_party/swap-c29/int-util.h",
        ])),
        "linux:tst-session": sorted(set(recipes + cli_sources)),
        "windows:tst-swap-miner.exe": sorted(set(recipes + launcher_windows)),
        "windows:tst-miner.exe": sorted(set(recipes + launcher_windows)),   # compatibility copy, same inputs
        "windows:tst-cli.exe": sorted(set(recipes + cli_sources)),
        "windows:tst-miner-12g.exe": sorted(set(pool_common + [
            "tst-miner/research/x10.17-relay/cuda/ship_build.py",
            "tst-miner/research/x10.17-relay/cuda/ship_package.py",
        ])),
        "windows:tst-miner-8g.exe": sorted(set(pool_common + [
            "tst-miner/research/x10.17-relay/cuda/ship_build.py",
            "tst-miner/research/x10.17-relay/cuda/ship_package.py",
        ])),
        "windows:track-a-reference.exe": sorted(set(ref_sources + [
            "tst-miner/research/x10.17-relay/cuda/ship_build.py",
            "tst-miner/research/x10.17-relay/cuda/ship_package.py",
        ])),
    }
    return coverage


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, default=REPO_DEFAULT)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--manifest-output", type=Path)
    parser.add_argument("--tari", type=Path,
                        help="pre-staged TARI tree; omitted = fetch+patch pinned upstream")
    parser.add_argument("--workspace", type=Path,
                        help="pre-staged rp023 workspace; omitted = reconstruct pinned commit")
    parser.add_argument("--tari-cache", type=Path)
    parser.add_argument("--upstream-dir", type=Path)
    parser.add_argument("--source-date-epoch", type=int, default=da.DEFAULT_EPOCH)
    args = parser.parse_args(argv)
    repo = args.repo.resolve()
    stage_inputs = load_module("tst_stage_inputs_archive", STAGE_INPUTS)
    lock_path = repo / "research/x10.17-relay/cuda/workspace-lock.json"
    lock = stage_inputs.load_workspace_lock(lock_path)
    meta_path = repo / "third_party/tari-miner/UPSTREAM.json"
    meta = json.loads(meta_path.read_text(encoding="utf-8"))
    tari_commit = meta["upstream"]["commit"]
    ws_commit = stage_inputs.WS_COMMIT
    dirty = subprocess.run(["git", "-C", str(repo), "status", "--porcelain", "--untracked-files=no"],
                           capture_output=True, text=True).stdout.strip()
    if dirty:
        raise SystemExit("refusing to archive a dirty tracked worktree; commit first")
    commit = subprocess.run(["git", "-C", str(repo), "rev-parse", "HEAD"],
                            capture_output=True, text=True, check=True).stdout.strip()

    with tempfile.TemporaryDirectory(prefix="tst-source-archive-") as temporary:
        work = Path(temporary)
        tari_dir = args.tari.resolve() if args.tari is not None else work / "tari-r39d"
        if args.tari is None:
            tari_record = stage_inputs.stage_tari(
                tari_dir, meta_path=meta_path,
                patch_dir=repo / "third_party/tari-miner/patches",
                cache_dir=args.tari_cache, upstream_dir=args.upstream_dir)
        else:
            tari_record = stage_inputs.verify_tari_tree(tari_dir, meta_path=meta_path)
        verify_tari = stage_inputs.verify_tari_tree(
            tari_dir, meta_path=meta_path,
            patch_dir=repo / "third_party/tari-miner/patches")
        ws_dir = args.workspace.resolve() if args.workspace is not None else work / "ws-source"
        if args.workspace is None:
            ws_record = stage_inputs.stage_workspace(ws_dir, repo=repo, overlay_v2=True,
                                                     lock_path=lock_path)
        else:
            ws_record = stage_inputs.verify_workspace_tree(ws_dir, overlay_v2=True,
                                                           lock_path=lock_path)
        if ws_record["inventory_sha256"] != lock["final_inventory_sha256"]:
            raise SystemExit("workspace inventory differs from pinned lock")

        entries = {}
        modes = {}
        repo_original = {}
        archive_data = subprocess.run(["git", "-C", str(repo), "archive", "--format=tar", "HEAD"],
                                      capture_output=True, check=True).stdout
        with tarfile.open(fileobj=io.BytesIO(archive_data), mode="r:") as bundle:
            for member in bundle.getmembers():
                if member.isdir():
                    continue
                if not member.isfile():
                    raise SystemExit("unexpected non-regular git tree member: %s" % member.name)
                rel = member.name
                data = bundle.extractfile(member).read()
                repo_original[rel] = data
                if rel in EXCLUDED_REPO_FILES or rel.startswith(EXCLUDED_REPO_PREFIXES):
                    continue
                data = privacy_export.sanitize_document(rel, data)
                arc = "tst-miner/" + rel
                entries[arc] = data
                modes[arc] = member.mode & 0o777
        for path in sorted(tari_dir.rglob("*")):
            if path.is_symlink():
                raise SystemExit("unexpected symlink in TARI tree: %s" % path)
            if path.is_file():
                arc = "third_party-derived/tari-r39d/" + path.relative_to(tari_dir).as_posix()
                entries[arc] = path.read_bytes()
                modes[arc] = 0o644
        for path in sorted(ws_dir.rglob("*")):
            if path.is_symlink():
                raise SystemExit("unexpected symlink in workspace snapshot: %s" % path)
            if path.is_file():
                rel = path.relative_to(ws_dir).as_posix()
                if rel not in lock["final_files"]:
                    raise SystemExit("unexpected workspace file: %s" % rel)
                arc = "workspace/rp023-base/" + rel
                entries[arc] = path.read_bytes()
                modes[arc] = lock["final_files"][rel]["mode"]

        if ARCHIVED_INVENTORY in entries:
            entries[ARCHIVED_INVENTORY] = reconcile_archived_inventory(
                entries[ARCHIVED_INVENTORY], entries, repo_original.get)

        modified_tari = {item["target"] for item in meta["patches"]}
        v2_overlay = set(stage_inputs.WS_V2_FILES)
        sanitized_docs = set()
        for arc, data in sorted(entries.items()):
            if arc.startswith("tst-miner/") and privacy_export.is_documentation(arc[len("tst-miner/"):]):
                original = repo_original.get(arc[len("tst-miner/"):])
                if original is not None and data != original:
                    sanitized_docs.add(arc)
        metadata = {}
        for arc, data in sorted(entries.items()):
            metadata[arc] = {
                "sha256": da.sha_bytes(data),
                "bytes": len(data),
                "mode": "%04o" % modes[arc],
                "role": role_for(arc),
                "license": license_for(arc),
                "origin": origin_for(arc, commit, tari_commit, ws_commit,
                                     modified_tari, v2_overlay, sanitized_docs),
            }
        executables = build_coverage(stage_inputs, meta, lock, commit, ws_commit, tari_commit)
        archive_paths = set(metadata)
        for exe, sources in executables.items():
            missing = [src for src in sources if src not in archive_paths]
            if missing:
                raise SystemExit("executable coverage references missing sources for %s: %s"
                                 % (exe, missing[:8]))
        inputs_meta = {
            "tst-miner/": {
                "file_count": sum(1 for n in metadata if n.startswith("tst-miner/")),
                "inventory_sha256": tree_inventory_digest(metadata, "tst-miner/"),
            },
            "third_party-derived/tari-r39d/": {
                "file_count": sum(1 for n in metadata if n.startswith("third_party-derived/tari-r39d/")),
                "inventory_sha256": tree_inventory_digest(metadata, "third_party-derived/tari-r39d/"),
            },
            "workspace/rp023-base/": {
                "file_count": sum(1 for n in metadata if n.startswith("workspace/rp023-base/")),
                "inventory_sha256": tree_inventory_digest(metadata, "workspace/rp023-base/"),
            },
        }
        manifest = {
            "format": "tst-miner-corresponding-source-v1",
            "version": "2.3.0-early-access",
            "source_commit": commit,
            "source_tree_dirty": False,
            "source_date_epoch": args.source_date_epoch,
            "upstream_tari": {
                "repository": meta["upstream"]["repository"],
                "commit": tari_commit,
                "upstream_files": meta["files"],
                "patches": meta["patches"],
            },
            "workspace_base": {
                "repository": "TheSummerTriangle/tst-miner",
                "commit": ws_commit,
                "v2_overlay": sorted(stage_inputs.WS_V2_FILES.values()),
                "workspace_lock_sha256": da.sha_file(lock_path),
                "inventory_sha256": lock["final_inventory_sha256"],
            },
            "inventories": inputs_meta,
            "license_summary": {
                "project": "GPL-3.0-or-later",
                "tari": "GPL-3.0-or-later root; GPL-2.0-or-later Tromp-derived files; CC0-1.0 BLAKE2",
                "tromp": "GPL-2.0-or-later alternative selected",
                "swap": "BSD-style per third_party/licenses/Swap-BSD.txt",
                "yyjson": "MIT",
                "blake2": "CC0-1.0",
                "nvidia_toolkit": "not redistributed; proprietary external build toolchain",
            },
            "required_notices": [
                "tst-miner/LICENSE",
                "tst-miner/third_party/yyjson/LICENSE",
                "tst-miner/third_party/licenses/CC0-1.0.txt",
                "tst-miner/third_party/licenses/Swap-BSD.txt",
                "tst-miner/third_party/licenses/Tromp-LICENSE.txt",
                "tst-miner/third_party/licenses/TARI-LICENSE.txt",
                "tst-miner/third_party/licenses/TARI-THIRD_PARTY_NOTICES.md",
                "third_party-derived/tari-r39d/LICENSE",
                "third_party-derived/tari-r39d/THIRD_PARTY_NOTICES.md",
                "third_party-derived/tari-r39d/third_party/cuckoo/LICENSE.txt",
                "workspace/rp023-base/LICENSE",
            ],
            "publication": {
                "public_export": True,
                "excluded_non_build_private_paths": sorted(EXCLUDED_REPO_PREFIXES) + sorted(EXCLUDED_REPO_FILES),
                "sanitized_document_count": len(sanitized_docs),
                "sanitization_policy": "non-build documentation sanitized; source/libraries/licenses preserved",
                "archived_inventory_policy": "archive copy of docs/build-input-inventory.json records sanitized/excluded bytes with original repository provenance retained",
            },
            "executables": executables,
            "required_future_qualification": [
                "physical RTX 30/40/50 Linux and Windows qualification",
                "native Windows build/runtime qualification",
                "public/controlled pool and endurance qualification",
            ],
            "manifest_self_exclusion": ["MANIFEST.json", "SHA256SUMS"],
            "files": metadata,
        }
        manifest_bytes = da.canonical_json(manifest)
        tar_entries = {}
        for name, data in entries.items():
            tar_entries[name] = {"data": data, "mode": modes[name]}
        tar_entries["MANIFEST.json"] = {"data": manifest_bytes, "mode": 0o644}
        sums = da.sha256sums_lines({**{k: v["data"] for k, v in tar_entries.items()},
                                    "SHA256SUMS": b""}, exclude=("SHA256SUMS",)).encode("utf-8")
        tar_entries["SHA256SUMS"] = {"data": sums, "mode": 0o644}
        if args.manifest_output:
            args.manifest_output.parent.mkdir(parents=True, exist_ok=True)
            args.manifest_output.write_bytes(manifest_bytes)
        digest = da.deterministic_tar_zst(args.output, tar_entries, args.source_date_epoch)
        print("%s  %s" % (digest, args.output))
        return 0


def after_tree_data(repo, arc):
    # Re-read committed blob only for sanitization detection; never read worktree.
    rel = arc[len("tst-miner/"):]
    data = subprocess.run(["git", "-C", str(repo), "show", "HEAD:" + rel],
                          capture_output=True, check=True).stdout
    return data


if __name__ == "__main__":
    raise SystemExit(main())
