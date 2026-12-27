#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# GNU Autoconf 2.72 for Banana OS (/bin/autoconf, autoreconf...): makes the
# `configure` script of sources that came from a repository. Scripts in sh and
# Perl, with their macros in /usr/share/autoconf.
#     ports/autoconf/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch autoconf 2.72 ba885c1319578d6c94d46e9b0dceb4014caafe2490e437a0dbca3f270a223f5a \
    https://ftp.gnu.org/gnu/autoconf/autoconf-2.72.tar.xz https://ftpmirror.gnu.org/autoconf/autoconf-2.72.tar.xz
port_scripts --prefix=/usr --bindir=/bin
port_zip share.zip inst/usr/share/autoconf
port_launcher autoconf
port_package "$OUT" name=autoconf "title=GNU Autoconf" version=$PORT_VER type=console \
    "description=Makes the configure script of a program's sources (/bin/autoconf, /bin/autoreconf)" \
    "author=Free Software Foundation" "category=Developer Tools" depends=m4,perl \
    bin=autoconf,autoheader,autom4te,autoreconf,autoscan,autoupdate,ifnames unpack=share.zip:/usr/share/autoconf \
    -- launcher share.zip autoconf.sh=inst/bin/autoconf inst/bin/autoheader inst/bin/autom4te inst/bin/autoreconf \
    inst/bin/autoscan inst/bin/autoupdate inst/bin/ifnames "COPYING.EXCEPTION=$SRC/COPYING.EXCEPTION" "COPYINGv3=$SRC/COPYINGv3"
