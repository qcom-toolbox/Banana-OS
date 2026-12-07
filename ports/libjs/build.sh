#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
JOBS=${JOBS:-2}
SRC=$HERE/src
PREFIX=${LIBJS_PREFIX:-$HERE/build/prefix}
REF=${LIBJS_NATIVE_BUILD:-$HERE/build/native}
OUT=${LIBJS_OUT:-$HERE/build/banana}
SOURCE=${LADYBIRD_SOURCE:-$SRC/ladybird-480fdb1da07946a6230a089aed32876638e657b0}
MODE=${1:-native}
[ "$#" -le 1 ] && { [ "$MODE" = native ] || [ "$MODE" = target ]; } || {
    echo 'usage: build.sh [native|target]' >&2; exit 2;
}
if [ "$MODE" = target ] && ! command -v nasm >/dev/null 2>&1; then
    echo 'LibJS target: install nasm to assemble the renderer fonts' >&2
    exit 1
fi
command -v cargo >/dev/null 2>&1 || PATH=$HOME/.cargo/bin:$PATH
command -v cargo >/dev/null 2>&1 || { echo 'LibJS: install Rust with rustup (rust-toolchain.toml pins the version)' >&2; exit 1; }
python3 -m py_compile "$HERE"/*.py
python3 "$HERE/prepare_source.py"

# Native third-party libraries for the reference build (stamped, built once).
native() {
    name=$1; shift
    [ -f "$PREFIX/.$name" ] && return 0
    cmake -G Ninja -S "$SRC/$name" -B "$HERE/build/$name-native" \
        -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF \
        -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DCMAKE_INSTALL_PREFIX="$PREFIX" "$@"
    cmake --build "$HERE/build/$name-native" -j "$JOBS"
    cmake --install "$HERE/build/$name-native"
    touch "$PREFIX/.$name"
}
native simdutf-9.5.0 -DSIMDUTF_TESTS=OFF -DSIMDUTF_TOOLS=OFF -DSIMDUTF_BENCHMARKS=OFF
native fast_float-8.3.3 -DFASTFLOAT_TEST=OFF
native zmij-1.2
native mimalloc-2.2.7 -DMI_BUILD_SHARED=OFF -DMI_BUILD_TESTS=OFF -DMI_BUILD_OBJECT=OFF
if [ ! -f "$PREFIX/.llvm-libc" ]; then
    LIBC=$SRC/llvm-project-e54169423e7ee5d8b41c2f1b6f7a59000c901ee0/libc
    for d in hdr include shared src/__support src/string/memory_utils; do
        mkdir -p "$PREFIX/include/llvm-libc/$d"
        (cd "$LIBC/$d" && find . -name '*.h' | cpio -pdm --quiet "$PREFIX/include/llvm-libc/$d")
    done
    touch "$PREFIX/.llvm-libc"
fi
if [ ! -f "$PREFIX/.icu" ]; then
    mkdir -p "$HERE/build/icu-native"
    (cd "$HERE/build/icu-native" &&
        "$SRC/icu/source/configure" --prefix="$PREFIX" --enable-static --disable-shared \
            --disable-tests --disable-samples --disable-extras &&
        make -j"$JOBS" && make install)
    touch "$PREFIX/.icu"
fi

cmake -G Ninja -S "$HERE" -B "$REF" \
    -DCMAKE_BUILD_TYPE=Release -DLADYBIRD_SOURCE="$SOURCE" -DLIBJS_PREFIX="$PREFIX" \
    -DCMAKE_PREFIX_PATH="$PREFIX" -DICU_ROOT="$PREFIX"
# Everything: rebuild.py recompiles all of compile_commands.json, which needs
# every generated header (LibRegex/RustFFI.h comes only with LibRegex itself).
cmake --build "$REF" -j "$JOBS"
"$REF/bin/libjs-probe"
"$REF/bin/libjs-dom-session-test"

if [ "$MODE" = target ]; then
    python3 "$HERE/prepare_sdk.py"
    python3 "$HERE/rebuild.py" "$REF" "$OUT"
    python3 "$HERE/build_dependencies.py"
    # The Rust half; the C++ AK above provides what the ak crate would compile.
    # x86-64-v2, as upstream ships it: the generated interpreter needs SSE4.2
    # and POPCNT anyway (the kernel keeps older processors on the legacy engine).
    LADYBIRD_LINKS_AK=1 CARGO_TARGET_DIR="$OUT/rust" \
    CARGO_TARGET_X86_64_UNKNOWN_LINUX_MUSL_RUSTFLAGS="-C target-cpu=x86-64-v2" \
        "$ROOT/sdk/tools/banana-cargo" build --release -j "$JOBS" \
        --manifest-path "$HERE/rust/Cargo.toml"
    python3 "$HERE/package.py"
fi
