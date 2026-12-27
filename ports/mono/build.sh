#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Mono 6.14.1 for Banana OS: C# programs run there (/bin/mono), and are
# compiled there: csc (Roslyn), mcs, and csharp, a prompt.
#     ports/mono/build.sh <output.bpk>
# Mono is built twice: for this machine, which compiles the class libraries
# and the compilers (they are .NET programs, the same everywhere), then its
# runtime alone for Banana OS, with mlibc (mono.patch).
# MONO_CLASSES=<folder>: the first one's `make install DESTDIR`, made already.
set -e
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
P=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$P/../.." && pwd)
VER=6.14.1
SHA=3024c97c0bc8cbcd611c401d5f994528704108ceb31f31b28dea4783004d0820
B=$P/build
S=$P/src/mono-$VER
JOBS=$(nproc)
TOOLS=$ROOT/ports/mlibc/tools
mkdir -p "$P/src" "$B"
quiet() {   # quiet LOG command...
    local log=$1; shift
    "$@" > "$B/$log" 2>&1 || { echo "mono: failed: $*" >&2; grep -E "error[: ]" "$B/$log" | head -20 >&2; tail -30 "$B/$log" >&2; exit 1; }
}
[ -f "$S.tar.xz" ] || { curl -fL --retry 5 --retry-all-errors -sS -o "$S.tar.xz.part" "https://dl.winehq.org/mono/sources/mono/mono-$VER.tar.xz" && mv "$S.tar.xz.part" "$S.tar.xz"; }
echo "$SHA  $S.tar.xz" | sha256sum -c --quiet
if [ "$(cat "$S/.patched" 2>/dev/null)" != "$(sha256sum < "$P/mono.patch")" ]; then
    rm -rf "$S"
    tar xJf "$S.tar.xz" -C "$P/src"
    patch -s -p1 -d "$S" < "$P/mono.patch"
    sha256sum < "$P/mono.patch" > "$S/.patched"
fi

COMMON="--prefix=/usr --sysconfdir=/etc --disable-nls --with-mcs-docs=no --disable-boehm --with-ikvm-native=no --without-x --disable-btls --with-libgdiplus=no --disable-llvm"
N=${MONO_CLASSES:-$B/classes}
if [ ! -f "$N/.done" ] && [ -z "$MONO_CLASSES" ]; then
    echo "mono: the class libraries and compilers (with a Mono for this machine)"
    rm -rf "$B/native" "$N"
    # (in a copy of the sources: the class libraries are built in them)
    cp -r "$S" "$B/native"
    cd "$B/native"
    # shellcheck disable=SC2086
    quiet native-configure.log ./configure $COMMON
    quiet native-make.log make -j"$JOBS"
    quiet native-install.log make install DESTDIR="$N"
    rm -rf "$B/native"
    touch "$N/.done"
fi

echo "mono: the runtime for Banana OS"
want=$( (cat "$P/mono.patch" "$ROOT/ports/mlibc/mlibc.patch"; sed -n '/^ *# (runtime)/,/^ *# (end)/p' "$P/build.sh") | sha256sum | cut -d' ' -f1)
if [ "$(cat "$B/runtime/.configured" 2>/dev/null)" != "$want" ]; then
    rm -rf "$B/runtime"
    mkdir -p "$B/runtime"
    cd "$B/runtime"
    # (runtime)
    # MONO_ARCH_NOMAP32BIT: there is no memory below 4 GB to ask for (MAP_32BIT);
    # libgcc_eh: _Unwind_Backtrace, which gcc finds in a libgcc_s; no getfsent()
    # shellcheck disable=SC2086
    ac_cv_func_inotify_init=yes ac_cv_header_fstab_h=no LIBS="-lm $(gcc -print-file-name=libgcc_eh.a)" BANANA_MLIBC_DYNAMIC=1 CFLAGS="-O2 -g0 -fPIC" CXXFLAGS="-O2 -g0 -fPIC" CPPFLAGS="-DMONO_ARCH_NOMAP32BIT=1 -DL_cuserid=9" \
        CXX="$TOOLS/banana-mlibc-c++" CXXCPP="$TOOLS/banana-mlibc-c++ -E" \
        quiet runtime-configure.log "$TOOLS/banana-mlibc-configure" "$S/configure" ${COMMON/=\/etc /=/usr/lib/mono/etc } --disable-mcs-build --with-shared_mono=no --with-pic
    # (end)
    echo "$want" > .configured
fi
cd "$B/runtime"
export BANANA_MLIBC_DYNAMIC=1
quiet runtime-make.log make -j"$JOBS"
X=$B/runtime
MONOPROG=$(find mono/mini -maxdepth 2 -name mono-sgen -type f -size +1M | head -1)

# what the class libraries call through DllImport: libraries of their own
# (each object in, whoever calls it)
shared() {   # shared OUT.so ARCHIVE
    # (libtool puts the libgcc_eh.a of LIBS in the archive as it is: ld refuses an archive in one)
    cp "$2" "$B/shared.a"
    ar t "$B/shared.a" | grep '\.a$' | xargs -r ar d "$B/shared.a"
    quiet shared.log "$TOOLS/banana-mlibc-cc" -shared -Wl,-soname,"$1" -o "$B/pkg/tree/native/$1" -Wl,--whole-archive "$B/shared.a" -Wl,--no-whole-archive
    strip --strip-unneeded "$B/pkg/tree/native/$1"
}
# what goes in /usr/lib/mono: the class libraries and programs of 4.5, as
# files (not the links to mono/gac, nor what older versions had, nor this
# machine's compiled copies of them, *.so)
rm -rf "$B/pkg"
mkdir -p "$B/pkg/tree/native" "$B/pkg/tree/4.5/Facades" "$B/pkg/tree/etc"
cd "$B/pkg"
cp -L "$N"/usr/lib/mono/4.5/*.dll "$N"/usr/lib/mono/4.5/*.exe "$N"/usr/lib/mono/4.5/*.rsp tree/4.5/ 2> /dev/null || true
cp -L "$N"/usr/lib/mono/4.5/Facades/*.dll tree/4.5/Facades/
cp -L "$N"/usr/lib/mono/4.5/*.config tree/4.5/ 2> /dev/null || true
rm -f tree/4.5/Microsoft.CodeAnalysis.VisualBasic.dll tree/4.5/vbc.* tree/4.5/sqlmetal.exe tree/4.5/monodoc.dll tree/4.5/mdoc.exe tree/4.5/xbuild.* tree/4.5/VBCSCompiler.*
cp -r "$N"/etc/mono tree/etc/
[ -d "$N/usr/lib/mono/mono-configuration-crypto" ] && cp -rL "$N/usr/lib/mono/mono-configuration-crypto" tree/
shared libmono-native.so "$X/mono/native/.libs/libmono-native.a"
shared libMonoPosixHelper.so "$X/support/.libs/libMonoPosixHelper.a"
sed -i -e 's|\$mono_libdir/|/usr/lib/mono/native/|' -e 's|"libc\.so\.6"|"/lib/libc.so"|' -e 's|"libsqlite3\.so\.0"|"libsqlite3.so"|' tree/etc/mono/config
python3 - <<'PY'
import os, zipfile
z = zipfile.ZipFile("mono-files.zip", "w", zipfile.ZIP_DEFLATED)
for root, dirs, files in os.walk("tree"):
    dirs.sort()
    for f in sorted(files):
        p = os.path.join(root, f)
        z.write(p, os.path.relpath(p, "tree"))
z.close()
PY
cp "$X/$MONOPROG" mono
strip mono
# (gmcs, dmcs: what older Makefiles call it)
bins="mono"
files=()
prog() {   # prog NAME PROGRAM.exe [options of mono]
    printf '#!/bin/sh\nexec /bin/mono%s $MONO_OPTIONS /usr/lib/mono/4.5/%s "$@"\n' "${3:+ $3}" "$2" > "$1.sh"
    bins="$bins,$1"
    files+=("$1=$1.sh")
}
prog mcs mcs.exe
prog csc csc.exe --gc-params=nursery-size=64m
prog csharp csharp.exe
prog gacutil gacutil.exe
prog ikdasm ikdasm.exe
prog ilasm ilasm.exe
prog resgen resgen.exe
prog sn sn.exe
prog xsd xsd.exe
prog cert-sync cert-sync.exe
cat > manifest <<E2
name=mono
title=C# (Mono)
version=$VER
type=console
description=C# and .NET Framework programs: mcs and csc compile, mono runs, csharp is a prompt
author=The Mono Project
category=Developer Tools
bin=$bins
unpack=mono-files.zip:/usr/lib/mono
E2
python3 "$ROOT/sdk/tools/bpkg" pack -o "$OUT" manifest app-x86_64=mono "${files[@]}" mono-files.zip LICENSE="$S/LICENSE" > /dev/null
python3 "$ROOT/sdk/tools/bpkg" check "$OUT"
