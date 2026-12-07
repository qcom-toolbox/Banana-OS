#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# mkcljit.sh TCC_PORT_DIR OUT_DIR - TinyCC's Banana OS source (ports/tcc,
# made by its build.sh) copied to OUT_DIR for in-memory compilation and
# the OpenCL vector extension. Banana Code keeps its own compiler unchanged.
# sdk/banana.mk runs it for apps with USE_CL = 1.
set -e
TCC=$1
OUT=$2
SRC=$TCC/src/banana
if [ ! -f "$SRC/libtcc.c" ]; then
    echo "mkcljit: getting TinyCC first ($TCC/build.sh)"
    "$TCC/build.sh" "$TCC/build"
fi
mkdir -p "$OUT"
cp -r "$SRC"/. "$OUT"/
sed -i 's|^#define CONFIG_TCC_NO_NATIVE 1.*|/* (in memory: OpenCL kernels run inside the app - sdk/lib/mkcljit.sh) */|' "$OUT/config.h"
grep -q CONFIG_TCC_NO_NATIVE "$OUT/config.h" && { echo "mkcljit: could not change $OUT/config.h" >&2; exit 1; }
echo "mkcljit: $OUT"
# tccrun.c protects the pages it fills (malloc'd memory, page-aligned): the
# SDK's own sys/mman.h mprotect makes them runnable - malloc's memory is not
# (no-execute). (Earlier copies had a do-nothing mprotect here.)
rm -f "$OUT/sys/mman.h"

python3 "$(dirname "$0")/patch-cljit.py" "$OUT"
