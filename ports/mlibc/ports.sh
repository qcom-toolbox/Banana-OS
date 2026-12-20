#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# GNU programs built with mlibc (docs/LIBC.md), with banana-mlibc-cc and
# banana-mlibc-configure - the same sources and options as ports/<name>:
#
#     ports/mlibc/ports.sh [name...]      (default: all of them)
#
# Each into build/ports/<name>; its program copied to build/ports/<name>.elf
# (tools/test_mlibc_vm.py runs them). Needs ports/mlibc/build.sh run first.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
B=$HERE/build/ports
SRCS=$HERE/src/ports
TOOLS=$HERE/tools
[ -f "$HERE/build/sysroot/lib/libc.a" ] || { echo "ports.sh: run ports/mlibc/build.sh first" >&2; exit 1; }
mkdir -p "$B" "$SRCS"

# name version sha256 url program configure options...
PORTS='
sed 4.9 6e226b732e1cd739464ad6862bd1a1aba42d7982922da7a53519631d24975181 https://ftp.gnu.org/gnu/sed/sed-4.9.tar.xz sed/sed --disable-nls --disable-acl --without-selinux --prefix=/usr --bindir=/bin
grep 3.11 1db2aedde89d0dea42b16d9528f894c8d15dae4e190b59aecc78f5a951276eab https://ftp.gnu.org/gnu/grep/grep-3.11.tar.xz src/grep --disable-nls --disable-perl-regexp --prefix=/usr --bindir=/bin
diffutils 3.10 90e5e93cc724e4ebe12ede80df1634063c7a855692685919bfe60b556c9bd09e https://ftp.gnu.org/gnu/diffutils/diffutils-3.10.tar.xz src/diff --disable-nls --prefix=/usr --bindir=/bin
gawk 5.3.1 694db764812a6236423d4ff40ceb7b6c4c441301b72ad502bb5c27e00cd56f78 https://ftp.gnu.org/gnu/gawk/gawk-5.3.1.tar.xz gawk --disable-nls --disable-extensions --disable-mpfr --without-readline --without-libsigsegv-prefix --prefix=/usr --bindir=/bin
'

build() {
    name=$1 ver=$2 sha=$3 url=$4 prog=$5
    shift 5
    src=$SRCS/$name-$ver
    if [ ! -d "$src" ]; then
        f=$SRCS/$(basename "$url")
        [ -f "$f" ] || curl -fsSL --retry 4 --retry-delay 10 --retry-all-errors -o "$f.part" "$url"
        [ -f "$f" ] || mv "$f.part" "$f"
        echo "$sha  $f" | sha256sum -c - > /dev/null
        tar -C "$SRCS" -xf "$f"
        # as ports/port.sh: gnulib's stack-overflow catching searches the
        # whole address space here (grep, diff hung at start): off
        for h in $(find "$src" -name sigsegv.in.h -path '*lib/*'); do
            sed -i 's/^#if defined __linux__ || defined __ANDROID__ || defined __GNU__ \\$/#if !defined __BANANA_OS__ \&\& (defined __linux__ || defined __ANDROID__ || defined __GNU__) \&\& 1 \\/' "$h"
            grep -q '!defined __BANANA_OS__' "$h" || { echo "ports.sh: could not patch $h"; exit 1; }
        done
    fi
    rm -rf "$B/$name"
    mkdir -p "$B/$name"
    cd "$B/$name"
    CFLAGS="-O2 -g0" "$TOOLS/banana-mlibc-configure" "$src/configure" "$@" > configure.log 2>&1 ||
        { tail -30 configure.log; exit 1; }
    make -j"$(nproc)" > make.log 2>&1 || { grep -a -B2 -A6 "error" make.log | head -60; exit 1; }
    strip -o "$B/$name.elf" "$prog"
    echo "ports.sh: $name $ver: $B/$name.elf ($(stat -c %s "$B/$name.elf") bytes)"
}

echo "$PORTS" | while read -r name rest; do
    [ -n "$name" ] || continue
    if [ $# -gt 0 ]; then
        case " $* " in *" $name "*) ;; *) continue ;; esac
    fi
    build $name $rest
done
