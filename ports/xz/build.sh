#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# XZ Utils 5.8.1 for Banana OS: /bin/xz (unxz, xzcat, lzma), xzgrep, xzless and
# the others; tar xJf uses it.
#     ports/xz/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch xz 5.8.1 0b54f79df85912504de0b14aec7971e3f964491af1812d83447005807513cd9e \
    https://github.com/tukaani-project/xz/releases/download/v5.8.1/xz-5.8.1.tar.xz
port_configure --disable-nls --disable-shared --enable-static --disable-doc --enable-sandbox=no --prefix=/usr --bindir=/bin
port_make
S=
for f in xzdiff xzcmp=xzdiff xzgrep xzegrep=xzgrep xzfgrep=xzgrep xzless xzmore; do S="$S ${f%=*}=src/scripts/${f#*=}"; done
port_package "$OUT" name=xz "title=XZ Utils" version=$PORT_VER type=console \
    "description=Compresses files to .xz and .lzma (/bin/xz), unxz, xzcat, xzgrep, xzless and the others" \
    "author=The Tukaani Project" "category=System" \
    bin=xz,unxz,xzcat,lzma,unlzma,lzcat,xzdiff,xzcmp,xzgrep,xzegrep,xzfgrep,xzless,xzmore,lzmainfo -- src/xz/xz lzmainfo=src/lzmainfo/lzmainfo $S
