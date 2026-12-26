/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef TIMER_H
#define TIMER_H

#include "types.h"

void     timer_init(void);          /* PIT channel 0 at 1 kHz, driven by IRQ0 */
void     timer_check_tick(int force); /* after sti: the HPET drives IRQ0 if the PIT does not tick */
void     timer_s3_resume(uint64_t before_ns); /* rearm PIT; monotonic time excludes sleep */
uint32_t timer_ticks(void);         /* 100 Hz ticks since init (10 ms each) */
uint32_t timer_ms_exact(void);      /* the clock read now, rounded up (where a wait begins) */
/* 1 once a wait that began with timer_ms_exact() and ends at end is over:
 * timer_ms() first (no clock read), then the clock itself - the tick's ms
 * can be a little ahead of it, and a 1 ms wait then ended early */
int      timer_passed(uint32_t end);
uint32_t timer_ms(void);            /* milliseconds since init, excluding time in S3 */
uint64_t timer_counter(void);       /* shared monotonic nanoseconds, including on other cores */
/* the same without a clock read (which exits to the hypervisor in a VM), up to
 * some us behind; never goes back, on any core. Programs' clocks, files' dates */
uint64_t timer_counter_near(void);
/* the time stamp counter's cycles in a millisecond (0: not known yet) */
uint64_t timer_tsc_per_ms(void);
uint64_t timer_counter_per_ms(void);/* 1000000: counter units per millisecond */
const char* timer_clock_source(void);
int timer_has_hardware_clock(void);
uint32_t timer_irq_count(void);     /* timer interrupts so far: do they arrive? */
void     timer_poll(void);          /* kept for callers; a no-op under IRQs */
void     timer_sleep_ms(uint32_t ms);

/* Halts the CPU until the next interrupt (at most ~1 ms away). Used by
 * every idle wait loop instead of spinning, so an idle Banana OS no
 * longer pins its host CPU core at 100%. */
void     timer_idle(void);

#endif
