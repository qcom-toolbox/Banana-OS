/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef SPEC_H
#define SPEC_H

#include "types.h"

/*
 * Speculative execution (Meltdown, Spectre and what came after): what a
 * processor runs ahead and takes back leaves traces in its caches, and a
 * program can read there what it may not read. What the kernel does about it
 * depends on the processor (kernel/spec.c decides once, at boot):
 *
 *  - Meltdown: a program reads the kernel's memory, mapped but not allowed.
 *    Its page tables leave the kernel out while it runs (kernel/kpti.h).
 *  - Spectre v2: a program trains the kernel's, or another program's,
 *    indirect jumps. The kernel's go through thunks (kernel/spec64.asm) that
 *    do not use what was trained, or the processor keeps the two apart by
 *    itself (IBRS). Between programs that must not trust each other
 *    (tlb_tag_t.owner: another user's, a confined one) what was learned is
 *    thrown away.
 *  - Spectre v1: a check run ahead of. The number of a system call and of a
 *    file are masked (spec_index), and nothing of a program's memory is read
 *    before the checks are done (user_open, kernel/uaccess.h).
 *  - MDS, TAA, MMIO stale data, RFDS, TSA: the processor's buffers are emptied
 *    on the way back to a program (VERW, kernel/ret64.inc).
 *  - L1TF: no page table entry that is not there names memory that is
 *    (kernel/uspace.c).
 *
 * "mitigations=off" on the kernel's command line turns all of it off (the
 * boot menu's second entry does); "pti=on" leaves the kernel out of programs'
 * page tables on any processor, "pti=off" on none.
 * /sys/devices/system/cpu/vulnerabilities says what was done, as Linux does.
 */

#ifdef __x86_64__

/* decides, and does the boot core's part. Before the kernel's code is shut
 * (paging_kernel_shut: the thunks may be rewritten) and before other cores */
void spec_boot(const char* cmdline);
void spec_core(void);                   /* each other core as it starts; the boot core after a wake */
/* this core goes on with a program that the last one must not influence */
void spec_switch(void);
/* the k-th file of .../vulnerabilities: its name and its line; 0 after the last */
int  spec_report(int k, const char** name, const char** text);
/* a processor register that may not be there: 0 if it is */
int  spec_rdmsr(uint32_t msr, uint64_t* v);
int  spec_wrmsr(uint32_t msr, uint64_t v);
/* #GP at ip: one of those two? where to go on (kernel/idt.c), or 0 */
uintptr_t spec_msr_fault(uintptr_t ip);

/* i if it is below n, else 0 - also where the processor runs ahead of the
 * check that it is: no jump */
static inline uint64_t spec_index(uint64_t i, uint64_t n) {
    uint64_t mask;
    __asm__ volatile("cmp %2, %1; sbb %0, %0" : "=r"(mask) : "r"(i), "r"(n) : "cc");
    return i & mask;
}
/* nothing after it starts before the checks before it are done */
static inline void spec_barrier(void) { __asm__ volatile("lfence" ::: "memory"); }

#else

static inline void spec_boot(const char* cmdline) { (void)cmdline; }
static inline void spec_core(void) {}
static inline int  spec_report(int k, const char** name, const char** text) { (void)k; (void)name; (void)text; return 0; }
static inline uint32_t spec_index(uint32_t i, uint32_t n) { return i < n ? i : 0; }
static inline void spec_barrier(void) {}

#endif
#endif
