#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build one predeclared Track A arm through the Windows ship recipe."""

import argparse
import json
import os
from pathlib import Path
import sys


# Hashes of the CRLF CMake rendered from the pinned RP-047 template. SeedA
# geometry is passed via configure arguments, so T128 and B1 share T's hash.
BASE_ALIAS_FLAGS = " -DX10_K_HANDOFF=0 -DX10_ALIAS_TRIM=1 -DX10_ALIAS_SCHEDULE=0 -DX10_ALIAS_DEVICE_LOOP=0"

ARMS = {
    "T": ({}, {}, "a0706a68b023866f330595721e8fa3c5af887a798664b68f07c6c7dcfe031ba1"),
    "L": ({"X10_ALIAS_DEVICE_LOOP": 1}, {},
          "cd0f262d417ba18f0b524c9626f871bb2987c21127da6f62c36caf67ebb24c7e"),
    "SCH1-64K": ({"X10_ALIAS_SCHEDULE": 1}, {},
                 "d7f8ef010a2dc86252527347ebf68d50a952beb930ee86fd770c85de98d02713"),
    "SCH1-80K": ({"X10_ALIAS_SCHEDULE": 1, "X10_ALIAS_TILE_BYTES": 81920}, {},
                 "06739a68e05a89132167182c9b063211c418f72c37fb3e7ee96c4098e2a467d6"),
    "Q64": ({"X10_ALIAS_SEQ_END": 64}, {},
            "bfa770e0df1f21aee55c9bb38d3fdbf8554d00917203a51ce9ef1b4ec3735954"),
    "X1": ({"X10_ALIAS_SEQ_END": 64, "X10_ALIAS_EXTRA": 1}, {},
           "37500987142cf33136d2411a9f5aa52b7c9876acebf706ccdf6fdfdc68c174eb"),
    "X8": ({"X10_ALIAS_SEQ_END": 64, "X10_ALIAS_EXTRA": 8}, {},
           "46f08270b654450dc9f25de5acc414f5b8063f715f36f6324ea4e6e9cae9429b"),
    "Q70": ({"X10_ALIAS_SEQ_END": 70}, {},
            "2b524e57c8a62f6f64504628f72bbca2a3cff42144d65deb82a4d58b8b5d4783"),
    "T128": ({}, {"tpb": 128}, None),
    "B1": ({}, {"bpsm": 1}, None),
    "T80": ({"X10_ALIAS_TILE_BYTES": 81920}, {},
            "2608f34ab7309cb953fe2ad1170b5c75418c5af68235a3587b3d64c8812553ac"),
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("arm", choices=ARMS)
    parser.add_argument("--check-only", action="store_true",
                        help="verify pins and render the arm CMake without compiling")
    args = parser.parse_args()

    # Import after argument parsing so --help works without the build environment.
    import ship_build as ship

    arm_defines, geometry, cmake_pin = ARMS[args.arm]
    alias_defines = dict(flag[2:].split("=", 1) for flag in BASE_ALIAS_FLAGS.split())
    alias_defines.update(arm_defines)
    ship.ALIAS_FLAGS = "".join(f" -D{name}={value}" for name, value in alias_defines.items())
    ship.GEOMETRY = {**ship.GEOMETRY, **geometry}
    ship.TRACK_A_CMAKE_SHA = cmake_pin or ship.TRACK_A_S0_CMAKE_SHA

    root = ship.SHIP.resolve()
    ship.SHIP = root / ("check-only" if args.check_only else "sweep") / args.arm
    ship.OUT = ship.SHIP / "out"
    args.dship2 = False
    # Modified arms have their own receipts and no pinned ship executable.
    args.exploratory_arm = bool(arm_defines or geometry)
    if args.arm == "T":
        ship.EXPECTED_EXE["track-a"] = ship.EXPECTED_EXE["track-a-s0"]
    with ship.staging(args.check_only) as stage:
        # Keep each arm's receipts intact if this invocation is retried.
        try:
            ship.SHIP.mkdir(parents=True)
        except FileExistsError:
            parser.error(f"arm output already exists at {ship.SHIP}; use a fresh X10_SHIP_ROOT")
        status = ship.build_ship(args, stage)

    manifest_path = ship.OUT / "ship-build-manifest.json"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    variant = next(iter(manifest["variants"]), {})
    build_dir = ship.OUT / "track-a"
    # Retain the configured commands as emitted by NMake, including expanded
    # CUDA defines and the C/C++ and link flags for the relay and CUDA library.
    build_rules = {
        path.relative_to(build_dir).as_posix(): path.read_text(encoding="utf-8")
        for pattern in ("*.dir/build.make", "*.dir/flags.make", "*.dir/link.txt")
        for path in sorted(build_dir.rglob(pattern))
        if path.parent.name in {"tst_x10_swap.dir", "tst_cuda.dir"}
    }
    receipt = {
        "arm": args.arm,
        "check_only": args.check_only,
        "ok": status == 0,
        "tst_miner_commit": manifest["tst_miner_commit"],
        "driver_sha256": ship.sha(Path(__file__)),
        "ship_build_sha256": ship.sha(Path(ship.__file__)),
        "alias_flags": ship.ALIAS_FLAGS.split(),
        "geometry": ship.GEOMETRY,
        "cmake_sha256": variant.get("cmake_sha256", manifest["cmake"]["track_a_s1_sha256"]),
        "cmake_source": ship.cmake_text(True).replace("\n", "\r\n"),
        "configure": variant.get("configure"),
        "build_rules": build_rules,
        "cl_flags": ((os.environ.get("CL", "") + " " + ship.DETERMINISTIC).strip()
                     if manifest.get("cl_deterministic") else os.environ.get("CL", "")),
        "exe_sha256": variant.get("exe_sha256"),
        "ship_manifest_sha256": ship.sha(manifest_path),
    }
    path = ship.OUT / "sweep-build-receipt.json"
    path.write_text(json.dumps(receipt, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    print("sweep receipt", path, ship.sha(path), flush=True)
    return status


if __name__ == "__main__":
    sys.exit(main())
