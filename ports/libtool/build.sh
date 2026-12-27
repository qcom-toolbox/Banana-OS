#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# GNU Libtool 2.5.4 for Banana OS (/bin/libtoolize): puts what makes shared
# libraries on every system into a program's sources, for its `configure`.
# (Each program's configure makes its own ./libtool: there is none in /bin.)
#     ports/libtool/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch libtool 2.5.4 f81f5860666b0bc7d84baddefa60d1cb9fa6fceb2398cc3baca6afaa60266675 \
    https://ftp.gnu.org/gnu/libtool/libtool-2.5.4.tar.xz https://ftpmirror.gnu.org/libtool/libtool-2.5.4.tar.xz
# (its macros in its own folder, where aclocal finds them: ports/automake)
port_scripts --prefix=/usr --bindir=/bin --datadir=/usr/share/libtool --disable-shared
port_zip share.zip inst/usr/share/libtool
port_launcher libtoolize
port_package "$OUT" name=libtool "title=GNU Libtool" version=$PORT_VER type=console \
    "description=Puts what makes shared libraries into a program's sources (/bin/libtoolize)" \
    "author=Free Software Foundation" "category=Developer Tools" depends=automake bin=libtoolize \
    unpack=share.zip:/usr/share/libtool -- launcher share.zip libtoolize.sh=inst/bin/libtoolize
