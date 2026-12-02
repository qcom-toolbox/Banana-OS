/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
static inline int cpu_id(void) { return 0; }
static inline int cpu_count(void) { return 1; }
#define SMP_MAX_CPUS 4
