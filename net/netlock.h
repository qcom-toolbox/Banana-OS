/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NETLOCK_H
#define NETLOCK_H

#include "types.h"

/*
 * The network stack's lock. The stack (net/, kernel/usock.c) was the boot
 * core's alone and is not reentrant (static buffers, tables changed in
 * place); now a socket call on another core may run it there, under this
 * lock. Every way in takes it: the public functions (NET_GUARD), net_rx
 * (USB and Wi-Fi drivers' own tasks) and net_poll (netd).
 *
 * - Recursive: the stack's functions call each other.
 * - Dropped whole where the stack sleeps or gives way (net_wait,
 *   NET_YIELD, a socket's wait): the boot core's kernel tasks switch only
 *   there, so none holds it across a switch. Code already expected the
 *   world to change across those points (other tasks ran there before).
 * - The boot core waits for it (interrupts as they were: it still answers
 *   other cores' requests). Another core never waits: it runs with
 *   interrupts off, so net_trylock, and if the lock is taken the call goes
 *   to the boot core as before. Code holding it on another core waits for
 *   nothing.
 * - Network cards are the boot core's: a frame sent on another core is
 *   queued, and netd hands it to the card (net.c eth_send).
 */
void net_lock(void);
int  net_trylock(void);            /* 1: taken (or already this thread's) */
void net_unlock(void);
int  net_lock_drop(void);          /* lets it go wholly if this thread has it: the depth, for... */
void net_lock_take(int depth);     /* ... taking it back (0: nothing) */
void net_lock_stats(uint64_t* waits0, uint64_t* busy, uint64_t* yields);   /* the boot core waited / another core went home / the boot core gave way to a holder there */

static inline void net_guard_end(int* x) { (void)x; net_unlock(); }
#define NET_GUARD int net_guard_ __attribute__((cleanup(net_guard_end), unused)) = (net_lock(), 0)
/* the boot core's task gives way (a long upload or download), the lock let go meanwhile */
#define NET_YIELD() do { int d_ = net_lock_drop(); task_maybe_yield(); net_lock_take(d_); } while (0)

#endif
