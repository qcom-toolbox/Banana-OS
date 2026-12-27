#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# GCC 14.3 and binutils 2.44 that run on this machine and make Banana OS
# programs (x86_64-pc-banana-gcc, -g++, -ld...), with mlibc as their C
# library: ports/gcc/build/cross. ports/gcc/build.sh makes Banana OS's own
# GCC with them - and its libgcc and libstdc++ are the ones made here.
#     ports/gcc/cross.sh
set -e
P=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$P/../.." && pwd)
M=$ROOT/ports/mlibc/build/sysroot
T=x86_64-pc-banana
X=$P/build/cross
SYS=$P/build/sysroot
JOBS=$(nproc)
. "$P/versions"
mkdir -p "$P/build" "$P/src"
exec 7> "$P/build/.cross-lock"           # (ports/gcc and ports/cmake side by side: make -j)
flock 7
# mlibc as a system's C library is: usr/include, lib (tools/banana-mlibc-cc links
# without gcc's crtbegin.o, so mlibc's own start files have __dso_handle too)
clib() {
    mkdir -p "$SYS/lib"
    cp "$M"/lib/*.a "$M/lib/crt1.o" "$M"/lib/dynamic/* "$SYS/lib/"
    objcopy --weaken-symbol=__dso_handle "$SYS/lib/crt1.o"
    objcopy --weaken-symbol=__dso_handle "$SYS/lib/Scrt1.o"
}
# (a compiler made for other headers of mlibc's, or from other sources, is made again)
want=$( (cat "$0" "$P/versions" "$P/gcc.patch" "$ROOT/ports/binutils/binutils.patch"
         find "$M/include" -type f | LC_ALL=C sort | xargs cat) | sha256sum | cut -d' ' -f1)
if [ "$(cat "$X/.made" 2>/dev/null)" = "$want" ]; then clib; exit 0; fi
rm -rf "$X" "$SYS" "$P/build/work"
W=$P/build/work
mkdir -p "$X" "$SYS/usr" "$W"

quiet() {   # quiet LOG command...: its output in LOG, the end of that when it fails
    local log=$1; shift
    "$@" > "$log" 2>&1 || { echo "gcc: failed: $*" >&2; grep -E "error:|Error [0-9]|undefined reference|cannot find" "$log" | head -30 >&2; tail -20 "$log" >&2; exit 1; }
}

cp -r "$M/include" "$SYS/usr/include"
clib
fetch_all
# (on Banana OS itself, which config.guess does not know: a system of its own to
# all this, so that what is made for it is told from what is made to be run now)
BUILD=$("$P/src/gcc-$GCC/config.guess" 2> /dev/null || echo x86_64-build-linux-gnu)
for n in gmp-$GMP mpfr-$MPFR mpc-$MPC; do
    echo "gcc: $n (this machine's)"
    mkdir -p "$W/$n"
    cd "$W/$n"
    quiet configure.log "$P/src/$n/configure" --build="$BUILD" --prefix="$W/deps" --with-gmp="$W/deps" --with-mpfr="$W/deps" --disable-shared --enable-static
    quiet make.log make -j"$JOBS"
    quiet install.log make install
done
export PATH=$X/bin:$PATH

echo "gcc: binutils (cross)"
mkdir -p "$W/binutils"
cd "$W/binutils"
quiet configure.log "$P/src/binutils-$BINUTILS/configure" --build="$BUILD" --target=$T --prefix="$X" --with-sysroot="$SYS" --disable-nls --disable-werror \
    --disable-gdb --disable-gprofng --disable-gprof --disable-plugins --enable-deterministic-archives --without-zstd MAKEINFO=true
quiet make.log make -j"$JOBS" MAKEINFO=true
quiet install.log make install MAKEINFO=true

echo "gcc: gcc (cross)"
mkdir -p "$W/gcc"
cd "$W/gcc"
# shellcheck disable=SC2086
quiet configure.log "$P/src/gcc-$GCC/configure" --build="$BUILD" --target=$T --prefix="$X" --with-sysroot="$SYS" $GCC_OPTIONS \
    --with-gmp="$W/deps" --with-mpfr="$W/deps" --with-mpc="$W/deps" MAKEINFO=true
quiet make.log make -j"$JOBS" all-gcc MAKEINFO=true
quiet install.log make install-gcc MAKEINFO=true
quiet libgcc.log make -j"$JOBS" all-target-libgcc
quiet libgcc-install.log make install-target-libgcc

# (alone: GCC's build would make it for -m32 too, which has no C library)
# (with gcc, not g++, which would link its checks with the libstdc++ to be made)
# (-fPIC: shared libraries written in C++ take what they need of it too. Its
# configure has --with-pic for that, and does nothing with it)
echo "gcc: libstdc++"
mkdir -p "$W/libstdc++" "$W/libgcc"
cp "$P/src/gcc-$GCC/libgcc/gthr-posix.h" "$W/libgcc/gthr-default.h"       # (it looks there for the kind of threads)
cd "$W/libstdc++"
CC=$T-gcc CXX="$T-gcc -nostdinc++" CFLAGS="-O2 -g0 -fPIC" CXXFLAGS="-O2 -g0 -fPIC" \
    quiet configure.log "$P/src/gcc-$GCC/libstdc++-v3/configure" --build="$BUILD" \
    --host=$T --target=$T --prefix="$X" --with-cross-host=yes --with-gxx-include-dir="$X/$T/include/c++/$GCC" \
    --disable-multilib --disable-nls --disable-shared --enable-static --enable-libstdcxx-time=yes \
    --disable-libstdcxx-pch --enable-clocale=generic
quiet make.log make -j"$JOBS"
quiet install.log make install
rm -rf "$W"
echo "$want" > "$X/.made"
echo "gcc: $X/bin/$T-gcc"
