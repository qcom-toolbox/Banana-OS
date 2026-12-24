# SPDX-License-Identifier: GPL-3.0-or-later
APP         = webhost
TITLE       = Web engine's broker
VERSION     = 1.0
TYPE        = console
DESCRIPTION = The browser's tabs and the apps' web views, their cookies, downloads and rights: a service of init's (service webhost), a process for each user
AUTHOR      = Banana OS
CATEGORY    = System
# (what the 32-bit kernel has in it)
W           = ../../web
SRCS        = main.c sys.c fetch.c image.c ../kport/klib.c ../kport/kfs.c ../kport/knet.c ../../net/url.c \
              $(addprefix $(W)/,browser.c webview.c media.c remote_page.c web_policy.c browser_test.c)
CFLAGS      = -DBANANA_USER_WORKER -DBANANA_WEBHOST -I. -I$(W) -I../../net -I../../kernel -I../../drivers -I../../gpu -I../../fs -I../../gui \
              -Wno-misleading-indentation

include ../app.mk
