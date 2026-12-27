#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Builds OpenJDK 17 (64-bit) for Banana OS: VARIANT=server (the default:
# HotSpot's template interpreter and its C1 / C2 JIT compilers) or VARIANT=zero
# (the portable C++ interpreter, no JIT):
#     ports/openjdk/build.sh [output dir]      (default: ports/openjdk/build)
# Out: <output>/jdk - a JDK: Java SE, javac, jar, jshell... (MODULES below; copy it to /jdk, or a
# disk's jdk folder: the java app finds /jdk, /mnt/usb/jdk, /mnt/virtio/jdk,
# /mnt/sata/jdk, or JAVA_HOME) - and <output>/jdkdisk.img, a FAT32 disk with
# jdk/, java.bpk and the test classes (Hello, NetTest) for QEMU
# (-drive file=...,if=virtio).
#
# How: OpenJDK is first built for Linux (configure + make images, the
# reference build, ~1 h); then every C/C++ object of HotSpot and of
# java.base's native libraries is compiled again from that build's command
# lines (rebuild.py) and linked into shared libraries for either C library
# (ports/mlibc/either): they load in the java app, built with mlibc, and in
# programs built with the SDK's library that start the JVM themselves (the
# Minecraft launcher). The Java classes (lib/modules) are the reference
# build's: java.base runs on both Linux-like C libraries as it does on Linux.
# Needs: the reference build's tools (gcc/g++, make, autoconf, zip, the X11,
# CUPS, fontconfig, ALSA headers are not needed: headless), libffi-dev,
# mtools and sfdisk for the disk.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=$(realpath -m "${1:-$HERE/build}")
VER=17.0.20.1
SRC_SHA=8e5f18f6f75a759fc9584c3c2f8c44a5737692f3ea348cc1f9e63704b9dd81ee
BOOT_SHA=3808d1d15e3ec6bd5b84057fb5d84c33d8a1536a258146bcea2e603fc726e08e
DL=$HERE/src
SRC=${JDK_SRC:-$DL/jdk17u-jdk-$VER-ga}       # (JDK_SRC, BOOT_JDK: ones already there)
BOOT=${BOOT_JDK:-$DL/jdk-$VER+1}
VARIANT=${VARIANT:-server}
CONF=linux-x86_64-$VARIANT-release
REFB=$SRC/build/$CONF
JOBS=${JOBS:-$(nproc)}
mkdir -p "$DL" "$OUT"

# ── the sources and a boot JDK (Temurin) ──────────────────────────────
# (SOURCES_ONLY=1: the source archive only, checked - for the release's
#  corresponding source, tools/collect_sources.py; the boot JDK is a build tool)
if [ "${SOURCES_ONLY:-}" = 1 ]; then
    T=$DL/jdk17u-$VER.tar.gz
    [ -f "$T" ] || { curl -fsSL --retry 4 -o "$T.part" https://github.com/openjdk/jdk17u/archive/refs/tags/jdk-$VER-ga.tar.gz && mv "$T.part" "$T"; }
    echo "$SRC_SHA  $T" | sha256sum -c -
    exit 0
fi
if [ ! -d "$SRC" ]; then
    T=$DL/jdk17u-$VER.tar.gz
    [ -f "$T" ] || { curl -fsSL --retry 4 -o "$T.part" https://github.com/openjdk/jdk17u/archive/refs/tags/jdk-$VER-ga.tar.gz && mv "$T.part" "$T"; }
    echo "$SRC_SHA  $T" | sha256sum -c -
    tar -C "$DL" -xzf "$T"
fi
if [ ! -d "$BOOT" ]; then
    T=$DL/temurin-$VER.tar.gz
    [ -f "$T" ] || { curl -fsSL --retry 4 -o "$T.part" "https://github.com/adoptium/temurin17-binaries/releases/download/jdk-$VER%2B1/OpenJDK17U-jdk_x64_linux_hotspot_${VER}_1.tar.gz" && mv "$T.part" "$T"; }
    echo "$BOOT_SHA  $T" | sha256sum -c -
    tar -C "$DL" -xzf "$T"
fi

# ── the reference Linux build (its command lines and its classes) ─────
# (server: no ZGC / Shenandoah (memory mapped several times), JFR, JVMCI, CDS)
FEATURES=
[ "$VARIANT" = server ] && FEATURES="--with-jvm-features=-zgc,-shenandoahgc,-jfr,-jvmci,-cds,-dtrace --disable-cds-archive"
# (os.name is "Banana OS" here; what the JDK does by its name it does as on Linux:
# ProcessBuilder, jdk.net's socket options)
for f in java.base/unix/classes/java/lang/ProcessImpl.java jdk.net/share/classes/jdk/net/ExtendedSocketOptions.java; do
    sed -i -e 's/osName\.equals("Linux"))/osName.equals("Linux") || osName.equals("Banana OS"))/' \
        -e 's/"Linux"\.equals(osname))/"Linux".equals(osname) || "Banana OS".equals(osname))/' "$SRC/src/$f"
    grep -q '"Banana OS"' "$SRC/src/$f" || { echo "build.sh: could not patch $f"; exit 1; }
done
if [ ! -f "$REFB/images/jdk/lib/modules" ]; then
    # (--build: under WSL configure would take the machine for Windows)
    (cd "$SRC" && sh configure --build=x86_64-unknown-linux-gnu --with-boot-jdk="$BOOT" --with-jvm-variants=$VARIANT --enable-headless-only \
        --with-debug-level=release --disable-warnings-as-errors --with-native-debug-symbols=none \
        --with-jobs="$JOBS" --with-version-opt=banana --with-conf-name=$CONF $FEATURES)
    make -C "$SRC" CONF=$CONF images
fi

# ── HotSpot and java.base's native code, for Banana OS ────────────────
W=$OUT/work
EITHER=$HERE/../mlibc/either
EITHER_OUT=$W/either
[ -f "$EITHER/../build/sysroot/lib/dynamic/libc.so" ] || bash "$EITHER/../build.sh"
. "$EITHER/flags.sh"
export EITHER_CFLAGS EITHER_CXXFLAGS
N=$REFB/support/native/java.base
mkdir -p "$W" "$OUT/lib/server"
JOBS=$JOBS python3 "$HERE/rebuild.py" "$REFB/hotspot/variant-$VARIANT/libjvm/objs" "$W/hotspot-$VARIANT"
for l in libfdlibm libjava libnio libnet libjimage libverify libzip; do
    extra=
    [ $l = libzip ] && extra=-I$SRC/src/java.base/share/native/libzip/zlib
    # (glibc's <netdb.h> brings in <netinet/in.h>; off_t has 64 bits in both libraries)
    case $l in libnet|libnio) extra="-include netinet/in.h -Dsendfile64=sendfile";; esac
    [ $l = libjimage ] && extra="-fno-exceptions -fno-rtti"       # (no C++ runtime with it)
    echo "== $l"
    EXTRA="$extra" JOBS=$JOBS python3 "$HERE/rebuild.py" "$N/$l" "$W/$l"
done
# zlib (bundled with OpenJDK; libzip's own copy)
mkdir -p "$W/zlib"
for c in "$SRC"/src/java.base/share/native/libzip/zlib/*.c; do
    # shellcheck disable=SC2086
    gcc $EITHER_CFLAGS -O2 -fvisibility=hidden -DHAVE_UNISTD_H \
        -c "$c" -o "$W/zlib/$(basename "$c" .c).o"
done
rm -f "$W/libfdlibm.a"
ar rcs "$W/libfdlibm.a" "$W"/libfdlibm/objs/*.o

L=$OUT/lib
# libjvm: with its own copy of what it uses of the C++ runtime (EITHER_CXXLIBS:
# __cxa_demangle, C++ statics; crtbeginS/crtendS, their destructors)
# shellcheck disable=SC2086
g++ -shared -Wl,-soname,libjvm.so \
    -Wl,--version-script="$REFB/hotspot/variant-$VARIANT/libjvm/mapfile" -o "$L/server/libjvm.so" \
    "$W"/hotspot-$VARIANT/objs/*.o /usr/lib/x86_64-linux-gnu/libffi.a $EITHER_CXXLIBS
so() {   # so NAME objects/libraries...
    n=$1; shift
    # shellcheck disable=SC2086
    gcc -shared -Wl,-soname,$n.so -o "$L/$n.so" "$@" -L"$L" -L"$L/server" $RT
}
RT=$EITHER_LIBS
so libjava "$W"/libjava/objs/*.o "$W/libfdlibm.a" -ljvm
so libnet "$W"/libnet/objs/*.o -ljvm -ljava
so libnio "$W"/libnio/objs/*.o -ljava -lnet
RT=$EITHER_CXXLIBS      # (operator new)
so libjimage "$W"/libjimage/objs/*.o -ljvm
RT=$EITHER_LIBS
so libverify "$W"/libverify/objs/*.o -ljvm
so libzip "$W"/libzip/objs/*.o "$W"/zlib/*.o -ljvm -ljava
# java.management's (the JVM's threads, memory and GC for java.lang.management):
# kept out of the image if it does not build yet - only those classes fail then
echo "== libmanagement"
if JOBS=$JOBS python3 "$HERE/rebuild.py" "$REFB/support/native/java.management/libmanagement" "$W/libmanagement"; then
    so libmanagement "$W"/libmanagement/objs/*.o -ljvm -ljava
else
    echo "warning: libmanagement did not build (logs: $W/libmanagement/logs) - left out"
fi
# java.desktop's, headless (no X11, no printing): images - ImageIO, BufferedImage
# and drawing into one (Minecraft up to 1.12 loads its textures that way).
# libawt is built HEADLESS (it is that or X11's here); in libawt_headless the
# X11, GLX, CUPS and fontconfig parts do not compile without their headers and
# are left out (rebuild.py reports them) - none of them is used headless
D=$REFB/support/native/java.desktop
for l in libmlib_image libawt libawt_headless liblcms libjavajpeg; do
    extra=
    [ $l = libawt ] && extra=-DHEADLESS
    echo "== $l"
    EXTRA="$extra" JOBS=$JOBS python3 "$HERE/rebuild.py" "$D/$l" "$W/$l" || true
done
so libmlib_image "$W"/libmlib_image/objs/*.o -ljava -ljvm
so libawt "$W"/libawt/objs/*.o -ljvm -ljava
so libawt_headless "$W"/libawt_headless/objs/*.o -lawt -ljvm -ljava
so liblcms "$W"/liblcms/objs/*.o -lawt -ljvm -ljava
so libjavajpeg "$W"/libjavajpeg/objs/*.o -ljava -ljvm
# what other programs than Minecraft use: agents, preferences, more socket
# options, the memory and processor figures of com.sun.management, RMI's GC,
# the debugger's side of a program (jshell runs what is typed in one)
for l in java.instrument/libinstrument java.prefs/libprefs jdk.net/libextnet jdk.management/libmanagement_ext java.rmi/librmi \
         jdk.jdwp.agent/libjdwp jdk.jdwp.agent/libdt_socket; do
    n=${l#*/}
    extra=
    # (its jar and manifest reading: libjli's, compiled into it)
    [ $n = libinstrument ] && extra="-I$SRC/src/java.base/share/native/libjli -I$SRC/src/java.base/unix/native/libjli"
    echo "== $n"
    EXTRA="$extra" JOBS=$JOBS python3 "$HERE/rebuild.py" "$REFB/support/native/$l" "$W/$n"
done
echo "== libjli's part of libinstrument"
mkdir -p "$W/jli"
for c in share/native/libjli/parse_manifest share/native/libjli/jli_util share/native/libjli/wildcard; do
    # shellcheck disable=SC2086
    gcc $EITHER_CFLAGS -O2 -w -fvisibility=hidden -D_LP64=1 -DLINUX -D__linux__ -DLIBARCHNAME='"amd64"' -DVERSION_STRING='""' -DHAVE_UNISTD_H \
        -I"$SRC/src/java.base/share/native/libjli" -I"$SRC/src/java.base/unix/native/libjli" -I"$SRC/src/java.base/share/native/libzip/zlib" \
        -I"$REFB/images/jdk/include" -I"$REFB/images/jdk/include/linux" -I"$SRC/src/hotspot/share/include" -I"$SRC/src/hotspot/os/posix/include" \
        -c "$SRC/src/java.base/$c.c" -o "$W/jli/$(basename $c).o"
done
so libinstrument "$W"/libinstrument/objs/*.o "$W"/jli/*.o "$W"/zlib/*.o -ljvm -ljava
so libprefs "$W"/libprefs/objs/*.o -ljvm -ljava
so libextnet "$W"/libextnet/objs/*.o -ljava
so libmanagement_ext "$W"/libmanagement_ext/objs/*.o -lmanagement -ljvm -ljava
so librmi "$W"/librmi/objs/*.o -ljvm
so libjdwp "$W"/libjdwp/objs/*.o -ljvm -ljava
so libdt_socket "$W"/libdt_socket/objs/*.o -ljvm -ljava
python3 "$EITHER/check.py" types
python3 "$EITHER/check.py" imports "$L"/*.so "$L/server/libjvm.so"

# ── the image ─────────────────────────────────────────────────────────
# Java SE and what the JDK adds to it: the compiler (javac), jar, javadoc,
# javap and jshell; jdk.unsupported (sun.misc.Unsafe: LWJGL), jdk.naming.dns
# (server address lookups), jdk.zipfs (Minecraft 1.16+ opens its own jar as a
# file system), jdk.crypto.ec (without it Java's HTTPS fails its handshake with
# most servers), jdk.httpserver, jdk.charsets... jdk.jdi and jdk.jdwp.agent: the
# debugger (jdb). Not in it: jlink's jmods, jconsole, Flight Recorder.
MODULES=java.se,jdk.unsupported,jdk.naming.dns,jdk.zipfs,jdk.crypto.ec,jdk.compiler,jdk.jartool,jdk.javadoc,jdk.jdeps,jdk.jshell,jdk.jdi,jdk.jdwp.agent
MODULES=$MODULES,jdk.net,jdk.httpserver,jdk.charsets,jdk.management,jdk.security.auth,jdk.xml.dom,jdk.nio.mapmode,jdk.dynalink
rm -rf "$OUT/jdk"
"$REFB/images/jdk/bin/jlink" --add-modules $MODULES --strip-debug --no-header-files --no-man-pages --output "$OUT/jdk"
rm -rf "$OUT/jdk/bin" "$OUT/jdk/lib/jexec" "$OUT/jdk/lib/jspawnhelper"
# the Linux builds of the native libraries are of no use here (libawt...):
# only the ones built above for Banana OS go in
find "$OUT/jdk/lib" -name '*.so' -delete
cp "$L"/*.so "$OUT/jdk/lib/"
cp "$L/server/libjvm.so" "$OUT/jdk/lib/server/"
sh "$HERE/programs.sh" "$SRC" "$OUT/jdk" "$REFB/images/jdk/include"

# ── the java app and a test disk ──────────────────────────────────────
make -C "$HERE/launcher" java-x86_64.bpk
S=$OUT/disk
rm -rf "$S" && mkdir -p "$S"
cp -r "$OUT/jdk" "$S/jdk"
cp "$HERE/launcher/java-x86_64.bpk" "$S/java.bpk"
"$BOOT/bin/javac" --release 17 -d "$S" "$HERE"/test/*.java
IMG=$OUT/jdkdisk.img
rm -f "$IMG"
truncate -s 256M "$IMG"
printf 'label: dos\nstart=2048, type=c\n' | /sbin/sfdisk -q "$IMG"
mformat -i "$IMG@@1M" -F -v JDK ::
mcopy -s -i "$IMG@@1M" "$S"/* ::/
echo "OpenJDK for Banana OS: $OUT/jdk ($(du -sh "$OUT/jdk" | cut -f1)), test disk $IMG"
