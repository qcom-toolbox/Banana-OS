# SPDX-License-Identifier: GPL-3.0-or-later
APP         = music
TITLE       = Music
VERSION     = 1.0
TYPE        = gui
DESCRIPTION = Your music library: albums, artists, a queue, an equalizer and a visualizer (after Amethyst)
AUTHOR      = Banana OS
ICON        = icon.png
SRCS        = music.c

# FFmpeg's sound-only build, for both CPUs (ports/ffmpeg/build.sh ... audio)
FF      = ../../ports/ffmpeg
FFB     = $(FF)/build
FFLIBS  = libavformat/libavformat.a libavcodec/libavcodec.a libswscale/libswscale.a \
          libswresample/libswresample.a libavutil/libavutil.a
CFLAGS  = -I$(FF)/src/ffmpeg-7.1 -I$(FFB)/audio-x86_64 -Wno-unused-parameter
LIBS_i686   = $(addprefix $(FFB)/audio-i686/,$(FFLIBS)) $(shell gcc -m32 -print-libgcc-file-name)
LIBS_x86_64 = $(addprefix $(FFB)/audio-x86_64/,$(FFLIBS)) $(shell gcc -m64 -print-libgcc-file-name)

include ../app.mk

# (build.sh itself sees whether there is something to do)
$(FFB)/audio-%/libavutil/libavutil.a: $(FF)/build.sh $(FF)/../mlibc/mlibc.patch
	$(FF)/build.sh $* $(FFB)/audio-$* audio
	@touch $@

$(BUILD)/i686/music.o $(BUILD)/mlibc/music.o: $(FFB)/audio-x86_64/libavutil/libavutil.a
$(BUILD)/app-i686: $(FFB)/audio-i686/libavutil/libavutil.a
$(BUILD)/mlibc/app-x86_64: $(FFB)/audio-x86_64/libavutil/libavutil.a
