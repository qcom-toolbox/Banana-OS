#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# GNU patch 2.8 for Banana OS (/bin/patch).   ports/patch/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch patch 2.8 f87cee69eec2b4fcbf60a396b030ad6aa3415f192aa5f7ee84cad5e11f7f5ae3 \
    https://ftp.gnu.org/gnu/patch/patch-2.8.tar.xz https://ftpmirror.gnu.org/patch/patch-2.8.tar.xz
port_configure --disable-xattr --prefix=/usr --bindir=/bin
port_make
port_package "$OUT" name=patch "title=GNU patch" version=$PORT_VER type=console \
    "description=Applies a diff's changes to files (/bin/patch)" \
    "author=Free Software Foundation" "category=Developer Tools" bin=patch -- src/patch
