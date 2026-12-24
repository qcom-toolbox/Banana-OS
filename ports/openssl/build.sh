#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# OpenSSL 3.5.4 for Banana OS: the openssl command and the shared libraries
# libcrypto.so.3 and libssl.so.3 (/lib), which ports/openssh and ports/python
# are linked with, and Mozilla's CA certificates, where programs look for
# them (/usr/lib/ssl; /etc/ssl is a link to it).
# For those ports: build/x86_64/inst (include, lib).
#     ports/openssl/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"

port_fetch openssl 3.5.4 967311f84955316969bdb1d8d4b983718ef42338639c621ec4c34fddef355e99 \
    https://github.com/openssl/openssl/releases/download/openssl-3.5.4/openssl-3.5.4.tar.gz
SUM=$( (echo "1 $PORT_VER"; port_toolchain) | sha256sum | cut -d" " -f1)
if [ "$(cat "$B/.configured" 2>/dev/null)" != "$SUM" ]; then
    rm -rf "$B"
    mkdir -p "$B"
    cd "$B"
    # (no threads pool, sockets of the kernel's, engines or loadable modules: the
    #  legacy provider is in libcrypto)
    CC=$PORT_CC AR=ar RANLIB=ranlib "$SRC/Configure" linux-x86_64 shared no-tests no-docs no-dso no-engine no-module \
        no-afalgeng no-async no-ktls no-devcryptoeng --prefix=/usr --openssldir=/usr/lib/ssl --libdir=lib -O2 \
        > configure.log 2>&1 || { tail -30 configure.log; exit 1; }
    echo "$SUM" > .configured
fi
cd "$B"
export BANANA_MLIBC_DYNAMIC=1
port_make build_sw
rm -rf inst
mkdir -p inst/lib
cp -r "$SRC/include" inst/include
cp -r include/openssl inst/include/
cp libcrypto.so.3 libssl.so.3 inst/lib/
ln -s libcrypto.so.3 inst/lib/libcrypto.so
ln -s libssl.so.3 inst/lib/libssl.so

CACERT=$PORT_DIR/src/cacert-2024-11-26.pem      # (as ports/git's)
[ -f "$CACERT" ] || { curl -fsSL --retry 4 -o "$CACERT.part" https://curl.se/ca/cacert-2024-11-26.pem && mv "$CACERT.part" "$CACERT"; }
echo "bb1782d281fe60d4a2dcf41bc229abe3e46c280212597d4abcc25bddf667739b  $CACERT" | sha256sum -c - > /dev/null
rm -rf conf ssl.zip
mkdir -p conf/certs
cp "$SRC/apps/openssl.cnf" conf/
cp "$CACERT" conf/certs/ca-certificates.crt
cp "$CACERT" conf/cert.pem                       # (where OpenSSL itself looks)
python3 - <<'PY'
import os, zipfile
with zipfile.ZipFile("ssl.zip", "w", zipfile.ZIP_DEFLATED) as z:
    for top, dirs, files in os.walk("conf"):
        dirs.sort()
        for f in sorted(files):
            p = os.path.join(top, f)
            i = zipfile.ZipInfo(os.path.relpath(p, "conf"), (2026, 1, 1, 0, 0, 0))
            i.compress_type, i.external_attr = zipfile.ZIP_DEFLATED, 0o100644 << 16
            z.writestr(i, open(p, "rb").read())
PY
port_package "$OUT" name=openssl title=OpenSSL version=$PORT_VER type=console \
    "description=The openssl command, its libraries and the CA certificates programs check servers with" \
    "author=The OpenSSL Project" category=Network bin=openssl lib=libcrypto.so.3,libssl.so.3 \
    unpack=ssl.zip:/usr/lib/ssl \
    -- apps/openssl libcrypto.so.3 libssl.so.3 ssl.zip
