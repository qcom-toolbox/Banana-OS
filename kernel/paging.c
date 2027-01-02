/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "paging.h"
#include "kheap.h"
#include "kstring.h"
#include "serial.h"
#include "uspace.h"
#include "tlb.h"
#include "kpti.h"

#ifdef __x86_64__

#define P_PRESENT 0x001ull
#define P_WRITE   0x002ull
#define P_USER    0x004ull
#define P_PWT     0x008ull
#define P_PCD     0x010ull
#define P_LARGE   0x080ull
#define P_GLOBAL  0x100ull              /* kept when CR3 is loaded: every space has the kernel's (kernel/tlb.c) */
#define ADDR_MASK 0x000FFFFFFFFFF000ull
#define P_NX      (1ull << 63)

/* The kernel's own page tables (boot/boot64.asm). While an app runs, CR3
 * holds the app's tables instead (kernel/uspace.c): copies of these in which
 * only its memory is open to it. The kernel changes only its own, and every
 * change is copied into the apps' (uspace_kernel_changed). */
static uintptr_t g_kernel_cr3;

uintptr_t paging_kernel_cr3(void) {
    if (!g_kernel_cr3) __asm__ volatile("mov %%cr3, %0" : "=r"(g_kernel_cr3));
    return g_kernel_cr3;
}

/* after a change to the kernel's tables: the apps' copies follow, and this
 * processor forgets what it cached - global pages too - the others before
 * their next task */
static void kernel_tables_changed(void) {
    uspace_kernel_changed();
    tlb_kernel_changed(0);
}

/* a zeroed, 4 KiB-aligned page for a new table (heap memory is below
 * 4 GiB and identity-mapped, so its address is also its physical one) */
static uint64_t* new_table(void) {
    uint64_t* t = (uint64_t*)kmalloc_aligned(4096, 4096);
    if (t) memset(t, 0, 4096);
    return t;
}

/* identity-maps [phys, phys + size) above 4 GiB with 2 MiB pages of the
 * given extra flags (cache attributes) */
static int map_high(uint64_t phys, uint64_t size, uint64_t flags) {
    if (phys + size > (1ull << 46)) return 0;           /* beyond what we support */
    uint64_t* pml4 = (uint64_t*)(paging_kernel_cr3() & ADDR_MASK);
    for (uint64_t a = phys & ~0x1FFFFFull; a < phys + size; a += 0x200000ull) {
        if (a < (4ull << 30)) continue;
        uint64_t* e4 = &pml4[(a >> 39) & 511];
        if (!(*e4 & P_PRESENT)) {
            uint64_t* t = new_table();
            if (!t) return 0;
            *e4 = (uint64_t)(uintptr_t)t | P_PRESENT | P_WRITE;
        }
        uint64_t* pdpt = (uint64_t*)(uintptr_t)(*e4 & ADDR_MASK);
        uint64_t* e3 = &pdpt[(a >> 30) & 511];
        if (!(*e3 & P_PRESENT)) {
            uint64_t* t = new_table();
            if (!t) return 0;
            *e3 = (uint64_t)(uintptr_t)t | P_PRESENT | P_WRITE;
        }
        if (*e3 & P_LARGE) continue;                    /* a 1 GiB page covers it already */
        uint64_t* pd = (uint64_t*)(uintptr_t)(*e3 & ADDR_MASK);
        uint64_t* e2 = &pd[(a >> 21) & 511];
        *e2 = a | P_PRESENT | P_WRITE | P_LARGE | P_GLOBAL | paging_nx() | flags;
        __asm__ volatile("invlpg (%0)" :: "r"((uintptr_t)a) : "memory");
    }
    kernel_tables_changed();
    return 1;
}

int mmio_map(uint64_t phys, uint64_t size) {
    if (phys + size <= (4ull << 30)) return 1;          /* mapped since boot */
    if (!map_high(phys, size, P_PCD | P_PWT)) return 0; /* device memory: uncached */
    klog("paging: mapped device memory at %llx (%llu KiB)\n", phys, size >> 10);
    return 1;
}

int paging_map_ram(uint64_t phys, uint64_t size) {
    if (phys < (4ull << 30) || (phys & 0x1FFFFF) || (size & 0x1FFFFF)) return 0;
    return map_high(phys, size, 0);                     /* RAM: cached */
}

/* ── write-combining ── */
#define P_PAT_LARGE (1ull << 12)              /* the PAT bit of a 2 MiB page */
#define P_PAT_SMALL (1ull << 7)               /* ... of a 4 KiB one */
static int g_pat;

void paging_pat_init(void) {
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
    if (!(d & (1u << 16))) return;                 /* no PAT */
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0x277));
    lo = (lo & ~0x0000FF00u) | (0x01u << 8);       /* entry 1 (PWT): write-combining (was write-through) */
    __asm__ volatile("wbinvd" ::: "memory");
    __asm__ volatile("wrmsr" :: "a"(lo), "d"(hi), "c"(0x277));
    tlb_flush_all();
    __asm__ volatile("wbinvd" ::: "memory");
    g_pat = 1;
}

uint64_t paging_user_wc_bits(void) { return g_pat ? P_PWT : (P_PCD | P_PWT); }

int paging_set_wc(uint64_t phys, uint64_t size) {
    if (!g_pat || !size || !mmio_map(phys, size)) return -1;
    uint64_t* pml4 = (uint64_t*)(paging_kernel_cr3() & ADDR_MASK);
    for (uint64_t a = phys & ~0xFFFull; a < phys + size; ) {
        uint64_t e4 = pml4[(a >> 39) & 511];
        if (!(e4 & P_PRESENT)) return -1;
        uint64_t* pdpt = (uint64_t*)(uintptr_t)(e4 & ADDR_MASK);
        uint64_t e3 = pdpt[(a >> 30) & 511];
        if (!(e3 & P_PRESENT) || (e3 & P_LARGE)) return -1;   /* (1 GiB pages: not ours to change) */
        uint64_t* pd = (uint64_t*)(uintptr_t)(e3 & ADDR_MASK);
        uint64_t* e2 = &pd[(a >> 21) & 511];
        if (!(*e2 & P_PRESENT)) return -1;
        if (*e2 & P_LARGE) {
            *e2 = (*e2 & ~(P_PCD | P_PAT_LARGE)) | P_PWT;
            a = (a & ~0x1FFFFFull) + 0x200000ull;
        } else {
            uint64_t* pt = (uint64_t*)(uintptr_t)(*e2 & ADDR_MASK);
            uint64_t* e1 = &pt[(a >> 12) & 511];
            *e1 = (*e1 & ~(P_PCD | P_PAT_SMALL)) | P_PWT;
            a += 0x1000ull;
        }
    }
    kernel_tables_changed();                                     /* every TLB entry of it gone */
    __asm__ volatile("wbinvd" ::: "memory");
    klog("paging: write-combining at %llx (%llu KiB)\n", phys, size >> 10);
    return 0;
}

/* the 4 KiB page table entry for addr (below 4 GiB), splitting the 2 MiB
 * page that covers it into 512 small ones (same mapping) the first time */
static uint64_t* small_pte(uintptr_t addr) {
    if (addr >= (4ull << 30)) return NULL;
    uint64_t* pml4 = (uint64_t*)(paging_kernel_cr3() & ADDR_MASK);
    uint64_t* pdpt = (uint64_t*)(uintptr_t)(pml4[0] & ADDR_MASK);
    uint64_t* pd = (uint64_t*)(uintptr_t)(pdpt[(addr >> 30) & 3] & ADDR_MASK);
    uint64_t* e2 = &pd[(addr >> 21) & 511];
    uint64_t was = __atomic_load_n(e2, __ATOMIC_ACQUIRE);
    if (was & P_LARGE) {
        uint64_t* pt = new_table();
        if (!pt) return NULL;
        /* (another core may be splitting it too, for a stack of its own: the
         * first one's table stays - with its guards - and the other's goes.
         * Again when only the processor wrote the entry, to note its use) */
        do {
            uint64_t big = was & ~0x1FFFFFull & ADDR_MASK;
            uint64_t flags = was & (P_WRITE | P_PWT | P_PCD | P_GLOBAL | P_NX);
            for (int i = 0; i < 512; i++) pt[i] = (big + ((uint64_t)i << 12)) | P_PRESENT | flags;
            if (__atomic_compare_exchange_n(e2, &was, (uint64_t)(uintptr_t)pt | P_PRESENT | P_WRITE, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                kernel_tables_changed();                /* flush */
                pt = NULL;
                break;
            }
        } while (was & P_LARGE);
        kfree(pt);
    }
    uint64_t* pt = (uint64_t*)(uintptr_t)(*e2 & ADDR_MASK);
    return &pt[(addr >> 12) & 511];
}

int paging_guard(uintptr_t addr, uint32_t size, int guard) {
    for (uintptr_t a = addr & ~(uintptr_t)4095; a < addr + size; a += 4096) {
        uint64_t* pte = small_pte(a);
        if (!pte) {
            /* (no memory for a table: none of it is guarded, as the caller
             * is told - a page left out would fault once it is used again) */
            if (guard && a > (addr & ~(uintptr_t)4095)) paging_guard(addr, (uint32_t)(a - (addr & ~(uintptr_t)4095)), 0);
            return 0;
        }
        if (guard) *pte &= ~P_PRESENT;
        else *pte |= P_PRESENT;
        __asm__ volatile("invlpg (%0)" :: "r"(a) : "memory");
    }
    /* (a global page: the other cores keep it across CR3 loads - they
     * forget it before their next task, as they used to) */
    if (guard) tlb_kernel_changed(!kpti_on());      /* (with PTI no page is global: this one too) */
    return 1;
}

/* The first 2 MiB are one big page at boot; split into 4 KiB pages with
 * page 0 left out, a NULL pointer dereference (an app's most common bug)
 * faults instead of quietly reading or scribbling on low memory. */
static uint64_t g_low_pt[512] __attribute__((aligned(4096)));

void paging_guard_null(void) {
    uint64_t* pml4 = (uint64_t*)(paging_kernel_cr3() & ADDR_MASK);
    uint64_t* pdpt = (uint64_t*)(uintptr_t)(pml4[0] & ADDR_MASK);
    uint64_t* pd = (uint64_t*)(uintptr_t)(pdpt[0] & ADDR_MASK);
    if (!(pd[0] & P_LARGE)) return;                     /* already split */
    for (int i = 0; i < 512; i++) g_low_pt[i] = ((uint64_t)i << 12) | P_PRESENT | P_WRITE | P_GLOBAL;
    g_low_pt[0] = 0;                                    /* 0..4095: not present */
    pd[0] = (uint64_t)(uintptr_t)g_low_pt | P_PRESENT | P_WRITE;
    kernel_tables_changed();                            /* flush the TLB */
}

void paging_init(void) {}               /* (long mode: boot/boot64.asm turned paging on) */

/* ── no-execute ── */
static uint64_t g_nx;
extern char __ktext_end[];              /* (boot/linker64.ld: the end of the kernel's code) */

uint64_t paging_nx(void) { return g_nx; }

int paging_runnable(uintptr_t addr) {
    const uint64_t* t = (const uint64_t*)(paging_kernel_cr3() & ADDR_MASK);
    for (int shift = 39; shift >= 12; shift -= 9) {
        uint64_t e = t[(addr >> shift) & 511];
        if (!(e & P_PRESENT) || (e & P_NX)) return 0;
        if (shift == 12 || (shift < 39 && (e & P_LARGE))) return 1;
        t = (const uint64_t*)(uintptr_t)(e & ADDR_MASK);
    }
    return 1;
}

void paging_nx_init(void) {
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000000u), "c"(0));
    if (a < 0x80000001u) { klog("paging: no-execute: not on this processor\n"); return; }
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000001u), "c"(0));
    if (!(d & (1u << 20))) { klog("paging: no-execute: not on this processor\n"); return; }
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xC0000080u));
    lo |= 1u << 11;                                     /* EFER.NXE */
    __asm__ volatile("wrmsr" :: "a"(lo), "d"(hi), "c"(0xC0000080u));
    g_nx = P_NX;
    /* every 2 MiB page from the end of the kernel's code up to 4 GiB: its
     * data, the heap, the framebuffer, device memory (already split pages
     * - guards - each of theirs) */
    uint64_t code_end = ((uint64_t)(uintptr_t)__ktext_end + 0x1FFFFFull) & ~0x1FFFFFull;
    uint64_t* pml4 = (uint64_t*)(paging_kernel_cr3() & ADDR_MASK);
    uint64_t* pdpt = (uint64_t*)(uintptr_t)(pml4[0] & ADDR_MASK);
    uint32_t pages = 0;
    for (uint64_t at = code_end; at < (4ull << 30); at += 0x200000ull) {
        uint64_t e3 = pdpt[(at >> 30) & 511];
        if (!(e3 & P_PRESENT) || (e3 & P_LARGE)) continue;
        uint64_t* pd = (uint64_t*)(uintptr_t)(e3 & ADDR_MASK);
        uint64_t* e2 = &pd[(at >> 21) & 511];
        if (!(*e2 & P_PRESENT)) continue;
        if (*e2 & P_LARGE) *e2 |= P_NX;
        else {
            uint64_t* pt = (uint64_t*)(uintptr_t)(*e2 & ADDR_MASK);
            for (int i = 0; i < 512; i++) if (pt[i] & P_PRESENT) pt[i] |= P_NX;
        }
        pages++;
    }
    kernel_tables_changed();
    klog("paging: no-execute on: code below %llx, %u MiB of data not runnable\n", code_end, pages * 2u);
}

/* ── the kernel's own pages ── */
extern char __kdata_start[];            /* (boot/linker64.ld: the end of its code and constants) */

int paging_writable(uintptr_t addr) {
    const uint64_t* t = (const uint64_t*)(paging_kernel_cr3() & ADDR_MASK);
    for (int shift = 39; shift >= 12; shift -= 9) {
        uint64_t e = t[(addr >> shift) & 511];
        if (!(e & P_PRESENT) || !(e & P_WRITE)) return 0;
        if (shift == 12 || (shift < 39 && (e & P_LARGE))) return 1;
        t = (const uint64_t*)(uintptr_t)(e & ADDR_MASK);
    }
    return 1;
}

/* A pointer gone wrong, or led astray by a program, changes neither the
 * kernel's code nor its constants (CR0.WP: ring 0 obeys too), and the data
 * in the 2 MiB pages they end in does not run either. Big pages stay big
 * where one is all code or all constants. */
void paging_kernel_shut(const char* cmdline) {
    if (strstr(cmdline, "rodata=off")) { klog("paging: the kernel's code can be written (rodata=off)\n"); return; }
    uintptr_t code = ((uintptr_t)__ktext_end + 4095) & ~(uintptr_t)4095, constants = (uintptr_t)__kdata_start;
    uintptr_t end = (constants + 0x1FFFFF) & ~(uintptr_t)0x1FFFFF;
    uint64_t* pml4 = (uint64_t*)(paging_kernel_cr3() & ADDR_MASK);
    uint64_t* pdpt = (uint64_t*)(uintptr_t)(pml4[0] & ADDR_MASK);
    for (uintptr_t a = 0x100000; a < end; ) {
        uint64_t* e2 = &((uint64_t*)(uintptr_t)(pdpt[(a >> 30) & 3] & ADDR_MASK))[(a >> 21) & 511];
        uintptr_t big = a + 0x200000;
        if (!(a & 0x1FFFFF) && (*e2 & P_LARGE) && (big <= code || (a >= code && big <= constants))) {
            *e2 = (*e2 & ~P_WRITE) | (a >= code ? g_nx : 0);
            a = big;
            continue;
        }
        uint64_t* pte = small_pte(a);
        if (!pte) { klog("paging: no memory to shut the kernel's code\n"); break; }
        *pte = (*pte & ~(a < constants ? P_WRITE : 0)) | (a >= code ? g_nx : 0);
        a += 4096;
    }
    kernel_tables_changed();
    klog("paging: the kernel's code (%u KiB) and constants (%u KiB) are not written\n",
         (uint32_t)((code - 0x100000) >> 10), (uint32_t)((constants - code) >> 10));
}

/* ── the programs' memory, out of ring 0's reach (kernel/uaccess.h) ── */
uint8_t g_smap;
static uint8_t g_smep;

void paging_user_init(const char* cmdline) {
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0), "c"(0));
    if (a >= 7) __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(7), "c"(0));
    else b = 0;
    int smep = (b >> 7) & 1, smap = (b >> 20) & 1;
    if (smep && strstr(cmdline, "nosmep")) smep = 0;
    if (smap && strstr(cmdline, "nosmap")) smap = 0;
    uint64_t cr4;
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    cr4 = (cr4 & ~(3ull << 20)) | (uint64_t)smep << 20 | (uint64_t)smap << 21;
    __asm__ volatile("mov %0, %%cr4" :: "r"(cr4) : "memory");
    g_smep = (uint8_t)smep;
    if (smap) __asm__ volatile("clac" ::: "cc");
    g_smap = (uint8_t)smap;
    klog("paging: programs' memory: %s\n", smep && smap ? "the kernel neither runs it (SMEP) nor touches it unasked (SMAP)" :
         smep ? "the kernel does not run it (SMEP); no SMAP" : smap ? "the kernel does not touch it unasked (SMAP); no SMEP" :
         "no SMEP, no SMAP");
}

/* another core, as it starts: as the boot core has them */
void paging_user_core(void) {
    uint64_t cr4, want = (uint64_t)g_smep << 20 | (uint64_t)g_smap << 21;
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    if ((cr4 & (3ull << 20)) != want) __asm__ volatile("mov %0, %%cr4" :: "r"((cr4 & ~(3ull << 20)) | want) : "memory");
    if (g_smap) __asm__ volatile("clac" ::: "cc");
}

int paging_user_guard(void) { return (g_smep ? 1 : 0) | (g_smap ? 2 : 0); }

int paging_user_page(uintptr_t addr) {
    uint64_t e;
    __asm__ volatile("mov %%cr3, %0" : "=r"(e));
    for (int shift = 39; ; shift -= 9) {
        const uint64_t* t = (const uint64_t*)(uintptr_t)(e & ADDR_MASK);
        e = t[(addr >> shift) & 511];
        if (!(e & P_PRESENT) || !(e & P_USER)) return 0;
        if (shift == 12 || (shift < 39 && (e & P_LARGE))) return 1;
    }
}

#else

/* The 32-bit kernel: paging on at boot, every address mapped to itself
 * (physical == virtual, as without paging: a pointer means the same thing
 * everywhere). The 4 GiB are 1024 pages of 4 MiB (PSE), global (PGE) where
 * the processor has it, read and write for the kernel only. The memory
 * types stay what the MTRRs say, as without paging (no PCD / PWT / PAT).
 * A processor without PSE (older than the Pentium) runs without paging, as
 * before. */
#define P_PRESENT 0x001u
#define P_WRITE   0x002u
#define P_LARGE   0x080u
#define P_GLOBAL  0x100u
#define CR4_PSE   (1u << 4)
#define CR4_PGE   (1u << 7)
#define CR0_PG    0x80000000u

static uint32_t  g_pd[1024] __attribute__((aligned(4096)));
static uintptr_t g_kernel_cr3;

void paging_init(void) {
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
    if (!(d & (1u << 3))) { klog("paging: no 4 MiB pages (PSE): paging stays off\n"); return; }
    int pge = (d & (1u << 13)) != 0;
    for (uint32_t i = 0; i < 1024; i++) g_pd[i] = (i << 22) | P_PRESENT | P_WRITE | P_LARGE | (pge ? P_GLOBAL : 0);
    uintptr_t cr4, cr0;
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    __asm__ volatile("mov %0, %%cr4" :: "r"(cr4 | CR4_PSE | (pge ? CR4_PGE : 0)));
    __asm__ volatile("mov %0, %%cr3" :: "r"((uintptr_t)g_pd) : "memory");
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    __asm__ volatile("mov %0, %%cr0" :: "r"(cr0 | CR0_PG) : "memory");
    g_kernel_cr3 = (uintptr_t)g_pd;
    klog("paging: on, 4 GiB identity-mapped in 4 MiB pages%s\n", pge ? " (global)" : "");
}

uintptr_t paging_kernel_cr3(void) { return g_kernel_cr3; }
int paging_map_ram(uint64_t phys, uint64_t size) { (void)phys; (void)size; return 0; }
void paging_guard_null(void) {}     /* no paging on the 32-bit kernel */
void paging_nx_init(void) {}        /* (no PAE: no no-execute bit) */
void paging_user_init(const char* cmdline) { (void)cmdline; }
void paging_user_core(void) {}
int  paging_user_guard(void) { return 0; }
int  paging_user_page(uintptr_t addr) { (void)addr; return 0; }
uint64_t paging_nx(void) { return 0; }
int paging_runnable(uintptr_t addr) { (void)addr; return 1; }
int paging_writable(uintptr_t addr) { (void)addr; return 1; }
void paging_kernel_shut(const char* cmdline) { (void)cmdline; }

int paging_guard(uintptr_t addr, uint32_t size, int guard) {
    (void)addr; (void)size; (void)guard;
    return 0;
}


void paging_pat_init(void) {}
uint64_t paging_user_wc_bits(void) { return 0; }
int  paging_set_wc(uint64_t phys, uint64_t size) { (void)phys; (void)size; return -1; }

int mmio_map(uint64_t phys, uint64_t size) {
    return phys + size <= (4ull << 30);   /* no paging: only the low 4 GiB exist */
}

#endif
