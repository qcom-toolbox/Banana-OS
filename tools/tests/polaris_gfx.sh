#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Polaris's graphics engine bring-up, the apps' address spaces and the amdgpu
# interface on a model card (tools/tests/polaris_gfx.c)
set -eu
cd "$(dirname "$0")/../.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
for bits in 64 32; do
    gcc -m"$bits" -O1 -g -no-pie -fno-pie -Wall -Wextra -Werror -Wno-unused-function \
        -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer \
        -I kernel -I drivers -I gpu -I fs -I gui -I web -DAMDGPU_MODEL tools/tests/polaris_gfx.c gpu/polaris_gmc.c gpu/polaris_vm.c gpu/polaris_rings.c gpu/amdgpu_drm.c kernel/kstring.c -o "$out/test$bits"
    ASAN_OPTIONS=detect_leaks=0 "$out/test$bits"
done
