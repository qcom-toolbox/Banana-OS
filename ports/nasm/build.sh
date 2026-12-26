#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# NASM 2.16.03 for Banana OS (/bin/nasm, ndisasm): the assembler of the
# system's own .asm files.
#     ports/nasm/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
export BANANA_MLIBC_DYNAMIC=1      # (linked with /lib/libc.so)
. "$(dirname "$0")/../port.sh"
port_fetch nasm 2.16.03 1412a1c760bbd05db026b6c0d1657affd6631cd0a63cddb6f73cc6d4aa616148 \
    https://www.nasm.us/pub/nasm/releasebuilds/2.16.03/nasm-2.16.03.tar.xz
# (its config.sub, in autoconf/helpers, does not know mlibc)
port_configure --host=x86_64-pc-linux-musl --prefix=/usr --bindir=/bin
# (built outside its source: its Makefile does not make the folders)
(cd "$SRC" && find . -type d) | while read -r d; do mkdir -p "$d"; done
port_make nasm ndisasm
port_package "$OUT" name=nasm "title=NASM" version=$PORT_VER type=console \
    "description=The Netwide Assembler for x86 (/bin/nasm) and its disassembler (ndisasm)" \
    "author=The NASM authors" "category=Developer Tools" bin=nasm,ndisasm -- nasm ndisasm
