#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Builds FFmpeg (libavformat, libavcodec, libswscale, libswresample,
# libavutil) as static libraries for Banana OS apps:
#     ports/ffmpeg/build.sh <i686|x86_64> <output dir> [full|audio]
# (x86_64: with mlibc, as the apps are, apps/app.mk; i686: the SDK's library)
# (audio: only what music needs - sound decoders, and JPEG for covers)
# The source is downloaded once (checked against its SHA-256) into
# ports/ffmpeg/src. Only decoders, demuxers and parsers are built - no
# network, no devices, no encoders.
set -e
ARCH=$1
OUT=$(realpath -m "$2")
PROFILE=${3:-full}
HERE=$(cd "$(dirname "$0")" && pwd)
SDK=$(cd "$HERE/../../sdk" && pwd)
VER=7.1
SHA=40973d44970dbc83ef302b0609f2e74982be2d85916dd2ee7472d30678a7abe6
SRC=$HERE/src/ffmpeg-$VER

# Music and Amethyst Music share one FFmpeg build: under make -j both can
# start it at once, and two configures / makes in one folder ruin it. The
# second waits here and then finds it built.
mkdir -p "$OUT"
exec 9>"$OUT.lock"
flock 9
# the download is shared by every build
mkdir -p "$HERE/build"
exec 8>"$HERE/build/src.lock"
flock 8

if [ ! -d "$SRC" ]; then
    mkdir -p "$HERE/src"
    T=$HERE/src/ffmpeg-$VER.tar.xz
    [ -f "$T" ] || curl -fsSL -o "$T" https://ffmpeg.org/releases/ffmpeg-$VER.tar.xz
    echo "$SHA  $T" | sha256sum -c -
    tar -C "$HERE/src" -xf "$T"
fi

# Banana OS runs apps in ring 0, where an interrupt is taken on the
# stack in use: nothing below the stack pointer survives (no "red zone").
# Two of FFmpeg's assembly files keep variables there on x86_64 - the
# resampler and H.264 deblocking - so they get real stack space instead.
if ! grep -q "Banana OS: no red zone" "$SRC/libswresample/x86/resample.asm"; then
    R="$SRC/libswresample/x86/resample.asm"
    sed -i 's/^cglobal resample_common_%1, 0, 15, 2, ctx, dst, src,/cglobal resample_common_%1, 0, 15, 2, -0x20, ctx, dst, src,/' "$R"
    sed -i 's/^cglobal resample_linear_%1, 0, 15, 5, ctx, dst, phase_mask,/cglobal resample_linear_%1, 0, 15, 5, -0x20, ctx, dst, phase_mask,/' "$R"
    sed -i 's/\[rsp-0x8\]/[rsp+0x18]/; s/\[rsp-0x10\]/[rsp+0x10]/; s/\[rsp-0x14\]/[rsp+0x0c]/; s/\[rsp-0x18\]/[rsp+0x08]/' "$R"
    sed -i '1i ; Banana OS: no red zone (ports/ffmpeg/build.sh)' "$R"
    H="$SRC/libavcodec/x86/h264_deblock.asm"
    sed -i 's/^cglobal deblock_%1_luma_intra_8, 4,6,16,ARCH_X86_64\*0x50-0x50/cglobal deblock_%1_luma_intra_8, 4,6,16,ARCH_X86_64*0x70-0x50/' "$H"
    sed -i 's/%define mask1q \[rsp-24\]/%define mask1q [rsp+0x10]/' "$H"
fi
exec 8>&-

case $ARCH in
    # x86_64: with the SIMD assembly of FFmpeg (SSE2..AVX2, chosen at run
    # time); i686: plain C (that assembly is not position-independent)
    x86_64) AFLAGS="-m64 -mno-red-zone -mcmodel=small"; FARCH=x86_64; ASM="" ;;
    i686)   AFLAGS="-m32 -march=i686 -mstackrealign"; FARCH=x86_32
            ASM="--disable-x86asm --disable-runtime-cpudetect" ;;
    *) echo "usage: $0 <i686|x86_64> <output dir> [full|audio]"; exit 1 ;;
esac
GCCINC=$(gcc -print-file-name=include)
CFLAGS="$AFLAGS -ffreestanding -fno-stack-protector -fpie -fvisibility=hidden -nostdinc \
 -fno-asynchronous-unwind-tables -fno-math-errno \
 -I$SDK/include -isystem $GCCINC -D__BANANA_OS__"

VDEC=h264,hevc,mpeg4,msmpeg4v1,msmpeg4v2,msmpeg4v3,h263,mpeg1video,mpeg2video,vp8,vp9,mjpeg,theora,flv,wmv1,wmv2
ADEC=aac,aac_latm,mp3,mp3float,mp2,mp2float,mp1,vorbis,opus,flac,alac,ac3,eac3,wmav1,wmav2,pcm_s16le,pcm_s16be,pcm_u8,pcm_s24le,pcm_s32le,pcm_f32le,pcm_alaw,pcm_mulaw,adpcm_ima_wav,adpcm_ms
DEMUX=mov,matroska,avi,mpegps,mpegts,mpegvideo,ogg,flv,mp3,flac,wav,aac,ac3,h264,hevc,m4v,asf,webm_dash_manifest
PARSE=h264,hevc,mpeg4video,mpegvideo,mpegaudio,aac,aac_latm,vp8,vp9,ac3,flac,vorbis,opus,mjpeg,h263
if [ "$PROFILE" = audio ]; then
    VDEC=mjpeg,webp
    DEMUX=mov,matroska,ogg,mp3,flac,wav,aac,ac3,asf
    PARSE=mpegaudio,aac,aac_latm,ac3,flac,vorbis,opus,mjpeg
fi

cd "$OUT"
if [ $ARCH = x86_64 ]; then
    # its C library from the compiler (ports/mlibc/tools/banana-mlibc-cc)
    CC=$HERE/../mlibc/tools/banana-mlibc-cc
    CFLAGS="$AFLAGS -D_GNU_SOURCE -fvisibility=hidden -ffunction-sections -fdata-sections -fno-math-errno"
    LDF="" LIBS=""
    M=$(cd "$HERE/../mlibc" && pwd)
    mkdir -p "$M/build"
    flock "$M/build/.port-lock" "$HERE/../../apps/need-mlibc.sh" "$M/build/sysroot/lib/libc.a"
    # (configured again when mlibc's headers change: its code comes with the app)
    CFLAGS="$CFLAGS -DMLIBC_HEADERS=$(cd "$M/build/sysroot/include" && find . -type f | LC_ALL=C sort | xargs cat | sha256sum | cut -c1-8)"
else
CC=gcc
mkdir -p "$OUT/sdklibc"
# the SDK libc as an archive: configure links its tests against it (so it
# finds what the libc has), and the app links it in the end anyway
LIBC_SRCS="crt0 libc malloc stdio banana math posix setjmp mman pthread socket signal dl cxxrt unix utf8 ufd math99 proc tty ufs regex divdi3"
for f in $LIBC_SRCS; do
    gcc $CFLAGS -O2 -fno-builtin -fno-tree-loop-distribute-patterns -c "$SDK/lib/$f.c" -o "sdklibc/$f.o"
done
rm -f sdklibc/libc.a
ar rcs sdklibc/libc.a sdklibc/*.o
LDF="-nostdlib $AFLAGS"
LIBS="$OUT/sdklibc/libc.a $(gcc $AFLAGS -print-libgcc-file-name)"
fi
# configured again only when what goes into configure changes (a checksum
# of it, not dates: a fresh checkout or a restored CI cache keeps the
# build). CONFV: bump it when changing the fixed configure options below.
CONFV=4
SUM=$(printf '%s|' "$CONFV" "$FARCH" "$ASM" "$VDEC" "$ADEC" "$DEMUX" "$PARSE" "$CFLAGS" "$AFLAGS" | sha256sum | cut -d" " -f1)
[ -n "$PRINT_SUM" ] && { echo "$SUM"; exit 0; }
if [ ! -f config.h ] || [ "$(cat .configured 2>/dev/null)" != "$SUM" ]; then
    [ $ARCH = x86_64 ] && [ -f ffbuild/config.mak ] && { make clean > /dev/null 2>&1 || true; }
    "$SRC/configure" --enable-cross-compile --target-os=none --arch=$FARCH --cc="$CC" --ar=ar \
        --prefix="$OUT/install" \
        --disable-everything --disable-programs --disable-doc --disable-network --disable-avdevice \
        --disable-avfilter --disable-autodetect --disable-pthreads --disable-w32threads \
        --disable-os2threads $ASM --disable-debug --disable-iconv \
        --enable-pic \
        --enable-swscale --enable-swresample --enable-protocol=file \
        --enable-decoder=$VDEC,$ADEC --enable-demuxer=$DEMUX --enable-parser=$PARSE \
        --extra-cflags="$CFLAGS" --extra-ldflags="$LDF" --extra-libs="$LIBS" >configure.log 2>&1 || { tail -30 configure.log; exit 1; }
    echo "$SUM" > .configured
fi
# (libavutil.a last: the apps look at that one to see whether FFmpeg is built -
# one that started meanwhile found it, and linked before libavcodec.a was there)
make -j"$(nproc)" libavformat/libavformat.a libavcodec/libavcodec.a libswscale/libswscale.a \
    libswresample/libswresample.a
make -j"$(nproc)" libavutil/libavutil.a
