#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Ninja 1.12.1 for Banana OS (/bin/ninja): runs the builds that Meson and
# CMake describe - mlibc's is one (ports/mlibc).
#     ports/ninja/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch ninja 1.12.1 821bdff48a3f683bc4bb3b6f0b5fe7b2d647cf65d52aeb63328c91a6c6df285a \
    https://github.com/ninja-build/ninja/archive/refs/tags/v1.12.1.tar.gz
mkdir -p "$B"
cd "$B"
# (what its configure.py would compile, its depfile and lexer sources being made already)
S="build build_log clean clparser debug_flags depfile_parser deps_log disk_interface dyndep dyndep_parser edit_distance
 eval_env graph graphviz json lexer line_printer manifest_parser metrics missing_deps parser state status
 string_piece_util subprocess-posix util version ninja"
: > browse_stub.cc
for f in $S; do echo "$f"; done | tr ' ' '\n' | grep . | xargs -P "$(nproc)" -I{} \
    "$MLIBC/tools/banana-mlibc-c++" -O2 -g0 -std=c++11 -DNDEBUG -Wno-deprecated -c -o {}.o "$SRC/src/{}.cc" > make.log 2>&1 || { tail -30 make.log; exit 1; }
"$MLIBC/tools/banana-mlibc-c++" -dynamic -o ninja $(for f in $S; do echo "$f.o"; done) >> make.log 2>&1 || { tail -30 make.log; exit 1; }
port_package "$OUT" name=ninja title=Ninja version=$PORT_VER type=console \
    "description=A small build system: runs what Meson and CMake write (/bin/ninja)" \
    "author=The Ninja authors" "category=Developer Tools" bin=ninja -- ninja
