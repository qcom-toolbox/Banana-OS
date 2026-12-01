#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Polaris power management, stage 1: the video BIOS's PowerPlay table read
# (kernel/polaris_pm.c) from a model RX 580's BIOS (tools/tests/polaris_pm.c)
set -eu
cd "$(dirname "$0")/../.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
for bits in 64 32; do
    gcc -m"$bits" -O1 -g -Wall -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function \
        -fsanitize=address,undefined -fno-sanitize-recover=undefined --param asan-globals=0 -fno-omit-frame-pointer \
        -I kernel -I shell -I net -I crypto -I usb -I web -I media \
        tools/tests/polaris_pm.c kernel/polaris_pm.c kernel/kstring.c -o "$out/test$bits"
    ASAN_OPTIONS=detect_leaks=0 "$out/test$bits" "$@"
done
