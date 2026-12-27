#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Perl 5.42.3 for Banana OS (/bin/perl, perldoc, prove, pod2text, pod2man...),
# an optional package (`apt install perl`): OpenSSL's build asks for it. The
# library is lib.zip, unpacked into /usr/lib/perl5, its modules in C with it
# (shared libraries) and the headers more of them are compiled with, by gcc.
# perl-cross configures it: Perl's own Configure runs what it compiles, and
# Banana OS's programs do not run on the build machine.
#     ports/perl/build.sh <output.bpk>
[ -n "$1" ] || { echo "usage: $0 <output.bpk>"; exit 1; }
OUT=$(realpath -m "$1")
PORT_LIBC=mlibc   # (built with mlibc - docs/LIBC.md)
export BANANA_MLIBC_DYNAMIC=1      # (linked with /lib/libc.so)
. "$(dirname "$0")/../port.sh"
port_fetch perl-cross 1.6.5 81130cd4b8c6d9eb2a1959f37d44391a46ad6a6794fc41fed5441f74e85e3dd0 \
    https://github.com/arsv/perl-cross/releases/download/1.6.5/perl-cross-1.6.5.tar.gz
CROSS=$SRC
port_fetch perl 5.42.3 c9387e1473a1866935cb047ece7c2e0a80767a3acdecb79d4a375f8a95970ddc \
    https://www.cpan.org/src/5.0/perl-5.42.3.tar.xz

# (-D: what perl-cross does not look for, or would have to run a program for)
OPTS="--target=x86_64-linux-musl --build=x86_64-build-linux-gnu --host-cc=${HOSTCC:-gcc} --with-cc=$PORT_CC
 --with-ar=ar --with-nm=nm --with-ranlib=ranlib --with-objdump=objdump --with-readelf=readelf
 --prefix=/usr -Dprivlib=/usr/lib/perl5 -Darchlib=/usr/lib/perl5/arch
 -Dsitelib=/usr/local/lib/perl5 -Dsitearch=/usr/local/lib/perl5/arch
 -Accflags=-D_GNU_SOURCE -Dosname=banana -Dman1dir=none -Dman3dir=none
 -Dsysroot=$B/root -Dd_nanosleep=define -Dd_fcntl_can_lock=define"
OPTIMIZE="-O2 -fwrapv -fno-strict-aliasing"      # (perl-cross: only the last two)
sum=$( (echo "$PORT_VER $OPTS $OPTIMIZE"; port_toolchain) | sha256sum | cut -d" " -f1)
if [ "$(cat "$B/.configured" 2>/dev/null)" != "$sum" ]; then
    rm -rf "$B"
    cp -r "$SRC" "$B"
    chmod -R u+w "$B"
    cp -r "$CROSS"/* "$B/"
    cd "$B"
    # (perl-cross 1.6.5 was made with 5.42.0: its changes fit)
    cp -r cnf/diffs/perl5-5.42.0 cnf/diffs/perl5-5.42.3
    # (made on Banana OS, what it makes first is for Banana OS too: perl-cross
    # knows nothing of it, and it has what Linux's hints say)
    cp cnf/hints/linux cnf/hints/banana
    case $(${HOSTCC:-gcc} -dumpmachine) in *-banana)
        export HOSTCFLAGS="-D_GNU_SOURCE ${HOSTCFLAGS:-}"
        OPTS="$OPTS --host-set-osname=linux" ;;
    esac
    # (where ext/Errno looks for errno.h)
    mkdir -p root/usr
    ln -s "$MLIBC/build/sysroot/include" root/usr/include
    ./configure $OPTS "-Doptimize=$OPTIMIZE" > configure.log 2>&1 || { tail -30 configure.log; exit 1; }
    echo "$sum" > .configured
fi
cd "$B"
port_make
rm -rf inst
make install DESTDIR="$B/inst" > install.log 2>&1 || { tail -20 install.log; exit 1; }
L=$B/inst/usr/lib/perl5
# (what it says of its own compiler: Banana OS has, not where it was built)
grep -rlF -e "$PORT_CC" -e "$B/root" "$L" | while read -r f; do
    chmod u+w "$f"
    sed -i "s|$PORT_CC|gcc|g; s| *--sysroot=$B/root||g; s|$B/root||g" "$f"
done
# (no static libraries, no tests; not the manual in Chinese, Japanese and
# Korean of 5.8, its table of contents, nor the changes of old versions)
rm -f "$L"/pod/perl5*delta.pod "$L"/pod/perlcn.pod "$L"/pod/perljp.pod "$L"/pod/perlko.pod "$L"/pod/perltw.pod \
      "$L"/pod/perltoc.pod "$L"/pod/perlintern.pod "$L"/pod/perlglossary.pod
find "$L" \( -name '*.a' -o -name '*.bs' -o -name .packlist -o -name '*.t' -o -name TestNorm.pl \) -delete
find "$L" -name '*.so' -exec chmod u+w {} + -exec strip --strip-unneeded {} +
rm -f lib.zip
python3 - "$L" <<'PY'
import os, sys, zipfile
top = sys.argv[1]
z = zipfile.ZipFile("lib.zip", "w", zipfile.ZIP_DEFLATED)
for root, dirs, files in os.walk(top):
    dirs.sort()
    for f in sorted(files):
        p = os.path.join(root, f)
        z.write(p, os.path.relpath(p, top))
z.close()
PY
set --
bin=perl
for s in perldoc pod2text pod2man pod2usage prove cpan h2xs xsubpp corelist json_pp shasum; do
    [ -f "inst/usr/bin/$s" ] || { echo "perl: no $s"; exit 1; }
    set -- "$@" "$s=inst/usr/bin/$s"
    bin=$bin,$s
done
port_package "$OUT" name=perl title=Perl version=$PORT_VER type=console \
    "description=The Perl language with its standard modules (/bin/perl)" \
    "author=Larry Wall and others" "category=Developer Tools" bin=$bin unpack=lib.zip:/usr/lib/perl5 \
    -- perl lib.zip "$@" "Artistic=$SRC/Artistic" "COPYING=$SRC/Copying"
