#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# GNU grep 3.11 for Banana OS (/bin/grep; regular expressions: POSIX basic,
# extended, fixed strings; Perl ones, grep -P, with PCRE2 10.45, built here
# too).   ports/grep/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch pcre2 10.45 21547f3516120c75597e5b30a992e27a592a31950b5140e7b8bfde3f192033c4 \
    https://github.com/PCRE2Project/pcre2/releases/download/pcre2-10.45/pcre2-10.45.tar.bz2
top=$B
B=$PORT_DIR/build/pcre2
port_configure --disable-shared --enable-static --disable-jit --disable-pcre2grep-libz --disable-pcre2grep-libbz2 --prefix=/usr
port_make libpcre2-8.la
B=$top
PCRE_CFLAGS="-I$PORT_DIR/build/pcre2/src -DPCRE2_STATIC"
PCRE_LIBS="$PORT_DIR/build/pcre2/.libs/libpcre2-8.a"
PORT_ENV="PCRE_CFLAGS PCRE_LIBS"
port_fetch grep 3.11 1db2aedde89d0dea42b16d9528f894c8d15dae4e190b59aecc78f5a951276eab \
    https://ftp.gnu.org/gnu/grep/grep-3.11.tar.xz https://ftpmirror.gnu.org/grep/grep-3.11.tar.xz
port_configure --disable-nls --enable-perl-regexp --prefix=/usr --bindir=/bin
port_make
# (egrep, fgrep: the commands of before POSIX, which scripts still call)
printf '#!/bin/sh\nexec grep -E "$@"\n' > egrep
printf '#!/bin/sh\nexec grep -F "$@"\n' > fgrep
port_package "$OUT" name=grep "title=GNU grep" version=$PORT_VER type=console \
    "description=Searches files for lines that match a pattern (/bin/grep, egrep, fgrep)" \
    "author=Free Software Foundation" "category=Developer Tools" bin=grep,egrep,fgrep -- src/grep egrep fgrep "LICENCE.pcre2=$PORT_DIR/src/pcre2-10.45/LICENCE.md"
