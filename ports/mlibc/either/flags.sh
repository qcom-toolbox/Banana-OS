# SPDX-License-Identifier: BSD-2-Clause
# For a shell script that compiles a library for either C library (README.md):
#     EITHER_OUT=folder; . ports/mlibc/either/flags.sh
# with EITHER=this folder set. Gives EITHER_CFLAGS, EITHER_CXXFLAGS (before
# the library's own flags) and EITHER_LIBS (the end of a gcc -shared line), and
# compiles what the library links in (compat.c, ../cxx/cxxcompat.c) to EITHER_OUT;
# EITHER_BANANA: banana.h's functions (windows, sound...), for a library that
# uses them (a program built with mlibc has them only if it uses them itself).
MLIBC=${MLIBC:-$EITHER/../build/sysroot}
[ -f "$MLIBC/lib/dynamic/libc.so" ] || { echo "either: mlibc is not built (ports/mlibc/build.sh)" >&2; exit 1; }
EITHER_COMMON="-nostdinc -isystem $EITHER/include -isystem $MLIBC/include -isystem $(gcc -print-file-name=include)
    -idirafter $EITHER/../../../sdk/include -D__BANANA_OS__ -D_GNU_SOURCE
    -fPIC -m64 -mno-red-zone -fno-stack-protector -mtls-dialect=gnu"
EITHER_CFLAGS=$EITHER_COMMON
gxx=$(g++ -dumpversion | cut -d. -f1)
EITHER_CXXFLAGS="-nostdinc++ -isystem /usr/include/c++/$gxx -isystem /usr/include/$(gcc -print-multiarch)/c++/$gxx
    $EITHER_COMMON -include $MLIBC/include/banana-mlibc/cxx.h -fno-exceptions"
mkdir -p "$EITHER_OUT"
gcc -c -O2 -fvisibility=hidden $EITHER_CFLAGS -o "$EITHER_OUT/either.o" "$EITHER/compat.c"
gcc -c -O2 -fvisibility=hidden $EITHER_CFLAGS -o "$EITHER_OUT/cxxcompat.o" "$EITHER/../cxx/cxxcompat.c"
EITHER_BANANA="$EITHER_OUT/banana.o $EITHER_OUT/banana-glue.o"
gcc -c -O2 -fvisibility=hidden $EITHER_CFLAGS -o "$EITHER_OUT/banana.o" "$EITHER/../../../sdk/lib/banana.c"
gcc -c -O2 -fvisibility=hidden $EITHER_CFLAGS -o "$EITHER_OUT/banana-glue.o" "$EITHER/../banana-glue.c"
EITHER_WRAP=$(printf -- '-Wl,--wrap=%s ' newlocale uselocale freelocale duplocale strtold_l strerror_r)
EITHER_LIBS="-nostdlib -Wl,--exclude-libs,ALL -Wl,-z,noexecstack $EITHER_WRAP $EITHER_OUT/either.o"
EITHER_CXXLIBS="$EITHER_LIBS $(gcc -print-file-name=crtbeginS.o) $EITHER_OUT/cxxcompat.o -Wl,--start-group $(g++ -print-file-name=libstdc++.a)
    $(gcc -print-file-name=libgcc_eh.a) $(gcc -print-libgcc-file-name) -Wl,--end-group $(gcc -print-file-name=crtendS.o)"
EITHER_LIBS="$EITHER_LIBS $(gcc -print-libgcc-file-name)"
