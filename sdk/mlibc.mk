# SPDX-License-Identifier: BSD-2-Clause
# Banana OS SDK - build an app for x86_64 only, with mlibc (docs/LIBC.md). The
# Makefile is banana.mk's, with this file included in its place:
#
#     APP         = hello
#     TITLE       = Hello World
#     VERSION     = 1.0
#     TYPE        = console
#     SRCS        = main.c
#     include /path/to/banana-sdk/mlibc.mk
#
# `make` packs the program into $(APP).bpk (OUT = another name), which `pkg
# install` takes as any app. The variables are banana.mk's (DYNAMIC = 1 too:
# the system's /lib/libc.so instead of a copy of its own); LIBS are the .a
# files linked after the objects.

ARCHS        = x86_64
BANANA_LIBC  = mlibc
LIBS        ?=
LIBS_x86_64 ?= $(LIBS)

include $(dir $(lastword $(MAKEFILE_LIST)))banana.mk
