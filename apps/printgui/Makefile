# SPDX-License-Identifier: GPL-3.0-or-later
APP         = printgui
TITLE       = Printers
VERSION     = 1.0
TYPE        = gui
CATEGORY    = System
DESCRIPTION = Print a document, and the printers of this computer and its network
AUTHOR      = Banana OS
ICON        = icon.png
K           = ../../gui
# the window (main.c); what prints is lp's (../print), what is drawn with is the office programs' (../office/draw.c) and the desktop's (../kport)
SRCS        = main.c words.c ../print/ipp.c ../print/mdns.c ../print/printers.c ../print/job.c ../print/topdf.c ../print/raster.c \
              ../office/draw.c ../office/pack.c ../office/pdf.c ../office/pdffont.c $(K)/ttf.c ../repod/inflate.c ../../kernel/deflate.c \
              ../kport/kport.c $(K)/gfx.c $(K)/kbnav.c $(K)/ctxmenu.c $(K)/font8x8.c $(K)/i18n.c \
              $(K)/lang_fr.c $(K)/lang_de.c $(K)/lang_it.c $(K)/lang_rm.c
CFLAGS      = -DBANANA_USER_WORKER -DI18N_WORDS -DPRINT_WORDS -I. -I../kport -I$(K) -I../../kernel -I../../drivers -I../../gpu -I../../fs -Wno-unused-function
LDLIBS      = -lm

include ../app.mk
