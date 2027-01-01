#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# MuPDF 1.28.7 for Banana OS (/bin/mutool): draws the pages of PDFs, which is
# what printers that take no PDF need (apps/print/raster.c).
#     ports/mupdf/build.sh <output.bpk>
# Without what prints nothing: JavaScript, e-books, office files. Its own
# fonts: the 14 every PDF reader has, and one for Chinese and Japanese.
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch mupdf 1.28.7-source 4052527c5064dc15033f8c2d842665afd409be520c9f52945ef703e5dec9d3ea \
    https://mupdf.com/downloads/archive/mupdf-1.28.7-source.tar.gz
PORT_VER=1.28.7
sum=$( (cat "$0"; port_toolchain) | sha256sum | cut -d" " -f1)
[ "$(cat "$B/.built" 2>/dev/null)" = "$sum" ] || { rm -rf "$B"; mkdir -p "$B"; }
make -C "$SRC" -j"$(nproc)" OS=banana build=release OUT="$B" CC="$PORT_CC" AR=ar RANLIB=ranlib HAVE_OBJCOPY=no \
    mujs=no html=no xps=no svg=no extract=no brotli=yes tofu=yes tofu_cjk_ext=yes HAVE_X11=no HAVE_GLUT=no HAVE_CURL=no HAVE_LIBCRYPTO=no \
    "$B/mutool" > "$PORT_DIR/build/build.log" 2>&1 || { tail -30 "$PORT_DIR/build/build.log"; exit 1; }
echo "$sum" > "$B/.built"
cd "$B"
port_package "$OUT" name=mupdf title=MuPDF version=$PORT_VER type=console \
    "description=Draws PDFs as pictures: for printers that take no PDF (/bin/mutool)" \
    "author=Artifex Software" "category=Tools" bin=mutool -- mutool
