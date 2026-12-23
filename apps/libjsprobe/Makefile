# SPDX-License-Identifier: GPL-3.0-or-later
# Optional internal test worker; never embedded in the normal ISO.
APP = libjsprobe
TITLE = LibJS prototype
TYPE = console
VERSION = 0.1
AUTHOR = Banana OS
DESCRIPTION = Experimental isolated Ladybird JavaScript engine probe
SRCS = main.c
include ../../ports/libjs/libjs.mk
include ../app.mk
build/mlibc/app-x86_64: $(LIBJS_LIBS)
