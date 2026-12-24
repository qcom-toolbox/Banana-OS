#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# The test of libraries for either C library (../README.md), into
# ports/mlibc/build/either: libeithertest.so, and the program that loads it
# built twice - eithertest-sdk (the SDK's C library) and eithertest-mlibc -, and
# three libraries that must not load: badsym.so (needs a function nobody has),
# badlib.so (needs a library nobody has), and fine-glibc.so, which must: it
# names glibc's libraries and versions, as one built for Linux does.
# tools/test_mlibc_vm.py runs them.
set -e
T=$(cd "$(dirname "$0")" && pwd)
EITHER=$(dirname "$T")
B=$EITHER/../build/either
EITHER_OUT=$B
. "$EITHER/flags.sh"
python3 "$EITHER/check.py" types
g++ -O2 $EITHER_CXXFLAGS -shared -o "$B/libeithertest.so" "$T/lib.cpp" -Wall -Wextra $EITHER_CXXLIBS -Wl,-soname,libeithertest.so
python3 "$EITHER/check.py" imports "$B/libeithertest.so"
printf 'int nobody_has_this(void);\nint f(void) { return nobody_has_this(); }\n' | gcc -shared -fPIC -nostdlib -x c -o "$B/badsym.so" -
printf 'int g(void) { return 1; }\n' | gcc -shared -fPIC -nostdlib -x c -Wl,-soname,libnobody.so -o "$B/libnobody.so" -
printf 'int g(void);\nint f(void) { return g(); }\n' | gcc -shared -fPIC -nostdlib -x c -o "$B/badlib.so" - -x none "$B/libnobody.so"
printf '#include <stdio.h>\n#include <string.h>\nint either_test(const char* who) { char b[60]; snprintf(b, 60, "%%s", who); return puts(b) < 0 || strlen(b) != strlen(who); }\n' |
    gcc -O1 -fno-builtin -shared -fPIC -x c -o "$B/fine-glibc.so" -
mkdir -p "$B/eithertest-sdk"
printf 'APP = eithertest\nSRCS = %s\nBUILD = %s\nBANANA_LIBC = sdk\ninclude %s\n' "$T/main.c" "$B/eithertest-sdk" "$EITHER/../../../sdk/banana.mk" > "$B/eithertest-sdk/Makefile"
make -s -C "$B/eithertest-sdk" "$B/eithertest-sdk/app-x86_64" >/dev/null
cp "$B/eithertest-sdk/app-x86_64" "$B/eithertest-sdk.elf"
# (with the ld.so of this build, which the test puts in /tmp/mx: hello-dyn's way)
"$EITHER/../tools/banana-mlibc-cc" -dynamic -Wl,-dynamic-linker,/tmp/mx/ld-banana.so -O2 "-DWHO=\"mlibc\"" -o "$B/eithertest-mlibc.elf" "$T/main.c"
