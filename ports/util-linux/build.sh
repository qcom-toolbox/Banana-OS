#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# util-linux 2.42 (GPL-2.0-or-later and others) for Banana OS: /bin/cal,
# /bin/dmesg, /bin/renice, /bin/lscpu - the kernel's own commands on the
# 64-bit system before (dmesg reads the kernel's log through klogctl, renice
# changes nice values through setpriority, lscpu reads /proc/cpuinfo and
# /sys/devices/system/cpu) - and what scripts use: flock, setsid, getopt,
# column, rev, look, col, colrm, hexdump (hd), namei, mcookie, fallocate,
# prlimit, taskset, logger, ipcs, ipcrm, ipcmk, mesg.
# Built into the 64-bit system.
#     ports/util-linux/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
export BANANA_MLIBC_DYNAMIC=1      # (linked with /lib/libc.so)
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
# (how many processors a mask has bits for: Linux's own call says it, else nobody)
sed -i 's/^#ifdef SYS_sched_getaffinity$/\treturn CPU_SETSIZE;\n#if 0/' "$SRC/lib/cpuset.c"
# (struct ipc_perm's key, by mlibc's name for it)
sed -i 's/^# define KEY key$/# define KEY __ipc_perm_key/' "$SRC/sys-utils/ipcutils.h"
port_configure --disable-all-programs --enable-cal --enable-dmesg --enable-lscpu --enable-libsmartcols \
    --without-ncurses --without-ncursesw --without-tinfo --without-systemd --without-udev \
    --without-python --without-readline --without-libmagic --without-cap-ng --without-econf \
    --without-btrfs --without-selinux --without-audit --without-utempter --without-user \
    --disable-nls --disable-asciidoc --disable-poman --disable-liblastlog2 --disable-pylibmount \
    --disable-shared --enable-static --prefix=/usr --sysconfdir=/etc
port_make
# (these have no --enable switch, so --disable-all-programs leaves them out:
#  built here from their files and util-linux's libraries)
one() {      # one NAME sources...
    local n=$1 f s=
    shift
    for f in "$@"; do s="$s $SRC/$f"; done
    $PORT_CC -O2 -DHAVE_COPY_FILE_RANGE=1 -DHAVE_PRLIMIT=1 -include "$B/config.h" -I"$B" -I"$SRC/include" -I"$PORT_DIR/compat" \
        -I"$SRC/libsmartcols/src" -I"$B/libsmartcols/src" -o "$B/$n" $s \
        "$B/.libs/libsmartcols.a" "$B/.libs/libtcolors.a" "$B/.libs/libcommon.a"
}
one renice sys-utils/renice.c
one flock sys-utils/flock.c lib/monotonic.c lib/timer.c
one fallocate sys-utils/fallocate.c
one setsid sys-utils/setsid.c
one getopt misc-utils/getopt.c
one look misc-utils/look.c
one namei misc-utils/namei.c lib/idcache.c
one mcookie misc-utils/mcookie.c lib/md5.c
one rev text-utils/rev.c
one col text-utils/col.c
one colrm text-utils/colrm.c
one column text-utils/column.c
one prlimit sys-utils/prlimit.c
one taskset schedutils/taskset.c
one logger misc-utils/logger.c lib/strv.c
one ipcs sys-utils/ipcs.c sys-utils/ipcutils.c
one ipcrm sys-utils/ipcrm.c sys-utils/ipcutils.c
one ipcmk sys-utils/ipcmk.c lib/randutils.c
one mesg term-utils/mesg.c
one hexdump text-utils/hexdump-conv.c text-utils/hexdump-display.c text-utils/hexdump.c text-utils/hexdump-parse.c
MORE="dmesg logger renice prlimit taskset lscpu flock fallocate setsid getopt look namei mcookie rev col colrm column hexdump ipcs ipcrm ipcmk mesg"
# (/bin/cal is the main program, the others their own; hd is hexdump -C)
printf '#!/bin/sh\nexec hexdump -C "$@"\n' > "$B/hd"
port_package "$OUT" name=util-linux title=util-linux version=$PORT_VER type=console \
    "description=util-linux's cal, dmesg, renice, lscpu, flock, setsid, getopt, column, rev, hexdump, logger and more (in /bin)" \
    "author=Karel Zak and the util-linux developers" "category=System" "bin=cal,$(echo $MORE hd | tr ' ' ,)" \
    -- cal $MORE hd
