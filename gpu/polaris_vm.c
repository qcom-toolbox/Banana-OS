/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Polaris (RX 400 / 500): the apps' GPU address spaces - GPU.md, section 9,
 * step 4. VM contexts 1-15 as Linux's gmc_v8_0_gart_enable sets them (two
 * levels, 2 MiB page tables, faults sent to the dummy page and reported in
 * VM_CONTEXT1_PROTECTION_FAULT_*), the page directory and tables in video
 * memory as amdgpu_vm keeps them, the entries in GMC 8's format (gmc_v8_0.c:
 * "PTE format on VI"). One context an address space while it lives - at
 * most 15 at once; amdgpu shares them out per job, a later refinement.
 * Experimental (gpu experimental on), not yet run on a card. */
#include "polaris_vm.h"
#include "polaris_gmc.h"
#include "polaris_gfx.h"
#include "kheap.h"
#include "kstring.h"
#include "timer.h"
#include "serial.h"
#include "../third_party/amdgpu/gmc_8_1_d.h"
#include "../third_party/amdgpu/gmc_8_1_sh_mask.h"
#include "../third_party/amdgpu/vid.h"

#define SETF(v, reg, field, x) \
    (((v) & ~(uint32_t)reg##__##field##_MASK) | (((uint32_t)(x) << reg##__##field##__SHIFT) & (uint32_t)reg##__##field##_MASK))
#define GETF(v, reg, field) (((v) & (uint32_t)reg##__##field##_MASK) >> reg##__##field##__SHIFT)

#define BLOCK      9                                  /* a page table's 2^9 entries */
#define VM_PFNS    (POL_VM_SIZE >> 12)
#define PDES       ((uint32_t)(VM_PFNS >> BLOCK))      /* 32768 */
#define PD_PAGES   (PDES * 8u / 4096u)                /* 64: 256 KiB */
#define PTE_VALID      (1ull << 0)
#define PTE_SYSTEM     (1ull << 1)
#define PTE_SNOOPED    (1ull << 2)
#define PTE_EXECUTABLE (1ull << 4)
#define PTE_READABLE   (1ull << 5)
#define PTE_WRITEABLE  (1ull << 6)
#define PTE_ADDR       0x000000FFFFFFF000ull
#define PDE_VALID      (1ull << 0)

struct pol_vm { uint32_t vmid; uint64_t pd_off; int used; };

static radeon_t* g_r;
static pol_vm_t g_vm[16];                       /* (index = context; 0 is the kernel's GART) */
static uint64_t g_pool_off;                     /* the pool: page-sized pieces of video memory */
static uint32_t g_pool_pages;
static uint8_t* g_pool_used;
static uint64_t g_empty_pd;                     /* a directory with nothing in it (idle contexts) */
static int g_up;
static char g_status[160] = "not started (gpu radeon 3d)";

static uint32_t R(uint32_t reg) { return rad_rd(g_r, reg * 4); }
static void W(uint32_t reg, uint32_t v) { rad_wr(g_r, reg * 4, v); }

/* ── the pool (offsets into video memory) ── */
static uint64_t pool_alloc(uint32_t n) {
    for (uint32_t i = 0; i + n <= g_pool_pages; i++) {
        uint32_t k = 0;
        while (k < n && !g_pool_used[i + k]) k++;
        if (k == n) {
            for (k = 0; k < n; k++) g_pool_used[i + k] = 1;
            uint64_t off = g_pool_off + (uint64_t)i * 4096u;
            memset((void*)(pol_gmc_vram_cpu() + (uintptr_t)off), 0, (size_t)n * 4096u);
            return off;
        }
        i += k;
    }
    return 0;
}
static void pool_free(uint64_t off, uint32_t n) {
    uint32_t i = (uint32_t)((off - g_pool_off) / 4096u);
    for (uint32_t k = 0; k < n && i + k < g_pool_pages; k++) g_pool_used[i + k] = 0;
}
static volatile uint64_t* at(uint64_t off) { return (volatile uint64_t*)(pol_gmc_vram_cpu() + (uintptr_t)off); }
static uint64_t mc(uint64_t off) { return pol_gmc_vram_start() + off; }
static uint64_t off_of(uint64_t mc_addr) { return mc_addr - pol_gmc_vram_start(); }

/* context n's page directory register (gmc_v8_0_emit_flush_gpu_tlb) */
static uint32_t base_reg(uint32_t vmid) {
    return vmid < 8 ? mmVM_CONTEXT0_PAGE_TABLE_BASE_ADDR + vmid : mmVM_CONTEXT8_PAGE_TABLE_BASE_ADDR + vmid - 8;
}
static void flush(uint32_t vmid) { pol_gmc_hdp_flush(); W(mmVM_INVALIDATE_REQUEST, 1u << vmid); }

int pol_vm_init(uint64_t pool_off, uint64_t pool_bytes, char* why, int cap) {
    if (g_up) { kstrlcpy(why, g_status, (size_t)cap); return 0; }
    g_r = pol_gmc_card();
    if (!g_r) { kstrlcpy(why, "the GART is not on", (size_t)cap); return -1; }
    if (pool_off % 4096u || pool_off + pool_bytes > pol_gmc_visible() || pool_bytes < (uint64_t)(PD_PAGES * 2 + 8) * 4096u) {
        kstrlcpy(why, "no room for the page tables in the visible video memory", (size_t)cap);
        return -1;
    }
    g_pool_off = pool_off;
    g_pool_pages = (uint32_t)(pool_bytes / 4096u);
    if (!g_pool_used) g_pool_used = kmalloc(g_pool_pages);
    if (!g_pool_used) { kstrlcpy(why, "out of memory", (size_t)cap); return -1; }
    memset(g_pool_used, 0, g_pool_pages);
    g_empty_pd = pool_alloc(PD_PAGES);
    /* contexts 1-15 (gmc_v8_0_gart_enable): 64 GiB from 0, two levels, every
     * fault to the dummy page and reported; each on the empty directory */
    W(mmVM_CONTEXT1_PAGE_TABLE_START_ADDR, 0);
    W(mmVM_CONTEXT1_PAGE_TABLE_END_ADDR, (uint32_t)(VM_PFNS - 1));
    for (uint32_t v = 1; v < 16; v++) W(base_reg(v), (uint32_t)(mc(g_empty_pd) >> 12));
    W(mmVM_CONTEXT1_PROTECTION_FAULT_DEFAULT_ADDR, (uint32_t)(pol_gmc_dummy() >> 12));
    W(mmVM_CONTEXT1_CNTL2, 4);
    uint32_t t = R(mmVM_CONTEXT1_CNTL);
    t = SETF(t, VM_CONTEXT1_CNTL, ENABLE_CONTEXT, 1);
    t = SETF(t, VM_CONTEXT1_CNTL, PAGE_TABLE_DEPTH, 1);
    t = SETF(t, VM_CONTEXT1_CNTL, RANGE_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
    t = SETF(t, VM_CONTEXT1_CNTL, DUMMY_PAGE_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
    t = SETF(t, VM_CONTEXT1_CNTL, PDE0_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
    t = SETF(t, VM_CONTEXT1_CNTL, VALID_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
    t = SETF(t, VM_CONTEXT1_CNTL, READ_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
    t = SETF(t, VM_CONTEXT1_CNTL, WRITE_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
    t = SETF(t, VM_CONTEXT1_CNTL, EXECUTE_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
    t = SETF(t, VM_CONTEXT1_CNTL, PAGE_TABLE_BLOCK_SIZE, BLOCK - 9);
    W(mmVM_CONTEXT1_CNTL, t);
    pol_gmc_hdp_flush();
    W(mmVM_INVALIDATE_REQUEST, 0xFFFEu);
    for (uint32_t v = 0; v < 16; v++) { g_vm[v].vmid = v; g_vm[v].used = v == 0; }
    g_up = 1;
    ksnprintf(g_status, sizeof(g_status), "contexts 1-15 on: 64 GiB each, page tables in %u KiB of video memory at MC 0x%llx",
              g_pool_pages * 4u, (unsigned long long)mc(g_pool_off));
    kstrlcpy(why, g_status, (size_t)cap);
    return 0;
}

int pol_vm_ready(void) { return g_up; }
uint64_t pol_vm_pool_end(void) { return g_pool_off + (uint64_t)g_pool_pages * 4096u; }
const char* pol_vm_status(void) { return g_status; }
uint32_t pol_vm_id(const pol_vm_t* vm) { return vm ? vm->vmid : 0; }

pol_vm_t* pol_vm_create(void) {
    if (!g_up) return NULL;
    for (uint32_t v = 1; v < 16; v++) {
        if (g_vm[v].used) continue;
        uint64_t pd = pool_alloc(PD_PAGES);
        if (!pd) return NULL;
        g_vm[v].pd_off = pd;
        g_vm[v].used = 1;
        W(base_reg(v), (uint32_t)(mc(pd) >> 12));
        flush(v);
        return &g_vm[v];
    }
    return NULL;
}

void pol_vm_destroy(pol_vm_t* vm) {
    if (!g_up || !vm || !vm->vmid || !vm->used) return;
    /* the context back on the empty directory first: nothing it ran can reach the freed tables */
    W(base_reg(vm->vmid), (uint32_t)(mc(g_empty_pd) >> 12));
    flush(vm->vmid);
    volatile uint64_t* pd = at(vm->pd_off);
    for (uint32_t i = 0; i < PDES; i++)
        if (pd[i] & PDE_VALID) pool_free(off_of(pd[i] & PTE_ADDR), 1);
    pool_free(vm->pd_off, PD_PAGES);
    vm->used = 0;
}

/* n entries from va: system pages (phys) or video memory from vram_off */
static int map_pages(pol_vm_t* vm, uint64_t va, const uint64_t* phys, uint64_t vram_off, uint32_t n, int writable) {
    if (!g_up || !vm || !vm->used || !vm->vmid || va % 4096u || !n || va >= POL_VM_SIZE || n > (POL_VM_SIZE - va) / 4096u) return -1;
    volatile uint64_t* pd = at(vm->pd_off);
    for (uint32_t k = 0; k < n; k++) {
        uint64_t pfn = (va >> 12) + k;
        uint32_t di = (uint32_t)(pfn >> BLOCK), ti = (uint32_t)(pfn & ((1u << BLOCK) - 1));
        if (!(pd[di] & PDE_VALID)) {
            uint64_t pt = pool_alloc(1);
            if (!pt) { flush(vm->vmid); return -1; }
            pd[di] = (mc(pt) & PTE_ADDR) | PDE_VALID;
        }
        volatile uint64_t* t = at(off_of(pd[di] & PTE_ADDR));
        uint64_t e = phys ? (phys[k] & PTE_ADDR) | PTE_SYSTEM | PTE_SNOOPED
                          : (mc(vram_off + (uint64_t)k * 4096u) & PTE_ADDR);       /* (video memory: its MC address) */
        t[ti] = e | PTE_VALID | PTE_READABLE | PTE_EXECUTABLE | (writable ? PTE_WRITEABLE : 0);
    }
    flush(vm->vmid);
    return 0;
}

int pol_vm_map(pol_vm_t* vm, uint64_t va, const uint64_t* phys, uint32_t n, int writable) {
    return phys ? map_pages(vm, va, phys, 0, n, writable) : -1;
}

int pol_vm_map_vram(pol_vm_t* vm, uint64_t va, uint64_t vram_off, uint32_t n, int writable) {
    if (vram_off % 4096u) return -1;
    return map_pages(vm, va, NULL, vram_off, n, writable);
}

void pol_vm_unmap(pol_vm_t* vm, uint64_t va, uint32_t n) {
    if (!g_up || !vm || !vm->used || !vm->vmid || va % 4096u || va >= POL_VM_SIZE || n > (POL_VM_SIZE - va) / 4096u) return;
    volatile uint64_t* pd = at(vm->pd_off);
    for (uint32_t k = 0; k < n; k++) {
        uint64_t pfn = (va >> 12) + k;
        uint32_t di = (uint32_t)(pfn >> BLOCK);
        if (pd[di] & PDE_VALID) at(off_of(pd[di] & PTE_ADDR))[pfn & ((1u << BLOCK) - 1)] = 0;
    }
    flush(vm->vmid);
}

uint64_t pol_vm_translate(const pol_vm_t* vm, uint64_t va) {
    if (!g_up || !vm || !vm->used || va >= POL_VM_SIZE) return ~0ull;
    uint64_t pfn = va >> 12;
    uint64_t pde = at(vm->pd_off)[pfn >> BLOCK];
    if (!(pde & PDE_VALID)) return ~0ull;
    uint64_t pte = at(off_of(pde & PTE_ADDR))[pfn & ((1u << BLOCK) - 1)];
    return pte & PTE_VALID ? (pte & PTE_ADDR) | (va & 0xFFF) : ~0ull;
}

int pol_vm_fault(uint32_t* vmid, uint64_t* va) {
    if (!g_up) return 0;
    uint32_t st = R(mmVM_CONTEXT1_PROTECTION_FAULT_STATUS), a = R(mmVM_CONTEXT1_PROTECTION_FAULT_ADDR);
    if (!st && !a) return 0;
    if (vmid) *vmid = GETF(st, VM_CONTEXT1_PROTECTION_FAULT_STATUS, VMID);
    if (va) *va = (uint64_t)a << 12;
    W(mmVM_CONTEXT1_CNTL2, R(mmVM_CONTEXT1_CNTL2) | 1u);     /* (the report cleared: gmc_v8_0_process_interrupt) */
    return 1;
}

/* ── the proof ── */
#define VA_TARGET 0x100000ull
#define VA_IB     0x200000ull
#define VA_NONE   0x400000ull                    /* (mapped in neither) */

static uint32_t write_ib(volatile uint32_t* ib, uint64_t dst, uint32_t value) {
    ib[0] = (3u << 30) | ((uint32_t)PACKET3_WRITE_DATA << 8) | (3u << 16);
    ib[1] = WRITE_DATA_DST_SEL(5) | WR_CONFIRM;
    ib[2] = (uint32_t)dst;
    ib[3] = (uint32_t)(dst >> 32);
    ib[4] = value;
    return 5;
}

int pol_vm_selftest(char* why, int cap) {
    if (!g_up || !pol_gfx_ready()) { kstrlcpy(why, "the graphics engine is not running", (size_t)cap); return -1; }
    static uint8_t* mem;                                            /* (kept: run again, the same pages) */
    if (!mem) mem = kmalloc_aligned(5 * 4096u, 4096);
    if (!mem) { kstrlcpy(why, "out of memory", (size_t)cap); return -1; }
    memset(mem, 0, 5 * 4096u);
    volatile uint32_t* ta = (volatile uint32_t*)mem;               /* A's target */
    volatile uint32_t* tb = (volatile uint32_t*)(mem + 4096);      /* B's target */
    volatile uint32_t* ia = (volatile uint32_t*)(mem + 8192);      /* A's jobs */
    volatile uint32_t* ib = (volatile uint32_t*)(mem + 12288);     /* B's job */
    volatile uint32_t* ia2 = (volatile uint32_t*)(mem + 16384);    /* A's stray write */
    uint64_t pa[5];
    for (int i = 0; i < 5; i++) pa[i] = (uint64_t)(uintptr_t)(mem + i * 4096);
    pol_vm_t* A = pol_vm_create();
    pol_vm_t* B = pol_vm_create();
    const char* bad = NULL;
    uint32_t fv = 0;
    uint64_t fa = 0;
    if (!A || !B) { bad = "no free context"; goto out; }
    if (pol_vm_map(A, VA_TARGET, &pa[0], 1, 1) || pol_vm_map(B, VA_TARGET, &pa[1], 1, 1) ||
        pol_vm_map(A, VA_IB, &pa[2], 1, 0) || pol_vm_map(B, VA_IB, &pa[3], 1, 0) || pol_vm_map(A, VA_IB + 4096, &pa[4], 1, 0)) {
        bad = "the page tables' pool is full";
        goto out;
    }
    pol_vm_fault(NULL, NULL);                                       /* (an old report cleared) */
    /* the same address in both, each its own memory */
    uint32_t na = write_ib(ia, VA_TARGET, 0xAAAA0001u), nb = write_ib(ib, VA_TARGET, 0xBBBB0002u);
    uint32_t sa = pol_gfx_submit(pol_vm_id(A), VA_IB, na), sb = pol_gfx_submit(pol_vm_id(B), VA_IB, nb);
    if (pol_gfx_wait(sa, 1000) || pol_gfx_wait(sb, 1000)) { bad = "a job in an app's context never finished"; goto out; }
    if (ta[0] != 0xAAAA0001u || tb[0] != 0xBBBB0002u) { bad = "a job's write did not land in its own context's memory"; goto out; }
    /* a write where nothing is mapped: reported, and it lands nowhere */
    uint32_t n2 = write_ib(ia2, VA_NONE, 0xDEAD0003u);
    uint32_t s2 = pol_gfx_submit(pol_vm_id(A), VA_IB + 4096, n2);
    if (pol_gfx_wait(s2, 1000)) { bad = "the stray job never finished"; goto out; }
    if (!pol_vm_fault(&fv, &fa) || fv != pol_vm_id(A) || fa != VA_NONE) { bad = "the stray write was not reported as a fault"; goto out; }
    if (ta[0] != 0xAAAA0001u || tb[0] != 0xBBBB0002u) { bad = "the stray write landed in mapped memory"; goto out; }
out:
    if (A) pol_vm_destroy(A);
    if (B) pol_vm_destroy(B);
    if (bad) {
        ksnprintf(why, (size_t)cap, "failed: %s (A %08x, B %08x)", bad, ta[0], tb[0]);
        return -1;
    }
    ksnprintf(why, (size_t)cap, "two address spaces kept apart; a stray write faulted (context %u, 0x%llx) and landed nowhere",
              fv, (unsigned long long)fa);
    return 0;
}
