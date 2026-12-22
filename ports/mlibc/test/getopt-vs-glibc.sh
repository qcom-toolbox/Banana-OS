#!/bin/sh
# SPDX-License-Identifier: MIT
# getopt-vs-glibc.cpp, with the getopt of the patched mlibc source
# (ports/mlibc/build.sh unpacks it): about 20 s, on this machine
set -e
D=$(cd "$(dirname "$0")/.." && pwd)
I=$D/src/mlibc-7.0.0/options/internal
W=$(mktemp -d "$D/build/getopt.XXXXXX")
trap 'rm -rf "$W"' EXIT
(cat "$I/include/mlibc/getopt.hpp"; sed '/^#include/d' "$I/generic/getopt.cpp") > "$W/getopt_body.inc"
g++ -O1 -fsanitize=address,undefined -w -I"$W" -o "$W/t" "$D/test/getopt-vs-glibc.cpp"
"$W/t"
