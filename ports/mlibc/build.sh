#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# mlibc (https://github.com/managarm/mlibc) for Banana OS: the C library the
# ports will move to (docs/LIBC.md). Its part for this system is
# sysdeps/banana - each call the C library needs, made through the table a
# program is started with (banana_api.h). Builds the static library into
# ports/mlibc/build/sysroot (include/, lib/libc.a, lib/crt1.o), then
# the tests (test/*.c) against it into build/NAME.elf.
#
#     ports/mlibc/build.sh
set -e
D=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$D/../.." && pwd)
VER=7.0.0
COMMIT=7c2a178142625cc9852e59a1a090468c61a62d3b
SRC=$D/src/mlibc-$VER
B=$D/build
SYSROOT=$B/sysroot

if [ ! -d "$SRC" ]; then
    mkdir -p "$D/src"
    rm -rf "$SRC.git"
    git -c advice.detachedHead=false clone -q --depth 1 --branch "v$VER" https://github.com/managarm/mlibc "$SRC.git"
    got=$(git -C "$SRC.git" rev-parse HEAD)
    [ "$got" = "$COMMIT" ] || { echo "mlibc $VER is $got, not $COMMIT"; rm -rf "$SRC.git"; exit 1; }
    patch -s -d "$SRC.git" -p1 < "$D/mlibc.patch"
    mv "$SRC.git" "$SRC"
fi

# this system's part, fresh each build (the abi: Linux's numbers, as the
# SDK's own headers and the system's newer calls use)
rm -rf "$SRC/sysdeps/banana"
cp -r "$D/sysdeps/banana" "$SRC/sysdeps/banana"
mkdir -p "$SRC/sysdeps/banana/include/abi-bits"
for f in "$SRC"/abis/linux/*.h; do
    n=$(basename "$f")
    [ "$n" = riscv-hwprobe.h ] && continue
    ln -sf "../../../../abis/linux/$n" "$SRC/sysdeps/banana/include/abi-bits/$n"
done
# (its copy of glibc's FPU-state structs, the same layout, renamed: mlibc
# has its own)
sed -E 's/\b_libc_(fpxreg|xmmreg|fpstate)\b/banana_libc_\1/g' \
    "$ROOT/sdk/include/banana_api.h" > "$SRC/sysdeps/banana/include/banana_api.h"

# the SDK's code generation (sdk/banana.mk): position-independent, no red zone
sed "s|@ROOT@|$ROOT|g" "$D/banana.cross-file" > "$B.cross-file"
mkdir -p "$B"
mv "$B.cross-file" "$B/cross-file"
if [ ! -f "$B/meson/build.ninja" ]; then
    rm -rf "$B/meson"
    meson setup "$B/meson" "$SRC" --cross-file "$B/cross-file" \
        --prefix=/ -Ddefault_library=static -Dlinux_option=disabled \
        -Dbuildtype=release -Db_staticpic=true
fi
ninja -C "$B/meson"
rm -rf "$SYSROOT"
DESTDIR="$SYSROOT" meson install -C "$B/meson" --quiet

# the tests (test/*.c: hello, systest), linked the way the SDK links a
# program (sdk/banana.mk APP_LDFLAGS)
GCCINC=$(gcc -print-file-name=include)
for c in "$D"/test/*.c; do
    n=$(basename "$c" .c)
    gcc -c -O2 -m64 -march=x86-64 -mtune=generic -mno-red-zone -fpie -ffreestanding \
        -nostdinc -isystem "$SYSROOT/include" -isystem "$GCCINC" \
        -o "$B/$n.o" "$c"
    ld -pie --no-dynamic-linker -z noexecstack -z norelro -z max-page-size=4096 \
        -z noseparate-code --hash-style=sysv -e _banana_start \
        -o "$B/$n.elf" "$SYSROOT/lib/crt1.o" "$B/$n.o" \
        --start-group "$SYSROOT/lib/libc.a" "$(gcc -print-libgcc-file-name)" --end-group
    echo "mlibc: $B/$n.elf ($(stat -c %s "$B/$n.elf") bytes)"
done
