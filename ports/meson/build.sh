#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Meson 1.7.0 for Banana OS (/bin/meson): describes builds, in Python, for
# Ninja to run - mlibc's is one (ports/mlibc). Unpacked into /usr/share/meson.
#     ports/meson/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch meson 1.7.0 08efbe84803eed07f863b05092d653a9d348f7038761d900412fddf56deb0284 \
    https://github.com/mesonbuild/meson/releases/download/1.7.0/meson-1.7.0.tar.gz
mkdir -p "$B"
cd "$B"
"$PORT_CC" -dynamic -O2 -Wall -o meson "$PORT_DIR/launcher.c"
rm -f meson.zip
python3 - "$SRC" <<'PY'
import os, sys, zipfile
top = sys.argv[1]
z = zipfile.ZipFile("meson.zip", "w", zipfile.ZIP_DEFLATED)
for root, dirs, files in os.walk(os.path.join(top, "mesonbuild")):
    dirs[:] = sorted(d for d in dirs if d != "__pycache__")
    for f in sorted(files):
        p = os.path.join(root, f)
        z.write(p, os.path.relpath(p, top))
z.write(os.path.join(top, "meson.py"), "meson.py")
z.close()
PY
port_package "$OUT" name=meson title=Meson version=$PORT_VER type=console \
    "description=A build system written in Python: describes a build for Ninja (/bin/meson)" \
    "author=The Meson development team" "category=Developer Tools" depends=python,ninja bin=meson \
    unpack=meson.zip:/usr/share/meson -- meson meson.zip
