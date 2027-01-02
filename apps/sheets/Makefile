# SPDX-License-Identifier: GPL-3.0-or-later
APP         = sheets
TITLE       = Sheets
VERSION     = 1.0
TYPE        = gui
CATEGORY    = Office
DESCRIPTION = Sheets: a spreadsheet - formulas, .xlsx and .csv files
AUTHOR      = Banana OS
ICON        = icon.png
K           = ../../gui
# the workbook (book.h: plain C, tried by tools/test_sheets.py), its window, and
# the desktop's drawing code compiled as it is (../kport)
SRCS        = main.c grid.c charts.c paper.c edit.c book.c chart.c raster.c formula.c funcs.c numfmt.c files.c xlsx.c xchart.c ../office/pack.c ../office/parts.c ../office/draw.c ../kport/toprinter.c ../office/pdf.c ../office/pdffont.c $(K)/ttf.c \
              ../repod/inflate.c ../../kernel/deflate.c ../kport/kport.c ../kport/kfs.c \
              $(K)/filechooser.c $(K)/fileicons.c $(K)/vecicon.c $(K)/gfx.c $(K)/kbnav.c $(K)/ctxmenu.c $(K)/font8x8.c $(K)/i18n.c \
              $(K)/lang_fr.c $(K)/lang_de.c $(K)/lang_it.c $(K)/lang_rm.c
CFLAGS      = -DBANANA_USER_WORKER -I. -I../kport -I$(K) -I../../kernel -I../../drivers -I../../gpu -I../../fs -Wno-unused-function
LDLIBS      = -lm

include ../app.mk
