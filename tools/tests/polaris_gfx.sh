#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Polaris's graphics engine bring-up on a model command processor (tools/tests/polaris_gfx.c)
set -eu
cd "$(dirname "$0")/../.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
for bits in 64 32; do
    gcc -m"$bits" -O1 -g -no-pie -fno-pie -Wall -Wextra -Werror -Wno-unused-function \
        -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer \
        -I kernel tools/tests/polaris_gfx.c kernel/polaris_gmc.c kernel/polaris_vm.c kernel/kstring.c -o "$out/test$bits"
    ASAN_OPTIONS=detect_leaks=0 "$out/test$bits"
done
