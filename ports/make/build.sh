#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# GNU make 4.4.1 for Banana OS (/bin/make, also gmake).
#     ports/make/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch make 4.4.1 dd16fb1d67bfab79a72f5e8390735c49e3e8e70b4945a15ab1f81ddb78658fb3 \
    https://ftp.gnu.org/gnu/make/make-4.4.1.tar.gz https://ftpmirror.gnu.org/make/make-4.4.1.tar.gz
port_configure --disable-nls --without-guile --disable-load --prefix=/usr --bindir=/bin
port_make
port_package "$OUT" name=make "title=GNU make" version=$PORT_VER type=console \
    "description=Builds what a Makefile describes (/bin/make)" \
    "author=Free Software Foundation" "category=Developer Tools" bin=make,gmake -- make
