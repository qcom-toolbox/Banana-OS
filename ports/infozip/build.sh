#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Info-ZIP's zip 3.0 and unzip 6.0 (Info-ZIP license) for Banana OS: /bin/zip,
# /bin/unzip, /bin/zipinfo, /bin/funzip - with Debian's patches (zip 3.0-16,
# unzip 6.0-32: the security fixes Info-ZIP never released, CVE-2014-8139
# to CVE-2022-0530, the zip bomb checks). Built into the 64-bit system.
#     ports/infozip/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
CC=$PORT_CC

# fetch NAME FILE SHA URL...: a file into src/, checked
fetch() {
    local f=$PORT_DIR/src/$1 sha=$2 u
    shift 2
    mkdir -p "$PORT_DIR/src"
    for u in "$@"; do
        [ -f "$f" ] && break
        curl -fsSL --retry 4 --retry-delay 10 --retry-all-errors --connect-timeout 30 -o "$f.part" "$u" && mv "$f.part" "$f"
    done
    echo "$sha  $f" | sha256sum -c - >/dev/null || { echo "infozip: $f: wrong checksum"; exit 1; }
}
fetch zip30.tar.gz f0e8bb1f9b7eb0b01285495a2699df3a4b766784c1765a8f1aeedf63c0806369 \
    https://downloads.sourceforge.net/infozip/zip30.tar.gz https://deb.debian.org/debian/pool/main/z/zip/zip_3.0.orig.tar.gz
fetch unzip60.tar.gz 036d96991646d0449ed0aa952e4fbe21b476ce994abc276e49d30e686708bd37 \
    https://downloads.sourceforge.net/infozip/unzip60.tar.gz https://deb.debian.org/debian/pool/main/u/unzip/unzip_6.0.orig.tar.gz
fetch zip_3.0-16.debian.tar.xz fa79a0226f00f487b290489f62e1cd7f4a338df529a1e413fea4d168b8eee8f7 \
    https://deb.debian.org/debian/pool/main/z/zip/zip_3.0-16.debian.tar.xz
fetch unzip_6.0-32.debian.tar.xz b84bd393d0ff68740a013b9f82d4538cefaa6f293ae2741c143d0feff2a136f4 \
    https://deb.debian.org/debian/pool/main/u/unzip/unzip_6.0-32.debian.tar.xz

# built from scratch when the compiler, the SDK's headers or this script change
B=$PORT_DIR/build/x86_64
SUM=$( (echo 1; cat "$CC" "$0"; port_toolchain) | sha256sum | cut -d" " -f1)
if [ "$(cat "$B/.built" 2>/dev/null)" != "$SUM" ]; then
    rm -rf "$B"
    mkdir -p "$B"
    cd "$B"
    for p in zip30:zip_3.0-16 unzip60:unzip_6.0-32; do
        d=${p%%:*}
        tar -xzf "$PORT_DIR/src/$d.tar.gz"
        mkdir -p "$d.deb"
        tar -C "$d.deb" -xJf "$PORT_DIR/src/${p#*:}.debian.tar.xz"
        while read -r f; do
            case $f in ''|'#'*) continue ;; esac
            patch -d "$d" -p1 < "$d.deb/debian/patches/$f" >/dev/null || { echo "infozip: $d: $f failed"; exit 1; }
        done < "$d.deb/debian/patches/series"
    done
    # zip: its own configure picks the options (compiling small tests with CC);
    # what it can only learn by running one here is given: 64-bit files (Zip64).
    # No assembler parts, no bzip2.
    ( cd zip30 && make -f unix/Makefile generic CC="$CC" CPP="$CC -E" AS="$CC -c" \
          LOCAL_ZIP="-O2 -DNO_ASM -DNO_BZIP2_SUPPORT -DLARGE_FILE_SUPPORT -DZIP64_SUPPORT" ) > zip.log 2>&1 \
        || { grep -E "error:|Error [0-9]|undefined" zip.log | head -30; exit 1; }
    # unzip: its configure's tests declare nothing, so a C compiler of today
    # (GCC 14: an undeclared function is an error) fails them all and it
    # turns off errno, directories, fchmod... - the options here instead
    ( cd unzip60 && make -f unix/Makefile unzips CC="$CC" LD="$CC" AS="$CC -c" LF2="" \
          CF="-I. -O2 -DUNIX -DNO_ASM -DLARGE_FILE_SUPPORT -DUNICODE_SUPPORT -DUNICODE_WCHAR -DUTF8_MAYBE_NATIVE \
              -DNO_LCHMOD -DGOT_UTIMBUF= -include utime.h -DHAVE_DIRENT_H -DHAVE_TERMIOS_H -D_MBCS -DNO_VALLOC" ) > unzip.log 2>&1 \
        || { grep -E "error:|Error [0-9]|undefined" unzip.log | head -30; exit 1; }
    echo "$SUM" > .built
fi
cd "$B"
cat unzip60/LICENSE > LICENSE
port_package "$OUT" name=infozip "title=Info-ZIP zip and unzip" version=3.0-6.0 type=console \
    "description=Info-ZIP's zip and unzip, with Debian's security fixes (/bin/zip, /bin/unzip, /bin/zipinfo, /bin/funzip)" \
    "author=Info-ZIP" "category=System" bin=unzip,zip,zipinfo,funzip \
    -- unzip60/unzip zip=zip30/zip funzip=unzip60/funzip "LICENSE=$B/LICENSE"
