# SPDX-License-Identifier: GPL-3.0-or-later
APP         = browser
TITLE       = Browser
VERSION     = 2.0
TYPE        = gui
CATEGORY    = Internet
ICON        = icon.png
DESCRIPTION = Banana Browser: the web browser's window (its tabs are the system's web engine, web/browser.c)
AUTHOR      = Banana OS
K           = ../../gui
# the window as the kernel drew it (main.c), with the desktop's drawing, menu
# and file chooser code compiled as they are (../kport)
SRCS        = main.c words.c bhist.c ../kport/kport.c ../kport/kfs.c $(K)/filechooser.c $(K)/fileicons.c $(K)/vecicon.c \
              $(K)/gfx.c $(K)/kbnav.c $(K)/ctxmenu.c $(K)/font8x8.c $(K)/i18n.c \
              $(K)/lang_fr.c $(K)/lang_de.c $(K)/lang_it.c $(K)/lang_rm.c
CFLAGS      = -DBANANA_USER_WORKER -DI18N_WORDS -I. -I../kport -I$(K) -I../../kernel -I../../drivers -I../../gpu -I../../fs -Wno-unused-function

include ../app.mk
