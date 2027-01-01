#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# paxmirabilis (MirBSD's pax, BSD and MirOS licences) for Banana OS: /bin/pax,
# POSIX's archiver, and /bin/cpio, the same program (tar stays GNU's).
#     ports/pax/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
export BANANA_MLIBC_DYNAMIC=1      # (linked with /lib/libc.so)
. "$(dirname "$0")/../port.sh"
# (fts(3), the walk through a folder's files, which mlibc has not)
port_fetch musl-fts 1.2.7 49ae567a96dbab22823d045ffebe0d6b14b9b799925e9ca9274d47d26ff482a6 \
    https://github.com/void-linux/musl-fts/archive/refs/tags/v1.2.7/musl-fts-1.2.7.tar.gz
FTS=$SRC
# (Debian's copy: its author's site has only a cpio archive)
port_fetch pax 20240817 e955d5d3af97aede0a3f463a9a59b83e8d1083aaf142eb6f388c549a7d182e6b \
    http://deb.debian.org/debian/pool/main/p/pax/pax_20240817.orig.tar.gz \
    https://snapshot.debian.org/archive/debian/20260101T000000Z/pool/main/p/pax/pax_20240817.orig.tar.gz
mkdir -p "$B"
SRC=$PORT_DIR/src/pax         # (the archive's own folder has no version in its name)
cp -ru "$SRC"/*.c "$SRC"/*.h "$SRC"/.linked "$B/"
cp "$FTS/fts.c" "$FTS/fts.h" "$B/"
rm -f "$B/reallocarray.c"    # (the C library's own)
: > "$B/config.h"
cd "$B"
# (its Build.sh would run what it compiles: these are its answers)
Y= N=
for h in UTMP_H SYS_TIME_H TIME_H BOTH_TIME_H SYS_RESOURCE_H SYS_SYSMACROS_H GRP_H PATHS_H STDINT_H STRINGS_H UTIME_H \
         CAN_INTTYPES CAN_UCBINTS CAN_ULONG ATTRIBUTE_FORMAT ATTRIBUTE_NONNULL ATTRIBUTE_NORETURN ATTRIBUTE_PURE ATTRIBUTE_UNUSED ATTRIBUTE_USED \
         DPRINTF FCHMODAT FCHOWNAT FUTIMENS LCHOWN LINKAT REALLOCARRAY STRLCPY STRLCAT UTIMENSAT UTIMES OFFT_LONG TIMET_LONG TIMET_LARGE ST_MTIMENSEC; do Y="$Y -DHAVE_$h=1"; done
for h in SYS_MKDEV_H SYS_MTIO_H UTMPX_H VIS_H ATTRIBUTE_BOUNDED FUTIMES LCHMOD LUTIMES PLEDGE SETPGENT STRMODE STRTONUM UG_FROM_UGID UGID_FROM_UG; do N="$N -DHAVE_$h=0"; done
$PORT_CC -O2 -D_GNU_SOURCE $Y $N -DHAVE_DECL_MAX=0 -DHAVE_DECL_UINTMAX_MAX=1 -DHAVE_DIRFD=1 -DUT_NAMESIZE=32 '-DMBSDPORT_H="compat.h"' -Dst_atimensec=st_atim.tv_nsec -Dst_ctimensec=st_ctim.tv_nsec -Dst_mtimensec=st_mtim.tv_nsec \
    -I. -o pax *.c
# (its licence is at the top of each file)
{ echo "pax, cpio:"; sed -n "/^\/\*-/,/^ \*\//p" pax.c | sed "s/^[ \/]\*[-\/]\{0,1\} \{0,1\}//"; echo "fts.c (musl-fts):"; cat "$FTS/COPYING"; } > COPYING
port_package "$OUT" name=pax title=pax version=$PORT_VER type=console \
    "description=Archives, POSIX's way: pax, and cpio (/bin/pax, /bin/cpio)" \
    "author=Keith Muller and mirabilos" "category=Tools" bin=pax,cpio -- pax COPYING
