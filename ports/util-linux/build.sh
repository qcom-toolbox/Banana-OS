#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# util-linux 2.42 (GPL-2.0-or-later and others) for Banana OS: /bin/cal,
# /bin/dmesg, /bin/renice, /bin/lscpu - the kernel's own commands on the
# 64-bit system before (dmesg reads the kernel's log through klogctl, renice
# changes nice values through setpriority, lscpu reads /proc/cpuinfo and
# /sys/devices/system/cpu). Built into the 64-bit system.
#     ports/util-linux/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch util-linux 2.42.4 fbd62a100ab7bb8746ba0661255c3c48185b1e9021507c624da01fbc696330ec \
    https://mirrors.edge.kernel.org/pub/linux/utils/util-linux/v2.42/util-linux-2.42.4.tar.xz \
    https://www.kernel.org/pub/linux/utils/util-linux/v2.42/util-linux-2.42.4.tar.xz
# (else configure asks the build machine's pkg-config)
PKG_CONFIG=false
# (compat/: the few Linux headers it asks for)
# (copy_file_range: mlibc declares it, mlibc-config.site says the system has none, and
#  util-linux would define its own; dmesg, cal, renice and lscpu do not call it)
CPPFLAGS="-I$PORT_DIR/compat -DHAVE_COPY_FILE_RANGE=1"
PORT_ENV="CPPFLAGS PKG_CONFIG"
# (lscpu-virt.c keeps a sigsetjmp in a jmp_buf: glibc's are the same type, the SDK's not)
sed -i 's/^static jmp_buf segv_handler_env;/static sigjmp_buf segv_handler_env;/' "$SRC/sys-utils/lscpu-virt.c"
port_configure --disable-all-programs --enable-cal --enable-dmesg --enable-lscpu --enable-libsmartcols \
    --without-ncurses --without-ncursesw --without-tinfo --without-systemd --without-udev \
    --without-python --without-readline --without-libmagic --without-cap-ng --without-econf \
    --without-btrfs --without-selinux --without-audit --without-utempter --without-user \
    --disable-nls --disable-asciidoc --disable-poman --disable-liblastlog2 --disable-pylibmount \
    --disable-shared --enable-static --prefix=/usr --sysconfdir=/etc
port_make
# (renice has no --enable switch, so --disable-all-programs leaves it out:
#  built here from its one file and util-linux's libcommon)
$PORT_CC -O2 -DHAVE_COPY_FILE_RANGE=1 -include "$B/config.h" -I"$B" -I"$SRC/include" -I"$PORT_DIR/compat" \
    -o "$B/renice" "$SRC/sys-utils/renice.c" "$B/.libs/libcommon.a"
# (four programs: /bin/cal the main one, /bin/dmesg, /bin/renice, /bin/lscpu their own)
port_package "$OUT" name=util-linux title=util-linux version=$PORT_VER type=console \
    "description=util-linux's cal, dmesg, renice and lscpu (in /bin)" \
    "author=Karel Zak and the util-linux developers" "category=System" bin=cal,dmesg,renice,lscpu \
    -- cal dmesg renice lscpu
