#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Mesa's radeonsi (shaders by ACO) on the hosted kernel amdgpu interface and
# the model RX 580 of tools/tests/polaris_gfx.c: an OpenGL 3.3 program
# through OSMesa. Needs the reference build of RADEONSI=1 ports/mesa/build.sh.
#   tools/tests/amdgpu_host/run.sh [frames]
set -e
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
REF=${MESA_REF:-$ROOT/ports/mesa/build-radeonsi/ref}
SRC=$(ls -d "$ROOT"/ports/mesa/src/mesa-*/ | head -1)
OUT=${TMPDIR:-/tmp}/amdgpu_host
mkdir -p "$OUT"
cd "$ROOT"                                   # (the model's firmware: firmware/amd)
cc -O1 -g -fPIC -shared -fvisibility=hidden -w -I kernel -I drivers -I gpu -I fs -I gui -I web -DAMDGPU_MODEL tools/tests/amdgpu_host/preload.c \
   gpu/polaris_gmc.c gpu/polaris_vm.c gpu/polaris_rings.c gpu/amdgpu_drm.c kernel/kstring.c \
   -o "$OUT/preload.so" -ldl -lpthread
cc -O1 -w -I "$SRC/include" tools/tests/crocus_host/gltri.c -L "$REF/src/gallium/targets/osmesa" -lOSMesa \
   -Wl,-rpath,"$REF/src/gallium/targets/osmesa" -o "$OUT/gltri"
GALLIUM_DRIVER=radeonsi LD_PRELOAD="$OUT/preload.so" timeout -s KILL 900 "$OUT/gltri" "${1:-30}" | tee "$OUT/log"
grep -q 'frames, glGetError 0,' "$OUT/log" || { echo "radeonsi on the model: the program did not finish cleanly"; exit 1; }
grep -q 'gltri: AMD / .*(radeonsi, polaris10, ACO' "$OUT/log" || { echo "radeonsi on the model: not radeonsi's context"; exit 1; }
grep -q '(0 refused), [0-9]* jobs (0 refused)' "$OUT/log" || { echo "radeonsi on the model: requests or jobs refused by the kernel"; exit 1; }
grep -q ' 0 bad addresses, 0 faults in the apps. spaces, 0 unknown packets' "$OUT/log" ||
    { echo "radeonsi on the model: the GPU was sent to bad addresses"; exit 1; }
grep -q ' [1-9][0-9]* draws' "$OUT/log" || { echo "radeonsi on the model: nothing was drawn"; exit 1; }
grep -q 'compute queue [1-9][0-9]* runs' "$OUT/log" || { echo "radeonsi on the model: nothing ran on the compute queue"; exit 1; }
echo "radeonsi on the model: ran"
