#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# What a C compiler needs of the C library (mlibc, ports/mlibc) and of the
# system: the headers, unpacked into /usr/include (Linux's own for user space
# too: linux/, asm/), and in /lib the start files, the static library and
# banana.h's (libbanana.a). Its program is GCC's names in POSIX, c99 and c17
# (and c89): gcc with that edition of C. FlexLexer.h is flex's
# (ports/flex): what a scanner it made in C++ is compiled with.
#     ports/libc-dev/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
S=$MLIBC/build/sysroot
rm -rf "$B"
mkdir -p "$B"
cd "$B"
"$PORT_CC" -dynamic -O2 -Wall -o c99 "$PORT_DIR/c99.c"
# (GCC's crtbegin.o has __dso_handle: these give way to it)
for f in crt1.o Scrt1.o; do
    case $f in S*) cp "$S/lib/dynamic/$f" . ;; *) cp "$S/lib/$f" . ;; esac
    objcopy --weaken-symbol=__dso_handle "$f"
done
python3 - "$S/include" "$PORT_DIR/FlexLexer.h" <<'PY'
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
z.write(sys.argv[2], "FlexLexer.h")
z.close()
PY
# What a configure script reads here (the environment's CONFIG_SITE): what this
# system is, which its config.guess does not know, and its answers for ports
{
    echo "# Banana OS, for configure scripts (autoconf): read because CONFIG_SITE names this file."
    echo "# The system's name in GNU's words: ELF, a Unix's calls, mlibc."
    echo 'if test -z "$build_alias"; then ac_cv_build=${ac_cv_build=x86_64-pc-linux-mlibc}; fi'
    echo '# (Python asks uname, and makes its modules with a bare ld on a system it does not know)'
    echo 'if test "$PACKAGE_NAME" = python; then MACHDEP=${MACHDEP=linux} ac_sys_system=${ac_sys_system=Linux}; fi'
    echo
    cat "$MLIBC/tools/mlibc-config.site"
} > config.site
# (port_package takes the symbols out of every ELF file: not of these two)
strip() { case $3 in *.o) cp "$3" "$2" ;; *) command strip "$@" ;; esac; }
A=
for f in "$S"/lib/*.a; do A="$A $(basename "$f")=$f"; done
L=$(for f in "$S"/lib/*.a; do printf '%s,' "$(basename "$f")"; done)
SRC=$MLIBC/src/mlibc-7.0.0
# shellcheck disable=SC2086
port_package "$OUT" name=libc-dev "title=C library headers" version=7.0.0 type=console \
    "description=The C library's headers and static library, for GCC (/usr/include), and c99, c17" \
    "author=The mlibc and Banana OS authors" "category=Developer Tools" \
    bin=c89,c99,c17 "lib=${L}crt1.o,Scrt1.o" unpack=include.zip:/usr/include \
    -- c99 config.site include.zip crt1.o Scrt1.o $A
