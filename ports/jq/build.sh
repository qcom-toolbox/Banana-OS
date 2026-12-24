#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# jq 1.8.1 for Banana OS (/bin/jq): reads and changes JSON.
#     ports/jq/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
port_fetch jq 1.8.1 2be64e7129cecb11d5906290eba10af694fb9e3e7f9fc208a311dc33ca837eb0 \
    https://github.com/jqlang/jq/releases/download/jq-1.8.1/jq-1.8.1.tar.gz
# (old names of BSD's math library, not declared here)
ac_cv_lib_m_drem=no
ac_cv_lib_m_scalb=no
ac_cv_lib_m_significand=no
PORT_ENV="ac_cv_lib_m_drem ac_cv_lib_m_scalb ac_cv_lib_m_significand"
port_configure --disable-docs --disable-shared --enable-static --disable-valgrind --with-oniguruma=builtin --prefix=/usr --bindir=/bin
port_make
port_package "$OUT" name=jq title=jq version=$PORT_VER type=console \
    "description=Reads, picks from and changes JSON (/bin/jq)" \
    "author=Stephen Dolan and the jq developers" "category=Developer Tools" bin=jq -- jq
