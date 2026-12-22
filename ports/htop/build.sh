#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# htop 3.5.3 (GPL-2.0+) for Banana OS: /bin/htop, and /bin/top as htop too.
# Its Linux backend reads the system from /proc (kernel/procfs.c), on
# ncurses (ports/ncurses: built first). Built into the 64-bit system.
#     ports/htop/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch htop 3.5.3 a8b164386494cb85bb255a415a3f5f80afe7a0c4491da5d113b3a0f951087e65 \
    https://github.com/htop-dev/htop/releases/download/3.5.3/htop-3.5.3.tar.xz
NC=$PORT_DIR/../ncurses/build/x86_64
[ -f "$NC/lib/libncursesw.a" ] || { echo "htop: build ports/ncurses first"; exit 1; }
# (htop includes <ncursesw/curses.h>: the ncurses build keeps its headers in include/)
mkdir -p "$PORT_DIR/build/inc"
ln -sfn "$NC/include" "$PORT_DIR/build/inc/ncursesw"
CPPFLAGS="-I$PORT_DIR/compat -I$PORT_DIR/build/inc -I$NC/include"
LDFLAGS="-L$NC/lib"
# (else configure asks the build machine's pkg-config, which adds its -ltinfo)
PKG_CONFIG=false
PORT_ENV="CPPFLAGS LDFLAGS PKG_CONFIG"
port_configure --enable-unicode --disable-sensors --disable-hwloc --disable-capabilities --disable-delayacct \
    --disable-unwind --disable-affinity --disable-openvz --disable-vserver --disable-ancient-vserver \
    --disable-backtrace --sysconfdir=/etc --prefix=/usr
port_make
port_package "$OUT" name=htop title=htop version=$PORT_VER type=console \
    "description=htop: an interactive process viewer (/bin/htop, and /bin/top)" \
    "author=Hisham Muhammad and the htop developers" "category=System" bin=htop,top \
    -- htop "COPYING=$SRC/COPYING"
