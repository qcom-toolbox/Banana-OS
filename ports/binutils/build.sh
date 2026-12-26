#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# GNU binutils 2.44 for Banana OS: the assembler, the linker, objcopy... that
# GCC (ports/gcc) and the system's own build use, for x86_64-pc-banana
# (binutils.patch) - ELF of 64 and 32 bits, and PE (the UEFI loaders).
#     ports/binutils/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
export BANANA_MLIBC_DYNAMIC=1      # (linked with /lib/libc.so)
. "$(dirname "$0")/../port.sh"
port_fetch binutils 2.44 ce2017e059d63e67ddb9240e9d4ec49c2893605035cd60e92ad53177f4377237 \
    https://ftp.gnu.org/gnu/binutils/binutils-2.44.tar.xz https://ftpmirror.gnu.org/binutils/binutils-2.44.tar.xz \
    https://sourceware.org/pub/binutils/releases/binutils-2.44.tar.xz
if [ ! -f "$SRC/.banana" ]; then
    patch -d "$SRC" -p1 < "$PORT_DIR/binutils.patch" >/dev/null
    touch "$SRC/.banana"
fi
# (host and target the same: a native ld, which looks for libraries in /lib)
port_configure --host=x86_64-pc-banana --target=x86_64-pc-banana --with-lib-path=/lib:/usr/lib:/usr/local/lib \
    --disable-nls --disable-werror --disable-gdb --disable-gdbserver --disable-sim --disable-gprofng --disable-gprof --disable-gold \
    --disable-plugins --disable-multilib --enable-deterministic-archives --without-zstd --without-debuginfod --without-system-zlib --prefix=/usr MAKEINFO=true
port_make MAKEINFO=true
S=
for f in ar nm=nm-new objcopy objdump ranlib readelf size strings strip=strip-new addr2line c++filt=cxxfilt; do S="$S ${f%=*}=binutils/${f#*=}"; done
port_package "$OUT" name=binutils "title=GNU Binutils" version=$PORT_VER type=console \
    "description=The assembler and the linker (/bin/as, ld), ar, nm, objcopy, objdump, readelf, strip..." \
    "author=Free Software Foundation" "category=Developer Tools" \
    bin=as,ld,ar,nm,objcopy,objdump,ranlib,readelf,size,strings,strip,addr2line,c++filt -- gas/as-new ld=ld/ld-new $S
