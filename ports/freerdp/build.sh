#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# FreeRDP 3.34.2 for Banana OS (on OpenSSL 3.5.10 LTS, static), in ring 3:
#   - rdp (and xfreerdp): FreeRDP's client in a Banana window (client/:
#     bf_freerdp.c, its frontend - FreeRDP's GDI into the window's pixels,
#     the window's keys and mouse to the server);
#   - freerdp-shadow-cli: FreeRDP's shadow server sharing this screen
#     (`rdpd start`, net/rdpd_svc.c): shadow/ is its Banana subsystem - the
#     screen by the screen_read call, keys and mouse by input_inject (root
#     only), the desktop's user let in with that user's password.
# patches/: the two Banana directories in FreeRDP's build, the server's
# certificate in /etc/rdp/shadow, --banana-service (its log, a pid file
# once it listens), no Linux serial-port counters.
#     ports/freerdp/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
CC=$PORT_CC
COMPAT=$PORT_DIR/banana_compat.h
MLDEF=                                     # (banana_compat.h: what mlibc has, left out)
[ "$PORT_LIBC" = mlibc ] && MLDEF="-DBANANA_MLIBC -D_GNU_SOURCE"   # (_GNU_SOURCE before banana_compat.h reads headers: as OpenSSL asks)

SV=3.5.10
SF=$PORT_DIR/src/openssl-$SV.tar.gz
if [ ! -f "$SF" ]; then
    mkdir -p "$PORT_DIR/src"
    for u in https://github.com/openssl/openssl/releases/download/openssl-$SV/openssl-$SV.tar.gz \
             https://www.openssl.org/source/openssl-$SV.tar.gz; do
        [ -f "$SF" ] && break
        curl -fsSL --retry 4 --retry-delay 10 --retry-all-errors --connect-timeout 30 -o "$SF.part" "$u" && mv "$SF.part" "$SF"
    done
fi
echo "809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03  $SF" | sha256sum -c - >/dev/null
port_fetch freerdp 3.34.2 190007b45a08cccc9a46cd1f792e7e67680a2c545398a3a9a3e99b142e64ba94 \
    https://pub.freerdp.com/releases/freerdp-3.34.2.tar.gz \
    https://github.com/FreeRDP/FreeRDP/releases/download/3.34.2/freerdp-3.34.2.tar.gz
if [ ! -f "$SRC/.banana-patched" ]; then
    for p in "$PORT_DIR"/patches/*.patch; do patch -d "$SRC" -p1 < "$p" >/dev/null || { echo "freerdp: $p failed"; exit 1; }; done
    touch "$SRC/.banana-patched"
fi
# (the Banana code, copied in as it is now - times kept: only an edit is built again)
rm -rf "$SRC/server/shadow/Banana" "$SRC/client/Banana"
cp -rp "$PORT_DIR/shadow" "$SRC/server/shadow/Banana"
cp -rp "$PORT_DIR/client" "$SRC/client/Banana"

# what goes into a build: again from scratch when it changes (OpenSSL: the
# compiler, the SDK's headers; FreeRDP: those, its patches and this script)
SSLSUM=$( (echo 1; cat "$CC" "$COMPAT"; port_toolchain) \
          | sha256sum | cut -d" " -f1)
SUM=$( (echo "$SSLSUM"; cat "$PORT_CMAKE_TOOLCHAIN" "$PORT_DIR"/patches/*.patch "$0") | sha256sum | cut -d" " -f1)

# OpenSSL, static (libcrypto, libssl), in the build folder
S=$PORT_DIR/build/openssl
if [ "$(cat "$S/.built" 2>/dev/null)" != "$SSLSUM" ]; then
    rm -rf "$S"
    mkdir -p "$S/obj"
    tar -C "$S" -xzf "$SF"
    ( cd "$S/obj" && "../openssl-$SV/Configure" linux-x86_64 CC="$CC" no-shared no-asm no-dso no-async no-engine \
          no-tests no-docs no-afalgeng no-module no-secure-memory $MLDEF -include "$COMPAT" \
          --prefix="$S/inst" --libdir=lib --openssldir=/etc/ssl \
      && make -j"$(nproc)" build_libs && make install_dev ) > "$S/build.log" 2>&1 \
        || { grep -E "error:|Error [0-9]" "$S/build.log" | head -30; tail -20 "$S/build.log"; exit 1; }
    echo "$SSLSUM" > "$S/.built"
fi

# FreeRDP: the libraries, the shadow server with the Banana subsystem, the
# Banana client; no X11, Wayland, SDL, sound, smartcards, USB, Kerberos
if [ "$(cat "$B/.configured" 2>/dev/null)" != "$SUM" ]; then
    rm -rf "$B"
    mkdir -p "$B"
    cmake -S "$SRC" -B "$B" -G "Unix Makefiles" -DCMAKE_TOOLCHAIN_FILE="$PORT_CMAKE_TOOLCHAIN" \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS="$MLDEF -include $COMPAT" \
        -DOPENSSL_ROOT_DIR="$S/inst" -DOPENSSL_USE_STATIC_LIBS=ON \
        -DWITH_SERVER=ON -DWITH_SHADOW=ON -DWITH_SHADOW_SUBSYSTEM=ON -DWITH_SHADOW_BANANA=ON -DWITH_SHADOW_X11=OFF \
        -DWITH_CLIENT=ON -DWITH_CLIENT_BANANA=ON -DWITH_CLIENT_SDL=OFF -DWITH_X11=OFF -DWITH_WAYLAND=OFF \
        -DWITH_SAMPLE=OFF -DWITH_PROXY=OFF -DWITH_PLATFORM_SERVER=OFF -DWITH_FFMPEG=OFF -DWITH_SWSCALE=OFF \
        -DWITH_CUPS=OFF -DWITH_PULSE=OFF -DWITH_ALSA=OFF -DWITH_OSS=OFF -DWITH_PCSC=OFF -DWITH_KRB5=OFF \
        -DWITH_FUSE=OFF -DWITH_JSON_DISABLED=ON -DWITH_MANPAGES=OFF -DBUILD_TESTING=OFF -DWITH_WINPR_TOOLS=ON \
        -DWITH_LIBSYSTEMD=OFF -DWITH_OPENH264=OFF -DWITH_CAIRO=OFF -DWITH_SMARTCARD_EMULATE=OFF \
        -DWITH_FREERDP_DEPRECATED_COMMANDLINE=OFF -DWITH_CHANNELS=ON -DWITH_CLIENT_CHANNELS=ON \
        -DWITH_SERVER_CHANNELS=ON -DCHANNEL_URBDRC=OFF -DCHANNEL_URBDRC_CLIENT=OFF -DWITH_SIMD=OFF \
        -DWITH_UNICODE_BUILTIN=ON -DWITH_TIMEZONE_ICU=OFF -DWITH_TIMEZONE_FROM_FILE=OFF -DWITH_AAD=OFF \
        -DWITH_SSO_MIB=OFF -DWITH_WEBVIEW=OFF -DWITH_URIPARSER=OFF -DWITH_SDL_IMAGE_DIALOGS=OFF \
        -DWITH_KEYBOARD_LAYOUT_FROM_FILE=OFF -DWITH_RDPEUDP_SERVER=OFF -DWITH_LAME=OFF -DWITH_FAAD2=OFF \
        -DWITH_FAAC=OFF -DWITH_SOXR=OFF -DWITH_OPUS=OFF -DWITH_GSM=OFF -DWITH_JPEG=OFF -DWITH_ZLIB=OFF \
        -DUSE_UNWIND=OFF -DWITH_VERBOSE_WINPR_ASSERT=OFF -DWITH_INTERNAL_RC4=ON -DWITH_INTERNAL_MD4=ON -DWITH_INTERNAL_MD5=ON \
        > "$PORT_DIR/build/cmake.log" 2>&1 || { tail -40 "$PORT_DIR/build/cmake.log"; exit 1; }
    echo "$SUM" > "$B/.configured"
fi
cd "$B"
port_make bfreerdp freerdp-shadow-cli
port_package "$OUT" name=freerdp "title=Remote Desktop" version=$PORT_VER type=console \
    "description=FreeRDP: rdp, the Remote Desktop client in a window, and the Remote Desktop server (rdpd start)" \
    "author=The FreeRDP project; OpenSSL: the OpenSSL project" category=Network \
    bin=rdp,xfreerdp \
    -- client/Banana/bfreerdp server/shadow/cli/freerdp-shadow-cli \
       "LICENSE=$SRC/LICENSE" "LICENSE.openssl=$S/openssl-$SV/LICENSE.txt"
