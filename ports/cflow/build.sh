#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# GNU cflow 1.8 for Banana OS (/bin/cflow): which function of a C program calls
# which.
#     ports/cflow/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
export BANANA_MLIBC_DYNAMIC=1      # (linked with /lib/libc.so)
. "$(dirname "$0")/../port.sh"
port_fetch cflow 1.8 a968bc4180ade2176ffb8dac80a329ba4faa2a3c15a3df795dcbe2a729b5e7a0 \
    https://ftp.gnu.org/gnu/cflow/cflow-1.8.tar.gz https://ftpmirror.gnu.org/cflow/cflow-1.8.tar.gz
port_configure --disable-nls --disable-dependency-tracking --prefix=/usr
port_make
port_package "$OUT" name=cflow "title=GNU cflow" version=$PORT_VER type=console \
    "description=Which function of a C program calls which (/bin/cflow)" \
    "author=Sergey Poznyakoff" "category=Developer Tools" bin=cflow -- src/cflow
