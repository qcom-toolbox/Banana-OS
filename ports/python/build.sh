#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Python 3.13.7 for Banana OS (/bin/python3, /bin/python, /bin/pydoc3), an
# optional package (`apt install python`). The modules in C are linked in,
# with the libraries they need, all built here: OpenSSL (ssl, hashlib), libffi
# (ctypes), SQLite, zlib, bzip2, xz (lzma); curses with ports/ncurses. The
# standard library is stdlib.zip, unpacked into /usr/lib/python3.13, with pip
# (a user's packages go to ~/.local) and venv. Mozilla's CA
# certificates are the package's (/apps/python/cert.pem).
#
# Not there: tkinter, readline (the interactive prompt has its own editor),
# the test suite.
# Python is built for the build machine first: the build runs it.
#     ports/python/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
. "$(dirname "$0")/../port.sh"
top=$B
D=$PORT_DIR/build/dep                           # what the libraries install
JOBS=$(nproc)
mkdir -p "$D/lib" "$D/include"
logged() { log=$1; shift; "$@" > "$B/$log.log" 2>&1 || { tail -30 "$B/$log.log"; exit 1; }; }
# a library that has no autoconf: built again when the C library's headers or tools change
fresh() {
    local sum
    sum=$( (echo "$PORT_VER $*"; port_toolchain) | sha256sum | cut -d" " -f1)
    [ "$(cat "$B/.configured" 2>/dev/null)" = "$sum" ] && return 1
    rm -rf "$B"
    cp -r "$SRC" "$B"
    cd "$B"
    FRESH=$sum
}
made() { echo "$FRESH" > "$B/.configured"; }

B=$PORT_DIR/build/zlib
port_fetch zlib 1.3.1 9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23 \
    https://zlib.net/fossils/zlib-1.3.1.tar.gz https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz
if fresh; then
    logged configure env CC="$PORT_CC" AR=ar RANLIB=ranlib CFLAGS=-O2 ./configure --static
    port_make libz.a
    cp libz.a "$D/lib/"
    cp zlib.h zconf.h "$D/include/"
    made
fi
B=$PORT_DIR/build/bzip2
port_fetch bzip2 1.0.8 ab5a03176ee106d3f0fa90e381da478ddae405918153cca248e682cd0c4a2269 \
    https://sourceware.org/pub/bzip2/bzip2-1.0.8.tar.gz
BZ_LICENSE=$SRC/LICENSE
if fresh; then
    port_make CC="$PORT_CC" CFLAGS="-O2 -D_FILE_OFFSET_BITS=64" libbz2.a
    cp libbz2.a "$D/lib/"
    cp bzlib.h "$D/include/"
    made
fi
B=$PORT_DIR/build/sqlite
port_fetch sqlite-autoconf 3500400 a3db587a1b92ee5ddac2f66b3edb41b26f9c867275782d46c3a088977d6a5b18 \
    https://sqlite.org/2025/sqlite-autoconf-3500400.tar.gz
if fresh; then
    "$PORT_CC" -O2 -DSQLITE_THREADSAFE=1 -DSQLITE_ENABLE_FTS5 -DSQLITE_ENABLE_RTREE -DSQLITE_ENABLE_MATH_FUNCTIONS \
        -DSQLITE_ENABLE_COLUMN_METADATA -DSQLITE_OMIT_LOAD_EXTENSION -c sqlite3.c -o sqlite3.o
    ar rcs "$D/lib/libsqlite3.a" sqlite3.o
    cp sqlite3.h sqlite3ext.h "$D/include/"
    made
fi
# (its configuration folder: where it looks for cert.pem)
B=$PORT_DIR/build/openssl
port_fetch openssl 3.5.4 967311f84955316969bdb1d8d4b983718ef42338639c621ec4c34fddef355e99 \
    https://github.com/openssl/openssl/releases/download/openssl-3.5.4/openssl-3.5.4.tar.gz
OPENSSL_LICENSE=$SRC/LICENSE.txt
if fresh; then
    logged configure env CC="$PORT_CC" AR=ar RANLIB=ranlib ./Configure linux-x86_64 no-shared no-tests no-docs no-dso no-engine no-module \
        no-apps no-afalgeng no-async no-ktls no-devcryptoeng --prefix=/usr --openssldir=/apps/python --libdir=lib -O2
    port_make build_libs
    cp libssl.a libcrypto.a "$D/lib/"
    cp -r include/openssl "$D/include/"
    made
fi
PORT_ENV=
B=$PORT_DIR/build/xz
port_fetch xz 5.8.1 0b54f79df85912504de0b14aec7971e3f964491af1812d83447005807513cd9e \
    https://github.com/tukaani-project/xz/releases/download/v5.8.1/xz-5.8.1.tar.xz
port_configure --disable-xz --disable-xzdec --disable-lzmadec --disable-lzmainfo --disable-scripts --disable-doc \
    --disable-nls --enable-threads=no --prefix="$D"
port_make install
B=$PORT_DIR/build/libffi
port_fetch libffi 3.4.8 bc9842a18898bfacb0ed1252c4febcc7e78fa139fd27fdc7a3e30d9d9356119b \
    https://github.com/libffi/libffi/releases/download/v3.4.8/libffi-3.4.8.tar.gz
FFI_LICENSE=$SRC/LICENSE
port_configure --disable-docs --disable-multi-os-directory --prefix="$D"
port_make install

NC=$PORT_DIR/../ncurses/build/x86_64
[ -f "$NC/lib/libpanelw.a" ] || { echo "python: build ports/ncurses first"; exit 1; }
mkdir -p "$D/include/ncursesw"
cp "$NC"/include/curses.h "$NC"/include/panel.h "$NC"/include/term.h "$NC"/include/unctrl.h "$NC"/include/ncurses_dll.h "$D/include/ncursesw/"
cp "$D/include/ncursesw/curses.h" "$D/include/ncursesw/ncurses.h"
cp "$NC/lib/libncursesw.a" "$NC/lib/libpanelw.a" "$D/lib/"

port_fetch Python 3.13.7 5462f9099dfd30e238def83c71d91897d8caa5ff6ebc7a50f14d4802cdaaa79a \
    https://www.python.org/ftp/python/3.13.7/Python-3.13.7.tar.xz
# the build machine's own
H=$PORT_DIR/build/host
if [ ! -x "$H/inst/bin/python3.13" ]; then
    rm -rf "$H"
    mkdir -p "$H"
    cd "$H"
    B=$H
    logged configure "$SRC/configure" --prefix="$H/inst" --without-ensurepip --disable-test-modules
    # (it names a folder after uname's answer, and its Makefile has no place for the space in "Banana OS")
    export _PYTHON_HOST_PLATFORM=host
    make -j"$JOBS" > make.log 2>&1 && make install > install.log 2>&1 || { tail -30 make.log; exit 1; }
    unset _PYTHON_HOST_PLATFORM
fi

B=$top
CPPFLAGS="-I$D/include"
LDFLAGS="-L$D/lib"
PKG_CONFIG=false
MODULE_BUILDTYPE=static
ZLIB_CFLAGS=" " ZLIB_LIBS=-lz BZIP2_CFLAGS=" " BZIP2_LIBS=-lbz2 LIBLZMA_CFLAGS=" " LIBLZMA_LIBS=-llzma
LIBFFI_CFLAGS=" " LIBFFI_LIBS=-lffi LIBSQLITE3_CFLAGS=" " LIBSQLITE3_LIBS="-lsqlite3 -lm"
CURSES_CFLAGS="-DHAVE_NCURSESW=1 -I$D/include/ncursesw" CURSES_LIBS=-lncursesw
PANEL_CFLAGS=$CURSES_CFLAGS PANEL_LIBS=-lpanelw
ac_cv_file__dev_ptmx=yes ac_cv_file__dev_ptc=no
ac_cv_buggy_getaddrinfo=no
ac_cv_posix_semaphores_enabled=yes
ac_cv_broken_sem_getvalue=no
PORT_ENV="CPPFLAGS LDFLAGS PKG_CONFIG MODULE_BUILDTYPE ZLIB_CFLAGS ZLIB_LIBS BZIP2_CFLAGS BZIP2_LIBS LIBLZMA_CFLAGS LIBLZMA_LIBS
 LIBFFI_CFLAGS LIBFFI_LIBS LIBSQLITE3_CFLAGS LIBSQLITE3_LIBS CURSES_CFLAGS CURSES_LIBS PANEL_CFLAGS PANEL_LIBS
 ac_cv_file__dev_ptmx ac_cv_file__dev_ptc ac_cv_buggy_getaddrinfo ac_cv_posix_semaphores_enabled ac_cv_broken_sem_getvalue"
port_configure --with-build-python="$H/inst/bin/python3.13" --with-openssl="$D" --with-ssl-default-suites=openssl \
    --without-ensurepip --disable-test-modules --prefix=/usr
port_make
# every module that can be there is (configure leaves one out without a word)
for m in _BZ2 _LZMA ZLIB _SQLITE3 _SSL _HASHLIB _CTYPES _CURSES _CURSES_PANEL _SOCKET _DECIMAL MMAP _MULTIPROCESSING _POSIXSHMEM; do
    grep -q "^MODULE_${m}_STATE=yes" Makefile || { echo "python: the module $m was left out"; exit 1; }
done
rm -rf inst
make install DESTDIR="$B/inst" > install.log 2>&1 || { tail -20 install.log; exit 1; }

# the standard library, compiled already (nobody but root may write there):
# without a date or a checksum of the source to compare
L=$B/inst/usr/lib/python3.13
rm -rf "$L/idlelib" "$L/turtledemo" "$L/tkinter" "$L/turtle.py" "$L"/config-3.13* "$L/lib-dynload" "$L/site-packages"
find "$L" -name __pycache__ -type d -prune -exec rm -rf {} +
mkdir -p "$L/lib-dynload" "$L/site-packages"
echo "Extension modules: all of them are linked into python3 itself." > "$L/lib-dynload/README"
# (pip too: the wheel that comes with it. The machine's python3 for the
# archives: the one just built has no zlib where its headers are missing)
python3 -m zipfile -e "$L"/ensurepip/_bundled/pip-*.whl "$L/site-packages"
"$H/inst/bin/python3.13" -m compileall -q -j "$JOBS" --invalidation-mode unchecked-hash -s "$B/inst" -p / "$L" > compile.log 2>&1 ||
    { tail -20 compile.log; exit 1; }
rm -f stdlib.zip
python3 - "$L" <<'PY'
import os, sys, zipfile
top = sys.argv[1]
z = zipfile.ZipFile("stdlib.zip", "w", zipfile.ZIP_DEFLATED)
for root, dirs, files in os.walk(top):
    dirs.sort()
    for f in sorted(files):
        p = os.path.join(root, f)
        z.write(p, os.path.relpath(p, top))
z.close()
PY
CACERT=$PORT_DIR/src/cacert-2026-12-03.pem      # (as ports/git's)
[ -f "$CACERT" ] || { curl -fsSL --retry 4 -o "$CACERT.part" https://curl.se/ca/cacert-2026-12-03.pem && mv "$CACERT.part" "$CACERT"; }
echo "e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12  $CACERT" | sha256sum -c - > /dev/null
printf '#!/bin/sh\nexec python3 -m pydoc "$@"\n' > pydoc3
printf '#!/bin/sh\nexec python3 -m pip "$@"\n' > pip3
cp pip3 pip
port_package "$OUT" name=python title=Python version=$PORT_VER type=console \
    "description=The Python language with its standard library, SQLite, SSL and pip (/bin/python3)" \
    "author=Python Software Foundation" "category=Developer Tools" bin=python3,python,pip3,pip,pydoc3 \
    unpack=stdlib.zip:/usr/lib/python3.13 \
    -- python stdlib.zip pip3 pip pydoc3 "cert.pem=$CACERT" "LICENSE.openssl=$OPENSSL_LICENSE" "LICENSE.libffi=$FFI_LICENSE" "LICENSE.bzip2=$BZ_LICENSE"
