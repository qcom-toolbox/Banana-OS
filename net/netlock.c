/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "netlock.h"
#include "task.h"
#include "smp.h"
#include "timer.h"

static volatile int g_v;                 /* 1: taken */
static volatile int g_owner = -1;        /* who: a task id (cores' own numbers past them) */
static int g_depth;
static volatile int g_owner_cpu = -1;
static volatile uint64_t g_waits0, g_busy, g_yields;

static int me(void) {
    int p = task_current_pid();
    return p >= 0 ? p : TASK_MAX + cpu_id();
}

void net_lock(void) {
    int m = me();
    if (g_owner == m) { g_depth++; return; }     /* (only m sets it to m) */
    if (__sync_lock_test_and_set(&g_v, 1)) {
        __sync_fetch_and_add(&g_waits0, 1);
        do {
            while (g_v) {
                /* held by another of the boot core's tasks, which gave way
                 * holding it (a driver waiting in its poll?): let it run */
                if (g_owner_cpu == 0 && cpu_id() == 0) { g_yields++; task_yield(); }
                else __asm__ volatile("pause");
            }
        } while (__sync_lock_test_and_set(&g_v, 1));
    }
    g_owner = m;
    g_owner_cpu = cpu_id();
    g_depth = 1;
}

/* another core waits this long for the lock before the call goes to the
 * boot core (bounded: it never waits for something the boot core must do
 * first - interrupts are off there) */
#define TRY_US 20

int net_trylock(void) {
    int m = me();
    if (g_owner == m) { g_depth++; return 1; }
    if (__sync_lock_test_and_set(&g_v, 1)) {
        uint64_t end = timer_counter_near() + TRY_US * 1000ull;      /* (nanoseconds, any core) */
        for (;;) {
            while (g_v && timer_counter_near() < end) __asm__ volatile("pause");
            if (!__sync_lock_test_and_set(&g_v, 1)) break;
            if (timer_counter_near() >= end) { __sync_fetch_and_add(&g_busy, 1); return 0; }
        }
    }
    g_owner = m;
    g_owner_cpu = cpu_id();
    g_depth = 1;
    return 1;
}

void net_unlock(void) {
    if (--g_depth > 0) return;
    g_owner = -1;
    __sync_lock_release(&g_v);
}

int net_lock_drop(void) {
    if (g_owner != me()) return 0;
    int d = g_depth;
    g_depth = 0;
    g_owner = -1;
    __sync_lock_release(&g_v);
    return d;
}

void net_lock_take(int depth) {
    if (depth <= 0) return;
    net_lock();
    g_depth = depth;
}

void net_lock_stats(uint64_t* waits0, uint64_t* busy, uint64_t* yields) { *waits0 = g_waits0; *busy = g_busy; *yields = g_yields; }
