#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# banana-sdk.tar.gz: what it takes to build apps on another Linux machine -
# sdk/, and mlibc (docs/LIBC.md) as ports/mlibc/build.sh installed it, where
# it was built: banana-sdk/mlibc/sysroot (headers, libc.a, libc.so) and
# banana-sdk/mlibc/tools (banana-mlibc-cc, -c++, -configure).
#     tools/mksdk.sh OUT.tar.gz            make it
#     tools/mksdk.sh --check OUT.tar.gz    unpack it elsewhere, build with it
set -e
cd "$(dirname "$0")/.."
if [ "$1" = --check ]; then
    sdk=$(realpath "$2") tmp=$(mktemp -d)
    trap 'rm -rf "$tmp"' EXIT
    cd "$tmp"
    tar xzf "$sdk"
    [ -d banana-sdk/mlibc/sysroot ] || { echo "$2 has no mlibc"; exit 1; }
    mkdir app
    printf '#include <stdio.h>\nint main(void) { puts("hello"); return 0; }\n' > app/hello.c
    printf '#include <iostream>\n#include <vector>\nint main() { std::vector<int> v(3, 2); std::cout << v.size() << std::endl; }\n' > app/hi.cpp
    for d in 0 1; do
        printf 'APP = hello%s\nSRCS = hello.c\nDYNAMIC = %s\ninclude ../banana-sdk/mlibc.mk\n' $d $d > app/Makefile
        make -s -C app > log 2>&1 || { cat log; exit 1; }
        [ -s app/hello$d.bpk ]
        make -s -C app clean; rm -rf app/build
    done
    # an app for both CPUs: the 64-bit program with mlibc, the other with sdk/lib
    printf 'APP = hello2\nSRCS = hello.c\ninclude ../banana-sdk/banana.mk\n' > app/Makefile
    make -s -C app > log 2>&1 || { cat log; exit 1; }
    python3 banana-sdk/tools/bpkg check app/hello2.bpk | grep -q 'app-i686 + app-x86_64'
    nm -C app/build/mlibc/hello.o > /dev/null
    banana-sdk/mlibc/tools/banana-mlibc-cc -O2 -o hello app/hello.c
    banana-sdk/mlibc/tools/banana-mlibc-c++ -O2 -o hi app/hi.cpp
    banana-sdk/tools/banana-cc -O2 -o hello-cc app/hello.c -lm -liconv
    banana-sdk/tools/banana-c++ -O2 -o hi-cc app/hi.cpp
    readelf -h hello hi > /dev/null
    cmp hello hello-cc      # (banana-cc is banana-mlibc-cc, for x86_64)
    cmp hi hi-cc
    echo "$2: builds C and C++ programs with mlibc"
    exit 0
fi
out=${1:?usage: tools/mksdk.sh OUT.tar.gz}
m=ports/mlibc
tar cf "$out.tar" --transform 's,^sdk,banana-sdk,' --exclude=build --exclude='*.bpk' --exclude=__pycache__ sdk
if [ -f $m/build/sysroot/lib/libc.a ]; then
    tar rf "$out.tar" --transform "s,^$m/build/sysroot,banana-sdk/mlibc/sysroot,;s,^$m/src/[^/]*/,banana-sdk/mlibc/,;s,^$m/,banana-sdk/mlibc/," \
        $m/build/sysroot $m/src/mlibc-*/LICENSE $m/tools/banana-mlibc-cc $m/tools/banana-mlibc-c++ \
        $m/tools/banana-mlibc-configure $m/tools/mlibc-config.site $m/tools/mlibc-toolchain.cmake
else
    echo "mksdk: mlibc is not built (ports/mlibc/build.sh): $out has the SDK's own library only" >&2
fi
gzip -9 < "$out.tar" > "$out"
rm "$out.tar"
