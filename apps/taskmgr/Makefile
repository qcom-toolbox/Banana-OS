# SPDX-License-Identifier: GPL-3.0-or-later
APP         = taskmgr
TITLE       = Task Manager
VERSION     = 1.0
TYPE        = gui
CATEGORY    = System
ICON        = icon.png
DESCRIPTION = Task Manager: what the computer is doing - its devices, apps and tasks
AUTHOR      = Banana OS
K           = ../../gui
# the desktop's own drawing code and languages, compiled as they are (../kport)
SRCS        = main.c words.c taskmgr.c ../kport/kport.c $(K)/gfx.c $(K)/kbnav.c $(K)/ctxmenu.c \
              $(K)/font8x8.c $(K)/i18n.c $(K)/lang_fr.c $(K)/lang_de.c $(K)/lang_it.c $(K)/lang_rm.c
CFLAGS      = -DBANANA_USER_WORKER -DI18N_WORDS -I. -I../kport -I$(K) -I../../kernel -I../../drivers -I../../gpu -I../../fs -Wno-unused-function

include ../app.mk
