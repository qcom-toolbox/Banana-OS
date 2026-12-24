# SPDX-License-Identifier: BSD-2-Clause
# Banana OS SDK - build an app with mlibc (docs/LIBC.md) instead of the
# SDK's own C library. The Makefile is banana.mk's, with this file
# included in its place:
#
#     APP         = hello
#     TITLE       = Hello World
#     VERSION     = 1.0
#     TYPE        = console
#     SRCS        = main.c
#     include /path/to/banana-sdk/mlibc.mk
#
# `make` builds the app for x86_64 only (mlibc's port is 64-bit) and packs
# it into $(APP).bpk (OUT = another name), which `pkg install` takes as
# any app. The variables are banana.mk's: APP TITLE VERSION TYPE
# DESCRIPTION AUTHOR SRCS DATA CATEGORY DEPENDS ICON UNPACK BIN LIB BUILD,
# LIBS (.a files linked after the objects), CFLAGS, LDFLAGS, USE_GL, USE_GL3,
# USE_EGL, USE_CL.
#
# The program has its own copy of the C library, and a library it dlopens
# finds what of it the program uses. DYNAMIC = 1 links it against the
# system's /lib/libc.so (package mlibc) instead, whole for such a library:
# the default with USE_GL3 or USE_EGL, which load Mesa.
#
# MLIBC is where mlibc is: its headers (mlibc's and banana.h), crt1.o, libc.a
# and libbanana.a (banana.h's API). The released SDK has it, in mlibc/sysroot;
# in the Banana OS tree it is what ports/mlibc/build.sh made
# (ports/mlibc/build/sysroot).

BANANA_SDK := $(patsubst %/,%,$(dir $(lastword $(MAKEFILE_LIST))))
MLIBC       ?= $(firstword $(wildcard $(BANANA_SDK)/mlibc/sysroot) $(BANANA_SDK)/../ports/mlibc/build/sysroot)

APP         ?= app
TITLE       ?= $(APP)
VERSION     ?= 1.0
TYPE        ?= console
DESCRIPTION ?=
AUTHOR      ?=
SRCS        ?= main.c
DATA        ?=
CATEGORY    ?=
DEPENDS     ?=
ICON        ?=
UNPACK      ?=
BIN         ?=
LIB         ?=
BUILD       ?= build
OUT         ?= $(APP).bpk
LIBS        ?=

CC   ?= gcc
LD   ?= ld
PYTHON ?= python3

# as ports/mlibc/build.sh builds mlibc's own programs: freestanding
# position-independent code, no red zone, mlibc's headers and gcc's own
# (float.h, the intrinsics) instead of the build machine's
MLIBC_GCCINC := $(shell $(CC) -print-file-name=include)
MLIBC_LIBGCC := $(shell $(CC) -m64 -print-libgcc-file-name)
APP_CFLAGS = -m64 -march=x86-64 -mtune=generic -mno-red-zone -mcmodel=small \
             -ffreestanding -fno-stack-protector -fpie -nostdinc \
             -isystem $(MLIBC)/include -isystem $(MLIBC_GCCINC) -idirafter $(BANANA_SDK)/include \
             -fno-asynchronous-unwind-tables -D_GNU_SOURCE -D__BANANA_OS__ \
             -O2 -Wall -Wextra $(CFLAGS)
DYNAMIC    ?= $(if $(filter 1,$(USE_GL3) $(USE_EGL)),1,0)
ifeq ($(strip $(DYNAMIC)),1)
APP_LDFLAGS = -m elf_x86_64 -pie -dynamic-linker /lib/ld-banana.so -z noexecstack -z max-page-size=4096 \
              -z noseparate-code --hash-style=gnu -e _start -s $(LDFLAGS)
MLIBC_FILES = $(MLIBC)/lib/dynamic/Scrt1.o $(MLIBC)/lib/dynamic/libc.so $(MLIBC)/lib/libbanana.a $(MLIBC)/lib/exports.syms
else
APP_LDFLAGS = -m elf_x86_64 -pie --no-dynamic-linker -z noexecstack -z norelro -z max-page-size=4096 \
              -z noseparate-code --hash-style=sysv -e _banana_start -s $(LDFLAGS)
MLIBC_FILES = $(MLIBC)/lib/crt1.o $(MLIBC)/lib/libc.a $(MLIBC)/lib/libbanana.a $(MLIBC)/lib/exports.syms
endif

include $(BANANA_SDK)/graphics.mk
OBJS = $(patsubst %.c,$(BUILD)/mlibc/%.o,$(notdir $(SRCS)))
vpath %.c $(sort $(dir $(SRCS)))

.PHONY: all clean bins
all: $(OUT)
bins: $(BUILD)/app-x86_64

$(MLIBC_FILES):
	@echo "mlibc.mk: $@ is missing: build mlibc first (ports/mlibc/build.sh), or set MLIBC to its sysroot" >&2
	@exit 1

$(BUILD)/mlibc/%.o: %.c $(MLIBC_FILES)
	@mkdir -p $(dir $@)
	$(CC) $(APP_CFLAGS) -c $< -o $@

# the app's functions and data and the C library's, exported (as banana.mk's
# __exports.c): a library it dlopens finds them. Not __thread variables (the
# system's loader does no TLS relocations); -Bsymbolic: the program's own
# calls stay its own (plain relative relocations)
$(BUILD)/mlibc/exports.list: $(OBJS) $(MLIBC)/lib/exports.syms
	@mkdir -p $(dir $@)
	@{ echo '{'; { for o in $(OBJS); do readelf -Ws $$o | \
	    awk '$$7 != "UND" && ($$5 == "GLOBAL" || $$5 == "WEAK") && ($$4 == "FUNC" || $$4 == "OBJECT") { print $$8 }'; \
	  done; cat $(MLIBC)/lib/exports.syms; } | sort -u | sed 's/.*/  &;/'; echo '};'; } > $@

$(BUILD)/app-x86_64: $(OBJS) $(MLIBC_FILES) $(BUILD)/mlibc/exports.list
	$(LD) $(APP_LDFLAGS) -Bsymbolic --dynamic-list=$(BUILD)/mlibc/exports.list -o $@ $(filter %crt1.o,$(MLIBC_FILES)) $(OBJS) $(LIBS) \
	    --start-group $(filter %.a %.so,$(MLIBC_FILES)) $(MLIBC_LIBGCC) --end-group

sq = $(subst ','\'',$(1))

$(BUILD)/manifest: $(MAKEFILE_LIST)
	@mkdir -p $(BUILD)
	@printf 'name=%s\ntitle=%s\nversion=%s\ntype=%s\ndescription=%s\nauthor=%s\ncategory=%s\ndepends=%s\n' \
	    '$(call sq,$(APP))' '$(call sq,$(TITLE))' '$(call sq,$(VERSION))' '$(call sq,$(TYPE))' \
	    '$(call sq,$(DESCRIPTION))' '$(call sq,$(AUTHOR))' '$(call sq,$(CATEGORY))' '$(call sq,$(DEPENDS))' > $@
	@$(if $(UNPACK),printf 'unpack=%s\n' '$(call sq,$(UNPACK))' >> $@,true)
	@$(if $(BIN),printf 'bin=%s\n' '$(call sq,$(BIN))' >> $@,true)
	@$(if $(LIB),printf 'lib=%s\n' '$(call sq,$(LIB))' >> $@,true)

ICON_FILE = $(if $(ICON),icon.png=$(ICON))

$(OUT): $(BUILD)/manifest $(BUILD)/app-x86_64 $(DATA) $(ICON)
	$(PYTHON) $(BANANA_SDK)/tools/bpkg pack -o $@ $(BUILD)/manifest $(BUILD)/app-x86_64 $(DATA) $(ICON_FILE)
	@$(PYTHON) $(BANANA_SDK)/tools/bpkg check $@

clean:
	rm -rf $(BUILD) $(OUT)
