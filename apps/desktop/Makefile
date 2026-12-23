# SPDX-License-Identifier: GPL-3.0-or-later
APP         = desktop
TITLE       = Desktop
VERSION     = 1.0
TYPE        = console
CATEGORY    = System
DESCRIPTION = The desktop: the taskbar, the icons, the windows' frames and their order
AUTHOR      = Banana OS
K           = ../../gui
# the desktop (gui/, as it is in the 32-bit kernel) with what it called there
# under it: shim.c (the system, through /dev/screen: kernel/screendev.h),
# ../kport (drawing, fonts, the theme, files), ../files/fsx.c (moving files,
# the Recycle Bin), ../nettray/netshim.c (the network)
SRCS        = main.c shim.c $(K)/gui.c $(K)/appwin.c $(K)/toast.c $(K)/nettray.c $(K)/calpanel.c $(K)/emojipick.c \
              $(K)/startmenu.c $(K)/popuphost.c $(K)/ctxmenu.c $(K)/fileicons.c $(K)/kbnav.c $(K)/progicons.c \
              $(K)/winframe.c $(K)/shortcut.c $(K)/screenshot.c $(K)/gfx.c $(K)/font8x8.c $(K)/i18n.c \
              $(K)/lang_fr.c $(K)/lang_de.c $(K)/lang_it.c $(K)/lang_rm.c ../../kernel/deflate.c \
              ../kport/kport.c ../kport/kfs.c ../files/fsx.c ../nettray/netshim.c
CFLAGS      = -DBANANA_USER_WORKER -DBANANA_DESKTOP -I. -I../kport -I../files -I$(K) -I../../kernel -I../../drivers \
              -I../../gpu -I../../fs -I../../net -I../../shell -I../../web -Wno-unused-function

include ../../sdk/banana.mk
# (the headers it shares with the kernel: what was built with older ones is built again)
$(wildcard $(BUILD)/*/*.o): $(wildcard *.h ../kport/*.h ../files/*.h ../nettray/*.h $(K)/*.h $(addprefix ../../,kernel fs net drivers shell):%=%/*.h) Makefile
