/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "spinlock.h"
#include "lockstat.h"
#include "io.h"
#include "smp.h"
#include "timer.h"
#include "kstring.h"
#include "idt.h"

/* Lock contention (docs/SMP.md): every time a spinlock is found taken, the
 * wait is timed (TSC) and counted against the lock - its address - with
 * the place that waited longest (the caller of spin_lock, a code address).
 * Only the contended path pays; a free lock costs what it did. Each core
 * has its own table, written with plain stores (it is counted while the
 * lock is held: atomics there lengthened the very waits being measured);
 * /proc/lockstat adds the cores up. */

const char* prof_ksym(uintptr_t ip, uint32_t* off);    /* kernel/prof.c */

#define LS_SLOTS 128
typedef struct {
    uintptr_t lock, site;
    uint64_t  n, cycles, max;
} ls_t;
static ls_t g_ls[SMP_MAX_CPUS][LS_SLOTS];
static uint64_t g_lost[SMP_MAX_CPUS];               /* (a core's table full) */
static volatile uint64_t g_tsc0, g_ns0;

/* A lock is held for moments: one waited for half a minute was left behind
 * by code that ended while holding it, and nothing on this core would ever go
 * on. The system stops and says which one, rather than freeze without a word.
 * (A step of the counter counts as a millisecond at most: a machine that was
 * paused in between did not wait.) */
#define STUCK_MS 30000u
static __attribute__((noinline)) void stuck(spinlock_t* l, uintptr_t site) {
    static char msg[160];
    uint32_t o1 = 0, o2 = 0;
    const char* a = prof_ksym((uintptr_t)l, &o1);
    const char* b = prof_ksym(site, &o2);
    ksnprintf(msg, sizeof msg, "lock %p (%s+0x%x) was never given back - waited for at %p (%s+0x%x)", (void*)l, a ? a : "?", o1,
              (void*)site, b ? b : "?", o2);
    kernel_panic(msg);
}

__attribute__((noinline)) void spin_lock_slow(spinlock_t* l) {
    uint64_t t0 = rdtsc(), last = t0, waited = 0;
    uint32_t n = 0;
    do {
        while (l->v) {
            __asm__ volatile("pause");
            if (++n & 1023) continue;
            uint64_t t = rdtsc(), ms = timer_tsc_per_ms(), d = t - last;
            last = t;
            waited += d < ms ? d : ms;
            if (ms && waited > STUCK_MS * ms) stuck(l, (uintptr_t)__builtin_return_address(0));
        }
    } while (__sync_lock_test_and_set(&l->v, 1));
    uint64_t w = rdtsc() - t0;
    int c = cpu_id();
    if (c < 0 || c >= SMP_MAX_CPUS) return;
    if (!g_tsc0) { g_ns0 = timer_counter(); g_tsc0 = t0; }
    ls_t* t = g_ls[c];
    uintptr_t a = (uintptr_t)l;
    uint32_t h = (uint32_t)((a >> 3) * 2654435761u) % LS_SLOTS;
    for (int k = 0; k < LS_SLOTS; k++, h = (h + 1) % LS_SLOTS) {
        ls_t* s = &t[h];
        if (s->lock != a && s->lock) continue;
        s->lock = a;
        s->n++;
        s->cycles += w;
        if (w > s->max) { s->max = w; s->site = (uintptr_t)__builtin_return_address(0); }
        return;
    }
    g_lost[c]++;
}

void lockstat_reset(void) {
    memset(g_ls, 0, sizeof g_ls);
    memset(g_lost, 0, sizeof g_lost);
}


/* the most waited-for locks first: the address, the place of the longest
 * wait (function+offset), times found taken, total and longest wait */
#define LS_ROWS 32
int lockstat_print(char* out, int cap) {
    static ls_t sum[LS_ROWS * 8];
    int ns = 0;
    uint64_t lost = 0;
    int ncpu = cpu_count();
    for (int c = 0; c < ncpu && c < SMP_MAX_CPUS; c++) {
        lost += g_lost[c];
        for (int i = 0; i < LS_SLOTS; i++) {
            ls_t s = g_ls[c][i];                      /* (a copy: that core may be writing it) */
            if (!s.lock || !s.n) continue;
            int k;
            for (k = 0; k < ns && sum[k].lock != s.lock; k++) {}
            if (k == ns) { if (ns == LS_ROWS * 8) { lost += s.n; continue; } sum[ns++] = (ls_t){ s.lock, s.site, 0, 0, 0 }; }
            sum[k].n += s.n;
            sum[k].cycles += s.cycles;
            if (s.max > sum[k].max) { sum[k].max = s.max; sum[k].site = s.site; }
        }
    }
    uint64_t tsc_per_us = 0;
    if (g_tsc0) {
        uint64_t dt = rdtsc() - g_tsc0, dn = timer_counter() - g_ns0;
        if (dn > 1000000ull) tsc_per_us = dt / (dn / 1000ull);
    }
    if (!tsc_per_us) tsc_per_us = 1000;               /* (nothing waited yet) */
    int o = ksnprintf(out, (size_t)cap, "lock               longest wait at                      contended      wait us     max us\n");
    for (int row = 0; row < LS_ROWS && o < cap - 200; row++) {
        int best = -1;
        for (int i = 0; i < ns; i++)
            if (sum[i].n && (best < 0 || sum[i].cycles > sum[best].cycles)) best = i;
        if (best < 0) break;
        ls_t* s = &sum[best];
        char where[64];
        uint32_t off = 0;
        const char* nm = prof_ksym(s->site, &off);
        if (nm) ksnprintf(where, sizeof where, "%s+0x%x", nm, off);
        else ksnprintf(where, sizeof where, "0x%lx", (unsigned long)s->site);
        o += ksnprintf(out + o, (size_t)(cap - o), "0x%-16lx %-36s %10lu %12lu %10lu\n", (unsigned long)s->lock, where,
                       (unsigned long)s->n, (unsigned long)(s->cycles / tsc_per_us), (unsigned long)(s->max / tsc_per_us));
        s->n = 0;
    }
    if (lost && o < cap - 80) o += ksnprintf(out + o, (size_t)(cap - o), "(%lu waits not counted: a table was full)\n", (unsigned long)lost);
    return o;
}
