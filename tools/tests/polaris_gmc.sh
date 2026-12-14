#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Polaris's memory controller and GART against a model (tools/tests/polaris_gmc.c)
set -eu
cd "$(dirname "$0")/../.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
for bits in 64 32; do
    gcc -m"$bits" -O1 -g -Wall -Wextra -Werror -Wno-unused-function \
        -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer \
        -I kernel -I drivers -I gpu -I fs -I gui -I web tools/tests/polaris_gmc.c kernel/kstring.c -o "$out/test$bits"
    ASAN_OPTIONS=detect_leaks=0 "$out/test$bits"
done
