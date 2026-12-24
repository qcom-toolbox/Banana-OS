/* SPDX-License-Identifier: BSD-2-Clause */
/* The CPU_ macros without mlibc's functions behind them, which the SDK's
 * library has not (the sets are the same): ports/mlibc/either/README.md */
#ifndef BANANA_EITHER_CPU_SET_H
#define BANANA_EITHER_CPU_SET_H
#include_next <bits/linux/cpu_set.h>
#undef CPU_ALLOC_SIZE
#undef CPU_ALLOC
#undef CPU_ZERO_S
#undef CPU_SET_S
#undef CPU_CLR_S
#undef CPU_ISSET_S
#undef CPU_COUNT_S
#define __EITHER_CPU_BITS (8 * sizeof(__cpu_mask))
#define __EITHER_CPU_IN(cpu, size) ((size_t)(cpu) < 8 * (size_t)(size))
#define __EITHER_CPU_WORD(cpu, set) ((set)->__bits[(size_t)(cpu) / __EITHER_CPU_BITS])
#define __EITHER_CPU_BIT(cpu) ((__cpu_mask)1 << ((size_t)(cpu) % __EITHER_CPU_BITS))
#define CPU_ALLOC_SIZE(n) (((size_t)(n) + __EITHER_CPU_BITS - 1) / __EITHER_CPU_BITS * sizeof(__cpu_mask))
#define CPU_ALLOC(n) ((cpu_set_t*)calloc(1, CPU_ALLOC_SIZE(n)))
#define CPU_ZERO_S(size, set) ((void)__builtin_memset((set), 0, (size)))
#define CPU_SET_S(cpu, size, set) ((void)(__EITHER_CPU_IN(cpu, size) && (__EITHER_CPU_WORD(cpu, set) |= __EITHER_CPU_BIT(cpu))))
#define CPU_CLR_S(cpu, size, set) ((void)(__EITHER_CPU_IN(cpu, size) && (__EITHER_CPU_WORD(cpu, set) &= ~__EITHER_CPU_BIT(cpu))))
#define CPU_ISSET_S(cpu, size, set) (__EITHER_CPU_IN(cpu, size) && (__EITHER_CPU_WORD(cpu, set) & __EITHER_CPU_BIT(cpu)) != 0)
#define CPU_COUNT_S(size, set) __either_cpu_count((size), (set))
static inline int __either_cpu_count(size_t __size, const cpu_set_t* __set) {
    int __n = 0;
    for (size_t __i = 0; __i < __size / sizeof(__cpu_mask); __i++) __n += __builtin_popcountl((unsigned long)__set->__bits[__i]);
    return __n;
}
#endif
