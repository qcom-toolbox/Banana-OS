#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# GNU gzip 1.14 for Banana OS (/bin/gzip) and its scripts (gunzip, zcat, zgrep,
# zless...).   ports/gzip/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch gzip 1.14 01a7b881bd220bfdf615f97b8718f80bdfd3f6add385b993dcf6efd14e8c0ac6 \
    https://ftp.gnu.org/gnu/gzip/gzip-1.14.tar.xz https://ftpmirror.gnu.org/gzip/gzip-1.14.tar.xz
port_configure --prefix=/usr --bindir=/bin
port_make
S=
for f in gunzip zcat zcmp zdiff zegrep zfgrep zforce zgrep zless zmore znew gzexe; do S="$S $f=$f"; done
port_package "$OUT" name=gzip "title=GNU gzip" version=$PORT_VER type=console \
    "description=Compresses files (/bin/gzip), gunzip, zcat, zgrep, zless and the others" \
    "author=Free Software Foundation" "category=System" \
    bin=gzip,gunzip,zcat,zcmp,zdiff,zegrep,zfgrep,zforce,zgrep,zless,zmore,znew,gzexe -- gzip $S
