/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef FILESINFO_H
#define FILESINFO_H
#include "types.h"

/* What Files (apps/files, in ring 3) reads, as text (kernel/procfs.c):
 *
 * /proc/volumes - the drives, a line each (sizes in KiB):
 *   root 0 disk TOTAL FREE<TAB>/<TAB>NAME<TAB>FS        the system's
 *   vol MNT usb|disk TOTAL FREE<TAB>POINT<TAB>LABEL<TAB>FS   each one mounted
 * /proc/fsgen - "gen HEX": changes when files or folders are made,
 *   deleted or grow, or a drive is mounted or unmounted
 * /proc/fileclip - the files copied (or cut) on the desktop:
 *   "clip CUT N", then N paths, a line each
 * Each returns the bytes written into out (NUL-ended). */
uint32_t files_volumes_print(char* out, uint32_t cap);
uint32_t files_gen_print(char* out, uint32_t cap);
uint32_t files_clip_print(char* out, uint32_t cap);

#endif
