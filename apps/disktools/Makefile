# SPDX-License-Identifier: GPL-3.0-or-later
APP         = disktools
TITLE       = Disks and devices, from the command line
VERSION     = 1.0
TYPE        = console
DESCRIPTION = diskmgr, mkfs, mount, umount, fsck, swap, devmgr: the disks and the devices, seen and changed
AUTHOR      = Banana OS
CATEGORY    = System
# (dpcmd.c and devdata.c: the disks and the devices as the desktop's windows read them)
SRCS        = main.c devices.c ../diskmgr/dpcmd.c ../devmgr/devdata.c
BIN         = diskmgr,diskpart,mkfs.fat,mkfs.vfat,mkfs.exfat,mount,umount,eject,fsck,e2fsck,swap,drop_caches,devmgr,lsdev
CFLAGS      = -DBANANA_USER_WORKER -I. -I../diskmgr -I../devmgr -I../kport -I../../kernel -I../../drivers -I../../fs -I../../gui -I../../gpu -Wno-unused-function

include ../../sdk/banana.mk
