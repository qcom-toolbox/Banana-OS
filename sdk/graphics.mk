# SPDX-License-Identifier: BSD-2-Clause
# USE_GL, USE_GL3, USE_EGL and USE_CL (banana.mk has them explained) for a
# program built with mlibc: sdk/mlibc.mk and apps/app.mk include this. The
# same sources, compiled like the app's own.

GRAPHICS_SRCS = $(if $(filter 1,$(USE_GL)),gl.c) \
                $(if $(filter 1,$(USE_GL3) $(USE_EGL)),gl3.c) \
                $(if $(filter 1,$(USE_EGL)),egl.c) \
                $(if $(filter 1,$(USE_CL)),cl.c cljit.c)
SRCS += $(addprefix $(BANANA_SDK)/lib/,$(GRAPHICS_SRCS))

ifeq ($(USE_CL),1)
BANANA_TCC ?= $(BANANA_SDK)/../ports/tcc
CLJIT       = $(BUILD)/cljit
CFLAGS     += -I$(CLJIT)
.DEFAULT_GOAL := all
$(CLJIT)/config.h: $(BANANA_SDK)/lib/mkcljit.sh $(BANANA_SDK)/lib/patch-cljit.py $(BANANA_SDK)/lib/clvectors-tcc.h
	sh $(BANANA_SDK)/lib/mkcljit.sh $(BANANA_TCC) $(CLJIT)
$(BUILD)/mlibc/cl.o $(BUILD)/mlibc/cljit.o: $(CLJIT)/config.h $(wildcard $(BANANA_SDK)/lib/cl*.h)
endif
