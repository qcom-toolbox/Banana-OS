# SPDX-License-Identifier: GPL-3.0-or-later
APP         = startmenu
TITLE       = Start menu
VERSION     = 1.0
TYPE        = gui
CATEGORY    = System
DESCRIPTION = The desktop's Start menu: the programs, the places, search, shut down
AUTHOR      = Banana OS
K           = ../../gui
# the menu (was gui/startmenu.c) and the desktop's drawing, menu and
# icon code, compiled as they are (../kport); the installed apps as the Apps
# window picks them (../launcher/catalog.c)
SRCS        = main.c menu.c ../launcher/catalog.c ../kport/kport.c ../kport/kfs.c $(K)/progicons.c $(K)/fileicons.c $(K)/vecicon.c \
              $(K)/gfx.c $(K)/kbnav.c $(K)/ctxmenu.c $(K)/font8x8.c $(K)/i18n.c \
              $(K)/lang_fr.c $(K)/lang_de.c $(K)/lang_it.c $(K)/lang_rm.c
CFLAGS      = -DBANANA_USER_WORKER -I. -I../kport -I$(K) -I../../kernel -I../../drivers -I../../gpu -I../../fs -Wno-unused-function

include ../app.mk
