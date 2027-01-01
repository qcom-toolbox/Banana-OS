/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Page table isolation: what a program's view has of the kernel (kpti.h). */
#ifdef __x86_64__
#include "kpti.h"
#include "idt.h"
#include "paging.h"
#include "tlb.h"
#include "smp.h"
#include "kheap.h"
#include "kstring.h"
#include "serial.h"

#define P_PRESENT 0x001ull
#define P_WRITE   0x002ull
#define P_USER    0x004ull
#define BLOCK     0x200000ull

extern uint8_t __entry_text[], __entry_text_end[], __entry_bss[], __entry_bss_end[];

ENTRY_BSS uint8_t g_exit_work;
ENTRY_BSS uint16_t g_verw_sel;          /* VERW wants a data segment's selector */
ENTRY_BSS uint64_t g_kpti_kcr3;         /* the kernel's own tables (a fault nothing comes back from) */

/* the blocks of 2 MiB the entry code and its data are in: a page table each */
static struct { uint64_t block; uint64_t* pt; } g_part[4];
static int g_parts, g_pages;
static uint64_t* g_pd;                  /* the first gigabyte with only those */

/* (kernel/kpti64.asm has these as numbers) */
_Static_assert(SMP_MAX_CPUS == 64 && sizeof(kpti_core_t) == 1024 && __builtin_offsetof(kpti_core_t, fault_stack) == 960, "kpti64.asm");
_Static_assert(sizeof(percpu_t) == 64 && __builtin_offsetof(percpu_t, kcr3) == 16 && __builtin_offsetof(percpu_t, ucr3) == 24 &&
               __builtin_offsetof(percpu_t, keep) == 32 && __builtin_offsetof(percpu_t, tmp) == 40 &&
               __builtin_offsetof(percpu_t, estack) == 56, "kpti64.asm");

uint64_t kpti_entry(uint64_t block) {
    for (int i = 0; i < g_parts; i++)
        if (g_part[i].block == block) return (uint64_t)(uintptr_t)g_part[i].pt | P_PRESENT | P_WRITE | P_USER;
    return 0;
}

uint64_t kpti_entry_pd(void) { return g_pd ? (uint64_t)(uintptr_t)g_pd | P_PRESENT | P_WRITE | P_USER : 0; }
int kpti_pages(void) { return g_pages; }

static int add(const uint8_t* from, const uint8_t* to, uint64_t bits) {
    for (uint64_t a = (uint64_t)(uintptr_t)from; a < (uint64_t)(uintptr_t)to; a += 4096) {
        int i = 0;
        while (i < g_parts && g_part[i].block != a / BLOCK) i++;
        if (i == g_parts) {
            if (i == 4 || a / BLOCK >= 512) return -1;
            uint64_t* t = (uint64_t*)kmalloc_aligned(4096, 4096);
            if (!t) return -1;
            memset(t, 0, 4096);
            g_part[i].block = a / BLOCK;
            g_part[i].pt = t;
            g_parts++;
        }
        g_part[i].pt[(a >> 12) & 511] = a | bits;   /* (the kernel's: no P_USER) */
        g_pages++;
    }
    return 0;
}

void kpti_init(int on, int verw) {
    g_verw_sel = idt_data_selector();
    g_kpti_kcr3 = paging_kernel_cr3();
    if (on && (!(g_pd = (uint64_t*)kmalloc_aligned(4096, 4096)) ||
               add(__entry_text, __entry_text_end, P_PRESENT) != 0 ||
               add(__entry_bss, __entry_bss_end, P_PRESENT | P_WRITE | paging_nx()) != 0)) {
        klog("kpti: no memory for the entry pages - the kernel stays in programs' page tables\n");
        on = 0;
    }
    if (on) {
        memset(g_pd, 0, 4096);
        for (uint64_t b = 0; b < 512; b++) g_pd[b] = kpti_entry(b);
    }
    g_exit_work = (uint8_t)((verw ? 1 : 0) | (on ? 2 : 0));
    if (!on) return;
    idt_kpti();                         /* the gates and the syscall instruction lead through the entry code */
    tlb_cpu_init();                     /* no global pages */
}

void kpti_user_stale(void) {
    int c = cpu_id();
    if (!kpti_on() || c < 0 || c >= SMP_MAX_CPUS) return;
    __atomic_and_fetch(&g_percpu[c].ucr3, ~KPTI_KEEP, __ATOMIC_RELAXED);
}

#else
typedef int kpti_is_64_bit_only;
#endif
