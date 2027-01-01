/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef SIGQ_H
#define SIGQ_H

#include "types.h"

/*
 * What comes with a signal (64-bit): who sent it and why, and a number of the
 * sender's (sigqueue) - siginfo_t. kernel/app.c keeps a bit per signal that is
 * pending; the rest of it is here, one note per signal sent. A real-time signal
 * (32 and up) is taken as often as it was sent, in that order; the others once,
 * however often. And the timers programs make (timer_create, setitimer).
 *
 * proc is a process's number, thread one of its threads (0 the first), or -1:
 * any of them. The notes may be taken on any core, the timers are the boot
 * core's.
 */

#define SIGQ_MOST 256              /* notes one process may have waiting (sysconf: SIGQUEUE_MAX) */

typedef struct {
    int      sig, code;            /* SI_*, CLD_* (Linux's numbers) */
    int      pid;
    uint32_t uid;
    int      status;               /* a child's; a timer's number (SI_TIMER) */
    uint64_t value;
} sigq_info_t;

#define SIGQ_USER    0
#define SIGQ_QUEUE (-1)
#define SIGQ_TIMER (-2)
#define SIGQ_MESGQ (-3)
#define SIGQ_TKILL (-6)

/* 0; 1: one like it (below 32) is there already, and stays; -11: no room */
int  sigq_add(int proc, int thread, const sigq_info_t* i);
/* the oldest note of sig: how many are left of it, or -1: there was none */
int  sigq_take(int proc, int thread, int sig, sigq_info_t* out);
void sigq_forget(int proc, int sig);           /* sig 0: all of the process's */
int  sigq_count(void);                         /* (tests) */

/* ── timers ── */
#define KTIMER_MOST 256            /* one process's (sysconf: TIMER_MAX) */
#define KTIMER_REAL 0              /* the time of day */
#define KTIMER_MONO 1              /* since the system started */
#define KTIMER_CPU  2              /* what the process has used of the processors */
#define KTIMER_SIGNAL 1
#define KTIMER_NONE   2
#define KTIMER_THREAD 3            /* (the C library's thread waits for it: ktimer_wait) */
/* the timer's number, from 1; -11, -12, -22. how | KTIMER_OWN: its value is that number */
#define KTIMER_OWN 0x100
int  ktimer_new(int proc, int clock, int how, int thread, int sig, uint64_t value);
/* at value ns from now (or on the clock, abs), then every so many ns; value 0:
 * not at all. left, every_was: what there was before (may be NULL) */
int  ktimer_set(int proc, int id, int abs, uint64_t value, uint64_t every, uint64_t* left, uint64_t* every_was);
int  ktimer_get(int proc, int id, uint64_t* left, uint64_t* every);
int  ktimer_overrun(int proc, int id);         /* the times it was up while its last signal was still on its way */
int  ktimer_delete(int proc, int id);
int  ktimer_wait(int proc, int id);            /* -11: not up yet; how often it was, since last asked; -22: gone */
void ktimer_taken(int proc, int id);           /* its signal was taken */
void ktimer_drop(int proc);                    /* the process ended, or runs another program */
/* those that are up: fire is told of a signal to send. ns until the next (~0: none) */
uint64_t ktimer_run(void (*fire)(int proc, int thread, const sigq_info_t* i), uint64_t (*cpu_ns)(int proc));
void ktimer_cpu_clock(uint64_t (*cpu_ns)(int proc));

#endif
