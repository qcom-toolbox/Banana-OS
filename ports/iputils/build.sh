#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# iputils 20250605 (ping: BSD-3-Clause) for Banana OS:
# /bin/ping - the kernel's own command on the 64-bit system before. It sends
# its echo requests through an ICMP echo socket (socket(AF_INET, SOCK_DGRAM,
# IPPROTO_ICMP), Linux's "ping sockets": kernel/usock.c, net/icmp.c), which
# needs no rights - no raw sockets, no setuid. IPv6 the same way (ping -6,
# ping6: IPPROTO_ICMPV6, net/ipv6.c).
# Built from its C files (its meson build only picks the options below).
# Built into the 64-bit system.
#     ports/iputils/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch iputils 20250605 6f213700dbf96b5cc4499ca70cb15ecd69c09f405b06785bb4a1a10b572b6276 \
    https://github.com/iputils/iputils/releases/download/20250605/iputils-20250605.tar.xz
CC=$PORT_CC

# built from scratch when the compiler, the SDK's headers or this script change
# (compat/: what the SDK headers lack - mlibc has it)
COMPAT="-I$PORT_DIR/compat"
[ "$PORT_LIBC" = mlibc ] && COMPAT=
SUM=$( (echo 1; cat "$CC" "$0"; find "$PORT_DIR/compat" -type f | LC_ALL=C sort | xargs cat; port_toolchain) | sha256sum | cut -d" " -f1)
if [ "$(cat "$B/.built" 2>/dev/null)" != "$SUM" ]; then
    rm -rf "$B"
    mkdir -p "$B"
    cp -a "$SRC/." "$B/"
    cd "$B"
    # a request the system refuses to send (the firewall): said, not only counted as lost -
    # an empty error queue is not an error of its own
    for f in ping/ping.c ping/ping6_common.c; do
        sed -i 's/if (errno == EAGAIN || errno == EINTR)/if (errno == EINTR)/' "$f"
    done
    [ "$(cat ping/ping.c ping/ping6_common.c | grep -c 'if (errno == EINTR)')" = 2 ] || { echo "iputils: ping's error queue code changed"; exit 1; }
    cat > config.h <<'H'
#define PACKAGE_NAME "iputils"
#define HAVE_NANOSLEEP 1
#define TIME_WITH_SYS_TIME 1

H
    cat > git-version.h <<'H'
#define PACKAGE_VERSION "20250605"
#define IPUTILS_VERSION(_prog) "%s from %s %s\n", _prog, PACKAGE_NAME, PACKAGE_VERSION
H
    $CC -O2 -include config.h -include git-version.h -I. $COMPAT \
        -o ping.bin ping/ping.c ping/ping_common.c ping/ping6_common.c ping/node_info.c -Iping iputils_common.c md5.c -lm \
        > build.log 2>&1 || { grep -E "error|undefined" build.log | head -40; exit 1; }
    echo "$SUM" > .built
fi
cd "$B"
port_package "$OUT" name=iputils title=iputils version=$PORT_VER type=console \
    "description=iputils' ping: echo requests through the system's ICMP echo sockets (in /bin)" \
    "author=Alexey Kuznetsov and the iputils developers" "category=Network" bin=ping,ping6 \
    -- ping.bin LICENSE.BSD3=Documentation/LICENSE.BSD3
