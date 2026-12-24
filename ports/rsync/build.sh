#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# rsync 3.4.1 for Banana OS (/bin/rsync): copies folders, only what changed; to
# other computers over ssh.
#     ports/rsync/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch rsync 3.4.1 2924bcb3a1ed8b551fc101f740b9f0fe0a202b115027647cf69850d65fd88c52 \
    https://download.samba.org/pub/rsync/src/rsync-3.4.1.tar.gz
rsync_cv_HAVE_SOCKETPAIR=yes
rsync_cv_can_hardlink_symlink=no
rsync_cv_can_hardlink_special=no
rsync_cv_HAVE_C99_VSNPRINTF=yes
rsync_cv_HAVE_SECURE_MKSTEMP=yes
PORT_ENV="rsync_cv_HAVE_SOCKETPAIR rsync_cv_can_hardlink_symlink rsync_cv_can_hardlink_special rsync_cv_HAVE_C99_VSNPRINTF rsync_cv_HAVE_SECURE_MKSTEMP"
port_configure --disable-openssl --disable-xxhash --disable-zstd --disable-lz4 --disable-md2man --disable-xattr-support --disable-acl-support \
    --disable-ipv6 --with-included-popt --with-included-zlib --disable-roll-simd --disable-md5-asm --prefix=/usr --bindir=/bin
port_make rsync
port_package "$OUT" name=rsync title=rsync version=$PORT_VER type=console \
    "description=Copies folders, only what changed, here or to another computer over ssh (/bin/rsync)" \
    "author=Andrew Tridgell, Wayne Davison and others" "category=Tools" bin=rsync -- rsync
