#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# build-deps.sh - the libraries the Ladybird browser processes need, built for
# Banana OS (64-bit) with vcpkg: static, with mlibc as the C library
# (ports/mlibc/tools/banana-mlibc-cc and -c++; triplet x64-banana). The
# versions are Ladybird's own (its vcpkg.json's baseline and overrides;
# vcpkg/vcpkg.json here lists which).
#
#   ports/mlibc/build.sh           (first: the C library)
#   ports/ladybird/build-deps.sh
#
# Environment: VCPKG_ROOT (a vcpkg checkout; default: build/vcpkg, cloned at
# Ladybird's baseline), LADYBIRD_DEPS (where they go; default:
# build/installed), JOBS (default 2).
# Needs: git, cmake, ninja, nasm, gperf, pkg-config, perl, python3, Rust
# (rustup) and the Ladybird source that ports/libjs prepares.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
JOBS=${JOBS:-2}
LB=${LADYBIRD_SOURCE:-$ROOT/ports/libjs/src/ladybird-480fdb1da07946a6230a089aed32876638e657b0}
OUT=${LADYBIRD_DEPS:-$HERE/build/installed}
for tool in git cmake ninja nasm gperf pkg-config perl python3; do
    command -v "$tool" >/dev/null 2>&1 || { echo "ladybird deps: install $tool" >&2; exit 1; }
done
command -v cargo >/dev/null 2>&1 || PATH=$HOME/.cargo/bin:$PATH
[ -f "$ROOT/ports/mlibc/build/sysroot/lib/libc.a" ] || { echo "ladybird deps: no mlibc (run ports/mlibc/build.sh)" >&2; exit 1; }
[ -d "$LB" ] || python3 "$ROOT/ports/libjs/prepare_source.py"
BASELINE=$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["builtin-baseline"])' "$HERE/vcpkg/vcpkg.json")
if [ -z "${VCPKG_ROOT:-}" ]; then
    VCPKG_ROOT=$HERE/build/vcpkg
    if [ ! -x "$VCPKG_ROOT/vcpkg" ]; then
        rm -rf "$VCPKG_ROOT"
        git clone --quiet https://github.com/microsoft/vcpkg "$VCPKG_ROOT"
        git -C "$VCPKG_ROOT" checkout --quiet "$BASELINE"
        "$VCPKG_ROOT/bootstrap-vcpkg.sh" -disableMetrics
    fi
fi
mkdir -p "$OUT"
VCPKG_MAX_CONCURRENCY=$JOBS "$VCPKG_ROOT/vcpkg" install \
    --triplet x64-banana --host-triplet x64-linux-dynamic \
    --x-manifest-root="$HERE/vcpkg" --x-install-root="$OUT" \
    --overlay-ports="$HERE/vcpkg/overlay-ports" \
    --overlay-ports="$LB/Meta/CMake/vcpkg/overlay-ports" \
    --overlay-triplets="$HERE/vcpkg/triplets" \
    --overlay-triplets="$LB/Meta/CMake/vcpkg/release-triplets" \
    --clean-after-build
echo "ladybird deps: $OUT/x64-banana"
