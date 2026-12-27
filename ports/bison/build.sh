#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# GNU Bison 3.8.2 for Banana OS (/bin/bison, /bin/yacc): makes a parser in C or
# C++ from a grammar. It writes it with m4, from /usr/share/bison.
#     ports/bison/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
export BANANA_MLIBC_DYNAMIC=1      # (linked with /lib/libc.so)
. "$(dirname "$0")/../port.sh"
port_fetch bison 3.8.2 9bba0214ccf7f1079c5d59210045227bcf619519840ebfa80cd3849cff5a5bf2 \
    https://ftp.gnu.org/gnu/bison/bison-3.8.2.tar.xz https://ftpmirror.gnu.org/bison/bison-3.8.2.tar.xz
M4=/usr/bin/m4      # (where it is on Banana OS)
PORT_ENV="M4"
port_configure --disable-nls --disable-dependency-tracking --prefix=/usr --bindir=/bin
port_make
rm -rf inst
make install DESTDIR="$B/inst" > install.log 2>&1 || { tail -20 install.log; exit 1; }
port_zip share.zip inst/usr/share/bison
port_package "$OUT" name=bison "title=GNU Bison" version=$PORT_VER type=console \
    "description=Makes a parser from a grammar, in C or C++ (/bin/bison, /bin/yacc)" \
    "author=Free Software Foundation" "category=Developer Tools" depends=m4 bin=bison,yacc lib=liby.a \
    unpack=share.zip:/usr/share/bison -- src/bison share.zip yacc=inst/bin/yacc liby.a=lib/liby.a
