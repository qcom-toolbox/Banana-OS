#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Zstandard 1.5.7 for Banana OS: /bin/zstd (unzstd, zstdcat, zstdmt), zstdgrep,
# zstdless; tar x uses it for .tar.zst.
#     ports/zstd/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch zstd 1.5.7 eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3 \
    https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz
rm -rf "$B/t"; mkdir -p "$B"
cp -a "$SRC" "$B/t"
cd "$B/t"
port_make -C programs CC="$PORT_CC" CFLAGS="-O2 -D_GNU_SOURCE" HAVE_ZLIB=0 HAVE_LZMA=0 HAVE_LZ4=0 BACKTRACE=0 HAVE_THREAD=1 zstd
cd "$B"
port_package "$OUT" name=zstd title=Zstandard version=$PORT_VER type=console \
    "description=Compresses files to .zst, fast (/bin/zstd), unzstd, zstdcat, zstdgrep, zstdless" \
    "author=Meta Platforms" "category=System" \
    bin=zstd,unzstd,zstdcat,zstdmt,zstdgrep,zstdless -- t/programs/zstd zstdgrep=t/programs/zstdgrep zstdless=t/programs/zstdless
