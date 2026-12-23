# SPDX-License-Identifier: GPL-3.0-or-later
APP = webmedia
TITLE = Isolated media decoder
VERSION = 1.0
TYPE = console
DESCRIPTION = Internal decoder of web page audio and video (FFmpeg), one restricted process per stream
AUTHOR = Banana OS
SRCS = main.c media.c
# FFmpeg, built by ports/ffmpeg/build.sh
FF      = ../../ports/ffmpeg
FFB     = $(FF)/build
FFLIBS  = libavformat/libavformat.a libavcodec/libavcodec.a libswscale/libswscale.a \
          libswresample/libswresample.a libavutil/libavutil.a
CFLAGS  = -I$(FF)/src/ffmpeg-7.1 -I$(FFB)/x86_64 -Wno-unused-parameter
LIBS_x86_64 = $(addprefix $(FFB)/x86_64/,$(FFLIBS)) $(shell gcc -m64 -print-libgcc-file-name)
# (a worker may not open /lib/libc.so)
STATIC  = 1
include ../app.mk
# (build.sh itself sees whether there is something to do)
$(FFB)/x86_64/libavutil/libavutil.a: $(FF)/build.sh $(FF)/../mlibc/mlibc.patch
	$(FF)/build.sh x86_64 $(FFB)/x86_64
	@touch $@
$(BUILD)/mlibc/media.o: $(FFB)/x86_64/libavutil/libavutil.a
$(BUILD)/mlibc/app-x86_64: $(FFB)/x86_64/libavutil/libavutil.a
