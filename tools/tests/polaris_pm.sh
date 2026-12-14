#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Polaris power management, stages 1 and 2a: the video BIOS's PowerPlay table
# read (gpu/polaris_pm.c) and the SMC's DPM table built from it
# (gpu/polaris_dpm.c) from a model RX 580's BIOS (tools/tests/polaris_pm.c;
# polaris_dpm.c built on its own with rad_atom_exec renamed model_exec, the
# test's model of the BIOS's GetVoltageInfo and ComputeMemoryEnginePLL), and
# stage 2b - the SMC's firmware and DPM started (gpu/polaris_smc.c,
# polaris_power.c; rad_rd / rad_wr renamed model_rd / model_wr: the test's
# SMC) with the real firmware images, and stage 3 (the screen, the limits, the
# levels, the sensors)
set -eu
cd "$(dirname "$0")/../.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
for bits in 64 32; do
    flags="-m$bits -O1 -g -Wall -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function
        -fsanitize=address,undefined -fno-sanitize-recover=undefined --param asan-globals=0 -fno-omit-frame-pointer
        -I kernel -I drivers -I gpu -I fs -I gui -I shell -I net -I crypto -I usb -I web -I media"
    # (ASIC_ProfilingInfo 3.6's offsets, amdgpu's atombios.h - the test itself has radeon's)
    gcc -m"$bits" -I kernel -I drivers -I gpu -I fs -I gui -I web -o "$out/avfsoff$bits" -x c - <<'EOF'
#include <stdio.h>
#include <stddef.h>
#include "types.h"
#include "../third_party/radeon/atom-types.h"
#include "../third_party/amdgpu/atombios.h"
int main(void) {
    printf("#define AVFS_SIZE %u\n#define AVFS_ACONST0 %u\n#define AVFS_MAXV %u\n#define AVFS_EN_CKSON %u\n#define AVFS_EN_FUSE_CKSON %u\n",
           (unsigned)sizeof(ATOM_ASIC_PROFILING_INFO_V3_6), (unsigned)offsetof(ATOM_ASIC_PROFILING_INFO_V3_6, ulAVFS_meanNsigma_Acontant0),
           (unsigned)offsetof(ATOM_ASIC_PROFILING_INFO_V3_6, usMaxVoltage_0_25mv), (unsigned)offsetof(ATOM_ASIC_PROFILING_INFO_V3_6, ucEnableGB_VDROOP_TABLE_CKSON),
           (unsigned)offsetof(ATOM_ASIC_PROFILING_INFO_V3_6, ucEnableGB_FUSE_TABLE_CKSON));
    return 0;
}
EOF
    "$out/avfsoff$bits" > "$out/avfs_off.h"
    gcc $flags -Drad_atom_exec=model_exec -c gpu/polaris_dpm.c -o "$out/dpm$bits.o"
    gcc $flags -Drad_rd=model_rd -Drad_wr=model_wr -Drad_atom_exec=model_exec -c gpu/polaris_smc.c -o "$out/smc$bits.o"
    gcc $flags -Drad_rd=model_rd -Drad_wr=model_wr -Drad_atom_exec=model_exec -DPOL_POWER_MODEL -c gpu/polaris_power.c -o "$out/power$bits.o"
    gcc $flags -I "$out" tools/tests/polaris_pm.c gpu/polaris_pm.c tools/tests/host_locks.c kernel/kstring.c "$out/dpm$bits.o" "$out/smc$bits.o" "$out/power$bits.o" -o "$out/test$bits"
    ASAN_OPTIONS=detect_leaks=0 "$out/test$bits" "$@"
done
