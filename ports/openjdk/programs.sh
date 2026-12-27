#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# The JDK's programs for Banana OS - java, javac, jar, jshell... - from
# OpenJDK's own launcher (java.base's launcher/main.c and libjli), and
# lib/jspawnhelper, which starts a process for ProcessBuilder.
#     ports/openjdk/programs.sh <OpenJDK source folder> <the JDK image: bin/ and lib/ go there> <a JDK's include/>
# As make/common/modules/LauncherCommon.gmk makes them: the same main.c for
# each, compiled with the class it starts.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$(realpath "$1")
INCLUDE=$(realpath "$3")
JDK=$(realpath "$2")
CC=$HERE/../mlibc/tools/banana-mlibc-cc
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
B=$SRC/src/java.base
VER=$(sed -n 's/^JAVA_VERSION="\(.*\)"/\1/p' "$JDK/release")
FEATURE=${VER%%.*}
# (the build's whole name, "17.0.20.1-internal+0-banana": jspawnhelper and libjava compare theirs)
FULL=$(grep -aoE "$VER-[a-z]+\\+[0-9]+-banana" "$JDK/lib/libjava.so" | head -1)
VER=${FULL:-$VER}
mkdir -p "$W/obj"
INC="-I$B/share/native/libjli -I$B/unix/native/libjli -I$B/share/native/launcher -I$B/share/native/include -I$B/unix/native/include
    -I$B/share/native/libzip/zlib -I$B/unix/native/libjava -I$B/share/native/libjava
    -I$SRC/src/hotspot/share/include -I$SRC/src/hotspot/os/posix/include -I$INCLUDE -I$INCLUDE/linux"
FLAGS="-O2 -fPIC -fvisibility=hidden -std=gnu99 -w -D_LP64=1 -D__linux__ -DLINUX -Damd64 -DARCH=\"amd64\" -DLIBARCHNAME=\"amd64\"
    -D_GNU_SOURCE -D_REENTRANT -DHAVE_UNISTD_H -DNDEBUG"
# (what main.c and java.c say of themselves: jdk/make/autoconf's VERSION_CFLAGS)
set -- "-DVERSION_STRING=\"$VER\"" "-DVERSION_SHORT=\"$VER\"" "-DVERSION_SPECIFICATION=\"$FEATURE\"" "-DVERSION_FEATURE=$FEATURE" \
    "-DVERSION_INTERIM=0" "-DVERSION_UPDATE=0" "-DLAUNCHER_NAME=\"openjdk\""

for c in "$B"/share/native/libjli/args.c "$B"/share/native/libjli/java.c "$B"/share/native/libjli/jli_util.c \
         "$B"/share/native/libjli/parse_manifest.c "$B"/share/native/libjli/splashscreen_stubs.c "$B"/share/native/libjli/wildcard.c \
         "$B"/unix/native/libjli/java_md.c "$B"/unix/native/libjli/java_md_common.c \
         "$B"/share/native/libzip/zlib/inflate.c "$B"/share/native/libzip/zlib/inftrees.c "$B"/share/native/libzip/zlib/inffast.c \
         "$B"/share/native/libzip/zlib/zadler32.c "$B"/share/native/libzip/zlib/zcrc32.c "$B"/share/native/libzip/zlib/zutil.c; do
    # shellcheck disable=SC2086
    $CC $FLAGS $INC "$@" -c "$c" -o "$W/obj/$(basename "$c" .c).o"
done
mkdir -p "$JDK/bin"
# program NAME [flags of main.c]
program() {
    n=$1; shift
    # shellcheck disable=SC2086
    $CC $FLAGS $INC "-DVERSION_STRING=\"$VER\"" "-DPROGNAME=\"$n\"" "-DLAUNCHER_NAME=\"openjdk\"" "-DVERSION_FEATURE=$FEATURE" "$@" \
        -c "$B/share/native/launcher/main.c" -o "$W/main.o"
    $CC -dynamic -o "$JDK/bin/$n" "$W/main.o" "$W"/obj/*.o -lpthread -ldl
    strip "$JDK/bin/$n"
}
# tool NAME MODULE/CLASS [all: --add-modules ALL-DEFAULT]
tool() {
    [ "$3" = all ] && all='"-J--add-modules", "-JALL-DEFAULT",' || all=
    program "$1" -DEXPAND_CLASSPATH_WILDCARDS "-DJAVA_ARGS={ $all \"-J-ms8m\", \"-m\", \"$2\", }"
}
program java -DEXPAND_CLASSPATH_WILDCARDS -DENABLE_ARG_FILES
tool keytool java.base/sun.security.tools.keytool.Main
tool javac jdk.compiler/com.sun.tools.javac.Main all
tool serialver jdk.compiler/sun.tools.serialver.SerialVer
tool javadoc jdk.javadoc/jdk.javadoc.internal.tool.Main all
tool jar jdk.jartool/sun.tools.jar.Main
tool jarsigner jdk.jartool/sun.security.tools.jarsigner.Main
tool javap jdk.jdeps/com.sun.tools.javap.Main
tool jdeps jdk.jdeps/com.sun.tools.jdeps.Main
tool jshell jdk.jshell/jdk.internal.jshell.tool.JShellToolProvider
tool jdb jdk.jdi/com.sun.tools.example.debug.tty.TTY

# shellcheck disable=SC2086
sed 's/^extern int errno;//' "$B/unix/native/jspawnhelper/jspawnhelper.c" > "$W/jspawnhelper.c"
$CC $FLAGS $INC "-DVERSION_STRING=\"$VER\"" -dynamic -o "$JDK/lib/jspawnhelper" "$W/jspawnhelper.c" "$B/unix/native/libjava/childproc.c"
strip "$JDK/lib/jspawnhelper"
ls -la "$JDK/bin" "$JDK/lib/jspawnhelper"
