# SPDX-License-Identifier: GPL-3.0-or-later
APP         = help
TITLE       = help, man, apropos
VERSION     = 1.0
TYPE        = console
DESCRIPTION = The pages of Banana OS's commands: help, man, apropos
AUTHOR      = Banana OS
CATEGORY    = System
SRCS        = main.c
BIN         = help,man,apropos

include ../../sdk/banana.mk

$(BUILD)/x86_64/main.o: ../../shell/help_pages.h
