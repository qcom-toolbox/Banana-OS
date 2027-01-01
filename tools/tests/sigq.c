/* SPDX-License-Identifier: GPL-3.0-or-later */
/* kernel/sigq.c on the build computer: notes in the order they were sent, and
 * timers on clocks this test turns. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define TYPES_H
#define KHEAP_H
#define KSTRING_H
#define RTC_H
#define SPINLOCK_H
#define TIMER_H
static int g_live;
static void* kzalloc(size_t n) { g_live++; return calloc(1, n); }
static void kfree(void* p) { if (p) g_live--; free(p); }
typedef struct { int held; } spinlock_t;
static uintptr_t spin_lock_irq(spinlock_t* l) { if (l->held) abort(); l->held = 1; return 7; }
static void spin_unlock_irq(spinlock_t* l, uintptr_t f) { if (!l->held || f != 7) abort(); l->held = 0; }
static uint64_t g_mono = 5000000000ull, g_day = 1700000000000000000ull, g_cpu_used;
static uint64_t rtc_now_utc_ns_near(void) { return g_day; }
static uint64_t timer_counter_near(void) { return g_mono; }
#include "../../kernel/sigq.c"

static int bad, checks;
#define CHECK(c) do { checks++; if (!(c)) { bad++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)
#define MS 1000000ull

static sigq_info_t of(int sig, int value) { return (sigq_info_t){ sig, SIGQ_QUEUE, 9, 1000, 0, (uint64_t)value }; }

static void notes(void) {
    sigq_info_t o;
    for (int i = 0; i < 5; i++) { sigq_info_t n = of(40, i), m = of(10, i); CHECK(sigq_add(3, -1, &n) == 0); CHECK(sigq_add(3, -1, &m) == (i ? 1 : 0)); }
    sigq_info_t other = of(40, 99);
    CHECK(sigq_add(4, -1, &other) == 0 && sigq_add(3, 2, &other) == 0);
    CHECK(sigq_take(3, -1, 41, &o) == -1);
    for (int i = 0; i < 5; i++) CHECK(sigq_take(3, -1, 40, &o) == 4 - i && o.value == (uint64_t)i && o.pid == 9);
    CHECK(sigq_take(3, -1, 40, &o) == -1);
    CHECK(sigq_take(3, -1, 10, &o) == 0 && o.value == 0 && sigq_take(3, -1, 10, &o) == -1);
    CHECK(sigq_take(3, 2, 40, &o) == 0 && o.value == 99);
    int n = 0;
    while (sigq_add(4, -1, &other) == 0) n++;
    CHECK(n == SIGQ_MOST - 1);
    CHECK(sigq_add(5, -1, &other) == 0);
    sigq_forget(4, 41);
    CHECK(sigq_count() == SIGQ_MOST + 1);
    sigq_forget(4, 40);
    CHECK(sigq_count() == 1);
    sigq_forget(5, 0);
    CHECK(sigq_count() == 0 && !g_first && !g_last);
    /* at random, against a plain list */
    static struct { int proc, sig, v; } l[NOTES];
    int len = 0, wrong = 0;
    srand(3);
    for (int c = 0; c < 200000 && !wrong; c++) {
        int proc = 1 + rand() % 12, sig = rand() % 2 ? 10 : 34 + rand() % 3;
        if (rand() % 100 < 52) {
            sigq_info_t i = of(sig, c);
            int mine = 0, there = 0, want;
            for (int k = 0; k < len; k++) if (l[k].proc == proc) { mine++; there |= sig == 10 && l[k].sig == 10; }
            want = there ? 1 : mine >= SIGQ_MOST || len >= NOTES ? -11 : 0;
            if (sigq_add(proc, -1, &i) != want) wrong = 1;
            if (!want) { l[len].proc = proc; l[len].sig = sig; l[len++].v = c; }
        } else {
            int at = -1, more = -1;
            for (int k = 0; k < len; k++) if (l[k].proc == proc && l[k].sig == sig) { more++; if (at < 0) at = k; }
            if (sigq_take(proc, -1, sig, &o) != more || (at >= 0 && o.value != (uint64_t)l[at].v)) wrong = 1;
            if (at >= 0) { memmove(l + at, l + at + 1, (size_t)(len - at - 1) * sizeof(l[0])); len--; }
        }
        if (sigq_count() != len) wrong = 1;
    }
    CHECK(!wrong);
    for (int p = 1; p <= 12; p++) sigq_forget(p, 0);
    CHECK(sigq_count() == 0);
}

static int g_fired, g_sig, g_id;
static uint64_t g_value;
static void fire(int proc, int thread, const sigq_info_t* i) {
    g_fired++;
    g_sig = i->sig;
    g_id = i->status;
    g_value = i->value;
    CHECK(i->code == SIGQ_TIMER && sigq_add(proc, thread, i) == 0);
}
static uint64_t cpu(int proc) { return proc == 7 ? g_cpu_used : 0; }
static uint64_t turn(uint64_t ns) { g_mono += ns; g_day += ns; return ktimer_run(fire, cpu); }

static void timers(void) {
    uint64_t left, every;
    sigq_info_t o;
    CHECK(ktimer_new(7, 5, 1, -1, 10, 0) == -22 && ktimer_new(7, 0, 1, -1, 0, 0) == -22 && ktimer_new(7, 0, 9, -1, 10, 0) == -22);
    int a = ktimer_new(7, KTIMER_REAL, KTIMER_SIGNAL, -1, 14, 55), b = ktimer_new(7, KTIMER_MONO, KTIMER_SIGNAL, -1, 40, 56);
    CHECK(a == 1 && b == 2 && turn(0) == ~0ull);
    CHECK(ktimer_set(7, 3, 0, 1, 0, NULL, NULL) == -22 && ktimer_set(8, a, 0, 1, 0, NULL, NULL) == -22);
    CHECK(ktimer_set(7, a, 0, 100 * MS, 0, &left, &every) == 0 && !left && !every);
    CHECK(turn(40 * MS) == 60 * MS && !g_fired && ktimer_get(7, a, &left, &every) == 0 && left == 60 * MS);
    CHECK(turn(60 * MS) == ~0ull && g_fired == 1 && g_sig == 14 && g_id == a && g_value == 55);
    CHECK(ktimer_get(7, a, &left, &every) == 0 && !left);
    CHECK(sigq_take(7, -1, 14, &o) == 0 && o.status == a);
    ktimer_taken(7, a);
    CHECK(ktimer_overrun(7, a) == 0 && ktimer_overrun(7, 9) == -22);
    /* every 10 ms, its signal not taken for 45: one signal, and three more times */
    CHECK(ktimer_set(7, b, 0, 10 * MS, 10 * MS, NULL, NULL) == 0);
    turn(10 * MS);
    CHECK(g_fired == 2);
    turn(10 * MS);
    CHECK(turn(25 * MS) == 5 * MS && g_fired == 2);
    CHECK(sigq_take(7, -1, 40, &o) == 0);
    ktimer_taken(7, b);
    CHECK(ktimer_overrun(7, b) == 3);
    turn(5 * MS);
    CHECK(g_fired == 3);
    sigq_forget(7, 40);                                          /* (SIG_IGN set: what was on its way is dropped) */
    turn(10 * MS);
    CHECK(g_fired == 4 && ktimer_overrun(7, b) == 0);
    sigq_forget(7, 0);
    CHECK(ktimer_set(7, b, 0, 0, 0, &left, &every) == 0 && left == 10 * MS && every == 10 * MS && turn(50 * MS) == ~0ull && g_fired == 4);
    /* a time of day: moved with the clock. So long from now: not */
    CHECK(ktimer_set(7, a, 1, g_day + 5000 * MS, 0, NULL, NULL) == 0 && ktimer_set(7, b, 0, 5000 * MS, 0, NULL, NULL) == 0);
    CHECK(turn(MS) == 1000 * MS);
    g_day += 4999 * MS;
    turn(0);
    CHECK(g_fired == 5 && g_sig == 14);
    turn(4999 * MS);
    CHECK(g_fired == 6 && g_sig == 40);
    sigq_forget(7, 0);
    CHECK(ktimer_set(7, a, 1, 1, 0, NULL, NULL) == 0);           /* (long ago: now) */
    turn(0);
    CHECK(g_fired == 7);
    /* the processors' time */
    int c = ktimer_new(7, KTIMER_CPU, KTIMER_THREAD, -1, 0, 0);
    CHECK(c == 3 && ktimer_set(7, c, 0, 30 * MS, 20 * MS, NULL, NULL) == 0);
    CHECK(turn(1000 * MS) == 10 * MS && ktimer_wait(7, c) == -11);
    g_cpu_used = 75 * MS;
    turn(0);
    CHECK(ktimer_wait(7, c) == 3 && ktimer_wait(7, c) == -11 && ktimer_overrun(7, c) == 2);
    CHECK(ktimer_delete(7, b) == 0 && ktimer_delete(7, b) == -22 && ktimer_wait(7, b) == -22);
    CHECK(ktimer_new(7, 0, 2, -1, 0, 0) == b);
    int n = 0;
    while (ktimer_new(8, 0, 2, -1, 0, 0) > 0) n++;
    CHECK(n == KTIMER_MOST);
    ktimer_drop(8);
    ktimer_drop(7);
    sigq_forget(7, 0);
    CHECK(!g_live && !g_ntimers && !g_timers && !sigq_count());
}

int main(void) {
    notes();
    timers();
    printf("%d checks, %d failed\n", checks, bad);
    return bad != 0;
}
