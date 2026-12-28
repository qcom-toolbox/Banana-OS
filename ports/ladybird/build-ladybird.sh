#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# build-ladybird.sh - Ladybird's browser processes (ladybird-render, -net,
# -image and the other helpers) for Banana OS (64-bit): built with mlibc
# (ports/mlibc/tools/banana-mlibc-c++), against the libraries build-deps.sh
# made. All of it is in the programs but the C library: that is the system's,
# /lib/libc.so (with a libc of its own in each, an open browser took 8 MB more
# memory and the image 13 MB more).
#
#   ports/mlibc/build.sh               (first: the C library)
#   ports/ladybird/build-deps.sh       (the libraries, a few hours)
#   ports/ladybird/build-ladybird.sh   (the programs: build/ladybird/bin)
#   ports/ladybird/stage.sh DIR        (the image's folder: make LADYBIRD_DIR=DIR)
#
# Environment: VCPKG_ROOT and LADYBIRD_DEPS as for build-deps.sh, OUT (the
# build folder; default build/ladybird), CMAKE (a CMake new enough for
# Ladybird; default: the one vcpkg downloaded, else cmake), JOBS (default 2),
# CCACHE (a compiler launcher, ccache: the CI's).
# Ladybird's source gets Banana's patches first (patch_source.py).
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
JOBS=${JOBS:-2}
LB=${LADYBIRD_SOURCE:-$ROOT/ports/libjs/src/ladybird-480fdb1da07946a6230a089aed32876638e657b0}
DEPS=${LADYBIRD_DEPS:-$HERE/build/installed}
VCPKG_ROOT=${VCPKG_ROOT:-$HERE/build/vcpkg}
OUT=${OUT:-$HERE/build/ladybird}
command -v cargo >/dev/null 2>&1 || PATH=$HOME/.cargo/bin:$PATH
export PATH
[ -d "$LB" ] || python3 "$ROOT/ports/libjs/prepare_source.py"
[ -f "$ROOT/ports/mlibc/build/sysroot/lib/dynamic/libc.so" ] || { echo "ladybird: no mlibc (run ports/mlibc/build.sh)" >&2; exit 1; }
export BANANA_MLIBC_DYNAMIC=1      # (banana-mlibc-cc: link with libc.so)
[ -d "$DEPS/x64-banana" ] || { echo "ladybird: no libraries in $DEPS (run build-deps.sh)" >&2; exit 1; }
python3 "$HERE/patch_source.py"
if [ -z "${CMAKE:-}" ]; then
    CMAKE=$(ls -d "$VCPKG_ROOT"/downloads/tools/cmake-*/cmake-*/bin/cmake 2>/dev/null | tail -1)
    [ -n "$CMAKE" ] || CMAKE=cmake
fi
# only the Banana libraries' .pc files: the build machine's own (PipeWire,
# PulseAudio) would bring its /usr/include into the compiles. (Exported, as
# CMake configures again by itself when a CMake file changes.)
PKG_CONFIG_LIBDIR=$DEPS/x64-banana/lib/pkgconfig:$DEPS/x64-banana/share/pkgconfig
export PKG_CONFIG_LIBDIR
# (CCACHE: a compiler launcher - the CI's ccache. Ladybird's setup_ccache.cmake
# puts it before the compiler, by its full path; without LADYBIRD_ENABLE_CCACHE
# it takes away a launcher given as CMAKE_CXX_COMPILER_LAUNCHER)
LAUNCH=-DLADYBIRD_ENABLE_CCACHE=OFF
[ -z "${CCACHE:-}" ] || LAUNCH="-DLADYBIRD_ENABLE_CCACHE=ON -DCCACHE_PROGRAM=$(command -v "$CCACHE")"
if [ ! -f "$OUT/build.ninja" ]; then
    "$CMAKE" -S "$LB" -B "$OUT" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_TOOLCHAIN_FILE="$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" \
        -DVCPKG_CHAINLOAD_TOOLCHAIN_FILE="$ROOT/ports/mlibc/tools/mlibc-toolchain.cmake" \
        -DVCPKG_TARGET_TRIPLET=x64-banana -DVCPKG_INSTALLED_DIR="$DEPS" -DVCPKG_MANIFEST_MODE=OFF \
        -DPKG_CONFIG_EXECUTABLE="$(command -v pkg-config)" -DBUILD_SHARED_LIBS=OFF \
        -DENABLE_GUI_TARGETS=ON -DLADYBIRD_SERVICES_ONLY=ON -DBUILD_TESTING=OFF \
        -DLADYBIRD_BANANA_UI="$ROOT/ports/ladybird/ui" \
        -DCMAKE_EXE_LINKER_FLAGS="-Wl,-z,stack-size=8388608" \
        -DLADYBIRD_ENABLE_UPDATE_CHECK=OFF -DENABLE_VAAPI=OFF \
        -DLADYBIRD_ENABLE_CPPTRACE=OFF -DENABLE_JS_JIT=OFF -DBANANA_OS=ON \
        -DRUST_TARGET_TRIPLE=x86_64-unknown-linux-musl \
        $LAUNCH \
        "-DCMAKE_CXX_FLAGS=-Wno-error -Wno-dangling-pointer"
fi
"$CMAKE" --build "$OUT" -j"$JOBS"
echo "ladybird: $OUT/bin"
