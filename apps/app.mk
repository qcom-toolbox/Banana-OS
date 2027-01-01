# SPDX-License-Identifier: BSD-2-Clause
# The system's own apps (apps/<name>): the Makefile is an SDK app's, with
# this file included instead of sdk/banana.mk.
#
# The 64-bit program is linked with mlibc, like the image's Unix programs
# (docs/LIBC.md): against /lib/libc.so, which is on the disk and in memory
# once however many programs use it. STATIC = 1: with its own copy, for what
# has to run without it (init, what repairs the system...) or may not open
# a file (the web engine's workers). The 32-bit program is banana.mk's, with
# the SDK's own library: mlibc's port has no 32 bits. More for the package:
# PKG_ARGS (name=path...) and PKG_DEPS, set before the include.

ifeq ($(filter %-x86_64.bpk %-x86_64.bpk.z,$(MAKECMDGOALS)),)
include $(dir $(lastword $(MAKEFILE_LIST)))../sdk/banana.mk
else

BANANA_SDK := $(patsubst %/,%,$(dir $(lastword $(MAKEFILE_LIST))))/../sdk
MLIBC_PORT := $(BANANA_SDK)/../ports/mlibc
MLIBC      := $(MLIBC_PORT)/build/sysroot
BUILD      ?= build
CC         ?= gcc
LD         ?= ld
PYTHON     ?= python3
O          := $(BUILD)/mlibc

# freestanding position-independent code, no red zone, mlibc's headers and
# gcc's own (the intrinsics), not the build machine's; from the SDK what
# mlibc has not (banana_components.h...)
APP_CFLAGS  = -m64 -march=x86-64 -mtune=generic -mno-red-zone -mcmodel=small \
              -ffreestanding -fstack-protector-strong -fstack-clash-protection -fpie -fvisibility=hidden -nostdinc \
              -isystem $(MLIBC)/include -isystem $(shell $(CC) -print-file-name=include) -idirafter $(BANANA_SDK)/include \
              -fno-asynchronous-unwind-tables -fno-exceptions -fno-builtin-malloc -fno-math-errno \
              -ffunction-sections -fdata-sections -D_GNU_SOURCE -D__BANANA_OS__ -O2 -Wall -Wextra $(CFLAGS)
STATIC     ?= 0
ifeq ($(strip $(STATIC)),1)
MLIBC_FILES = $(addprefix $(MLIBC)/lib/,crt1.o libc.a libbanana.a)
APP_LDFLAGS = -m elf_x86_64 -pie --no-dynamic-linker -z noexecstack -z relro -z now -z max-page-size=4096 \
              -z noseparate-code --hash-style=sysv --gc-sections -e _banana_start -s $(LDFLAGS)
else
MLIBC_FILES = $(addprefix $(MLIBC)/lib/,dynamic/Scrt1.o dynamic/libc.so libbanana.a)
APP_LDFLAGS = -m elf_x86_64 -pie -dynamic-linker /lib/ld-banana.so -z noexecstack -z relro -z now -z max-page-size=4096 \
              -z noseparate-code --hash-style=gnu --gc-sections -e _start -s $(LDFLAGS)
endif

include $(BANANA_SDK)/graphics.mk
OBJS = $(patsubst %.c,$(O)/%.o,$(notdir $(SRCS)))
vpath %.c $(sort $(dir $(SRCS)))

# mlibc, built once for everything that wants it (with ports/port.sh's lock:
# make -j builds apps and ports side by side)
$(MLIBC_FILES):
	@mkdir -p $(MLIBC_PORT)/build
	@flock $(MLIBC_PORT)/build/.port-lock $(BANANA_SDK)/../apps/need-mlibc.sh $@

# (-MMD: made again when a header it reads changes, the kernel's and mlibc's too)
$(O)/%.o: %.c $(MAKEFILE_LIST) $(MLIBC)/lib/libbanana.a
	@mkdir -p $(@D)
	$(CC) $(APP_CFLAGS) -MMD -MP -c $< -o $@
-include $(OBJS:.o=.d)

$(O)/app-x86_64: $(OBJS) $(MLIBC_FILES)
	$(LD) $(APP_LDFLAGS) -o $@ $(filter %crt1.o,$(MLIBC_FILES)) $(filter-out %crt1.o,$(filter %.o,$^)) $(LIBS_x86_64) \
	    --start-group $(filter %.a %.so,$(MLIBC_FILES)) $(shell $(CC) -m64 -print-libgcc-file-name) --end-group

sq = $(subst ','\'',$(1))
$(O)/manifest: $(MAKEFILE_LIST)
	@mkdir -p $(@D)
	@printf 'name=%s\ntitle=%s\nversion=%s\ntype=%s\ndescription=%s\nauthor=%s\ncategory=%s\ndepends=%s\n' \
	    '$(call sq,$(APP))' '$(call sq,$(TITLE))' '$(call sq,$(VERSION))' '$(call sq,$(TYPE))' \
	    '$(call sq,$(DESCRIPTION))' '$(call sq,$(AUTHOR))' '$(call sq,$(CATEGORY))' '$(call sq,$(DEPENDS))' > $@
	@$(if $(UNPACK),printf 'unpack=%s\n' '$(call sq,$(UNPACK))' >> $@,true)
	@$(if $(BIN),printf 'bin=%s\n' '$(call sq,$(BIN))' >> $@,true)
	@$(if $(LIB),printf 'lib=%s\n' '$(call sq,$(LIB))' >> $@,true)

$(APP)-x86_64.bpk: $(O)/manifest $(O)/app-x86_64 $(DATA) $(ICON) $(PKG_DEPS)
	$(PYTHON) $(BANANA_SDK)/tools/bpkg pack -o $@ $(O)/manifest $(O)/app-x86_64 $(DATA) $(if $(ICON),icon.png=$(ICON)) $(PKG_ARGS)
%.bpk.z: %.bpk
	$(PYTHON) -c "import sys, zlib; open(sys.argv[2], 'wb').write(zlib.compress(open(sys.argv[1], 'rb').read(), 9))" $< $@
endif
