#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# GCC 14.3 for Banana OS: a C and C++ compiler that runs there and makes its
# programs (/bin/gcc, cc, g++, c++, cpp), for a target of its own,
# x86_64-pc-banana (gcc.patch): position-independent programs linked with
# /lib/libc.so (mlibc), or their own copy of it with -static. -m32 is for code
# without a C library (the 32-bit kernel). Its own programs and libraries -
# cc1, libgcc, libstdc++ and its headers - are unpacked into /usr/lib/gcc.
# It needs binutils and libc-dev (mlibc's headers).
#     ports/gcc/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
P=$PORT_DIR
. "$P/versions"
"$P/cross.sh"
T=x86_64-pc-banana
X=$P/build/cross
export PATH=$X/bin:$PATH
JOBS=$(nproc)
BUILD_TRIPLET=$("$P/src/gcc-$GCC/config.guess" 2> /dev/null || echo x86_64-build-linux-gnu)      # (as cross.sh)
quiet() {
    local log=$1; shift
    "$@" > "$log" 2>&1 || { echo "gcc: failed: $*" >&2; grep -E "error:|Error [0-9]|undefined reference|cannot find" "$log" | head -30 >&2; tail -20 "$log" >&2; exit 1; }
}
want=$( (cat "$X/.made" "$0"; cat "$MLIBC"/build/sysroot/lib/*.a | sha256sum) | sha256sum | cut -d' ' -f1)
D=$P/build/deps
if [ "$(cat "$B/.made" 2>/dev/null)" != "$want" ]; then
    rm -rf "$B" "$D"
    mkdir -p "$B/gcc"
    export CONFIG_SITE=$MLIBC/tools/mlibc-config.site CC_FOR_BUILD=gcc CXX_FOR_BUILD=g++
    # (these three do not know the target: linux-musl, the nearest one, for what
    # their configure asks of it; the compiler is what counts)
    for n in gmp-$GMP mpfr-$MPFR mpc-$MPC; do
        echo "gcc: $n"
        mkdir -p "$B/$n"
        cd "$B/$n"
        quiet configure.log "$P/src/$n/configure" --build="$BUILD_TRIPLET" --host=x86_64-pc-linux-musl CC=$T-gcc AR=$T-ar RANLIB=$T-ranlib NM=$T-nm \
            CFLAGS="-O2 -g0" --prefix="$D" --with-gmp="$D" --with-mpfr="$D" --disable-shared --enable-static --with-pic
        quiet make.log make -j"$JOBS"
        quiet install.log make install
    done
    echo "gcc: gcc"
    cd "$B/gcc"
    # shellcheck disable=SC2086
    # (64 MB of stack, the most there is: cc1 calls itself deeply)
    CFLAGS="-O2 -g0" CXXFLAGS="-O2 -g0" LDFLAGS="-Wl,-z,stack-size=67108864" quiet configure.log "$P/src/gcc-$GCC/configure" --build="$BUILD_TRIPLET" --host=$T --target=$T \
        --prefix=/usr --libexecdir=/usr/lib --with-build-sysroot="$P/build/sysroot" $GCC_OPTIONS \
        --with-gxx-include-dir=/usr/lib/gcc/$T/$GCC/include/c++ \
        --with-gmp="$D" --with-mpfr="$D" --with-mpc="$D" --with-pkgversion="Banana OS" \
        --enable-host-pie MAKEINFO=true       # (the kernel runs position-independent programs only)
    quiet make.log make -j"$JOBS" all-gcc MAKEINFO=true
    rm -rf "$B/inst"
    quiet install.log make install-gcc DESTDIR="$B/inst" MAKEINFO=true
    echo "$want" > "$B/.made"
fi

# /usr/lib/gcc: what the compiler was installed as, with the libgcc and
# libstdc++ of the cross compiler (the same sources and options)
cd "$B"
L=lib/gcc/$T/$GCC
rm -rf tree gcc-files.zip
mkdir -p tree
cp -r "inst/usr/lib/gcc/$T" tree/
cp -r "$X/$L/." "tree/$T/$GCC/"          # (libgcc.a, 32/libgcc.a, crtbegin.o..., the headers)
for f in cc1 cc1plus collect2 lto-wrapper lto1 g++-mapper-server; do      # (not the cross compiler's own programs)
    rm -f "tree/$T/$GCC/$f"
    [ -f "inst/usr/lib/gcc/$T/$GCC/$f" ] && cp "inst/usr/lib/gcc/$T/$GCC/$f" "tree/$T/$GCC/$f"
done
rm -rf "tree/$T/$GCC/install-tools" "tree/$T/$GCC/plugin" "tree/$T/$GCC/include-fixed/README" "tree/$T/$GCC/g++-mapper-server" "tree/$T/$GCC/lto-wrapper"
cp -r "$X/$T/include/c++/$GCC" "tree/$T/$GCC/include/c++"
cp "$X/$T/lib/libstdc++.a" "$X/$T/lib/libsupc++.a" "$X/$T/lib/libstdc++exp.a" "tree/$T/$GCC/"
find tree -type f -perm /111 | while read -r f; do
    if [ "$(head -c 4 "$f" | od -An -c | tr -d ' ')" = 177ELF ]; then $T-strip "$f"; else chmod -x "$f"; fi
done
find tree -name '*.a' -exec $T-strip -g {} +
python3 - <<'PY'
import os, zipfile
z = zipfile.ZipFile("gcc-files.zip", "w", zipfile.ZIP_DEFLATED)
for root, dirs, files in os.walk("tree"):
    dirs.sort()
    for f in sorted(files):
        p = os.path.join(root, f)
        z.write(p, os.path.relpath(p, "tree"))
z.close()
PY
printf '#!/bin/sh\nexec g++ "$@"\n' > c++
SRC=$P/src/gcc-$GCC
PORT_VER=$GCC
port_package "$OUT" name=gcc "title=GCC" version=$GCC type=console \
    "description=The GNU C and C++ compilers (/bin/gcc, cc, g++, c++, cpp)" \
    "author=Free Software Foundation" "category=Developer Tools" depends=binutils,libc-dev \
    bin=gcc,cc,g++,c++,cpp,gcov unpack=gcc-files.zip:/usr/lib/gcc \
    -- inst/usr/bin/gcc g++=inst/usr/bin/g++ c++ cpp=inst/usr/bin/cpp gcov=inst/usr/bin/gcov gcc-files.zip \
    COPYING3="$SRC/COPYING3" COPYING.RUNTIME="$SRC/COPYING.RUNTIME"
