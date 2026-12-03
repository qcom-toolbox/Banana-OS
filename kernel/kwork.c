/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "kwork.h"
#include "smp.h"
#include "task.h"

/* The job under way, in one place (never on a stack: a core may look at it
 * after the caller returned). A core enters (g_in), sees the job on, takes
 * items by g_next until there are none; the caller, its items done, turns
 * it off and waits until no core is inside before the next one starts. */
static volatile int g_busy;
static void (*volatile g_fn)(void*, int);
static void* volatile g_arg;
static volatile int g_n, g_next, g_done, g_on, g_in;
static uint64_t g_jobs, g_here, g_away;

int kwork_pending(void) {
    return __atomic_load_n(&g_on, __ATOMIC_ACQUIRE) && g_next < g_n;
}

static int take_items(void) {
    int ran = 0;
    for (;;) {
        int i = __atomic_fetch_add(&g_next, 1, __ATOMIC_ACQ_REL);
        if (i >= g_n) break;
        g_fn(g_arg, i);
        __atomic_fetch_add(&g_done, 1, __ATOMIC_ACQ_REL);
        ran++;
    }
    return ran;
}

int kwork_run(void) {
    if (!__atomic_load_n(&g_on, __ATOMIC_ACQUIRE)) return 0;
    __atomic_fetch_add(&g_in, 1, __ATOMIC_SEQ_CST);
    int ran = 0;
    if (__atomic_load_n(&g_on, __ATOMIC_SEQ_CST)) ran = take_items();
    if (ran) __atomic_fetch_add(&g_away, (uint64_t)ran, __ATOMIC_RELAXED);
    __atomic_fetch_sub(&g_in, 1, __ATOMIC_SEQ_CST);
    return ran > 0;
}

int kwork_for(void (*fn)(void* arg, int i), void* arg, int n) {
    if (n <= 0) return 0;
    if (cpu_count() < 2 || __sync_lock_test_and_set(&g_busy, 1)) {
        for (int i = 0; i < n; i++) fn(arg, i);
        return 0;
    }
    g_fn = fn;
    g_arg = arg;
    g_n = n;
    g_next = 0;
    g_done = 0;
    __atomic_store_n(&g_on, 1, __ATOMIC_SEQ_CST);
    task_kick_idle(n - 1);                         /* (the caller takes items too) */
    int mine = take_items();
    while (__atomic_load_n(&g_done, __ATOMIC_ACQUIRE) < n) {
        smp_tlb_service();                         /* (a core waiting on this one meanwhile) */
        __asm__ volatile("pause");
    }
    __atomic_store_n(&g_on, 0, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(&g_in, __ATOMIC_SEQ_CST)) __asm__ volatile("pause");
    g_jobs++;
    g_here += (uint64_t)mine;
    __sync_lock_release(&g_busy);
    return n - mine;
}

void kwork_counts(uint64_t* jobs, uint64_t* here, uint64_t* away) {
    *jobs = g_jobs;
    *here = g_here;
    *away = g_away;
}
