#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# curl 8.24.0 for Banana OS (/bin/curl): HTTP and HTTPS (TLS 1.2 and 1.3, with
# the system's OpenSSL: ports/openssl, built first, and its CA certificates),
# FTP, uploads, cookies, compressed answers.
#     ports/curl/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"

# (from curl.se, where the build machine may only have this system's own curl)
port_fetch curl 8.24.0 fc2186817a3966cc99567da5d7284bcd5ed0538d654a634f666ebeeeebe4b174 \
    https://curl.se/download/curl-8.24.0.tar.xz https://github.com/curl/curl/releases/download/curl-8_24_0/curl-8.24.0.tar.xz
port_zlib
SSL=$PORT_DIR/../openssl/build/x86_64/inst
[ -f "$SSL/lib/libcrypto.so" ] || { echo "curl: build ports/openssl first"; exit 1; }
SSL=$(cd "$SSL" && pwd)
export BANANA_MLIBC_DYNAMIC=1      # (linked with /lib/libc.so)

PORT_CONFV=$(find "$SSL/include" -type f | LC_ALL=C sort | xargs cat | sha256sum | cut -c1-16)
port_configure --disable-shared --enable-static --prefix=/usr --bindir=/bin --with-openssl="$SSL" --with-zlib="$Z" \
    --with-ca-bundle=/usr/lib/ssl/certs/ca-certificates.crt --without-ca-path \
    --without-libpsl --without-brotli --without-zstd --without-nghttp2 --without-libidn2 \
    --disable-ldap --disable-ldaps --disable-docs --disable-manual
# (curl --version: the system it is for)
grep -q "^#define CURL_OS .*-banana" lib/curl_config.h || sed -i "s/^#define CURL_OS .*/#define CURL_OS \"x86_64-pc-banana\"/" lib/curl_config.h
port_make
port_package "$OUT" name=curl title=curl version=$PORT_VER type=console \
    "description=Transfers files with HTTP, HTTPS, FTP and more (/bin/curl)" \
    "author=Daniel Stenberg and the curl contributors" category=Network depends=openssl bin=curl -- src/curl
