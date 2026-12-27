#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# file 5.46 for Banana OS (/bin/file): what kind of file it is, by its contents.
#     ports/file/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch file 5.46 c9cc77c7c560c543135edc555af609d5619dbef011997e988ce40a3d75d86088 \
    https://astron.com/pub/file/file-5.46.tar.gz http://ftp.astron.com/pub/file/file-5.46.tar.gz
# (its list of kinds is compiled by the same version of file: one for the build machine first)
if [ ! -s "$PORT_DIR/build/host/magic/magic.mgc" ]; then
    rm -rf "$PORT_DIR/build/host"; mkdir -p "$PORT_DIR/build/host"
    (cd "$PORT_DIR/build/host" && "$SRC/configure" --build=x86_64-build-linux-gnu --disable-shared --disable-libseccomp --disable-zlib --disable-bzlib --disable-xzlib --disable-zstdlib --disable-lzlib &&
        make -j"$(nproc)") > "$PORT_DIR/build/host.log" 2>&1 || { tail -20 "$PORT_DIR/build/host.log"; exit 1; }
fi
port_configure --disable-shared --enable-static --disable-libseccomp --disable-zlib --disable-bzlib --disable-xzlib --disable-zstdlib --disable-lzlib --prefix=/usr --bindir=/bin
port_make -C src pkgdatadir=/apps/file
port_package "$OUT" name=file title=file version=$PORT_VER type=console \
    "description=Says what kind of file it is, by its contents (/bin/file)" \
    "author=Ian Darwin, Christos Zoulas" "category=Tools" bin=file -- src/file "magic.mgc=$PORT_DIR/build/host/magic/magic.mgc"
