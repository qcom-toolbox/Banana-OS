# SPDX-License-Identifier: GPL-3.0-or-later
APP         = pkgtools
TITLE       = Packages, from the command line
VERSION     = 1.0
TYPE        = console
DESCRIPTION = apt and pkg: apps found, installed, checked, upgraded and removed
AUTHOR      = Banana OS
CATEGORY    = System
SRCS        = main.c
BIN         = pkg,apt,apt-get

# (`pkg verify` puts a damaged /lib/libc.so back)
STATIC      = 1

include ../app.mk
