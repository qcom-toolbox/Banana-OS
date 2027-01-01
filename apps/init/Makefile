# SPDX-License-Identifier: GPL-3.0-or-later
APP         = init
TITLE       = init and service
VERSION     = 1.0
TYPE        = console
DESCRIPTION = Process 1: starts and watches the services (sshd, httpd, rdpd, dhcpc, repod, fetchd, webhost, crond, update); service: their state, start and stop
AUTHOR      = Banana OS
CATEGORY    = System
SRCS        = main.c image.c ../repod/files.c ../../kernel/bpk.c ../kport/klib.c
CFLAGS      = -DBANANA_USER_WORKER -I../repod -I../../kernel -I../../fs
DATA        = sshd.svc httpd.svc rdpd.svc dhcpc.svc repod.svc fetchd.svc webhost.svc crond.svc update.svc welcome.html
BIN         = service

# (the first program: it runs whatever became of /lib)
STATIC      = 1

include ../app.mk
