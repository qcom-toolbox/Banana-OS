#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# bzip2 1.0.8 for Banana OS: /bin/bzip2 (bunzip2, bzcat), bzip2recover, bzgrep and
# the others; tar xjf uses it.
#     ports/bzip2/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch bzip2 1.0.8 ab5a03176ee106d3f0fa90e381da478ddae405918153cca248e682cd0c4a2269 \
    https://sourceware.org/pub/bzip2/bzip2-1.0.8.tar.gz
mkdir -p "$B"
cp -u "$SRC"/*.c "$SRC"/*.h "$SRC"/words* "$SRC"/Makefile "$B/"
cd "$B"
port_make CC="$PORT_CC" CFLAGS="-O2 -Wall -Winline -D_FILE_OFFSET_BITS=64" bzip2 bzip2recover
port_package "$OUT" name=bzip2 title=bzip2 version=$PORT_VER type=console \
    "description=Compresses files to .bz2 (/bin/bzip2), bunzip2, bzcat, bzgrep and the others" \
    "author=Julian Seward" "category=System" \
    bin=bzip2,bunzip2,bzcat,bzip2recover,bzdiff,bzcmp,bzgrep,bzegrep,bzfgrep,bzmore,bzless \
    -- bzip2 bzip2recover "bzdiff=$SRC/bzdiff" "bzcmp=$SRC/bzdiff" "bzgrep=$SRC/bzgrep" "bzegrep=$SRC/bzgrep" "bzfgrep=$SRC/bzgrep" "bzmore=$SRC/bzmore" "bzless=$SRC/bzmore"
