#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# tree 2.2.1 for Banana OS (/bin/tree): a folder and all below it, drawn.
#     ports/tree/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch tree 2.2.1 5caddcbca805131ff590b126d3218019882e4ca10bc9eb490bba51c05b9b3b75 \
    https://github.com/Old-Man-Programmer/tree/archive/refs/tags/2.2.1/tree-2.2.1.tar.gz
mkdir -p "$B"
cp -u "$SRC"/*.c "$SRC"/*.h "$SRC"/Makefile "$B/"
cd "$B"
port_make CC="$PORT_CC" CFLAGS="-O2 -std=c11 -D_LARGEFILE64_SOURCE -D_FILE_OFFSET_BITS=64 -D_GNU_SOURCE" LDFLAGS= tree
port_package "$OUT" name=tree title=tree version=$PORT_VER type=console \
    "description=Draws a folder and all below it (/bin/tree)" \
    "author=Steve Baker" "category=Tools" bin=tree -- tree
