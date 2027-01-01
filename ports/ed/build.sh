#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# OpenBSD's ed (oed 7.4, BSD) for Banana OS: /bin/ed, the line editor
# scripts drive ("ed file < commands", diff -e's output).
#     ports/ed/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
export BANANA_MLIBC_DYNAMIC=1      # (linked with /lib/libc.so)
. "$(dirname "$0")/../port.sh"
port_fetch oed 7.4 31662ce90797a7de13f6b409d562ce32a4da291d304e9a4b0a6dc70d45953d16 \
    https://github.com/ibara/oed/releases/download/oed-7.4/oed-7.4.tar.gz
mkdir -p "$B"
cp -u "$SRC"/*.c "$SRC"/*.h "$B/"
cd "$B"
# (its configure would run what it compiles: these are its answers. Its own
#  regular expressions stay: they know a line may have a 0 in it)
printf '#define HAVE_REALLOCARRAY\n#define HAVE_STRLCAT\n#define HAVE_STRLCPY\n' > config.h
$PORT_CC -O2 -D_GNU_SOURCE -include config.h '-Dpledge(a,b)=0' -I. -o ed \
    buf.c glbl.c io.c main.c re.c sub.c undo.c regcomp.c regerror.c regexec.c regfree.c
# (its licences are at the top of its files)
for f in main.c regexec.c; do echo "$f:"; sed -n "/^\/\*-/,/^ \*\//p" $f | sed "s/^[ \/]\*[-\/]\{0,1\} \{0,1\}//"; done > COPYING
port_package "$OUT" name=ed title=ed version=$PORT_VER type=console \
    "description=The line editor, for scripts and for diff -e (/bin/ed)" \
    "author=Andrew Moore, OpenBSD and Brian Callahan" "category=Tools" bin=ed -- ed COPYING
