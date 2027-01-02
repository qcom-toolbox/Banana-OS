# SPDX-License-Identifier: GPL-3.0-or-later
APP         = diskmgr
TITLE       = Disk Management
VERSION     = 1.0
TYPE        = gui
CATEGORY    = System
ICON        = icon.png
DESCRIPTION = Disk Management: volumes and partitions - new, format, delete, mount
AUTHOR      = Banana OS
K           = ../../gui
# the desktop's own Disk Management and drawing code, compiled as they are (../kport);
# its changes are the diskmgr command's (dpcmd.c)
SRCS        = main.c diskmgr.c dpcmd.c ../kport/kport.c $(K)/gfx.c $(K)/kbnav.c $(K)/ctxmenu.c \
              $(K)/font8x8.c $(K)/i18n.c $(K)/lang_fr.c $(K)/lang_de.c $(K)/lang_it.c $(K)/lang_rm.c
CFLAGS      = -DBANANA_USER_WORKER -I. -I../kport -I$(K) -I../../kernel -I../../drivers -I../../gpu -I../../fs -Wno-unused-function

include ../app.mk
