/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LIBJS_CPU_H
#define LIBJS_CPU_H
#include "types.h"
/* Ladybird LibJS is built as upstream ships it, for x86-64-v2 processors
 * (about 2009 on): its generated interpreter uses SSE4.1/4.2 and POPCNT
 * directly. Older processors keep the legacy renderer. */
static inline int libjs_cpu_ok(void) {
#ifdef __x86_64__
    uint32_t a,b,c,d;
    __asm__ volatile("cpuid":"=a"(a),"=b"(b),"=c"(c),"=d"(d):"a"(1u),"c"(0u));
    /* SSE3, SSSE3, CMPXCHG16B, SSE4.1, SSE4.2, POPCNT */
    uint32_t need=(1u<<0)|(1u<<9)|(1u<<13)|(1u<<19)|(1u<<20)|(1u<<23);
    if((c&need)!=need)return 0;
    __asm__ volatile("cpuid":"=a"(a),"=b"(b),"=c"(c),"=d"(d):"a"(0x80000001u),"c"(0u));
    return (c&1u)!=0;                                   /* LAHF/SAHF in 64-bit mode */
#else
    return 0;
#endif
}
#endif
