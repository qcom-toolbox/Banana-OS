# SPDX-License-Identifier: GPL-3.0-or-later
APP         = files
TITLE       = Files
VERSION     = 1.0
TYPE        = gui
CATEGORY    = System
ICON        = icon.png
DESCRIPTION = Files: folders, copy, move, rename, the Recycle Bin, drives
AUTHOR      = Banana OS
K           = ../../gui
# the desktop's Files (it was kernel/explorer.c) with the C library under
# it (fsx.c); the desktop's own drawing code compiled as it is (../kport)
SRCS        = main.c explorer.c fsx.c words.c ../kport/kport.c ../kport/toprinter.c $(K)/fileicons.c $(K)/vecicon.c $(K)/gfx.c $(K)/kbnav.c $(K)/ctxmenu.c \
              $(K)/font8x8.c $(K)/i18n.c $(K)/lang_fr.c $(K)/lang_de.c $(K)/lang_it.c $(K)/lang_rm.c
CFLAGS      = -DBANANA_USER_WORKER -DI18N_WORDS -I. -I../kport -I$(K) -I../../kernel -I../../drivers -I../../gpu -I../../fs -Wno-unused-function

include ../app.mk
