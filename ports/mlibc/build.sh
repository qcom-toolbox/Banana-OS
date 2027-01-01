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

# mlibc's C++ needs GCC 14: where gcc is older (Ubuntu 24.04's is 13) and
# gcc-14 is there, gcc and g++ are it for this build
if [ "$(gcc -dumpversion | cut -d. -f1)" -lt 14 ] && command -v gcc-14 >/dev/null && command -v g++-14 >/dev/null; then
    mkdir -p "$B/gcc14"
    ln -sf "$(command -v gcc-14)" "$B/gcc14/gcc"
    ln -sf "$(command -v g++-14)" "$B/gcc14/g++"
    PATH=$B/gcc14:$PATH
    export PATH
fi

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
# has its own; and banana_siginfo_t's fields that are macros of mlibc's
# siginfo_t - si_addr... - so a program may include both)
sed -E -e 's/\b_libc_(fpxreg|xmmreg|fpstate)\b/banana_libc_\1/g' \
    -e '/^typedef struct \{$/,/\} banana_siginfo_t;/ s/\bsi_(addr|pid|uid|value)\b/bsi_\1/g' \
    "$ROOT/sdk/include/banana_api.h" > "$SRC/sysdeps/banana/include/banana_api.h"

# the system call numbers (abi/syscalls.list, docs/ABI.md): a program's own
# table of stubs that call by number, for a system that gives it none (the
# note in crt1.S asks for that), banana/syscall.h, and the 8x8 font the
# system's table has (font8x8_basic: public domain)
mkdir -p "$B/tmp"
GEN_SYSCALLS_TMP="$B/tmp" python3 "$ROOT/tools/gen_syscalls.py" --check \
    --table "$SRC/sysdeps/banana/generic/abi_table.c" --cancel "$SRC/sysdeps/banana/generic/abi_cancel.c" --header "$B/syscall.h"
{
    echo '/* font8x8_basic (Daniel Hepper, public domain), as gui/font8x8.c has it */'
    awk '/^const uint8_t font8x8_basic\[128\]\[8\] = \{/ { on = 1 } on { print } on && /^\};/ { exit }' "$ROOT/gui/font8x8.c" |
        sed 's/^const uint8_t font8x8_basic/const unsigned char __banana_font8x8/'
} > "$SRC/sysdeps/banana/generic/abi_font.c"

# Linux's user-space kernel headers (linux/, asm/, asm-generic/: numbers and
# structs only), which mlibc's Linux option builds against - epoll, eventfd,
# timerfd, signalfd, inotify, mincore, madvise... - and its headers include:
# from the build machine's linux-libc-dev, in a folder of their own (mlibc
# refuses the system's include folder), installed with mlibc's headers
KH=$B/linux-headers
if [ ! -f "$KH/linux/version.h" ]; then
    MA=$(gcc -print-multiarch)
    [ -d /usr/include/linux ] && [ -d "/usr/include/$MA/asm" ] ||
        { echo "mlibc: Linux's kernel headers are missing (Debian/Ubuntu: linux-libc-dev)" >&2; exit 1; }
    rm -rf "$KH"
    mkdir -p "$KH"
    cp -rL /usr/include/linux /usr/include/asm-generic "$KH/"
    cp -rL "/usr/include/$MA/asm" "$KH/asm"
fi

# what mlibc has not and the SDK's library has, built into mlibc itself (its
# static and shared libraries alike): iconv (extra/iconv.c, the SDK's own:
# UTF-8, ASCII, Latin-1, UTF-16, UTF-32), gettext without catalogs
# (extra/libintl.c), syscall() with <sys/syscall.h>
# (SYS_x for each of Linux's __NR_x: the calls ported code asks for by
# number; extra/syscall.c, over extra/linuxcall.c, which a language's
# runtime that makes them itself calls too, Go's), mbrtoc16 / c16rtomb (C11 <uchar.h>, over mlibc's 32-bit ones), and
# names of glibc that code compiled with its headers calls (extra/glibc.c);
# and what POSIX has and mlibc has not: queues, semaphores and shared memory
# (extra/ipc.c, over the system's `ipc`), asynchronous I/O (extra/aio.c),
# message catalogues and other XSI functions (extra/xsi.c), <ndbm.h>, crypt()
mkdir -p "$SRC/sysdeps/banana/include/sys"
cp "$D"/extra/*.h "$SRC/sysdeps/banana/include/"
{
    echo "/* made by ports/mlibc/build.sh from <asm/unistd_64.h> */"
    echo "#ifndef _SYS_SYSCALL_H"
    echo "#define _SYS_SYSCALL_H"
    echo "#include <asm/unistd.h>"
    sed -n 's/^#define __NR_\([a-z0-9_]*\) .*/#define SYS_\1 __NR_\1/p' "$KH/asm/unistd_64.h"
    echo "#ifdef __cplusplus"
    echo "extern \"C\" {"
    echo "#endif"
    echo "long syscall(long number, ...);"
    echo "#ifdef __cplusplus"
    echo "}"
    echo "#endif"
    echo "#endif"
} > "$SRC/sysdeps/banana/include/sys/syscall.h"
for x in aio confine crypt glibc iconv ipc libintl linuxcall ndbm syscall uchar16 xsi; do
    cp "$D/extra/$x.c" "$SRC/sysdeps/banana/generic/extra_$x.c"
done

# the SDK's code generation (sdk/banana.mk): position-independent, no red zone
sed "s|@ROOT@|$ROOT|g" "$D/banana.cross-file" > "$B.cross-file"
mkdir -p "$B"
mv "$B.cross-file" "$B/cross-file"
# (a build folder copied along with its tree would still build the tree it came from)
configured() {      # configured FOLDER options...: set up with these, now or before
    local d=$1; shift
    [ -f "$d/build.ninja" ] && grep -qF "\"source\": \"$SRC\"" "$d/meson-info/meson-info.json" && [ "$(cat "$d/.options" 2>/dev/null)" = "$*" ] && return
    rm -rf "$d"
    meson setup "$d" "$SRC" --cross-file "$B/cross-file" --prefix=/ -Dlinux_option=enabled -Dlinux_kernel_headers="$KH" -Dbuildtype=release "$@"
    echo "$*" > "$d/.options"
}
configured "$B/meson" -Ddefault_library=static -Db_staticpic=true
ninja -C "$B/meson"
rm -rf "$SYSROOT"
DESTDIR="$SYSROOT" meson install -C "$B/meson" --quiet
cp -r "$KH/linux" "$KH/asm" "$KH/asm-generic" "$SYSROOT/include/"
mkdir -p "$SYSROOT/include/banana"
cp "$B/syscall.h" "$SYSROOT/include/banana/syscall.h"

# (extra/: iconv.h, libintl.h and <sys/syscall.h>, installed; mbrtoc16 / c16rtomb
# declared in <uchar.h>)
cp "$D"/extra/*.h "$SYSROOT/include/"
cp "$SRC/sysdeps/banana/include/sys/syscall.h" "$SYSROOT/include/sys/syscall.h"
# (<syscall.h>, glibc's and musl's name for it too - htop)
printf '#include <sys/syscall.h>\n' > "$SYSROOT/include/syscall.h"
sed -i 's|^size_t mbrtoc32(.*|&\nsize_t c16rtomb(char *__restrict __s, char16_t __c16, mbstate_t *__restrict __ps);\nsize_t mbrtoc16(char16_t *__restrict __pc16, const char *__restrict __pmb, size_t __max, mbstate_t *__restrict __ps);|' \
    "$SYSROOT/include/uchar.h"
# <linux/version.h>: Banana OS is no Linux; as the SDK's own (sdk/include)
cp "$ROOT/sdk/include/linux/version.h" "$SYSROOT/include/linux/version.h"

# the SDK's own API for apps (banana.h: windows, drawing, sound, the web
# view...) over the same table, as a library of its own: libbanana.a
cp "$ROOT/sdk/include/banana.h" "$SYSROOT/include/banana.h"
GCCINC=$(gcc -print-file-name=include)
CFLAGS="-O2 -m64 -march=x86-64 -mtune=generic -mno-red-zone -fpie -ffreestanding -nostdinc -isystem $SYSROOT/include -isystem $GCCINC"
gcc -c $CFLAGS -o "$B/banana.o" "$ROOT/sdk/lib/banana.c"
gcc -c $CFLAGS -o "$B/banana-glue.o" "$D/banana-glue.c"
rm -f "$SYSROOT/lib/libbanana.a"
ar rcs "$SYSROOT/lib/libbanana.a" "$B/banana.o" "$B/banana-glue.o"
# what an app built with sdk/mlibc.mk exports for the libraries it dlopens:
# the C library's functions and data (not its __thread variables)
readelf -Ws "$SYSROOT/lib/libc.a" "$SYSROOT/lib/libbanana.a" 2>/dev/null | \
    awk '$7 != "UND" && ($5 == "GLOBAL" || $5 == "WEAK") && ($4 == "FUNC" || $4 == "OBJECT") && $8 ~ /^[A-Za-z_][A-Za-z0-9_]*$/ { print $8 }' | \
    sort -u > "$SYSROOT/lib/exports.syms"

# C++ (tools/banana-mlibc-c++): what GNU libstdc++, made for glibc, expects of
# the C library - a header put before everything, and cxxcompat.o
mkdir -p "$SYSROOT/include/banana-mlibc"
cp "$D/cxx/cxx.h" "$SYSROOT/include/banana-mlibc/cxx.h"
gcc -c $CFLAGS -D_GNU_SOURCE -fno-stack-protector -o "$SYSROOT/lib/cxxcompat.o" "$D/cxx/cxxcompat.c"

# the tests (test/*.c: hello, systest), linked the way the SDK links a
# program (sdk/banana.mk APP_LDFLAGS)
GCCINC=$(gcc -print-file-name=include)
for c in "$D"/test/*.c; do
    n=$(basename "$c" .c)
    gcc -c -O2 -m64 -march=x86-64 -mtune=generic -mno-red-zone -fpie -ffreestanding -fstack-protector-strong \
        -nostdinc -isystem "$SYSROOT/include" -isystem "$GCCINC" \
        -o "$B/$n.o" "$c"
    ld -pie --no-dynamic-linker -z noexecstack -z relro -z now -z max-page-size=4096 \
        -z noseparate-code --hash-style=sysv -e _banana_start \
        -o "$B/$n.elf" "$SYSROOT/lib/crt1.o" "$B/$n.o" \
        --start-group "$SYSROOT/lib/libc.a" "$(gcc -print-libgcc-file-name)" --end-group
    echo "mlibc: $B/$n.elf ($(stat -c %s "$B/$n.elf") bytes)"
done

# the SDK's examples (sdk/examples) that need only banana.h and the C
# library, built as apps with the SDK's mlibc.mk (each Makefile with
# mlibc.mk in banana.mk's place): build/examples/NAME.bpk, and NAME.elf the
# program alone (tools/test_mlibc_vm.py runs them); then test/hello as the
# package mlibc-hello.
mkdir -p "$B/examples"
example() {   # example NAME
    sed "s|^include .*banana\\.mk|include $ROOT/sdk/mlibc.mk|" "$ROOT/sdk/examples/$1/Makefile" > "$B/examples/$1.mk"
    make -s -C "$ROOT/sdk/examples/$1" -f "$B/examples/$1.mk" MLIBC="$SYSROOT" \
        BUILD="$B/examples/$1" OUT="$B/examples/$1.bpk" > /dev/null
    cp "$B/examples/$1/app-x86_64" "$B/examples/$1.elf"
}
for n in hello guess threads languages clock mandel mousetest paint tones webview systest shelltest posixtest gears; do example $n; done
make -s -C "$ROOT/ports/mlibc/test" MLIBC="$SYSROOT" BUILD="$B/test-app" OUT="$B/mlibc-hello.bpk" > /dev/null
# C++: test/cxxtest.cpp with banana-mlibc-c++
"$D/tools/banana-mlibc-c++" -O2 -o "$B/cxxtest.elf" "$D/test/cxxtest.cpp"
echo "mlibc: $B/cxxtest.elf ($(stat -c %s "$B/cxxtest.elf") bytes)"
echo "mlibc: the SDK's examples in $B/examples ($(ls "$B"/examples/*.bpk | wc -l) packages), $B/mlibc-hello.bpk"

# the dynamic linker and the shared C library (docs/ABI.md, step 3): a
# second, shared build - ld.so with only what it uses (sysdeps/banana's
# rtld.cpp and its own table of stubs), libc.so, and Scrt1.o, the start of
# a dynamically linked program - into $SYSROOT/lib/dynamic (beside libc.a,
# -lc would pick libc.so). Then test/hello.c linked against them, with
# /tmp/mx/ld.so as its interpreter (tools/test_mlibc_vm.py puts it there).
configured "$B/meson-shared" -Ddefault_library=shared -Dld_library_name=ld-banana -Ddefault_library_paths=/lib,/usr/lib,/usr/local/lib
ninja -C "$B/meson-shared"
DYN=$SYSROOT/lib/dynamic
rm -rf "$DYN"
mkdir -p "$DYN"
cp "$B/meson-shared/ld-banana.so" "$B/meson-shared/libc.so" "$B/meson-shared/sysdeps/banana/Scrt1.o" "$DYN/"
dynlink() {     # dynlink out.elf interpreter objects...
    local out=$1 interp=$2
    shift 2
    ld -pie -z noexecstack -z relro -z now -z max-page-size=4096 --hash-style=gnu -dynamic-linker "$interp" -e _start \
        -o "$out" "$DYN/Scrt1.o" "$@" -L"$DYN" -rpath-link "$DYN" -lc "$(gcc -print-libgcc-file-name)"
}
dynlink "$B/hello-dyn.elf" /tmp/mx/ld-banana.so "$B/hello.o"
echo "mlibc: $DYN/ld-banana.so, libc.so; $B/hello-dyn.elf ($(stat -c %s "$B/hello-dyn.elf") bytes, dynamically linked)"

# the package the image installs (make MLIBC_BPK=...): /lib/ld-banana.so and
# /lib/libc.so; the command mlibc (test/hello.c, static: the package's
# program - bpkg takes no dynamically linked one) and mlibc-dyn, the same
# linked against /lib's, which says whether a dynamically linked program runs;
# net6test, the checks of IPv6 sockets and names (tools/test_ipv6_vm.py)
PK=$B/package
rm -rf "$PK"
mkdir -p "$PK"
dynlink "$PK/mlibc-dyn.elf" /lib/ld-banana.so "$B/hello.o"
strip -o "$PK/mlibc-dyn" "$PK/mlibc-dyn.elf"
dynlink "$PK/net6test.elf" /lib/ld-banana.so "$B/net6test.o"
strip -o "$PK/net6test" "$PK/net6test.elf"
strip -o "$PK/app-x86_64" "$B/hello.elf"
strip --strip-unneeded -o "$PK/ld-banana.so" "$DYN/ld-banana.so"
strip --strip-unneeded -o "$PK/libc.so" "$DYN/libc.so"
cat > "$PK/manifest" <<EOF
name=mlibc
title=mlibc (C library and dynamic linker)
version=$VER
type=console
bin=mlibc,mlibc-dyn,net6test
lib=ld-banana.so,libc.so
EOF
python3 "$ROOT/sdk/tools/bpkg" pack -o "$B/mlibc-x86_64.bpk" "$PK/manifest" "$PK/app-x86_64" \
    mlibc-dyn="$PK/mlibc-dyn" net6test="$PK/net6test" ld-banana.so="$PK/ld-banana.so" libc.so="$PK/libc.so" LICENSE="$SRC/LICENSE" >/dev/null
python3 "$ROOT/sdk/tools/bpkg" check "$B/mlibc-x86_64.bpk"
echo "mlibc: $B/mlibc-x86_64.bpk ($(stat -c %s "$B/mlibc-x86_64.bpk") bytes)"

# banana-mlibc-cc -dynamic: the same program, linked dynamically by the
# compiler driver (its interpreter /lib/ld-banana.so: the image's)
"$D/tools/banana-mlibc-cc" -dynamic -O2 -o "$B/hello-cc-dyn.elf" "$D/test/hello.c"
readelf -lW "$B/hello-cc-dyn.elf" | grep -q "interpreter: /lib/ld-banana.so]" ||
    { echo "mlibc: banana-mlibc-cc -dynamic made no dynamically linked program" >&2; exit 1; }
# what a program may not write (same.c's "shut"), by the image's ld.so and libc.so
"$D/tools/banana-mlibc-cc" -dynamic -O2 -w -o "$B/same-dyn.elf" "$D/test/same.c"
# a program with its own malloc, both ways
"$D/tools/banana-mlibc-cc" -O2 -fno-builtin -o "$B/ownmalloc.elf" "$D/test/own/malloc.c"
"$D/tools/banana-mlibc-cc" -dynamic -O2 -fno-builtin -o "$B/ownmalloc-dyn.elf" "$D/test/own/malloc.c"
echo "mlibc: $B/hello-cc-dyn.elf ($(stat -c %s "$B/hello-cc-dyn.elf") bytes, banana-mlibc-cc -dynamic)"
# the SDK's posixtest (its dlopen libraries call back into it: -rdynamic)
# and the C++ test, linked dynamically the same way
"$D/tools/banana-mlibc-cc" -dynamic -rdynamic -o "$B/posixtest-dyn.elf" "$B/examples/posixtest/mlibc/posixtest.o"
"$D/tools/banana-mlibc-c++" -dynamic -O2 -o "$B/cxxtest-dyn.elf" "$D/test/cxxtest.cpp"
echo "mlibc: $B/posixtest-dyn.elf ($(stat -c %s "$B/posixtest-dyn.elf") bytes), $B/cxxtest-dyn.elf ($(stat -c %s "$B/cxxtest-dyn.elf") bytes)"
# the examples that load Mesa (linked against libc.so: sdk/mlibc.mk)
for n in gl3test gles2 glinfo; do example $n; done
# libraries for either C library, mlibc or the SDK's (either/README.md): Mesa's and
# Java's, made on another machine - not with Banana OS's own GCC, whose libstdc++ is mlibc's
case $(gcc -dumpmachine) in *-banana) ;; *) sh "$D/either/test/build.sh" ;; esac
