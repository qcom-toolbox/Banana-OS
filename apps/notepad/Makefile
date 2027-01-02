# SPDX-License-Identifier: GPL-3.0-or-later
APP         = notepad
TITLE       = Notepad
VERSION     = 1.0
TYPE        = gui
CATEGORY    = Accessories
ICON        = icon.png
DESCRIPTION = Notepad: a plain text editor
AUTHOR      = Banana OS
K           = ../../gui
# the desktop's own editor, text buffer, file chooser and drawing code, compiled as they are (../kport)
SRCS        = main.c words.c notepad.c ../kport/kport.c ../kport/toprinter.c ../kport/kfs.c $(K)/textbuf.c $(K)/filechooser.c $(K)/fileicons.c $(K)/vecicon.c \
              $(K)/gfx.c $(K)/kbnav.c $(K)/ctxmenu.c $(K)/font8x8.c $(K)/i18n.c \
              $(K)/lang_fr.c $(K)/lang_de.c $(K)/lang_it.c $(K)/lang_rm.c
CFLAGS      = -DBANANA_USER_WORKER -DI18N_WORDS -I. -I../kport -I$(K) -I../../kernel -I../../drivers -I../../gpu -I../../fs -Wno-unused-function

include ../app.mk
