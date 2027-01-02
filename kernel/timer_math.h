/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef TIMER_MATH_H
#define TIMER_MATH_H
#include "types.h"

/* Keep the multiply below 2^64 even after days of uptime. */
static inline uint64_t timer_hpet_ns(uint64_t ticks, uint32_t period_fs) {
    return ticks / 1000000u * period_fs + ticks % 1000000u * period_fs / 1000000u;
}
static inline uint64_t timer_pm_ns(uint64_t ticks) {
    return ticks / 3579545u * 1000000000u + ticks % 3579545u * 1000000000u / 3579545u;
}
static inline uint32_t timer_wrap_delta(uint32_t now, uint32_t before, uint32_t mask) {
    return (now - before) & mask;
}
/* Some hypervisors (QEMU before 9.1) make two reads of a 64-bit one: the low
 * half, then the high half - which may have gone up in between. A time 2^32
 * ticks (43 s) too late was given out then, and as no time ever goes back the
 * system stood still until the clock had caught up. True for a value near
 * enough below the rollover to be such a one: it is read again, by halves. */
static inline int timer_maybe_torn(uint64_t ticks) { return (uint32_t)ticks >= 0xF0000000u; }
void timer_math_tests(void (*report)(const char*, int, const char*));
#endif
