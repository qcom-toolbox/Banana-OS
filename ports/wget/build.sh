#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# GNU Wget 1.25.0 for Banana OS (/bin/wget): HTTP, HTTPS (with the system's
# OpenSSL: ports/openssl, built first, and its CA certificates) and FTP,
# whole sites (-r), interrupted downloads continued (-c).
#     ports/wget/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"

port_fetch wget 1.25.0 766e48423e79359ea31e41db9e5c289675947a7fcf2efdcedb726ac9d0da3784 \
    https://ftp.gnu.org/gnu/wget/wget-1.25.0.tar.gz https://deb.debian.org/debian/pool/main/w/wget/wget_1.25.0.orig.tar.gz
port_zlib
SSL=$PORT_DIR/../openssl/build/x86_64/inst
[ -f "$SSL/lib/libcrypto.so" ] || { echo "wget: build ports/openssl first"; exit 1; }
SSL=$(cd "$SSL" && pwd)
export BANANA_MLIBC_DYNAMIC=1      # (linked with /lib/libc.so)

CPPFLAGS="-I$SSL/include -I$Z/include"
LDFLAGS="-L$SSL/lib -L$Z/lib"
PORT_ENV="CPPFLAGS LDFLAGS"
PORT_CONFV=$(find "$SSL/include" -type f | LC_ALL=C sort | xargs cat | sha256sum | cut -c1-16)
port_configure --prefix=/usr --bindir=/bin --sysconfdir=/etc --with-ssl=openssl --with-libssl-prefix="$SSL" \
    --disable-nls --disable-iri --disable-pcre --disable-pcre2 --without-libpsl --without-libuuid --without-metalink
# (wget --version: the system it is for)
grep -q "^#define OS_TYPE .banana" src/config.h || sed -i "s/^#define OS_TYPE .*/#define OS_TYPE \"banana\"/" src/config.h
port_make
port_package "$OUT" name=wget "title=GNU Wget" version=$PORT_VER type=console \
    "description=Downloads files and sites, HTTP, HTTPS and FTP (/bin/wget)" \
    "author=Hrvoje Niksic, Free Software Foundation" category=Network depends=openssl bin=wget -- src/wget
