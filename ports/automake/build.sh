#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# GNU Automake 1.17 for Banana OS (/bin/automake, /bin/aclocal): makes the
# Makefile.in files that go with a `configure` script. Perl scripts, with
# their files in /usr/share/automake: a package's folder is its own, so that
# of the macros (aclocal) is not one that all share. It names the others'.
#     ports/automake/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch automake 1.17 8920c1fc411e13b90bf704ef9db6f29d540e76d232cb3b2c9f4dc4cc599bd990 \
    https://ftp.gnu.org/gnu/automake/automake-1.17.tar.xz https://ftpmirror.gnu.org/automake/automake-1.17.tar.xz
# (Banana OS's perl has no threads)
am_cv_prog_PERL_ithreads=no port_scripts --prefix=/usr --bindir=/bin --datadir=/usr/share/automake
D=inst/usr/share/automake
printf '%s\n' '/usr/share/*/aclocal' /usr/share/aclocal /usr/local/share/aclocal > $D/aclocal/dirlist
port_zip share.zip $D
port_launcher automake
port_package "$OUT" name=automake "title=GNU Automake" version=$PORT_VER type=console \
    "description=Makes the Makefiles that go with a configure script (/bin/automake, /bin/aclocal)" \
    "author=Free Software Foundation" "category=Developer Tools" depends=autoconf \
    bin=automake,aclocal,automake-1.17,aclocal-1.17 unpack=share.zip:/usr/share/automake \
    -- launcher share.zip automake.sh=inst/bin/automake inst/bin/aclocal automake-1.17=inst/bin/automake aclocal-1.17=inst/bin/aclocal
