#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# What a C compiler needs of the C library (mlibc, ports/mlibc) and of the
# system: the headers, unpacked into /usr/include (Linux's own for user space
# too: linux/, asm/), and in /lib the start files, the static library and
# banana.h's (libbanana.a). Its program is getconf.
#     ports/libc-dev/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
S=$MLIBC/build/sysroot
rm -rf "$B"
mkdir -p "$B"
cd "$B"
"$PORT_CC" -dynamic -O2 -Wall -o getconf "$PORT_DIR/getconf.c"
# (GCC's crtbegin.o has __dso_handle: these give way to it)
for f in crt1.o Scrt1.o; do
    case $f in S*) cp "$S/lib/dynamic/$f" . ;; *) cp "$S/lib/$f" . ;; esac
    objcopy --weaken-symbol=__dso_handle "$f"
done
python3 - "$S/include" <<'PY'
import os, sys, zipfile
top = sys.argv[1]
z = zipfile.ZipFile("include.zip", "w", zipfile.ZIP_DEFLATED)
for root, dirs, files in os.walk(top):
    dirs.sort()
    if root == top and "banana-mlibc" in dirs:
        dirs.remove("banana-mlibc")       # (for the build machine's libstdc++)
    for f in sorted(files):
        p = os.path.join(root, f)
        z.write(p, os.path.relpath(p, top))
z.close()
PY
# (port_package takes the symbols out of every ELF file: not of these two)
strip() { case $3 in *.o) cp "$3" "$2" ;; *) command strip "$@" ;; esac; }
A=
for f in "$S"/lib/*.a; do A="$A $(basename "$f")=$f"; done
L=$(for f in "$S"/lib/*.a; do printf '%s,' "$(basename "$f")"; done)
SRC=$MLIBC/src/mlibc-7.0.0
# shellcheck disable=SC2086
port_package "$OUT" name=libc-dev "title=C library headers" version=7.0.0 type=console \
    "description=The C library's headers and static library, for GCC (/usr/include), and getconf" \
    "author=The mlibc and Banana OS authors" "category=Developer Tools" \
    bin=getconf "lib=${L}crt1.o,Scrt1.o" unpack=include.zip:/usr/include \
    -- getconf include.zip crt1.o Scrt1.o $A
