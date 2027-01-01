/* SPDX-License-Identifier: GPL-3.0-or-later */
/* what comes with a signal, and the programs' timers: sigq.h */
#include "sigq.h"
#include "kheap.h"
#include "kstring.h"
#include "rtc.h"
#include "spinlock.h"
#include "timer.h"

#ifdef __x86_64__

#define NOTES 2048
typedef struct { sigq_info_t i; int proc, thread; int16_t next; } note_t;    /* (next: its place + 1) */
static note_t   g_notes[NOTES];
static int16_t  g_first, g_last, g_free;            /* (the used ones: oldest first) */
static int      g_made, g_used;
static spinlock_t g_lock;

int sigq_add(int proc, int thread, const sigq_info_t* i) {
    uintptr_t fl = spin_lock_irq(&g_lock);
    int rc = 0, mine = 0;
    for (int at = g_first; at; at = g_notes[at - 1].next) {
        const note_t* n = &g_notes[at - 1];
        if (n->proc != proc) continue;
        mine++;
        if (i->sig < 32 && n->i.sig == i->sig && n->thread == thread) { rc = 1; break; }
    }
    int at = 0;
    if (!rc && mine < SIGQ_MOST) {
        if (g_free) { at = g_free; g_free = g_notes[at - 1].next; }
        else if (g_made < NOTES) at = ++g_made;
    }
    if (at) {
        note_t* n = &g_notes[at - 1];
        n->i = *i;
        n->proc = proc;
        n->thread = thread;
        n->next = 0;
        if (g_last) g_notes[g_last - 1].next = (int16_t)at; else g_first = (int16_t)at;
        g_last = (int16_t)at;
        g_used++;
    } else if (!rc) rc = -11;
    spin_unlock_irq(&g_lock, fl);
    return rc;
}

/* the note at place at, after before, out of the list (the lock is held) */
static void unlink_note(int at, int before) {
    note_t* n = &g_notes[at - 1];
    if (before) g_notes[before - 1].next = n->next; else g_first = n->next;
    if (g_last == at) g_last = (int16_t)before;
    n->next = g_free;
    g_free = (int16_t)at;
    g_used--;
}

int sigq_take(int proc, int thread, int sig, sigq_info_t* out) {
    uintptr_t fl = spin_lock_irq(&g_lock);
    int left = -1, found = 0, before = 0;
    for (int at = g_first, prev = 0; at; prev = at, at = g_notes[at - 1].next) {
        const note_t* n = &g_notes[at - 1];
        if (n->proc != proc || n->thread != thread || n->i.sig != sig) continue;
        left++;
        if (!found) { found = at; before = prev; }
    }
    if (found) {
        *out = g_notes[found - 1].i;
        unlink_note(found, before);
    }
    spin_unlock_irq(&g_lock, fl);
    return left;
}

void sigq_forget(int proc, int sig) {
    int timers[16], n = 0;
    do {
        n = 0;
        uintptr_t fl = spin_lock_irq(&g_lock);
        for (int at = g_first, prev = 0; at && n < 16; ) {
            note_t* t = &g_notes[at - 1];
            int next = t->next;
            if (t->proc != proc || (sig && t->i.sig != sig)) { prev = at; at = next; continue; }
            if (t->i.code == SIGQ_TIMER) timers[n++] = t->i.status;
            unlink_note(at, prev);
            at = next;
        }
        spin_unlock_irq(&g_lock, fl);
        for (int i = 0; i < n; i++) ktimer_taken(proc, timers[i]);
    } while (n == 16);
}

int sigq_count(void) { return g_used; }

/* ── timers ── */

#define ALL_TIMERS 4096
typedef struct ktimer {
    struct ktimer* next;
    int      proc, id, how, thread, sig;
    uint8_t  clock, real, armed, sent;              /* real: due is a time of day; sent: its signal is on its way */
    uint64_t value, due, every;
    uint32_t over, over_last, ups;
} ktimer_t;
static ktimer_t* g_timers;
static int g_ntimers;
static spinlock_t g_tlock;                          /* (a signal is taken on any core: ktimer_taken) */
static uint64_t (*g_cpu)(int proc);
void ktimer_cpu_clock(uint64_t (*cpu_ns)(int proc)) { g_cpu = cpu_ns; }

static uint64_t clock_of(const ktimer_t* t) {
    return t->clock == KTIMER_CPU ? (g_cpu ? g_cpu(t->proc) : 0) : t->real ? rtc_now_utc_ns_near() : timer_counter_near();
}

/* (the lock is held here and in all that follow, but for the calls themselves) */
static ktimer_t* timer_of(int proc, int id) {
    for (ktimer_t* t = g_timers; t; t = t->next) if (t->proc == proc && t->id == id) return t;
    return NULL;
}

int ktimer_new(int proc, int clock, int how, int thread, int sig, uint64_t value) {
    int own = how & KTIMER_OWN;
    how &= ~KTIMER_OWN;
    if (clock < 0 || clock > KTIMER_CPU || how < KTIMER_SIGNAL || how > KTIMER_THREAD) return -22;
    if (how == KTIMER_SIGNAL && (sig < 1 || sig > 64)) return -22;
    ktimer_t* t = (ktimer_t*)kzalloc(sizeof(*t));
    if (!t) return -11;
    uintptr_t fl = spin_lock_irq(&g_tlock);
    int mine = 0, id = 1;
    for (ktimer_t* o = g_timers; o; o = o->next) mine += o->proc == proc;
    if (mine >= KTIMER_MOST || g_ntimers >= ALL_TIMERS) {
        spin_unlock_irq(&g_tlock, fl);
        kfree(t);
        return -11;
    }
    while (timer_of(proc, id)) id++;
    t->proc = proc;
    t->id = id;
    t->clock = (uint8_t)clock;
    t->how = how;
    t->thread = thread;
    t->sig = sig;
    t->value = own ? (uint64_t)id : value;
    t->next = g_timers;
    g_timers = t;
    g_ntimers++;
    spin_unlock_irq(&g_tlock, fl);
    return id;
}

static uint64_t left_of(const ktimer_t* t) {
    if (!t->armed) return 0;
    uint64_t now = clock_of(t);
    if (now < t->due) return t->due - now;
    return t->every ? t->every - (now - t->due) % t->every : 1;     /* (up, and not told yet) */
}

int ktimer_get(int proc, int id, uint64_t* left, uint64_t* every) {
    uintptr_t fl = spin_lock_irq(&g_tlock);
    const ktimer_t* t = timer_of(proc, id);
    if (t && left) *left = left_of(t);
    if (t && every) *every = t->every;
    spin_unlock_irq(&g_tlock, fl);
    return t ? 0 : -22;
}

int ktimer_set(int proc, int id, int abs, uint64_t value, uint64_t every, uint64_t* left, uint64_t* every_was) {
    uintptr_t fl = spin_lock_irq(&g_tlock);
    ktimer_t* t = timer_of(proc, id);
    if (t) {
        if (left) *left = left_of(t);
        if (every_was) *every_was = t->every;
        t->over = t->ups = 0;
        t->every = every;
        t->real = abs && t->clock == KTIMER_REAL;   /* (a time of day: moved with the clock; so long from now: not) */
        t->due = value;
        if (!abs) {
            t->due += clock_of(t);
            if (t->due < value) t->due = ~0ull;
        }
        t->armed = value != 0;
    }
    spin_unlock_irq(&g_tlock, fl);
    return t ? 0 : -22;
}

int ktimer_overrun(int proc, int id) {
    uintptr_t fl = spin_lock_irq(&g_tlock);
    const ktimer_t* t = timer_of(proc, id);
    int n = t ? (int)(t->over_last > 0x7FFFFFFFu ? 0x7FFFFFFFu : t->over_last) : -22;
    spin_unlock_irq(&g_tlock, fl);
    return n;
}

/* a timer of proc's (id 0: any) out of the list, and freed: 0 if there is none */
static int timer_gone(int proc, int id) {
    ktimer_t* t = NULL;
    uintptr_t fl = spin_lock_irq(&g_tlock);
    for (ktimer_t** at = &g_timers; *at; at = &(*at)->next) {
        if ((*at)->proc != proc || (id && (*at)->id != id)) continue;
        t = *at;
        *at = t->next;
        g_ntimers--;
        break;
    }
    spin_unlock_irq(&g_tlock, fl);
    kfree(t);
    return t != NULL;
}

int ktimer_delete(int proc, int id) { return id > 0 && timer_gone(proc, id) ? 0 : -22; }

void ktimer_drop(int proc) { while (timer_gone(proc, 0)) {} }

int ktimer_wait(int proc, int id) {
    uintptr_t fl = spin_lock_irq(&g_tlock);
    ktimer_t* t = timer_of(proc, id);
    int n = !t ? -22 : !t->ups ? -11 : (int)(t->ups > 0x7FFFFFFFu ? 0x7FFFFFFFu : t->ups);
    if (n > 0) {
        t->over_last = t->ups - 1;
        t->ups = 0;
    }
    spin_unlock_irq(&g_tlock, fl);
    return n;
}

void ktimer_taken(int proc, int id) {
    uintptr_t fl = spin_lock_irq(&g_tlock);
    ktimer_t* t = timer_of(proc, id);
    if (t) {
        t->over_last = t->over;
        t->over = 0;
        t->sent = 0;
    }
    spin_unlock_irq(&g_tlock, fl);
}

/* t, if it is up: 1 if a signal is to be sent for it */
static int timer_look(ktimer_t* t, uint64_t now) {
    if (now < t->due) return 0;
    uint64_t n = 1;
    if (t->every) { n += (now - t->due) / t->every; t->due += n * t->every; }
    else t->armed = 0;
    uint32_t k = n > 0x7FFFFFFFull ? 0x7FFFFFFFu : (uint32_t)n;
    if (t->how == KTIMER_THREAD) t->ups += k;
    if (t->how != KTIMER_SIGNAL) return 0;
    if (t->sent) { t->over += k; return 0; }
    t->sent = 1;
    t->over = k - 1;
    return 1;
}

uint64_t ktimer_run(void (*fire)(int proc, int thread, const sigq_info_t* i), uint64_t (*cpu_ns)(int proc)) {
    g_cpu = cpu_ns;
    for (;;) {
        uint64_t next = ~0ull;
        sigq_info_t i;
        int proc = 0, thread = 0, send = 0;
        uintptr_t fl = spin_lock_irq(&g_tlock);
        for (ktimer_t* t = g_timers; t && !send; t = t->next) {
            if (!t->armed) continue;
            uint64_t now = clock_of(t);
            send = timer_look(t, now);
            i = (sigq_info_t){ t->sig, SIGQ_TIMER, 0, 0, t->id, t->value };
            proc = t->proc;
            thread = t->thread;
            if (!t->armed) continue;
            /* (what the processors do for it, and a clock someone sets: looked at now and then) */
            uint64_t in = t->due - now;
            if (t->clock == KTIMER_CPU && in > 10000000ull) in = in / 8 > 10000000ull ? in / 8 : 10000000ull;
            if (t->real && in > 1000000000ull) in = 1000000000ull;
            if (in < next) next = in;
        }
        spin_unlock_irq(&g_tlock, fl);
        if (!send) return next;
        fire(proc, thread, &i);                     /* (then the rest: this one's signal is on its way now) */
    }
}
#endif
