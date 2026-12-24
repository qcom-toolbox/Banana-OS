/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
static inline void task_sleep_ms(unsigned ms) { (void)ms; }
static inline void task_yield(void) {}
__attribute__((weak)) unsigned long long stub_op_time;      /* (one, whoever includes this) */
static inline uint64_t* task_op_time(void) { return (uint64_t*)&stub_op_time; }
