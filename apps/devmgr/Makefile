# SPDX-License-Identifier: GPL-3.0-or-later
APP         = devmgr
TITLE       = Device Manager
VERSION     = 1.0
TYPE        = gui
CATEGORY    = System
ICON        = icon.png
DESCRIPTION = Device Manager: every device of the computer, its driver and resources
AUTHOR      = Banana OS
K           = ../../gui
# the desktop's own Device Manager and drawing code, compiled as they are (../kport)
SRCS        = main.c devmgr.c devdata.c ../kport/kport.c $(K)/gfx.c $(K)/vecicon.c $(K)/kbnav.c $(K)/ctxmenu.c \
              $(K)/font8x8.c $(K)/i18n.c $(K)/lang_fr.c $(K)/lang_de.c $(K)/lang_it.c $(K)/lang_rm.c
CFLAGS      = -DBANANA_USER_WORKER -I. -I../kport -I$(K) -I../../kernel -I../../drivers -I../../gpu -I../../fs -Wno-unused-function

include ../app.mk
