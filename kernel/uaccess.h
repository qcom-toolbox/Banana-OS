/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef UACCESS_H
#define UACCESS_H

#include "types.h"
#include "kstring.h"

/*
 * The programs' memory, and the kernel (64-bit). A processor with SMEP
 * (Supervisor Mode Execution Prevention) refuses to run a program's page in
 * ring 0, one with SMAP (... Access Prevention) to read or write one there -
 * unless the AC flag is set. The kernel sets it only where it means to touch
 * a program's memory:
 *
 *     uintptr_t w = user_open();
 *     memcpy(kernel, program, n);
 *     user_close(w);
 *
 * or, the same: user_copy(kernel, program, n). Whether the memory is the
 * program's is not its business: that was checked before.
 *
 * A pointer gone wrong anywhere else - a freed structure, a table entry a
 * program made up - faults instead of quietly reaching what the program put
 * there. An interrupt, a page fault or a system call enters the kernel with
 * the flag off (kernel/isr64.asm), and each task keeps its own
 * (kernel/task_switch64.asm): a copy may wait for a page from the disk.
 * What system calls do about it: kernel/app.c, "the pointers of a call".
 *
 * Opening it also waits for the checks before it: the processor does not run
 * ahead of them into memory they are about to refuse (kernel/spec.h). Without
 * SMAP that is all it does; on the 32-bit kernel, nothing.
 */

#if defined(__x86_64__) && !__STDC_HOSTED__    /* (the host tests compile it too) */

extern uint8_t g_smap;                  /* 1: on (kernel/paging.c) - the assembly reads it too */

#define EFLAGS_AC 0x40000ull

static inline uintptr_t user_open(void) {
    if (!g_smap) { __asm__ volatile("lfence" ::: "memory"); return 0; }
    uintptr_t f;
    __asm__ volatile("pushfq; pop %0; stac; lfence" : "=r"(f) :: "memory", "cc");
    return f & EFLAGS_AC;
}
/* w: what user_open gave (one inside another leaves it open) */
static inline void user_close(uintptr_t w) {
    if (g_smap && !w) __asm__ volatile("clac" ::: "memory", "cc");
}

#else

static inline uintptr_t user_open(void) { return 0; }
static inline void user_close(uintptr_t w) { (void)w; }

#endif

/* memcpy, for what is mostly a few bytes: rep movs (kernel/kstring.c) takes
 * its time to start */
static inline void copy_few(void* to, const void* from, size_t n) {
    typedef uint64_t __attribute__((aligned(1), may_alias)) word_t;
    uint8_t* d = (uint8_t*)to;
    const uint8_t* s = (const uint8_t*)from;
    if (n > 256) { memcpy(to, from, n); return; }
    for (; n >= 8; n -= 8, d += 8, s += 8) *(word_t*)d = *(const word_t*)s;
    while (n--) *d++ = *s++;
}

/* a copy from or to a program's memory (either may be the kernel's as well) */
static inline void user_copy(void* to, const void* from, size_t n) {
    uintptr_t w = user_open();
    copy_few(to, from, n);
    user_close(w);
}

#endif
