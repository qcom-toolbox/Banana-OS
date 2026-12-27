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
# build/installed), LADYBIRD_DOWNLOADS (archives kept from one build to the
# next; default: build/downloads), JOBS (default 2).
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

# The archives that do not come from GitHub, first: their servers turn away
# many requests at once (429), and vcpkg gives up after a few seconds. It
# finds them by their SHA-512 (its asset cache); one that is not here, or no
# longer the version it wants, it downloads itself.
KEEP=${LADYBIRD_DOWNLOADS:-$HERE/build/downloads}
mkdir -p "$KEEP"
fetch() {                                 # sha512 url...
    sha=$1; shift
    [ -f "$KEEP/$sha" ] && return 0
    for wait in 0 60 180 300; do
        sleep $wait
        for url in "$@"; do
            curl -fsSL --connect-timeout 30 --max-time 300 -o "$KEEP/part" "$url" || continue
            echo "$sha  $KEEP/part" | sha512sum -c --status || { echo "ladybird deps: $url: not the file it was" >&2; continue; }
            mv "$KEEP/part" "$KEEP/$sha"
            return 0
        done
    done
    rm -f "$KEEP/part"
    echo "ladybird deps: $1: not now" >&2
}
fetch fccfaa15eb79a105981bf634df34ac9ddf1c53550ec0b334903a1b21f9f8bf5eb2b3f9476e554afa112a0fca58ec85ab212d674dfd853670efec876bacbe8a53 \
    https://github.com/freetype/freetype/archive/VER-2-13-3.tar.gz \
    https://gitlab.freedesktop.org/freetype/freetype/-/archive/VER-2-13-3/freetype-VER-2-13-3.tar.gz
fetch 8e05cad63cd0c5ca15d1359e19a605912198fcc0ec6ecc11d5a0ef596d72e795cd8128e4d350716e63cbc01612c3807b1455b8153901333790316170c9ef8e75 \
    https://gitlab.freedesktop.org/fontconfig/fontconfig/-/archive/2.17.1/fontconfig-2.17.1.tar.gz
fetch 267c5346e5974682ade56f7bffaac74d356afaec9e569d49f3140eaeb6271d8c242fbe90f487f15c9bc5d656b742eb71e488c9137226be638d639fecdf6506a8 \
    https://gitlab.freedesktop.org/dbus/dbus/-/archive/dbus-1.16.4/dbus-dbus-1.16.4.tar.gz
fetch c4dcde3c79e5d69c7231f8862e2e5a83d90d9cce694fb2a4804800b2f8f1bc9db504b9252d81dce872eec8358b33a3a1dbdddcbb6181f6fb8d1d7fc0e9a9fc6a \
    https://gitlab.com/libtiff/libtiff/-/archive/v4.7.2/libtiff-v4.7.2.tar.gz
fetch 3df4348f54f5cd0554eec6d91e1d08a70535b7b78f497b2c6f24910b5087f6ef70483c9e35fa388bd8f38483cb8d1cb84e98ccdd58b9f525a10e0cf48c8c6742 \
    https://sqlite.org/2026/sqlite-autoconf-3540100.tar.gz

X_VCPKG_ASSET_SOURCES="clear;x-azurl,file://$KEEP/,,read" \
VCPKG_MAX_CONCURRENCY=$JOBS "$VCPKG_ROOT/vcpkg" install \
    --triplet x64-banana --host-triplet x64-linux-dynamic \
    --x-manifest-root="$HERE/vcpkg" --x-install-root="$OUT" \
    --overlay-ports="$HERE/vcpkg/overlay-ports" \
    --overlay-ports="$LB/Meta/CMake/vcpkg/overlay-ports" \
    --overlay-triplets="$HERE/vcpkg/triplets" \
    --overlay-triplets="$LB/Meta/CMake/vcpkg/release-triplets" \
    --clean-after-build
echo "ladybird deps: $OUT/x64-banana"
