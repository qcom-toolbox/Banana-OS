# SPDX-License-Identifier: GPL-3.0-or-later
APP         = settings
TITLE       = Settings
VERSION     = 1.0
TYPE        = gui
CATEGORY    = System
ICON        = icon.png
DESCRIPTION = Settings: the desktop's and the system's settings
AUTHOR      = Banana OS
K           = ../../gui
# the window as the desktop drew it (settings.c), its drawing code compiled as it is (../kport);
# what it shows and changes: /proc/sysconf and the sysconf / sysadm commands (sx.c)
SRCS        = main.c words.c settings.c sx.c ../kport/kport.c ../kport/kfs.c $(K)/filechooser.c $(K)/fileicons.c $(K)/vecicon.c \
              $(K)/gfx.c $(K)/kbnav.c $(K)/ctxmenu.c $(K)/font8x8.c $(K)/i18n.c \
              $(K)/lang_fr.c $(K)/lang_de.c $(K)/lang_it.c $(K)/lang_rm.c
CFLAGS      = -DBANANA_USER_WORKER -DI18N_WORDS -I. -I../kport -I$(K) -I../../kernel -I../../drivers -I../../gpu -I../../fs -Wno-unused-function

include ../app.mk
