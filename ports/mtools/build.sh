#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# GNU mtools 4.0.48 for Banana OS: FAT file systems in image files (mcopy,
# mdir, mmd...), as the system's own build makes the image's EFI partition.
#     ports/mtools/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
export BANANA_MLIBC_DYNAMIC=1      # (linked with /lib/libc.so)
. "$(dirname "$0")/../port.sh"
port_fetch mtools 4.0.48 88f273c6629ad5464482e98a9980727f585eead8736c50717c95e36f05ca05dc \
    https://ftp.gnu.org/gnu/mtools/mtools-4.0.48.tar.gz https://ftpmirror.gnu.org/mtools/mtools-4.0.48.tar.gz
# (its own table of code pages: the C library's iconv has none of DOS's)
port_configure ac_cv_header_iconv_h=no --without-x --disable-floppyd --sysconfdir=/etc --prefix=/usr --bindir=/bin
port_make mtools
port_package "$OUT" name=mtools "title=GNU mtools" version=$PORT_VER type=console \
    "description=Reads and writes FAT disks and images without mounting them (/bin/mcopy, mdir, mmd...)" \
    "author=Alain Knaff, David Niemi and the mtools authors" "category=Developer Tools" \
    bin=mtools,mattrib,mbadblocks,mcat,mcd,mcopy,mdel,mdeltree,mdir,mdu,mformat,minfo,mlabel,mmd,mmove,mpartition,mrd,mren,mshortname,mshowfat,mtoolstest,mtype,mzip -- mtools
