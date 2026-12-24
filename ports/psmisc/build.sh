#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# psmisc 23.7 for Banana OS: /bin/killall, pstree, fuser and prtstat.
#     ports/psmisc/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch psmisc 23.7 58c55d9c1402474065adae669511c191de374b0871eec781239ab400b907c327 \
    https://downloads.sourceforge.net/project/psmisc/psmisc/psmisc-23.7.tar.xz
# (<errno.h> declares it here, without the const)
sed -i '/^extern const char \*__progname;$/d' "$SRC/src/pstree.c"
NC=$PORT_DIR/../ncurses/build/x86_64
[ -f "$NC/lib/libncursesw.a" ] || { echo "psmisc: build ports/ncurses first"; exit 1; }
mkdir -p "$PORT_DIR/build/lib"
ln -sf "$NC/lib/libncursesw.a" "$PORT_DIR/build/lib/libtinfo.a"
CPPFLAGS="-I$NC/include"
LDFLAGS="-L$PORT_DIR/build/lib"
ac_cv_func_malloc_0_nonnull=yes
ac_cv_func_realloc_0_nonnull=yes
PORT_ENV="CPPFLAGS LDFLAGS ac_cv_func_malloc_0_nonnull ac_cv_func_realloc_0_nonnull"
port_configure --disable-nls --disable-harden-flags --prefix=/usr --bindir=/bin
port_make src/killall src/pstree src/fuser src/prtstat
port_package "$OUT" name=psmisc title=psmisc version=$PORT_VER type=console \
    "description=killall, pstree (the processes as a tree), fuser (who has a file open), prtstat" \
    "author=Werner Almesberger, Craig Small" "category=System" bin=killall,pstree,fuser,prtstat \
    -- src/killall pstree=src/pstree fuser=src/fuser prtstat=src/prtstat
