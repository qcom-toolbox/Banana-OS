#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# GNU m4 1.4.20 for Banana OS (/bin/m4).
#     ports/m4/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch m4 1.4.20 e236ea3a1ccf5f6c270b1c4bb60726f371fa49459a8eaaebc90b216b328daf2b \
    https://ftp.gnu.org/gnu/m4/m4-1.4.20.tar.xz https://ftpmirror.gnu.org/m4/m4-1.4.20.tar.xz
port_configure --disable-nls --prefix=/usr --bindir=/bin
port_make
port_package "$OUT" name=m4 "title=GNU M4" version=$PORT_VER type=console \
    "description=A macro processor (/bin/m4)" \
    "author=Free Software Foundation" "category=Developer Tools" bin=m4 -- src/m4
