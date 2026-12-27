# SPDX-License-Identifier: GPL-3.0-or-later
# What the ports of Unix software built with the SDK's cross compiler
# (sdk/tools/banana-cc) share - sourced by ports/<name>/build.sh:
#
#     . "$(dirname "$0")/../port.sh"
#     port_fetch NAME VERSION SHA256 URL      the source, once, into ports/<name>/src
#     port_fetch_git NAME VERSION REPO TAG COMMIT   (or from a git tag)
#     port_configure [configure options]      ports/<name>/build/x86_64, configured
#     make ...                                (there)
#     port_package OUT.bpk name=... title=... (the manifest's lines) -- FILES
#
# A port whose build.sh sets PORT_LIBC=mlibc (before sourcing this) is built
# with mlibc instead of the SDK's library (docs/LIBC.md, docs/ABI.md step 4):
# ports/mlibc/tools/banana-mlibc-configure, statically linked - mlibc built
# first (ports/mlibc/build.sh) when it is not there yet.
#
# Everything is 64-bit: these programs fork. A build is configured again
# from scratch when what goes into configure changes (its options, the
# PORT_ENV variables a port sets for configure, the toolchain, the SDK's
# headers): a fresh build directory, so nothing stale is left.

set -e
PORT_DIR=$(cd "$(dirname "$0")" && pwd)
SDK=$(cd "$PORT_DIR/../../sdk" && pwd)
B=$PORT_DIR/build/x86_64

MLIBC=$(cd "$PORT_DIR/../mlibc" && pwd)
PORT_LIBC=${PORT_LIBC:-sdk}
# the C compiler for a port that builds without port_configure (its own
# Makefile): the SDK's, or mlibc's with PORT_LIBC=mlibc
PORT_CC=$SDK/tools/banana-cc
[ "$PORT_LIBC" = mlibc ] && PORT_CC=$MLIBC/tools/banana-mlibc-cc
PORT_CONFIGURE=$SDK/tools/banana-configure                  # (and its configure wrapper, its CMake toolchain file)
PORT_CMAKE_TOOLCHAIN=$SDK/tools/banana-toolchain.cmake
[ "$PORT_LIBC" = mlibc ] && PORT_CMAKE_TOOLCHAIN=$MLIBC/tools/mlibc-toolchain.cmake
[ "$PORT_LIBC" = mlibc ] && PORT_CONFIGURE=$MLIBC/tools/banana-mlibc-configure

mkdir -p "$PORT_DIR/build"
exec 9>"$PORT_DIR/build/.lock"
flock 9

# mlibc built once for every port that wants it (a lock: make -j runs ports
# side by side)
if [ "$PORT_LIBC" = mlibc ]; then
    mkdir -p "$MLIBC/build"
    (
        flock 8
        [ -f "$MLIBC/build/sysroot/lib/libc.a" ] && [ -f "$MLIBC/build/sysroot/lib/libbanana.a" ] ||
            "$MLIBC/build.sh" > "$PORT_DIR/build/mlibc-build.log" 2>&1 ||
            { tail -30 "$PORT_DIR/build/mlibc-build.log"; exit 1; }
    ) 8>"$MLIBC/build/.port-lock" || exit 1
fi

# port_fetch name version sha256 url [mirror...]: SRC (the unpacked source)
port_fetch() {
    PORT_NAME=$1
    PORT_VER=$2
    local sha=$3 url=$4 file u
    shift 4
    file=$PORT_DIR/src/$(basename "$url")
    SRC=$PORT_DIR/src/$PORT_NAME-$PORT_VER
    if [ ! -d "$SRC" ]; then
        mkdir -p "$PORT_DIR/src"
        # (retried: a site that does not answer once must not fail the build;
        #  then the mirrors, if any; a .part file, so a cut-off download is
        #  never taken for the archive. What is not the archive - a site's
        #  error page - is not kept: the next one, and once more from the start)
        for u in "$url" "$@" again "$url" "$@"; do
            [ -f "$file" ] && break
            [ "$u" = again ] && { sleep 20; continue; }
            curl -fsSL --retry 4 --retry-delay 10 --retry-all-errors --connect-timeout 30 \
                 -o "$file.part" "$u" || continue
            if echo "$sha  $file.part" | sha256sum -c - >/dev/null 2>&1; then mv "$file.part" "$file"
            else echo "port.sh: $u: not the file expected ($(wc -c < "$file.part") bytes)" >&2; rm -f "$file.part"; fi
        done
        echo "$sha  $file" | sha256sum -c - >/dev/null
        tar -C "$PORT_DIR/src" -xf "$file"
    fi
    port_fixups
}

# port_fetch_git name version repo tag commit: the same from a git tag (a
# shallow clone; the tag must name that commit) - for sources only on GitHub
port_fetch_git() {
    PORT_NAME=$1
    PORT_VER=$2
    local repo=$3 tag=$4 commit=$5 got
    SRC=$PORT_DIR/src/$PORT_NAME-$PORT_VER
    if [ ! -d "$SRC" ]; then
        mkdir -p "$PORT_DIR/src"
        rm -rf "$SRC.git"
        git -c advice.detachedHead=false clone -q --depth 1 --branch "$tag" "$repo" "$SRC.git"
        got=$(git -C "$SRC.git" rev-parse HEAD)
        [ "$got" = "$commit" ] || { echo "port.sh: $repo $tag is $got, not $commit"; rm -rf "$SRC.git"; exit 1; }
        rm -rf "$SRC.git/.git"
        mv "$SRC.git" "$SRC"
    fi
    port_fixups
}

# what every port's source needs here, applied once (a mark in the file):
# gnulib's sigsegv module catches stack overflows on Linux by finding the
# stack in /proc/self/maps or with mincore - neither tells it here, and the
# search runs through the whole address space (grep, diff hung at start):
# off on Banana OS (c-stack then does without)
port_fixups() {
    local f
    for f in $(find "$SRC" -name sigsegv.in.h -path '*lib/*' 2>/dev/null); do
        grep -q __BANANA_OS__ "$f" && continue
        sed -i 's/^#if defined __linux__ || defined __ANDROID__ || defined __GNU__ \\$/#if !defined __BANANA_OS__ \&\& (defined __linux__ || defined __ANDROID__ || defined __GNU__) \&\& 1 \\/' "$f"
        # (as newer gnulibs write it: m4)
        sed -i 's/^#if defined __linux__ || defined __ANDROID__ || defined __gnu_hurd__ \\$/#if !defined __BANANA_OS__ \&\& (defined __linux__ || defined __ANDROID__ || defined __GNU__) \&\& 1 \\/' "$f"
        sed -i '1i /* (Banana OS: no stack overflow or SIGSEGV recovery - ports/port.sh) */' "$f"
        grep -q '!defined __BANANA_OS__' "$f" || { echo "port.sh: could not patch $f"; exit 1; }
    done
}

# what configure's results depend on: the compiler and its headers
port_toolchain() {
    if [ "$PORT_LIBC" = mlibc ]; then
        echo mlibc
        cat "$MLIBC/tools/banana-mlibc-configure" "$MLIBC/tools/mlibc-config.site" "$MLIBC/tools/banana-mlibc-cc"
        find "$MLIBC/build/sysroot/include" -type f | LC_ALL=C sort | xargs cat
        # (its code too: programs are linked with it statically)
        cat "$MLIBC/mlibc.patch"
        find "$MLIBC/sysdeps" "$MLIBC/extra" -type f 2>/dev/null | LC_ALL=C sort | xargs cat
    else
        cat "$SDK/tools/banana-configure" "$SDK/tools/banana-config.site" "$SDK/tools/banana-cc"
        find "$SDK/include" -name '*.h' | LC_ALL=C sort | xargs cat
    fi
}

# port_zlib: zlib 1.3.1, static, for a port that is linked with it, in $Z
# (include, lib), a folder of the port's; built again when the toolchain changes
port_zlib() {
    local v=1.3.1 f sum
    f=$PORT_DIR/src/zlib-$v.tar.gz
    Z=$PORT_DIR/build/zlib
    [ -f "$f" ] || { mkdir -p "$PORT_DIR/src"; curl -fsSL --retry 4 --retry-delay 10 --retry-all-errors \
        -o "$f.part" "https://github.com/madler/zlib/releases/download/v$v/zlib-$v.tar.gz" && mv "$f.part" "$f"; }
    echo "9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23  $f" | sha256sum -c - >/dev/null
    sum=$( (echo 1; port_toolchain) | sha256sum | cut -d" " -f1)
    [ "$(cat "$Z/.built" 2>/dev/null)" = "$sum" ] && return
    rm -rf "$Z"
    mkdir -p "$Z"
    tar -C "$Z" -xzf "$f"
    ( cd "$Z/zlib-$v" && CC=$PORT_CC CFLAGS="-O2 -g0" ./configure --static --prefix="$Z" && make -j"$(nproc)" libz.a && make install ) \
        > "$Z/build.log" 2>&1 || { tail -30 "$Z/build.log"; exit 1; }
    echo "$sum" > "$Z/.built"
}

# port_configure options...: configured in $B (cd there), when needed
port_configure() {
    local sum configure=$SDK/tools/banana-configure
    [ "$PORT_LIBC" = mlibc ] && configure=$MLIBC/tools/banana-mlibc-configure
    sum=$( (echo "${PORT_CONFV:-1} $PORT_VER $*"; for v in $PORT_ENV; do eval "echo $v=\${$v}"; done
            port_toolchain) | sha256sum | cut -d" " -f1)
    if [ ! -f "$B/Makefile" ] || [ "$(cat "$B/.configured" 2>/dev/null)" != "$sum" ]; then
        rm -rf "$B"
        mkdir -p "$B"
        cd "$B"
        for v in $PORT_ENV; do export "$v"; done
        BANANA_ARCH=x86_64 CFLAGS="${PORT_CFLAGS:--O2 -g0}" "$configure" "$SRC/configure" "$@" \
            >configure.log 2>&1 || { tail -30 configure.log; exit 1; }
        echo "$sum" > .configured
    fi
    cd "$B"
}

# the programs linked again when the SDK's C library changed (make sees no
# change of its own: the library is not one of its files)
port_relink() {
    local sum f
    if [ "$PORT_LIBC" = mlibc ]; then
        sum=$(cat "$MLIBC"/build/sysroot/lib/*.a "$MLIBC"/build/sysroot/lib/*.o "$MLIBC/tools/banana-mlibc-cc" 2>/dev/null | sha256sum | cut -d" " -f1)
    else
        sum=$(cat "$SDK"/lib/*.c "$SDK"/lib/*.h "$SDK/tools/banana-cc" 2>/dev/null | sha256sum | cut -d" " -f1)
    fi
    [ "$(cat "$B/.libc" 2>/dev/null)" = "$sum" ] && return
    find "$B" -type f ! -name '*.o' ! -name '*.a' ! -path '*/pkgdata/*' -size +1k | while read -r f; do
        [ "$(head -c 4 "$f" | od -An -c | tr -d ' ')" = "177ELF" ] || continue
        case $(od -An -tx1 -j16 -N1 "$f" | tr -d ' ') in 02|03) rm -f "$f" ;; esac
    done
    echo "$sum" > "$B/.libc"
}

# port_make targets...: make, its errors shown if it fails
port_make() {
    port_relink
    make -j"$(nproc)" "$@" >make.log 2>&1 || { grep -E "error:|Error [0-9]|undefined reference|cannot find" make.log | head -40; exit 1; }
}

# port_zip OUT.zip DIR: what is in DIR (links followed), for a package's unpack=
port_zip() {
    rm -f "$1"
    python3 - "$1" "$2" <<'PY'
import os, sys, zipfile
out, top = sys.argv[1:]
z = zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED)
for root, dirs, files in os.walk(top, followlinks=True):
    dirs.sort()
    for f in sorted(files):
        p = os.path.join(root, f)
        z.write(p, os.path.relpath(p, top))
z.close()
PY
}

# port_scripts CONFIGURE-OPTIONS: a program that is scripts, the same on every
# system: configured and installed (into $B/inst) with the build machine's own
port_scripts() {
    rm -rf "$B"
    mkdir -p "$B"
    cd "$B"
    # (its scripts name these: where Banana OS has them)
    PERL=/usr/bin/perl M4=/usr/bin/m4 SHELL=/bin/sh CONFIG_SHELL=/bin/sh "$SRC/configure" "$@" > configure.log 2>&1 &&
        make -j"$(nproc)" MAKEINFO=true > make.log 2>&1 && make install MAKEINFO=true DESTDIR="$B/inst" > install.log 2>&1 ||
        { tail -n 30 "$(ls -t ./*.log | head -n 1)"; exit 1; }
}

# port_launcher NAME: $B/launcher, the program of a package whose /bin/NAME is a
# script: it runs /apps/<package>/NAME.sh
port_launcher() {
    printf '#include <stdio.h>\n#include <unistd.h>\nint main(int argc, char** argv) {\n    (void)argc;\n    argv[0] = "%s";\n    execv(argv[0], argv);\n    perror(argv[0]);\n    return 127;\n}\n' \
        "/apps/$(basename "$PORT_DIR")/$1.sh" > launcher.c
    "$PORT_CC" -dynamic -O2 -Wall -o launcher launcher.c
}

# port_package out.bpk "key=value"... -- program [name=file...]: a package
# whose app-x86_64 is the program (stripped); the others are its data,
# stored as name - programs among them stripped too (bin=name then links
# /bin/name to that one: a package of several programs)
port_package() {
    local out=$1 prog f name src
    shift
    : > "$B/manifest"
    while [ $# -gt 0 ] && [ "$1" != "--" ]; do printf '%s\n' "$1" >> "$B/manifest"; shift; done
    [ "$1" = "--" ] && shift
    prog=$1
    shift
    strip -o "$B/app-x86_64" "$prog"
    mkdir -p "$B/pkgdata"
    set -- "$@" END
    while [ "$1" != END ]; do
        f=$1
        shift
        case $f in
            *=*) name=${f%%=*}; src=${f#*=} ;;
            *) name=$(basename "$f"); src=$f ;;
        esac
        if [ "$(head -c 4 "$src" | od -An -c | tr -d ' ')" = "177ELF" ]; then
            strip -o "$B/pkgdata/$name" "$src"
            src=$B/pkgdata/$name
        fi
        set -- "$@" "$name=$src"
    done
    shift
    # the upstream source's licence files go with it (/apps/<name>/COPYING...,
    # linked from /usr/share/licenses/<name>/ by kernel/pkg.c) - unless the
    # port's script gave one of that name already
    for f in COPYING COPYING.DOC COPYING.LIB COPYING.LESSER COPYING.LGPL COPYING.GPL COPYING.RUNTIME \
             LICENSE LICENSE.txt LICENSE.md LICENCE NOTICE NOTICE.txt COPYRIGHT; do
        [ -n "${SRC:-}" ] && [ -f "$SRC/$f" ] || continue
        case " $* " in *" $f="*) continue ;; esac
        set -- "$@" "$f=$SRC/$f"
    done
    python3 "$SDK/tools/bpkg" pack -o "$out" "$B/manifest" "$B/app-x86_64" "$@" >/dev/null
    python3 "$SDK/tools/bpkg" check "$out"
}
