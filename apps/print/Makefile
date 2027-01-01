# SPDX-License-Identifier: GPL-3.0-or-later
APP         = print
TITLE       = Printing
VERSION     = 1.0
TYPE        = console
DESCRIPTION = lp, lpstat, cancel and printers: prints on a network printer (IPP), no driver to install
AUTHOR      = Banana OS
CATEGORY    = System
K           = ../../gui
SRCS        = main.c ipp.c mdns.c printers.c job.c topdf.c raster.c ../office/pack.c ../office/pdf.c ../office/pdffont.c $(K)/ttf.c ../repod/inflate.c ../../kernel/deflate.c ../kport/klib.c
BIN         = lp,lpstat,cancel,printers
CFLAGS      = -DBANANA_USER_WORKER -I. -I$(K) -I../../kernel -I../../drivers -I../../gpu -I../../fs -Wno-unused-function
LDLIBS      = -lm

include ../app.mk
