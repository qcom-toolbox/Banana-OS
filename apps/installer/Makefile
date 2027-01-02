# SPDX-License-Identifier: GPL-3.0-or-later
APP         = installer
TITLE       = Install Banana OS
VERSION     = 1.0
TYPE        = gui
CATEGORY    = System
ICON        = icon.png
DESCRIPTION = The live CD's installer: Banana OS onto this computer's hard disk
AUTHOR      = Banana OS
K           = ../../gui
# the desktop's drawing code, compiled as it is (../kport); the disk work is
# the kernel's (kernel/sysinstall.c, the sysinstall command)
SRCS        = main.c words.c ../kport/kport.c $(K)/gfx.c $(K)/kbnav.c $(K)/font8x8.c $(K)/i18n.c \
              $(K)/lang_fr.c $(K)/lang_de.c $(K)/lang_it.c $(K)/lang_rm.c
CFLAGS      = -DBANANA_USER_WORKER -DI18N_WORDS -I. -I../kport -I$(K) -I../../kernel -I../../drivers -I../../gpu -I../../fs -Wno-unused-function

include ../app.mk
