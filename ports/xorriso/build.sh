#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# GNU xorriso 1.5.6.pl02 for Banana OS (/bin/xorriso): makes and changes ISO
# 9660 images - the system's own is made with it. With zlib (zisofs).
#     ports/xorriso/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
export BANANA_MLIBC_DYNAMIC=1      # (linked with /lib/libc.so)
. "$(dirname "$0")/../port.sh"
top=$B
D=$PORT_DIR/build/deps
B=$PORT_DIR/build/zlib
port_fetch zlib 1.3.1 38ef96b8dfe510d42707d9c781877914792541133e1870841463bfa73f883e32 \
    https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.xz https://zlib.net/fossils/zlib-1.3.1.tar.xz
ZLIB_LICENSE=$SRC/LICENSE
if [ ! -f "$D/lib/libz.a" ]; then
    rm -rf "$B"
    cp -r "$SRC" "$B"
    (cd "$B" && CC=$PORT_CC CFLAGS="-O2 -g0" ./configure --static --prefix="$D" > configure.log 2>&1 && make libz.a > make.log 2>&1 &&
        mkdir -p "$D/lib" "$D/include" && cp zlib.h zconf.h "$D/include/" && cp libz.a "$D/lib/") || { tail -20 "$B"/*.log; exit 1; }
fi
port_fetch xorriso 1.5.6 786f9f5df9865cc5b0c1fecee3d2c0f5e04cab8c9a859bd1c9c7ccd4964fdae1 \
    https://ftp.gnu.org/gnu/xorriso/xorriso-1.5.6.pl02.tar.gz https://ftpmirror.gnu.org/xorriso/xorriso-1.5.6.pl02.tar.gz
B=$top
# (no burner here: images only)
CPPFLAGS="-I$D/include -DLibburn_use_sg_dummY"
LDFLAGS="-L$D/lib"
PORT_ENV="CPPFLAGS LDFLAGS"
port_configure --disable-libreadline --disable-libedit --disable-libacl --disable-xattr --disable-libbz2 --disable-libcdio \
    --enable-libjte=no --disable-launch-frontend --enable-pkg-check-modules=no --prefix=/usr --bindir=/bin
port_make
port_package "$OUT" name=xorriso "title=GNU xorriso" version=1.5.6.pl02 type=console \
    "description=Makes, reads and changes ISO 9660 images (/bin/xorriso, xorrisofs, osirrox)" \
    "author=Thomas Schmitt, the libburnia project" "category=Developer Tools" \
    bin=xorriso,xorrisofs,osirrox -- xorriso/xorriso "LICENSE.zlib=$ZLIB_LICENSE"
