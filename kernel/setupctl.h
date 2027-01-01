/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef SETUPCTL_H
#define SETUPCTL_H
#include "types.h"
#include "textbuf.h"

/* /proc/setup: the system written to a disk, as install, update, repair and
 * checkmedium (apps/setup) do it. Orders, one a write:
 *   scan [FILE]           look for the disks, and for the image to copy: the
 *                         CD, the USB stick, or FILE
 *   compare               is the installed system the same as the image?
 *   install DISK PROFILE  erase DISK (its number in the list), copy the system
 *   update DISK|self      its system replaced, its files kept
 *   repair DISK           its built-in apps installed again at its next start
 *   check                 the CD or stick read back against its checksums
 * Root's, except on the live system, where who sits at the computer may look
 * and install. compare, install, update and check go on after the write; the
 * file says how far (state), then the result:
 *   live L installed I build B
 *   state RUNNING RAN JOB RESULT DONE TOTAL      (2 KB blocks; RESULT: FSDISK_*, or the
 *                                                 job's own number)
 *   apps 1                                       (RUNNING, at the last part: the apps are copied to the disk)
 *   why TEXT
 *   timing IMAGE WRITTEN TOTAL READ DISK FILES APPS   (bytes, then ms)
 *   grows G layout N
 *   profile N<tab>NAME<tab>APPS
 *   source<tab>WHERE<tab>BUILD
 *   room BYTES                                   (the biggest image the installed boot area takes, once scanned)
 *   disk N HOLDS MB<tab>WHERE<tab>MODEL          (HOLDS: 0 no Banana OS, 1 it
 *   self - 1 MB<tab>WHERE<tab>MODEL               does, 2 files unreadable) */
int setupctl_write(const char* order);
void setupctl_text(textbuf_t* tb);
int setupctl_running(void);
#endif
