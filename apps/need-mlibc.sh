#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# apps/app.mk's: mlibc built (ports/mlibc/build.sh) if FILE of its sysroot is
# not there. Run under the lock ports/port.sh takes for the same.
#     need-mlibc.sh FILE
[ -f "$1" ] && exit 0
P=$(cd "$(dirname "$0")/../ports/mlibc" && pwd)
# (that make's options are not for mlibc's build: with -B it would refuse the
# sysroot it has just made)
unset MAKEFLAGS MFLAGS MAKELEVEL
"$P/build.sh" > "$P/build/build.log" 2>&1 && exit 0
tail -30 "$P/build/build.log" >&2
exit 1
