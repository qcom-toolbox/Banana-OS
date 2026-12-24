/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef SPINLOCK_H
#define SPINLOCK_H

#include "types.h"
#ifdef BANANA_USER_WORKER
/* kernel code in a program (net/http.c in apps/repod): a plain spinlock */
typedef struct { volatile int v; } spinlock_t;
#define SPINLOCK_INIT { 0 }
static inline uintptr_t spin_lock_irq(spinlock_t* l) {
    while (__sync_lock_test_and_set(&l->v, 1)) __asm__ volatile("pause");
    return 0;
}
static inline void spin_unlock_irq(spinlock_t* l, uintptr_t f) { (void)f; __sync_lock_release(&l->v); }
static inline void spin_lock(spinlock_t* l) { spin_lock_irq(l); }
static inline void spin_unlock(spinlock_t* l) { spin_unlock_irq(l, 0); }
#else
#include "latency.h"

/*
 * Spinlocks, for the few kernel structures code on other processor cores
 * may touch (kernel/app.c: system calls that run where they are made - the
 * heap, apps' memory and page tables). The rest of the kernel still runs on
 * the boot core only.
 *
 * Rules: hold one only briefly, never across anything that may switch tasks
 * (task_yield, task_sleep_ms, waiting for a device) - another task on the
 * same core would spin for ever. spin_lock_irq also keeps interrupts off
 * while it is held, for structures interrupt handlers use too.
 */

typedef struct { volatile int v; } spinlock_t;
#define SPINLOCK_INIT { 0 }

/* (kernel/lockstat.c: a lock found taken - waited for there, the wait
 * counted for /proc/lockstat; the free path stays one instruction) */
void spin_lock_slow(spinlock_t* l);

static inline void spin_lock(spinlock_t* l) {
    if (__builtin_expect(__sync_lock_test_and_set(&l->v, 1), 0)) spin_lock_slow(l);
}

static inline void spin_unlock(spinlock_t* l) { __sync_lock_release(&l->v); }

static inline uintptr_t spin_lock_irq(spinlock_t* l) {
    uintptr_t f;
    __asm__ volatile("pushf; pop %0; cli" : "=r"(f) :: "memory");
    if (latency_enabled) latency_irq_begin(f);
    spin_lock(l);
    return f;
}

static inline void spin_unlock_irq(spinlock_t* l, uintptr_t flags) {
    spin_unlock(l);
    if (latency_enabled) latency_irq_end(flags);
    if (flags & 0x200) __asm__ volatile("sti" ::: "memory");
}

/*
 * A reader/writer spinlock: any number of readers at once, or one writer.
 * A writer waiting keeps new readers out (writers do not starve); a reader
 * never takes it twice (it would wait for a writer that waits for it).
 * v: readers holding it, or -1 a writer. Interrupts off while held, as
 * spin_lock_irq.
 */
typedef struct { volatile int v; volatile int wwait; } rwspin_t;
#define RWSPIN_INIT { 0, 0 }

static inline uintptr_t rw_read_lock_irq(rwspin_t* l) {
    uintptr_t f;
    __asm__ volatile("pushf; pop %0; cli" : "=r"(f) :: "memory");
    if (latency_enabled) latency_irq_begin(f);
    for (;;) {
        int v = l->v;
        if (v >= 0 && !l->wwait && __sync_bool_compare_and_swap(&l->v, v, v + 1)) break;
        __asm__ volatile("pause");
    }
    return f;
}

static inline void rw_read_unlock_irq(rwspin_t* l, uintptr_t flags) {
    __sync_fetch_and_sub(&l->v, 1);
    if (latency_enabled) latency_irq_end(flags);
    if (flags & 0x200) __asm__ volatile("sti" ::: "memory");
}

static inline uintptr_t rw_write_lock_irq(rwspin_t* l) {
    uintptr_t f;
    __asm__ volatile("pushf; pop %0; cli" : "=r"(f) :: "memory");
    if (latency_enabled) latency_irq_begin(f);
    if (!__sync_bool_compare_and_swap(&l->v, 0, -1)) {
        __sync_fetch_and_add(&l->wwait, 1);
        while (!__sync_bool_compare_and_swap(&l->v, 0, -1)) __asm__ volatile("pause");
        __sync_fetch_and_sub(&l->wwait, 1);
    }
    return f;
}

static inline void rw_write_unlock_irq(rwspin_t* l, uintptr_t flags) {
    __sync_lock_release(&l->v);                        /* (-1 -> 0) */
    if (latency_enabled) latency_irq_end(flags);
    if (flags & 0x200) __asm__ volatile("sti" ::: "memory");
}

#endif
#endif
