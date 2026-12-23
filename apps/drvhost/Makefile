# SPDX-License-Identifier: GPL-3.0-or-later
APP         = drvhost
TITLE       = Driver host
VERSION     = 1.0
TYPE        = console
DESCRIPTION = Runs a Driver Kit driver in ring 3, in a process of its own
AUTHOR      = Banana OS
SRCS        = main.c
CFLAGS      = -I../../driver-sdk

# (a driver may be what the disk needs)
STATIC      = 1

include ../app.mk
