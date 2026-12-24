#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# apps/app.mk's: mlibc built (ports/mlibc/build.sh) if FILE of its sysroot is
# not there. Run under the lock ports/port.sh takes for the same.
#     need-mlibc.sh FILE
[ -f "$1" ] && exit 0
P=$(cd "$(dirname "$0")/../ports/mlibc" && pwd)
# (an environment of its own: what make was given - its options, and an app's
# BUILD=, DATA=, UNPACK= - would go to the programs mlibc's build makes too)
env -i PATH="$PATH" HOME="${HOME:-/}" LC_ALL="${LC_ALL:-C.UTF-8}" TMPDIR="${TMPDIR:-/tmp}" \
    "$P/build.sh" > "$P/build/build.log" 2>&1 && exit 0
tail -30 "$P/build/build.log" >&2
exit 1
