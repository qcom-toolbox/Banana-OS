#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# util-linux 2.42 (GPL-2.0-or-later and others) for Banana OS: /bin/cal,
# /bin/dmesg, /bin/renice - the kernel's own commands on the 64-bit system
# before (dmesg reads the kernel's log through klogctl, renice changes nice
# values through setpriority). Built into the 64-bit system.
#     ports/util-linux/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
. "$(dirname "$0")/../port.sh"
port_fetch util-linux 2.42.4 fbd62a100ab7bb8746ba0661255c3c48185b1e9021507c624da01fbc696330ec \
    https://mirrors.edge.kernel.org/pub/linux/utils/util-linux/v2.42/util-linux-2.42.4.tar.xz \
    https://www.kernel.org/pub/linux/utils/util-linux/v2.42/util-linux-2.42.4.tar.xz
# (else configure asks the build machine's pkg-config)
PKG_CONFIG=false
# (compat/: the few Linux headers it asks for)
CPPFLAGS="-I$PORT_DIR/compat"
PORT_ENV="CPPFLAGS PKG_CONFIG"
port_configure --disable-all-programs --enable-cal --enable-dmesg \
    --without-ncurses --without-ncursesw --without-tinfo --without-systemd --without-udev \
    --without-python --without-readline --without-libmagic --without-cap-ng --without-econf \
    --without-btrfs --without-selinux --without-audit --without-utempter --without-user \
    --disable-nls --disable-asciidoc --disable-poman --disable-liblastlog2 --disable-pylibmount \
    --disable-shared --enable-static --prefix=/usr --sysconfdir=/etc
port_make
# (renice has no --enable switch, so --disable-all-programs leaves it out:
#  built here from its one file and util-linux's libcommon)
$SDK/tools/banana-cc -O2 -include "$B/config.h" -I"$B" -I"$SRC/include" -I"$PORT_DIR/compat" \
    -o "$B/renice" "$SRC/sys-utils/renice.c" "$B/.libs/libcommon.a"
# (three programs: /bin/cal the main one, /bin/dmesg and /bin/renice their own)
port_package "$OUT" name=util-linux title=util-linux version=$PORT_VER type=console \
    "description=util-linux's cal, dmesg and renice (in /bin)" \
    "author=Karel Zak and the util-linux developers" "category=System" bin=cal,dmesg,renice \
    -- cal dmesg renice
