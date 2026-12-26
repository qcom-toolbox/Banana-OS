#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# The IANA time zone database 2026f for Banana OS: /usr/share/zoneinfo, which
# the C library reads for TZ=Europe/Zurich, and /bin/zdump. (The system's own
# zone, `timezone`, is /etc/localtime: kernel/tz.c.)
#     ports/tzdata/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch_git tzdata 2026f https://github.com/eggert/tz 2026f a6cb1a1cebcc96269a02b25323c1a9424e3349a8
rm -rf "$B"
cp -a "$SRC" "$B"
cd "$B"
# (zic, which compiles the rules, runs on the build machine)
make -s CC="${HOSTCC:-gcc}" CFLAGS="-O2 -DHAVE_MEMPCPY=1" TZDIR=/usr/share/zoneinfo zic version.h tzdir.h > zic.log 2>&1 || { tail -20 zic.log; exit 1; }
./zic -b slim -d zoneinfo africa antarctica asia australasia europe northamerica southamerica etcetera factory backward
cp iso3166.tab zone.tab zone1970.tab zoneinfo/
python3 - <<'PY'
import os, zipfile
with zipfile.ZipFile("zoneinfo.zip", "w", zipfile.ZIP_DEFLATED) as z:
    for top, dirs, files in os.walk("zoneinfo"):
        dirs.sort()
        for f in sorted(files):
            p = os.path.join(top, f)
            i = zipfile.ZipInfo(os.path.relpath(p, "zoneinfo"), (2026, 1, 1, 0, 0, 0))
            i.compress_type, i.external_attr = zipfile.ZIP_DEFLATED, 0o100644 << 16
            z.writestr(i, open(p, "rb").read())
PY
$PORT_CC -O2 -DHAVE_ISSETUGID=0 -o zdump-banana zdump.c localtime.c asctime.c strftime.c 2> zdump.log || { tail -20 zdump.log; exit 1; }
port_package "$OUT" name=tzdata "title=Time zones" version=$PORT_VER type=console \
    "description=The IANA time zone database (/usr/share/zoneinfo: TZ=Europe/Zurich date) and zdump" \
    "author=IANA, Paul Eggert and the tz contributors" "category=System" bin=zdump \
    unpack=zoneinfo.zip:/usr/share/zoneinfo \
    -- zdump-banana zoneinfo.zip
