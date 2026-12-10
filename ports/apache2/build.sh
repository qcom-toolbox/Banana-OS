#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Apache HTTP Server 2.4.72 for Banana OS: the web server (`httpd start`),
# in ring 3, as www-data. APR 1.7.6 and APR-util 1.6.6 are built in
# (--with-included-apr), on PCRE2 10.49 and Expat 2.11.0, all statically;
# the prefork MPM and the modules linked in (no loadable modules, no TLS).
# The program and its default files are in /apps/apache2; its settings in
# /etc/apache2 (httpd.conf, copied there at its first start), the pages
# in /var/www, the logs in /var/log/apache2.
#     ports/apache2/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
. "$(dirname "$0")/../port.sh"
CC=$SDK/tools/banana-cc

# fetch name version sha256 url: an archive, into ports/apache2/src
fetch() {
    local file=$PORT_DIR/src/$(basename "$4")
    mkdir -p "$PORT_DIR/src"
    [ -f "$file" ] || { curl -fsSL --retry 4 --retry-delay 10 --retry-all-errors --connect-timeout 30 \
                             -o "$file.part" "$4" && mv "$file.part" "$file"; }
    echo "$3  $file" | sha256sum -c - >/dev/null
    [ -d "$PORT_DIR/src/$1-$2" ] || tar -C "$PORT_DIR/src" -xf "$file"
}
fetch pcre2 10.49 53c156e1ba416a20da8e65395daa132da0d80e76910424caca3fcdae7831d384 \
    https://github.com/PCRE2Project/pcre2/releases/download/pcre2-10.49/pcre2-10.49.tar.bz2
fetch expat 2.11.0 61e7614b602201c28a189dafee78f5bceaee192bbde46a930752ff09cf5542fa \
    https://github.com/libexpat/libexpat/releases/download/R_2_11_0/expat-2.11.0.tar.xz
fetch apr 1.7.6 49030d92d2575da735791b496dc322f3ce5cff9494779ba8cc28c7f46c5deb32 \
    https://archive.apache.org/dist/apr/apr-1.7.6.tar.bz2
fetch apr-util 1.6.6 aa77dd25f036731b7246abbfbebe6cc813b42799b62c874bc82bd4e1f90f2918 \
    https://archive.apache.org/dist/apr/apr-util-1.6.6.tar.bz2
port_fetch httpd 2.4.72 da1f6afbe82a8f4425a0b1990c7faf1f8dc0432e12ed540680c6d9054ec37051 \
    https://archive.apache.org/dist/httpd/httpd-2.4.72.tar.bz2
# APR and APR-util inside the server's source (srclib), as --with-included-apr wants
[ -d "$SRC/srclib/apr" ] || cp -a "$PORT_DIR/src/apr-1.7.6" "$SRC/srclib/apr"
[ -d "$SRC/srclib/apr-util" ] || cp -a "$PORT_DIR/src/apr-util-1.6.6" "$SRC/srclib/apr-util"
# the patches, once (a mark in the source)
if [ ! -f "$SRC/.banana-patched" ]; then
    for p in "$PORT_DIR"/patches/*.patch; do
        [ -f "$p" ] || continue
        patch -d "$SRC" -p1 < "$p" >/dev/null || { echo "apache2: $p failed"; exit 1; }
    done
    touch "$SRC/.banana-patched"
fi

# PCRE2 and Expat, static, in build/deps (again when the toolchain or headers change)
D=$PORT_DIR/build/deps
SUM=$( (echo 1; cat "$0" "$CC"; find "$SDK/include" -name '*.h' | LC_ALL=C sort | xargs cat) | sha256sum | cut -d" " -f1)
if [ "$(cat "$D/.built" 2>/dev/null)" != "$SUM" ]; then
    rm -rf "$D"
    mkdir -p "$D"
    for lib in pcre2-10.49 expat-2.11.0; do
        cp -a "$PORT_DIR/src/$lib" "$D/$lib"
        case $lib in
            pcre2*) opts="--disable-pcre2grep-jit --disable-jit --enable-pcre2-8 --disable-pcre2-16 --disable-pcre2-32" ;;
            expat*) opts="--without-docbook --without-examples --without-tests --without-xmlwf" ;;
        esac
        ( cd "$D/$lib" && BANANA_ARCH=x86_64 CFLAGS="-O2 -g0" "$SDK/tools/banana-configure" ./configure --prefix="$D" $opts \
          && make -j"$(nproc)" && make install ) > "$D/$lib.log" 2>&1 || { tail -30 "$D/$lib.log"; exit 1; }
    done
    echo "$SUM" > "$D/.built"
fi

# what APR would find out by running a test program
ac_cv_file__dev_zero=yes
ac_cv_func_setpgrp_void=yes
apr_cv_process_shared_works=yes
apr_cv_mutex_robust_shared=no
apr_cv_mutex_recursive=yes
apr_cv_tcp_nodelay_with_cork=no
ac_cv_o_nonblock_inherited=no
ac_cv_sizeof_struct_iovec=16
ac_cv_sizeof_pid_t=4
ac_cv_sizeof_ssize_t=8
ac_cv_sizeof_size_t=8
ac_cv_sizeof_off_t=8
ac_cv_strerror_r_rc_int=yes
ac_cv_struct_rlimit=yes
ap_cv_void_ptr_lt_long=no
PCRE_CONFIG=$D/bin/pcre2-config
CPPFLAGS="-include $PORT_DIR/banana_compat.h"
PORT_ENV="CPPFLAGS ac_cv_file__dev_zero ac_cv_func_setpgrp_void apr_cv_process_shared_works apr_cv_mutex_robust_shared
 apr_cv_mutex_recursive apr_cv_tcp_nodelay_with_cork ac_cv_o_nonblock_inherited
 ac_cv_sizeof_struct_iovec ac_cv_sizeof_pid_t ac_cv_sizeof_ssize_t ac_cv_sizeof_size_t ac_cv_sizeof_off_t
 ac_cv_strerror_r_rc_int ac_cv_struct_rlimit ap_cv_void_ptr_lt_long PCRE_CONFIG"
PORT_CONFV=$( (cat "$PORT_DIR"/patches/*.patch 2>/dev/null; echo 1) | sha256sum | cut -c1-16)
port_configure --with-included-apr --with-pcre="$D/bin/pcre2-config" --with-expat="$D" \
    --prefix=/apps/apache2 --sysconfdir=/etc/apache2 --localstatedir=/var \
    --with-mpm=prefork --enable-so=no --enable-mods-static=most \
    --disable-ssl --disable-deflate --disable-brotli --disable-lua --disable-http2 --disable-md \
    --disable-proxy-html --disable-xml2enc --disable-session-crypto --disable-socache-dc \
    --disable-ldap --disable-authnz-ldap
# server/test_char.h comes from a program run while building: made with
# this machine's compiler instead (its CROSS_COMPILE form), and the
# Makefile told test_char.h needs nothing
if [ ! -s server/test_char.h ]; then
    mkdir -p server
    gcc -DCROSS_COMPILE -o server/gen_test_char.host "$SRC/server/gen_test_char.c"
    ./server/gen_test_char.host > server/test_char.h
fi
sed -i "s|^test_char.h: gen_test_char$|test_char.h:|" server/Makefile
port_make
port_package "$OUT" name=apache2 "title=Apache HTTP Server" version=$PORT_VER type=console \
    "description=Apache HTTP Server: the web server (httpd start), /var/www, in ring 3 as www-data" \
    "author=The Apache Software Foundation" category=Network \
    -- httpd "httpd.conf=$PORT_DIR/httpd.conf" "mime.types=$SRC/docs/conf/mime.types" \
       "LICENSE=$SRC/LICENSE" "NOTICE=$SRC/NOTICE"
