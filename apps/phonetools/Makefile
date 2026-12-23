# SPDX-License-Identifier: GPL-3.0-or-later
APP         = phonetools
TITLE       = adb and fastboot
VERSION     = 1.0
TYPE        = console
DESCRIPTION = Android phones over USB: adb (files, shell, apps) and fastboot (the bootloader)
AUTHOR      = Banana OS
CATEGORY    = System
SRCS        = main.c ../../crypto/rsa.c
BIN         = adb,fastboot
CFLAGS      = -DBANANA_USER_WORKER -I. -I../../kernel

include ../../sdk/banana.mk
