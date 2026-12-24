/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <time.h>
static inline uint64_t rtc_now_utc_ns(void) { struct timespec t; clock_gettime(CLOCK_REALTIME, &t); return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec; }
static inline uint64_t rtc_now_utc_ns_near(void) { return rtc_now_utc_ns(); }
static inline uint32_t rtc_now_utc(void) { return (uint32_t)time(0); }
