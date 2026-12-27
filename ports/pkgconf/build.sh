#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# pkgconf 2.3.0 for Banana OS (/bin/pkg-config): the options to compile and link
# with a library, from the .pc file it installed.
#     ports/pkgconf/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
export BANANA_MLIBC_DYNAMIC=1      # (linked with /lib/libc.so)
. "$(dirname "$0")/../port.sh"
port_fetch pkgconf 2.3.0 3a9080ac51d03615e7c1910a0a2a8df08424892b5f13b0628a204d3fcce0ea8b \
    https://distfiles.ariadne.space/pkgconf/pkgconf-2.3.0.tar.xz
port_configure --disable-dependency-tracking --disable-shared --enable-static --prefix=/usr --bindir=/bin \
    --with-pkg-config-dir=/usr/local/lib/pkgconfig:/usr/local/share/pkgconfig:/usr/lib/pkgconfig:/usr/share/pkgconfig \
    --with-system-libdir=/lib:/usr/lib --with-system-includedir=/usr/include
port_make
rm -rf share
mkdir -p share/aclocal
cp "$SRC/pkg.m4" share/aclocal/      # (ports/automake: where aclocal looks)
port_zip share.zip share
port_package "$OUT" name=pkgconf title=pkgconf version=$PORT_VER type=console \
    "description=Says how to compile and link with an installed library (/bin/pkg-config)" \
    "author=The pkgconf authors" "category=Developer Tools" bin=pkgconf,pkg-config \
    unpack=share.zip:/usr/share/pkgconf -- pkgconf share.zip
