# SPDX-License-Identifier: GPL-3.0-or-later
APP         = emojipick
TITLE       = Emoji panel
VERSION     = 1.0
TYPE        = gui
CATEGORY    = System
DESCRIPTION = The emoji panel (Win+.): emoji typed into the window in front
AUTHOR      = Banana OS
K           = ../../gui
# the panel (was gui/emojipick.c, now panel.c) and the desktop's drawing
# and keyboard code, compiled as they are (../kport)
SRCS        = main.c panel.c ../kport/kport.c $(K)/gfx.c $(K)/kbnav.c $(K)/font8x8.c $(K)/i18n.c \
              $(K)/lang_fr.c $(K)/lang_de.c $(K)/lang_it.c $(K)/lang_rm.c
CFLAGS      = -DBANANA_USER_WORKER -I. -I../kport -I$(K) -I../../kernel -I../../drivers -I../../gpu -I../../fs -Wno-unused-function

include ../../sdk/banana.mk
