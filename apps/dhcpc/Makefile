# SPDX-License-Identifier: GPL-3.0-or-later
APP         = dhcpc
TITLE       = DHCP client
VERSION     = 1.0
TYPE        = console
DESCRIPTION = Gets the network card's address from the DHCP server: a service of init's (service dhcpc)
AUTHOR      = Banana OS
CATEGORY    = System
# (net/dhcp.c: the client itself, which the 32-bit kernel has in it)
SRCS        = main.c sock.c ../../net/dhcp.c
CFLAGS      = -DBANANA_USER_WORKER -I. -I../../net -I../../kernel -I../../drivers

include ../../sdk/banana.mk
