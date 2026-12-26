#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# OpenSSH 10.6p2 for Banana OS: the SSH server (sshd, `sshd start`) and the
# client programs (ssh, scp, sftp, ssh-keygen, ssh-keyscan, ssh-agent,
# ssh-add), in ring 3. RSA and ECDSA keys, the older key exchanges and the
# hardware's AES are OpenSSL's (libcrypto.so.3: build ports/openssl first);
# the programs are linked dynamically, with zlib in each.
# The server's helpers (sshd-session, sshd-auth, sftp-server, ...) are in
# /apps/openssh; its configuration and host keys in /etc/ssh.
# patches/: what Banana OS needs (a password checked by the system's auth
# call, no chroot for the privilege-separated child).
#     ports/openssh/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
CC=$PORT_CC

ZV=1.3.1
ZF=$PORT_DIR/src/zlib-$ZV.tar.gz
[ -f "$ZF" ] || { mkdir -p "$PORT_DIR/src"; curl -fsSL --retry 4 --retry-delay 10 --retry-all-errors \
    -o "$ZF.part" https://github.com/madler/zlib/releases/download/v$ZV/zlib-$ZV.tar.gz && mv "$ZF.part" "$ZF"; }
echo "9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23  $ZF" | sha256sum -c - >/dev/null
port_fetch openssh 10.6p2 9ae44872090cf2f06b3cf9ff147e7f16f309671340763ed2f99248398ae29d5b \
    https://cdn.openbsd.org/pub/OpenBSD/OpenSSH/portable/openssh-10.6p2.tar.gz
# the patches, once (a mark in the source)
if [ ! -f "$SRC/.banana-patched" ]; then
    for p in "$PORT_DIR"/patches/*.patch; do patch -d "$SRC" -p1 < "$p" >/dev/null || { echo "openssh: $p failed"; exit 1; }; done
    touch "$SRC/.banana-patched"
fi

# zlib, static, in the build folder (again when the toolchain changes)
Z=$PORT_DIR/build/zlib
ZSUM=$( (echo 1; cat "$CC") | sha256sum | cut -d" " -f1)
if [ "$(cat "$Z/.built" 2>/dev/null)" != "$ZSUM" ]; then
    rm -rf "$Z"
    mkdir -p "$Z"
    tar -C "$Z" -xzf "$ZF"
    ( cd "$Z/zlib-$ZV" && CC=$CC CFLAGS="-O2 -g0" ./configure --static --prefix="$Z" && make -j"$(nproc)" libz.a && make install ) \
        > "$Z/build.log" 2>&1 || { tail -30 "$Z/build.log"; exit 1; }
    echo "$ZSUM" > "$Z/.built"
fi

SSL=$PORT_DIR/../openssl/build/x86_64/inst
[ -f "$SSL/lib/libcrypto.so" ] || { echo "openssh: build ports/openssl first"; exit 1; }
SSL=$(cd "$SSL" && pwd)
export BANANA_MLIBC_DYNAMIC=1

# (what the SDK headers lack: banana_compat.h, given to every file)
CPPFLAGS="-include $PORT_DIR/banana_compat.h"
[ "$PORT_LIBC" = mlibc ] && CPPFLAGS="-DBANANA_MLIBC $CPPFLAGS"
PORT_ENV="CPPFLAGS"
PORT_CONFV=$( (cat "$PORT_DIR"/patches/*.patch; find "$SSL/include" -type f | LC_ALL=C sort | xargs cat) | sha256sum | cut -c1-16)
# (no sandbox of sshd's pre-login half: Linux's seccomp, which configure
#  picks by its header, is not there - it still runs as the user sshd)
port_configure --with-sandbox=no --with-ssl-dir="$SSL" --with-zlib="$Z" --prefix=/usr --bindir=/bin --sbindir=/bin \
    --libexecdir=/apps/openssh --sysconfdir=/etc/ssh --with-privsep-user=sshd --with-privsep-path=/var/empty \
    --with-pid-dir=/run --with-default-path=/usr/local/bin:/bin:/usr/bin:/apps --with-superuser-path=/usr/local/bin:/bin:/usr/bin:/apps \
    --without-pam --without-selinux --without-kerberos5 --without-ldns --without-libedit --without-security-key-builtin \
    --disable-lastlog --disable-utmp --disable-utmpx --disable-wtmp --disable-wtmpx --disable-strip \
    --with-xauth=/bin/xauth
port_make
port_package "$OUT" name=openssh "title=OpenSSH" version=$PORT_VER type=console \
    "description=OpenSSH: the SSH server (sshd start) and ssh, scp, sftp, ssh-keygen, ssh-agent" \
    "author=The OpenBSD project and the OpenSSH portable developers" category=Network \
    depends=openssl bin=ssh,scp,sftp,ssh-keygen,ssh-keyscan,ssh-agent,ssh-add \
    -- ssh scp sftp ssh-keygen ssh-keyscan ssh-agent ssh-add sshd sshd-session sshd-auth \
       sftp-server ssh-keysign ssh-pkcs11-helper ssh-sk-helper "sshd_config=$PORT_DIR/sshd_config" \
       "ssh_config=$SRC/ssh_config" "moduli=$SRC/moduli" "LICENCE=$SRC/LICENCE"
