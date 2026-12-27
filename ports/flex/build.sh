#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# flex 2.6.4 for Banana OS (/bin/flex, /bin/lex): makes a scanner in C or C++
# from patterns. It writes it with m4.
#     ports/flex/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
export BANANA_MLIBC_DYNAMIC=1      # (linked with /lib/libc.so)
. "$(dirname "$0")/../port.sh"
port_fetch flex 2.6.4 e87aae032bf07c26f85ac0ed3250998c37621d95f8bd748b31f15b33c45ee995 \
    https://github.com/westes/flex/releases/download/v2.6.4/flex-2.6.4.tar.gz
M4=/usr/bin/m4      # (where it is on Banana OS)
PORT_ENV="M4 ac_cv_func_malloc_0_nonnull ac_cv_func_realloc_0_nonnull"
ac_cv_func_malloc_0_nonnull=yes ac_cv_func_realloc_0_nonnull=yes      # (it cannot try them out)
# (its own scanner comes with it: no flex is made first to make it)
port_configure --disable-nls --disable-dependency-tracking --disable-bootstrap --disable-shared --enable-static \
    --prefix=/usr --bindir=/bin
port_make -C src
# (what a scanner in C++ includes, FlexLexer.h, comes with the C library's headers: /usr/include is theirs)
cmp "$SRC/src/FlexLexer.h" "$PORT_DIR/../libc-dev/FlexLexer.h"
port_package "$OUT" name=flex title=flex version=$PORT_VER type=console \
    "description=Makes a scanner from patterns, in C or C++ (/bin/flex, /bin/lex)" \
    "author=Vern Paxson and the flex project" "category=Developer Tools" depends=m4 bin=flex,lex,flex++ lib=libfl.a \
    -- src/flex libfl.a=src/.libs/libfl.a
