/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HWPROC_H
#define HWPROC_H

/* the text of /proc/block, sensors, boottime (64-bit) */
void hwproc_block(char* out, int cap);
void hwproc_sensors(char* out, int cap);
void hwproc_boottime(char* out, int cap);

#endif
