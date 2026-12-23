# SPDX-License-Identifier: GPL-3.0-or-later
# For the Makefiles of the two apps with the engine (apps/libjsworker,
# apps/libjsprobe), included before apps/app.mk: they are linked statically
# (a web worker may not open /lib/libc.so) with what ports/libjs/build.sh
# makes and with GNU libstdc++ on mlibc, as banana-mlibc-c++ links it.
LIBJS_PORT := $(patsubst %/,%,$(dir $(lastword $(MAKEFILE_LIST))))
LIBJS_OUT  ?= $(LIBJS_PORT)/build/banana
LIBJS_LIBS := $(LIBJS_OUT)/libjs-engine.a $(LIBJS_OUT)/rust/x86_64-unknown-linux-musl/release/libbanana_libjs.a
STATIC = 1
DATA  += $(LIBJS_OUT)/THIRD_PARTY_NOTICES.txt
LIBS_x86_64 = --start-group $(LIBJS_LIBS) $(LIBJS_PORT)/../mlibc/build/sysroot/lib/cxxcompat.o \
    $(shell g++ -print-file-name=libstdc++.a) $(shell gcc -print-file-name=libgcc_eh.a) $(shell gcc -print-libgcc-file-name) --end-group
# The engine expects a Linux-sized main stack: it compiles a function only
# with 1 MiB of stack to spare (kernel/app.c reads this, up to 64 MiB).
LDFLAGS += -Map $(BUILD)/libjs-link.map -z stack-size=8388608 \
    $(addprefix --wrap=,newlocale uselocale freelocale duplocale strtold_l)
