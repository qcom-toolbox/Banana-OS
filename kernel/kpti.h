/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef KPTI_H
#define KPTI_H

#include "types.h"

/*
 * Page table isolation: the kernel out of the page tables a program runs
 * with, for processors on which it could read what they map whether allowed
 * or not (Meltdown: Intel's up to about 2018; kernel/spec.c decides).
 *
 * Each address space has a second set of the upper tables
 * (kernel/uspace.c): the program's memory - the same lower tables - and, of
 * the kernel, only what the processor itself needs at an entry or a return:
 * the entry code (kernel/kpti64.asm), the IDT, the GDT, the TSSs, and for
 * each core a few words and a small stack (kpti_core_t). That code loads the
 * kernel's view of the same space and goes on as without PTI: everything
 * after it, and the C code, sees the same frame on the same stack.
 *
 * With it the kernel's pages are not global (they would stay in the TLB
 * while the program runs), and each space has two PCIDs: its number, and the
 * same with KPTI_PCID for the program's view.
 */

#ifdef __x86_64__

/* one core's words for the entry code, reached through GS (swapgs).
 * The offsets are in kernel/kpti64.asm, ret64.inc and isr64.asm too */
typedef struct {
    uint64_t kstack;                    /*  0: the kernel stack of the task running here */
    uint64_t ustack;                    /*  8: the program's, for a moment */
    uint64_t kcr3;                      /* 16: its space, the kernel's view */
    uint64_t ucr3;                      /* 24: its space, its own view; bit 63: what the TLB has of it still holds */
    uint64_t keep;                      /* 32: bit 63 with PCIDs, else 0 */
    uint64_t tmp[2];                    /* 40 */
    uint64_t estack;                    /* 56: the end of the entry stack below */
} percpu_t;

/* (in both views) a stack for the processor to put its frame on, one for the
 * faults nothing comes back from, and where those go on */
typedef struct {
    uint8_t  entry[448];
    uint8_t  fault[512];
    uint64_t fault_stack;               /* 960: the real one's end */
    uint64_t pad[7];
} __attribute__((aligned(1024))) kpti_core_t;

#define KPTI_PCID   0x800u
#define KPTI_KEEP   (1ull << 63)

/* what every program's tables have of the kernel: page aligned, nothing in
 * it is worth reading */
#define ENTRY_BSS   __attribute__((section(".bss.entry")))

extern percpu_t    g_percpu[];
extern kpti_core_t g_kpti_core[];
extern uint8_t     g_exit_work;         /* on the way to a program: bit 0 VERW, bit 1 the other page tables */

static inline int kpti_on(void) { return (g_exit_work & 2) != 0; }

/* (spec_boot) verw: the buffers are emptied at each return to a program */
void kpti_init(int on, int verw);
/* the entry for 2 MiB block `block` (an address >> 21) in a program's view: 0
 * if it has nothing of the kernel there */
uint64_t kpti_entry(uint64_t block);
/* the entry for the first gigabyte of a view that has nothing else there, and
 * how many pages of the kernel's a view has */
uint64_t kpti_entry_pd(void);
int      kpti_pages(void);
/* this core's TLB may still have what was changed in the program's view of
 * the space it is on: forgotten at the next return to it. (invlpg and a CR3
 * load only reach the kernel's) */
void kpti_user_stale(void);

#else
static inline int  kpti_on(void) { return 0; }
static inline void kpti_user_stale(void) {}
#endif
#endif
