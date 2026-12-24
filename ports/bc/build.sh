#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# GNU bc 1.08.2 for Banana OS: the calculators /bin/bc and /bin/dc.
#     ports/bc/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch bc 1.08.2 ae470fec429775653e042015edc928d07c8c3b2fc59765172a330d3d87785f86 \
    https://ftp.gnu.org/gnu/bc/bc-1.08.2.tar.gz https://ftpmirror.gnu.org/bc/bc-1.08.2.tar.gz
# (bc -l's library, which a bc compiles, is in the archive: libmath.h)
touch "$SRC/bc/libmath.h"
port_configure --without-readline --prefix=/usr --bindir=/bin
port_make -C lib
port_make -C bc bc
port_make -C dc dc
port_package "$OUT" name=bc "title=GNU bc" version=$PORT_VER type=console \
    "description=Calculators of any precision (/bin/bc, /bin/dc)" \
    "author=Free Software Foundation" "category=Tools" bin=bc,dc -- bc/bc dc=dc/dc
