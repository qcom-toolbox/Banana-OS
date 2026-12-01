#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Polaris power management, stages 1 and 2a: the video BIOS's PowerPlay table
# read (kernel/polaris_pm.c) and the SMC's DPM table built from it
# (kernel/polaris_dpm.c) from a model RX 580's BIOS (tools/tests/polaris_pm.c;
# polaris_dpm.c built on its own with rad_atom_exec renamed model_exec, the
# test's model of the BIOS's GetVoltageInfo and ComputeMemoryEnginePLL)
set -eu
cd "$(dirname "$0")/../.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
for bits in 64 32; do
    flags="-m$bits -O1 -g -Wall -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function
        -fsanitize=address,undefined -fno-sanitize-recover=undefined --param asan-globals=0 -fno-omit-frame-pointer
        -I kernel -I shell -I net -I crypto -I usb -I web -I media"
    gcc $flags -Drad_atom_exec=model_exec -c kernel/polaris_dpm.c -o "$out/dpm$bits.o"
    gcc $flags tools/tests/polaris_pm.c kernel/polaris_pm.c kernel/kstring.c "$out/dpm$bits.o" -o "$out/test$bits"
    ASAN_OPTIONS=detect_leaks=0 "$out/test$bits" "$@"
done
