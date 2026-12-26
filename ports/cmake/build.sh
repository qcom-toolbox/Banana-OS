#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# CMake 3.31.10 for Banana OS (/bin/cmake, /bin/ctest), an optional package
# (`apt install cmake`). The libraries it needs are its own copies, but for
# OpenSSL's (ports/openssl, made first if it is not there): downloads over
# HTTPS. Its modules are modules.zip, unpacked into /usr/share/cmake-3.31.
# cmake.patch: the system's name (Banana, for CMAKE_SYSTEM_NAME) and its files
# in Modules/Platform, and one program for both commands. Not there: cpack,
# ccmake, the manual.
#     ports/cmake/build.sh <output.bpk>
# Needs: cmake.
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
export BANANA_MLIBC_DYNAMIC=1      # (linked with /lib/libc.so)
. "$(dirname "$0")/../port.sh"
SSL=$PORT_DIR/../openssl/build/x86_64/inst
[ -f "$SSL/lib/libssl.so" ] || "$PORT_DIR/../openssl/build.sh" "$PORT_DIR/../openssl/build/openssl-x86_64.bpk"
port_fetch cmake 3.31.10 cf06fadfd6d41fa8e1ade5099e54976d1d844fd1487ab99942341f91b13d3e29 \
    https://github.com/Kitware/CMake/releases/download/v3.31.10/cmake-3.31.10.tar.gz
# Compiled with GCC for Banana OS, whose libstdc++ is made for mlibc: with the
# build machine's (glibc's), what moves in a file or converts its text cannot
# be linked. On Banana OS that is the system's own; elsewhere the cross
# compiler that ports/gcc is made with.
GV=
case $(gcc -dumpmachine) in
    *-banana) ;;
    *)  "$PORT_DIR/../gcc/cross.sh"
        X=$(cd "$PORT_DIR/../gcc/build/cross" && pwd)
        GV=$(cat "$X/.made")
        export BANANA_CC_GCC="$X/bin/x86_64-pc-banana-gcc" BANANA_CC_GXX="$X/bin/x86_64-pc-banana-g++" ;;
esac
psum=$(sha256sum < "$PORT_DIR/cmake.patch")
if [ "$(cat "$SRC/.banana-patch" 2>/dev/null)" != "$psum" ]; then
    rm -rf "$SRC"
    tar -C "$PORT_DIR/src" -xf "$PORT_DIR/src/cmake-3.31.10.tar.gz"
    patch -d "$SRC" -p1 -s < "$PORT_DIR/cmake.patch"
    echo "$psum" > "$SRC/.banana-patch"
fi
# (CMake_HAVE_...: what its configuration would run a program to know)
OPTS="-DCMAKE_BUILD_TYPE=MinSizeRel -DCMAKE_C_FLAGS=-ffunction-sections -DCMAKE_CXX_FLAGS=-ffunction-sections -DCMAKE_EXE_LINKER_FLAGS=-Wl,--gc-sections -DCMAKE_INSTALL_PREFIX=/usr -DBUILD_TESTING=OFF -DBUILD_CursesDialog=OFF -DBUILD_QtDialog=OFF
 -DCMake_BUILD_LTO=OFF -DCMAKE_USE_SYSTEM_LIBRARIES=OFF -DCMAKE_USE_OPENSSL=ON
 -DOPENSSL_INCLUDE_DIR=$SSL/include -DOPENSSL_SSL_LIBRARY=$SSL/lib/libssl.so -DOPENSSL_CRYPTO_LIBRARY=$SSL/lib/libcrypto.so
 -DCMake_HAVE_CXX_FILESYSTEM=ON"
sum=$( (echo "$PORT_VER $psum $OPTS $GV"; port_toolchain; cat "$PORT_CMAKE_TOOLCHAIN") | sha256sum | cut -d" " -f1)
if [ "$(cat "$B/.configured" 2>/dev/null)" != "$sum" ]; then
    rm -rf "$B"
    mkdir -p "$B"
    cmake -S "$SRC" -B "$B" -G "Unix Makefiles" -DCMAKE_TOOLCHAIN_FILE="$PORT_CMAKE_TOOLCHAIN" $OPTS \
        > "$B/configure.log" 2>&1 || { tail -40 "$B/configure.log"; exit 1; }
    echo "$sum" > "$B/.configured"
fi
cd "$B"
port_make cmake
rm -f modules.zip
python3 - "$SRC" <<'PY'
import os, sys, zipfile
top = sys.argv[1]
z = zipfile.ZipFile("modules.zip", "w", zipfile.ZIP_DEFLATED)
for part in ("Modules", "Templates"):
    for root, dirs, files in os.walk(os.path.join(top, part)):
        dirs.sort()
        for f in sorted(files):
            p = os.path.join(root, f)
            z.write(p, os.path.relpath(p, top))
z.close()
PY
port_package "$OUT" name=cmake title=CMake version=$PORT_VER type=console \
    "description=A build system generator: writes the files Make and Ninja build a project from (/bin/cmake)" \
    "author=Kitware" "category=Developer Tools" depends=openssl bin=cmake,ctest \
    unpack=modules.zip:/usr/share/cmake-3.31 -- bin/cmake modules.zip "Copyright.txt=$SRC/Copyright.txt"
