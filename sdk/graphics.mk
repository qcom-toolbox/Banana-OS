# SPDX-License-Identifier: BSD-2-Clause
# USE_GL, USE_GL3, USE_EGL and USE_CL (banana.mk has them explained): their
# sources, compiled like the app's own. banana.mk and apps/app.mk include this.
#   USE_GL   OpenGL 1.x (<GL/gl.h>, <GL/glu.h>, <GL/bgl.h>): drawn by the app
#   USE_GL3  OpenGL 3.3 (<GL/gl3.h>): Mesa, loaded from libOSMesa.so (ports/mesa)
#   USE_EGL  EGL 1.5 with OpenGL ES 1.1 / 2.0 / 3.x and desktop OpenGL: Mesa too
#   USE_CL   OpenCL (<CL/cl.h>): the runtime and TinyCC, which compiles the
#            kernels; TinyCC's source comes from the Banana OS tree (ports/tcc)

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
$(foreach a,i686 x86_64 mlibc,$(BUILD)/$(a)/cl.o $(BUILD)/$(a)/cljit.o): $(CLJIT)/config.h $(wildcard $(BANANA_SDK)/lib/cl*.h)
endif
