#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Mode setting on DCE 11.2 (Polaris: gpu/polaris_kms.c) against a model
# RX 580's video BIOS and a model DisplayPort sink (tools/tests/polaris_kms.c)
set -eu
cd "$(dirname "$0")/../.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
for bits in 64 32; do
    gcc -m"$bits" -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function \
        -fsanitize=address,undefined -fno-sanitize-recover=undefined --param asan-globals=0 -fno-omit-frame-pointer \
        -I kernel -I drivers -I gpu -I fs -I gui -I shell -I net -I crypto -I usb -I web -I media \
        tools/tests/polaris_kms.c tools/tests/polaris_kms_layout.c gpu/polaris_kms.c \
        third_party/amdgpu/dce_v11_0_wm.c tools/tests/host_locks.c kernel/kstring.c -o "$out/test$bits"
    # (the driver keeps the video BIOS and the interpreter for the life of the system)
    ASAN_OPTIONS=detect_leaks=0 "$out/test$bits" "$@"
done
