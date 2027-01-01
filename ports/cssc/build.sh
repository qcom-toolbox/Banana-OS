#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# GNU CSSC 1.4.1 for Banana OS: SCCS, the version control POSIX has (/bin/admin,
# delta, get, prs, rmdel, sact, unget, val, what, and sccs in front of them).
#     ports/cssc/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
export BANANA_MLIBC_DYNAMIC=1      # (linked with /lib/libc.so)
. "$(dirname "$0")/../port.sh"
port_fetch CSSC 1.4.1 d1bed0c80246ee4cd49d0aa45307c075d0876fe531057bb1c8b28f5330d651ef \
    https://ftp.gnu.org/gnu/cssc/CSSC-1.4.1.tar.gz https://ftpmirror.gnu.org/cssc/CSSC-1.4.1.tar.gz
# (it declares errno as an int, in two places: each thread has its own)
sed -i "/^ *extern int errno;/d" "$SRC/src/sccs.c"
# (it declares errno as an int, in two places: each thread has its own)
sed -i "/^ *extern int errno;/d" "$SRC/src/sccs.c"
CXX=$MLIBC/tools/banana-mlibc-c++
CXXFLAGS="-O2 -g0"
# (where they are on Banana OS, not on the machine that builds)
ac_cv_path_CONFIG_DIFF_COMMAND=/usr/bin/diff
ac_cv_path_PR=/usr/bin/pr
ac_cv_path_UNAME=/bin/uname
# (what gnulib cannot try when it is compiled elsewhere, and would replace)
gl_cv_func_gettimeofday_clobber=no
PORT_ENV="CXX CXXFLAGS ac_cv_path_CONFIG_DIFF_COMMAND gl_cv_func_gettimeofday_clobber ac_cv_path_PR ac_cv_path_UNAME"
port_configure --disable-dependency-tracking --prefix=/usr --libexecdir=/bin --with-valgrind=no
port_relink
{ make -j"$(nproc)" -C gl && make -j"$(nproc)" -C src; } > make.log 2>&1 || { grep -E "error:|Error [0-9]|undefined reference|cannot find" make.log | head -40; exit 1; }
# (sccs is the package's program: it looks for the others in $PATH; sccsdiff is a script)
P="admin cdc delta get prs prt rmdel sact unget val what"
port_package "$OUT" name=cssc "title=GNU CSSC" version=$PORT_VER type=console \
    "description=SCCS, the version control of UNIX: admin, get, delta, prs, what... (/bin/sccs)" \
    "author=Free Software Foundation" "category=Developer Tools" "bin=sccs,$(echo $P | tr ' ' ,)" \
    -- src/sccs $(for p in $P; do echo "$p=src/$p"; done) COPYING="$SRC/COPYING"
