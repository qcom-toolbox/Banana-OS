/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The kernel's lock slow paths for host tests (one thread, no other cores):
 * kernel/lockstat.c spin_lock_slow and net/netlock.c, which need the
 * scheduler and per-core data. A spinlock found taken here is a bug in the
 * code under test (it would wait for itself), so the test stops. */
#include <stdio.h>
#include <stdlib.h>

typedef struct { volatile int v; } spinlock_t;   /* (kernel/spinlock.h) */

void spin_lock_slow(spinlock_t* l) {
    (void)l;
    fprintf(stderr, "host_locks: a spinlock taken twice (it would wait for ever)\n");
    abort();
}

/* the network stack's lock: recursive, so only a depth */
static int net_depth;
void net_lock(void) { net_depth++; }
int  net_trylock(void) { net_depth++; return 1; }
void net_unlock(void) {
    if (net_depth <= 0) { fprintf(stderr, "host_locks: net_unlock without net_lock\n"); abort(); }
    net_depth--;
}
int  net_lock_drop(void) { int d = net_depth; net_depth = 0; return d; }
void net_lock_take(int depth) { net_depth += depth; }
