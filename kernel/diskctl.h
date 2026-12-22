/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DISKCTL_H
#define DISKCTL_H

#include "textbuf.h"

/* The disks' orders, for diskmgr, mkfs, mount, umount, fsck, swap...
 * (apps/disktools) and Disk Management (apps/diskmgr). What there is to see
 * is in /proc/diskscan, /proc/drives and /proc/zswap.
 *
 * One order a write to /proc/diskctl. Anyone may:
 *   mount DISK N [FOLDER]      partition N; -1: every volume of the drive
 *   unmount DISK N             the same way
 *   unmount-at FOLDER          the volume that holds FOLDER
 *   automount                  drives unmounted or not mounted: tried again
 *   usb-rescan
 * An administrator may (a desktop app's user is asked: kernel/elevate.c):
 *   init DISK mbr|gpt
 *   create DISK GAP SECTORS fat32|exfat [LABEL]     (sectors 0: all of it)
 *   format DISK N fat32|exfat [LABEL]               (0: the whole disk)
 *   delete DISK N
 *   fsck quick|full look|fix
 *   swap on|off|now|disk
 *   drop_caches
 *
 * Read, it is what the last order said: the process that gave it on the
 * first line, then its words. */
int  diskctl_write(const char* order);          /* 0, or -errno */
void diskctl_answer(textbuf_t* tb);

void diskctl_drives(textbuf_t* tb);             /* /proc/drives: the volumes mounted, the drives that are not; for reading */
void diskctl_zswap(textbuf_t* tb);              /* /proc/zswap: "name value" lines */

#endif
