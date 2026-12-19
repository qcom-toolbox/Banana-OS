/* SPDX-License-Identifier: GPL-3.0-or-later */
/* net/netlock.h for tools/test_tcp.py: one thread, no lock */
#ifndef NETLOCK_H
#define NETLOCK_H
static inline void net_lock(void) {}
static inline int  net_trylock(void) { return 1; }
static inline void net_unlock(void) {}
static inline int  net_lock_drop(void) { return 0; }
static inline void net_lock_take(int depth) { (void)depth; }
#define NET_GUARD do {} while (0)
#define NET_YIELD() do {} while (0)
#endif
