/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LOCKSTAT_H
#define LOCKSTAT_H

#include "types.h"

/* /proc/lockstat: the spinlocks found taken, the most waited-for first
 * (kernel/lockstat.c), counted since boot (lockstat_reset: from now on) */
int  lockstat_print(char* out, int cap);
void lockstat_reset(void);

#endif
