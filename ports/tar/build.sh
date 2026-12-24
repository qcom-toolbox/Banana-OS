#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# GNU tar 1.35 for Banana OS (/bin/tar): it starts gzip, zstd... from /bin for
# compressed archives.   ports/tar/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch tar 1.35 4d62ff37342ec7aed748535323930c7cf94acf71c3591882b26a7ea50f3edc16 \
    https://ftp.gnu.org/gnu/tar/tar-1.35.tar.xz https://ftpmirror.gnu.org/tar/tar-1.35.tar.xz
# (root may run it here as elsewhere; rmt is for tapes on other machines)
port_configure --disable-nls --disable-acl --without-selinux --without-posix-acls --without-xattrs \
    --prefix=/usr --bindir=/bin --libexecdir=/usr/libexec
port_make
port_package "$OUT" name=tar "title=GNU tar" version=$PORT_VER type=console \
    "description=Packs files into tar archives and unpacks them (/bin/tar)" \
    "author=Free Software Foundation" "category=System" bin=tar -- src/tar
