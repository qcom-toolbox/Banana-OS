# SPDX-License-Identifier: GPL-3.0-or-later
APP         = setup
TITLE       = Install and update, from the command line
VERSION     = 1.0
TYPE        = console
DESCRIPTION = install, update, repair, checkmedium: Banana OS written to a disk, or read back
AUTHOR      = Banana OS
CATEGORY    = System
SRCS        = main.c online.c ../../crypto/sha256.c
CFLAGS      = -DBANANA_USER_WORKER -I../../crypto -I../../kernel
BIN         = install,update,repair,checkmedium

# (`repair` runs whatever became of /lib. update's downloads: curl's, a program of its own)
STATIC      = 1

include ../app.mk
