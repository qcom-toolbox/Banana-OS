# SPDX-License-Identifier: GPL-3.0-or-later
APP         = nettray
TITLE       = Network panel
VERSION     = 1.0
TYPE        = gui
CATEGORY    = System
DESCRIPTION = The taskbar's network panel: the adapters, the address, Wi-Fi networks
AUTHOR      = Banana OS
K           = ../../gui
# the panel (was gui/nettray.c's, now panel.c) and the desktop's drawing
# and keyboard code, compiled as they are (../kport); netshim.c gives the
# panel the network from /proc/nettray and changes it with sysconf
SRCS        = main.c words.c panel.c netshim.c ../kport/kport.c $(K)/gfx.c $(K)/kbnav.c $(K)/font8x8.c $(K)/i18n.c \
              $(K)/lang_fr.c $(K)/lang_de.c $(K)/lang_it.c $(K)/lang_rm.c
CFLAGS      = -DBANANA_USER_WORKER -DI18N_WORDS -I. -I../kport -I$(K) -I../../kernel -I../../drivers -I../../gpu -I../../fs -Wno-unused-function

include ../app.mk
