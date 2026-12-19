#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Offline host validation for the dual-worker search relay. No CUDA, no GPU host.
# Stages the pinned X10.17 + padfix reference from a local tst-research checkout
# (X10_ARCHIVE),
# verifies every reference hash, then builds and runs the plain, ASan/UBSan and
# TSan variants plus the pinned one-worker compatibility harness.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
build=${BUILD_DIR:-"$here/build-local"}
archive=${X10_ARCHIVE:?set X10_ARCHIVE to a local tst-research checkout}

mkdir -p "$build"
ref="$build/reference"
mkdir -p "$ref"

if [ -n "${X10_REFERENCE_DIR:-}" ]; then
    ref=$X10_REFERENCE_DIR
else
    cp "$archive/rp-039/source/graph.r39b.hpp"                    "$ref/graph.hpp"
    cp "$archive/rp-039/source/compress.r39.hpp"                  "$ref/compress.hpp"
    cp "$archive/cpu-rp-001/sources/upstream/cuckoo/src/cuckaroo/bitmap.hpp" "$ref/bitmap.hpp"
    cp "$archive/RP-048/source/x10_cycle_search.padfix.h"         "$ref/x10_cycle_search.hpp"
fi

check() {
    local want=$1 name=$2 got
    got=$(sha256sum "$ref/$name" | cut -d' ' -f1)
    if [ "$got" != "$want" ]; then
        echo "reference hash mismatch: $name" >&2
        echo "  want $want" >&2
        echo "  got  $got" >&2
        exit 1
    fi
    echo "reference $name $got"
}

check 923dcc1747cd4e28e56691e3ec08d2d28278d42ed2517bd0ebbf016974d06dd6 graph.hpp
check 712dd7ef34296834cc78817f73af92c5063447eb3ad9fd775b464d168e7842d7 compress.hpp
check dcd2019aa5a0020ef790d86cd2d239b08c362eeb521de3540b06bc9826804626 bitmap.hpp
check 6dececef8f1331fb6286384f29ebcf438a68265aca818929dc720e859d3425b5 x10_cycle_search.hpp

flags=(-std=c++20 -pthread -I "$here" -I "$ref" -Wall -Wextra -Wpedantic)

build() {
    local name=$1; shift
    g++ "${flags[@]}" "$@" "$here/check_relay.cpp" -o "$build/check_relay_$name"
    g++ "${flags[@]}" "$@" "$here/check_host_compat.cpp" -o "$build/check_host_$name"
}

echo "== plain =="
build plain -O2
"$build/check_relay_plain"
"$build/check_host_plain"

echo "== address+undefined =="
build asan -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined
ASAN_OPTIONS=detect_leaks=1 "$build/check_relay_asan"
ASAN_OPTIONS=detect_leaks=1 "$build/check_host_asan"

echo "== thread =="
build tsan -O1 -g -fno-omit-frame-pointer -fsanitize=thread
TSAN_OPTIONS=halt_on_error=1 "$build/check_relay_tsan"
TSAN_OPTIONS=halt_on_error=1 "$build/check_host_tsan"

echo "all offline relay checks passed"
