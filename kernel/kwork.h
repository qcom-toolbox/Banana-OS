/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef KWORK_H
#define KWORK_H

#include "types.h"

/*
 * Kernel work on every core (docs/SMP.md step 5): fn(arg, i) for i in
 * 0..n-1, shared out to the idle cores. The caller runs items as well and
 * returns once every one is done. Only work that touches nothing but its
 * own item may go here - the rest of the kernel is still the boot core's:
 * compressing a page into its own buffer, say. One job at a time; a caller
 * that finds one under way runs its items alone. Returns the items the
 * other cores ran.
 */
int  kwork_for(void (*fn)(void* arg, int i), void* arg, int n);

/* (kernel/task.c, an idle core: items of the job under way; 1 if it ran any) */
int  kwork_run(void);
int  kwork_pending(void);
/* /proc/stat: items run, on the caller's core and on the others, since boot */
void kwork_counts(uint64_t* jobs, uint64_t* here, uint64_t* away);

#endif
