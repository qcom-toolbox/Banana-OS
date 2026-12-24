#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# tmux 3.5a for Banana OS (/bin/tmux): several terminals in one, which go on when
# it is closed. With libevent 2.1.12, built here too.
#     ports/tmux/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch libevent 2.1.12-stable 92e6de1be9ec176428fd2367677e61ceffc2ee1cb119035037a27d346b0403bb \
    https://github.com/libevent/libevent/releases/download/release-2.1.12-stable/libevent-2.1.12-stable.tar.gz
top=$B
B=$PORT_DIR/build/libevent
port_configure --disable-shared --enable-static --disable-openssl --disable-samples --disable-libevent-regress --disable-debug-mode --prefix="$PORT_DIR/build/ev"
port_make
make install > install.log 2>&1 || { tail -20 install.log; exit 1; }
B=$top
port_fetch tmux 3.5a 16216bd0877170dfcc64157085ba9013610b12b082548c7c9542cc0103198951 \
    https://github.com/tmux/tmux/releases/download/3.5a/tmux-3.5a.tar.gz
NC=$PORT_DIR/../ncurses/build/x86_64
[ -f "$NC/lib/libncursesw.a" ] || { echo "tmux: build ports/ncurses first"; exit 1; }
mkdir -p "$PORT_DIR/build/lib"
ln -sf "$NC/lib/libncursesw.a" "$PORT_DIR/build/lib/libtinfo.a"
mkdir -p "$PORT_DIR/build/inc"
ln -sf "$NC/include/curses.h" "$PORT_DIR/build/inc/ncurses.h"
CPPFLAGS="-I$PORT_DIR/build/ev/include -I$PORT_DIR/build/inc -I$NC/include"
LDFLAGS="-L$PORT_DIR/build/ev/lib -L$PORT_DIR/build/lib"
PKG_CONFIG=false
LIBEVENT_CORE_CFLAGS="-I$PORT_DIR/build/ev/include"
LIBEVENT_CORE_LIBS="-L$PORT_DIR/build/ev/lib -levent_core"
LIBTINFO_CFLAGS="-I$PORT_DIR/build/inc -I$NC/include"
LIBTINFO_LIBS="-L$PORT_DIR/build/lib -ltinfo"
PORT_ENV="CPPFLAGS LDFLAGS PKG_CONFIG LIBEVENT_CORE_CFLAGS LIBEVENT_CORE_LIBS LIBTINFO_CFLAGS LIBTINFO_LIBS"
port_configure --disable-utf8proc --disable-systemd --sysconfdir=/etc --prefix=/usr --bindir=/bin
port_make
port_package "$OUT" name=tmux title=tmux version=$PORT_VER type=console \
    "description=Several terminals in one, which go on when it is closed (/bin/tmux)" \
    "author=Nicholas Marriott and others" "category=Tools" bin=tmux -- tmux "COPYING.libevent=$PORT_DIR/src/libevent-2.1.12-stable/LICENSE"
