/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Polaris (RX 400 / 500): the memory controller and the GART - GPU.md,
 * section 9, step 2. After Linux's gmc_v8_0.c (MIT): gmc_v8_0_mc_program
 * and gmc_v8_0_gart_enable, the register fields from AMD's own headers
 * (third_party/amdgpu). The video memory stays where the video BIOS put it
 * (MC_VM_FB_LOCATION, as amdgpu leaves it outside SR-IOV); the GART - VM
 * context 0, a one-level page table in video memory - is a 256 MiB window
 * of system memory placed as amdgpu_gmc_gart_location places it. Contexts
 * 1-15 (the apps' own address spaces) are step 4: left off here.
 * Written without the card at hand: experimental (gpu experimental on). */
#include "polaris_gmc.h"
#include "kheap.h"
#include "kstring.h"
#include "timer.h"
#include "serial.h"
#include "../third_party/amdgpu/gmc_8_1_d.h"
#include "../third_party/amdgpu/gmc_8_1_sh_mask.h"
#include "../third_party/amdgpu/bif_5_0_d.h"
#include "../third_party/amdgpu/bif_5_0_sh_mask.h"
#include "../third_party/amdgpu/oss_3_0_d.h"
#include "../third_party/amdgpu/oss_3_0_sh_mask.h"

/* a field of a register value, as Linux's REG_SET_FIELD / REG_GET_FIELD */
#define SETF(v, reg, field, x) \
    (((v) & ~(uint32_t)reg##__##field##_MASK) | (((uint32_t)(x) << reg##__##field##__SHIFT) & (uint32_t)reg##__##field##_MASK))
#define GETF(v, reg, field) (((v) & (uint32_t)reg##__##field##_MASK) >> reg##__##field##__SHIFT)

/* the page table's entries (amdgpu_vm.h's AMDGPU_PTE_*: GCN 1-4) */
#define PTE_VALID      (1ull << 0)
#define PTE_SYSTEM     (1ull << 1)
#define PTE_SNOOPED    (1ull << 2)
#define PTE_EXECUTABLE (1ull << 4)
#define PTE_READABLE   (1ull << 5)
#define PTE_WRITEABLE  (1ull << 6)
#define PTE_ADDR       0x000000FFFFFFF000ull       /* (40 bits) */

#define GART_SIZE      (256ull << 20)
#define GART_PAGES     ((uint32_t)(GART_SIZE >> 12))
#define MC_MASK        0xFFFFFFFFFFull             /* the memory controller's 40-bit space */
#define FOUR_GB        (1ull << 32)

static radeon_t* g_r;
static volatile uint64_t* g_table;               /* the page table, through the video memory BAR */
static uint64_t g_table_mc;                      /* ... as the memory controller sees it */
static uint8_t* g_dummy;                         /* where unbound pages read and write */
static uint64_t g_vram_start, g_vram_end, g_gart_start;
static uintptr_t g_vram_cpu;                     /* the video memory BAR, as the CPU writes it */
static uint64_t g_visible;
static uint32_t g_vram_mb;
static int g_up;
static char g_status[96] = "not started (gpu radeon 3d)";

static uint32_t R(uint32_t reg) { return rad_rd(g_r, reg * 4); }
static void W(uint32_t reg, uint32_t v) { rad_wr(g_r, reg * 4, v); }

/* the memory controller idle (gmc_v8_0_is_idle): 0, or -1 after 100 ms */
static int mc_wait_idle(void) {
    const uint32_t busy = SRBM_STATUS__MCB_BUSY_MASK | SRBM_STATUS__MCB_NON_DISPLAY_BUSY_MASK |
                          SRBM_STATUS__MCC_BUSY_MASK | SRBM_STATUS__MCD_BUSY_MASK | SRBM_STATUS__VMC_BUSY_MASK;
    uint32_t t0 = timer_ms();
    while (R(mmSRBM_STATUS) & busy) {
        if (timer_ms() - t0 > 100) return -1;
        timer_sleep_ms(1);
    }
    return 0;
}

/* writes to video memory reach it before the GPU reads them (vi_flush_hdp) */
static void hdp_flush(void) { W(mmHDP_MEM_COHERENCY_FLUSH_CNTL, 1); (void)R(mmHDP_MEM_COHERENCY_FLUSH_CNTL); }

/* context 0's translations forgotten (gmc_v8_0_flush_gpu_tlb, VMID 0) */
static void tlb_flush(void) { hdp_flush(); W(mmVM_INVALIDATE_REQUEST, 1u << 0); }

/* gmc_v8_0_init_golden_registers: the PRT apertures closed (their low end at
 * the top), Polaris 10's read arbitration */
static void golden(void) {
    if (g_r->family == CHIP_POLARIS10) W(mmMC_ARB_WTM_GRPWT_RD, R(mmMC_ARB_WTM_GRPWT_RD) & ~3u);
    for (uint32_t i = 0; i < 4; i++)
        W(mmVM_PRT_APERTURE0_LOW_ADDR + i, (R(mmVM_PRT_APERTURE0_LOW_ADDR + i) & ~0x0FFFFFFFu) | 0x0FFFFFFFu);
    /* the memory controller's microcode: Linux 4.19 loads its own unless this
     * reads 0 (gmc_v8_0_polaris_mc_load_microcode). Only said here, for a real
     * card's log: the video BIOS's runs, the memory at the clock it set */
    W(mmMC_SEQ_IO_DEBUG_INDEX, 0x9F);
    uint32_t v = R(mmMC_SEQ_IO_DEBUG_DATA) & 0xF;
    klog("radeon: Polaris memory controller firmware: the video BIOS's (state %u%s)\n", v, v ? ": Linux would load its own" : "");
}

/* gmc_v8_0_mc_program, without the SR-IOV and VGA parts (the firmware's
 * screen is kept: its CRTC is not the VGA one) */
static int mc_program(void) {
    for (int i = 0, j = 0; i < 32; i++, j += 6)                /* the HDP's surface registers cleared */
        for (int k = 0; k < 5; k++) W(0xb05 + (uint32_t)j + (uint32_t)k, 0);
    W(mmHDP_REG_COHERENCY_FLUSH_CNTL, 0);
    if (mc_wait_idle() != 0) return -1;
    W(mmMC_VM_SYSTEM_APERTURE_LOW_ADDR, (uint32_t)(g_vram_start >> 12));
    W(mmMC_VM_SYSTEM_APERTURE_HIGH_ADDR, (uint32_t)(g_vram_end >> 12));
    W(mmMC_VM_SYSTEM_APERTURE_DEFAULT_ADDR, (uint32_t)(g_vram_start >> 12));
    /* no AGP aperture: its top below its bottom */
    W(mmMC_VM_AGP_BASE, 0);
    W(mmMC_VM_AGP_TOP, 0);
    W(mmMC_VM_AGP_BOT, MC_VM_AGP_BOT__AGP_BOT_MASK >> MC_VM_AGP_BOT__AGP_BOT__SHIFT);
    if (mc_wait_idle() != 0) return -1;
    W(mmBIF_FB_EN, BIF_FB_EN__FB_READ_EN_MASK | BIF_FB_EN__FB_WRITE_EN_MASK);
    W(mmHDP_MISC_CNTL, SETF(R(mmHDP_MISC_CNTL), HDP_MISC_CNTL, FLUSH_INVALIDATE_CACHE, 0));
    W(mmHDP_HOST_PATH_CNTL, R(mmHDP_HOST_PATH_CNTL));
    return 0;
}

/* gmc_v8_0_gart_enable for context 0 (fragments of 64 KiB, amdgpu's VI default) */
static void gart_enable(void) {
    uint32_t t = R(mmMC_VM_MX_L1_TLB_CNTL);
    t = SETF(t, MC_VM_MX_L1_TLB_CNTL, ENABLE_L1_TLB, 1);
    t = SETF(t, MC_VM_MX_L1_TLB_CNTL, ENABLE_L1_FRAGMENT_PROCESSING, 1);
    t = SETF(t, MC_VM_MX_L1_TLB_CNTL, SYSTEM_ACCESS_MODE, 3);
    t = SETF(t, MC_VM_MX_L1_TLB_CNTL, ENABLE_ADVANCED_DRIVER_MODEL, 1);
    t = SETF(t, MC_VM_MX_L1_TLB_CNTL, SYSTEM_APERTURE_UNMAPPED_ACCESS, 0);
    W(mmMC_VM_MX_L1_TLB_CNTL, t);
    t = R(mmVM_L2_CNTL);
    t = SETF(t, VM_L2_CNTL, ENABLE_L2_CACHE, 1);
    t = SETF(t, VM_L2_CNTL, ENABLE_L2_FRAGMENT_PROCESSING, 1);
    t = SETF(t, VM_L2_CNTL, ENABLE_L2_PTE_CACHE_LRU_UPDATE_BY_WRITE, 1);
    t = SETF(t, VM_L2_CNTL, ENABLE_L2_PDE0_CACHE_LRU_UPDATE_BY_WRITE, 1);
    t = SETF(t, VM_L2_CNTL, EFFECTIVE_L2_QUEUE_SIZE, 7);
    t = SETF(t, VM_L2_CNTL, CONTEXT1_IDENTITY_ACCESS_MODE, 1);
    t = SETF(t, VM_L2_CNTL, ENABLE_DEFAULT_PAGE_OUT_TO_SYSTEM_MEMORY, 1);
    W(mmVM_L2_CNTL, t);
    t = R(mmVM_L2_CNTL2);
    t = SETF(t, VM_L2_CNTL2, INVALIDATE_ALL_L1_TLBS, 1);
    t = SETF(t, VM_L2_CNTL2, INVALIDATE_L2_CACHE, 1);
    W(mmVM_L2_CNTL2, t);
    const uint32_t frag = 4;
    t = R(mmVM_L2_CNTL3);
    t = SETF(t, VM_L2_CNTL3, L2_CACHE_BIGK_ASSOCIATIVITY, 1);
    t = SETF(t, VM_L2_CNTL3, BANK_SELECT, frag);
    t = SETF(t, VM_L2_CNTL3, L2_CACHE_BIGK_FRAGMENT_SIZE, frag);
    W(mmVM_L2_CNTL3, t);
    /* the page tables in video memory, not system memory: every request bit clear */
    t = R(mmVM_L2_CNTL4);
    t = SETF(t, VM_L2_CNTL4, VMC_TAP_CONTEXT0_PDE_REQUEST_PHYSICAL, 0);
    t = SETF(t, VM_L2_CNTL4, VMC_TAP_CONTEXT0_PDE_REQUEST_SHARED, 0);
    t = SETF(t, VM_L2_CNTL4, VMC_TAP_CONTEXT0_PDE_REQUEST_SNOOP, 0);
    t = SETF(t, VM_L2_CNTL4, VMC_TAP_CONTEXT0_PTE_REQUEST_PHYSICAL, 0);
    t = SETF(t, VM_L2_CNTL4, VMC_TAP_CONTEXT0_PTE_REQUEST_SHARED, 0);
    t = SETF(t, VM_L2_CNTL4, VMC_TAP_CONTEXT0_PTE_REQUEST_SNOOP, 0);
    t = SETF(t, VM_L2_CNTL4, VMC_TAP_CONTEXT1_PDE_REQUEST_PHYSICAL, 0);
    t = SETF(t, VM_L2_CNTL4, VMC_TAP_CONTEXT1_PDE_REQUEST_SHARED, 0);
    t = SETF(t, VM_L2_CNTL4, VMC_TAP_CONTEXT1_PDE_REQUEST_SNOOP, 0);
    t = SETF(t, VM_L2_CNTL4, VMC_TAP_CONTEXT1_PTE_REQUEST_PHYSICAL, 0);
    t = SETF(t, VM_L2_CNTL4, VMC_TAP_CONTEXT1_PTE_REQUEST_SHARED, 0);
    t = SETF(t, VM_L2_CNTL4, VMC_TAP_CONTEXT1_PTE_REQUEST_SNOOP, 0);
    W(mmVM_L2_CNTL4, t);
    /* context 0: the GART */
    W(mmVM_CONTEXT0_PAGE_TABLE_START_ADDR, (uint32_t)(g_gart_start >> 12));
    W(mmVM_CONTEXT0_PAGE_TABLE_END_ADDR, (uint32_t)((g_gart_start + GART_SIZE - 1) >> 12));
    W(mmVM_CONTEXT0_PAGE_TABLE_BASE_ADDR, (uint32_t)(g_table_mc >> 12));
    W(mmVM_CONTEXT0_PROTECTION_FAULT_DEFAULT_ADDR, (uint32_t)(((uint64_t)(uintptr_t)g_dummy & PTE_ADDR) >> 12));
    W(mmVM_CONTEXT0_CNTL2, 0);
    t = R(mmVM_CONTEXT0_CNTL);
    t = SETF(t, VM_CONTEXT0_CNTL, ENABLE_CONTEXT, 1);
    t = SETF(t, VM_CONTEXT0_CNTL, PAGE_TABLE_DEPTH, 0);
    t = SETF(t, VM_CONTEXT0_CNTL, RANGE_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
    W(mmVM_CONTEXT0_CNTL, t);
    W(mmVM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR, 0);
    W(mmVM_L2_CONTEXT1_IDENTITY_APERTURE_HIGH_ADDR, 0);
    W(mmVM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET, 0);
    /* contexts 1-15: off until step 4 gives them page tables */
    W(mmVM_CONTEXT1_CNTL, SETF(R(mmVM_CONTEXT1_CNTL), VM_CONTEXT1_CNTL, ENABLE_CONTEXT, 0));
    tlb_flush();
}

/* the CPU sees the same video memory it wrote (the BAR, a few words of the table's room) */
static int vram_reads_back(void) {
    static const uint64_t PAT[3] = { 0x0123456789ABCDEFull, 0xFEDCBA9876543210ull, 0 };
    for (int i = 0; i < 3; i++) {
        g_table[i] = PAT[i];
        if (g_table[i] != PAT[i]) return 0;
    }
    return 1;
}

static int fail(const char* what, char* why, int cap) {
    ksnprintf(g_status, sizeof(g_status), "failed: %s", what);
    kstrlcpy(why, g_status, (size_t)cap);
    klog("radeon: Polaris GART %s\n", g_status);
    return -1;
}

int pol_gmc_init(radeon_t* r, uintptr_t vram_cpu, uint64_t visible, uint64_t table_off, char* why, int cap) {
    if (g_up) { kstrlcpy(why, g_status, (size_t)cap); return 0; }
    g_r = r;
    /* where the BIOS put the video memory (in 16 MiB units), and how much there is */
    uint32_t loc = R(mmMC_VM_FB_LOCATION);
    g_vram_start = (uint64_t)GETF(loc, MC_VM_FB_LOCATION, FB_BASE) << 24;
    g_vram_end = ((uint64_t)GETF(loc, MC_VM_FB_LOCATION, FB_TOP) << 24) | 0xFFFFFFull;
    g_vram_mb = R(mmCONFIG_MEMSIZE);
    if (!loc || g_vram_end <= g_vram_start || !g_vram_mb)
        return fail("the memory controller reads back nothing (FB_LOCATION / CONFIG_MEMSIZE 0)", why, cap);
    /* the page table: 8 bytes a page, in the CPU-visible video memory */
    uint64_t table_bytes = (uint64_t)GART_PAGES * 8u;
    if (table_off + table_bytes > visible) return fail("no room for the page table in the visible video memory", why, cap);
    g_vram_cpu = vram_cpu;
    g_visible = visible;
    g_table = (volatile uint64_t*)(vram_cpu + (uintptr_t)table_off);
    g_table_mc = g_vram_start + table_off;
    if (!vram_reads_back()) return fail("video memory does not read back through the BAR", why, cap);
    /* the GART: below the video memory if it fits there and that is the smaller gap,
     * else at the top of the 40-bit space - on a 4 GiB boundary (amdgpu_gmc_gart_location) */
    uint64_t size_bf = g_vram_start, size_af = MC_MASK - g_vram_end;
    if ((size_bf >= GART_SIZE && size_bf < size_af) || size_af < GART_SIZE) g_gart_start = 0;
    else g_gart_start = MC_MASK - GART_SIZE + 1;
    g_gart_start &= ~(FOUR_GB - 1);
    if (!g_dummy) g_dummy = kmalloc_aligned(4096, 4096);
    if (!g_dummy) return fail("out of memory", why, cap);
    memset(g_dummy, 0, 4096);
    for (uint32_t i = 0; i < GART_PAGES; i++) g_table[i] = ((uint64_t)(uintptr_t)g_dummy & PTE_ADDR) | PTE_VALID | PTE_SYSTEM | PTE_SNOOPED;
    hdp_flush();
    golden();
    if (mc_program() != 0) return fail("the memory controller stays busy", why, cap);
    gart_enable();
    /* what the card took: the registers as written */
    if (R(mmVM_CONTEXT0_PAGE_TABLE_BASE_ADDR) != (uint32_t)(g_table_mc >> 12) ||
        !GETF(R(mmVM_CONTEXT0_CNTL), VM_CONTEXT0_CNTL, ENABLE_CONTEXT))
        return fail("context 0 did not take its page table", why, cap);
    g_up = 1;
    ksnprintf(g_status, sizeof(g_status), "GART of %u MiB at MC 0x%llx, table at MC 0x%llx; video memory %u MiB at MC 0x%llx",
              (unsigned)(GART_SIZE >> 20), (unsigned long long)g_gart_start, (unsigned long long)g_table_mc,
              g_vram_mb, (unsigned long long)g_vram_start);
    kstrlcpy(why, g_status, (size_t)cap);
    klog("radeon: Polaris %s\n", g_status);
    return 0;
}

const char* pol_gmc_status(void) { return g_status; }
int pol_gmc_ready(void) { return g_up; }
uint64_t pol_gart_start(void) { return g_gart_start; }
uint32_t pol_gart_pages(void) { return GART_PAGES; }

uint64_t pol_gart_bind(uint32_t first, const uint64_t* phys, uint32_t n) {
    if (!g_up || first > GART_PAGES || n > GART_PAGES - first) return 0;
    for (uint32_t i = 0; i < n; i++)
        g_table[first + i] = (phys[i] & PTE_ADDR) | PTE_VALID | PTE_SYSTEM | PTE_SNOOPED | PTE_EXECUTABLE | PTE_READABLE | PTE_WRITEABLE;
    tlb_flush();
    return g_gart_start + ((uint64_t)first << 12);
}

void pol_gart_unbind(uint32_t first, uint32_t n) {
    if (!g_up || first > GART_PAGES || n > GART_PAGES - first) return;
    for (uint32_t i = 0; i < n; i++) g_table[first + i] = ((uint64_t)(uintptr_t)g_dummy & PTE_ADDR) | PTE_VALID | PTE_SYSTEM | PTE_SNOOPED;
    tlb_flush();
}

/* where a GPU address in the GART leads, as the card walks it (a check):
 * the physical address, or ~0 if it is outside the GART or not readable */
uint64_t pol_gart_translate(uint64_t gpu) {
    if (!g_up || gpu < g_gart_start || gpu >= g_gart_start + GART_SIZE) return ~0ull;
    uint64_t pte = g_table[(gpu - g_gart_start) >> 12];
    if (!(pte & PTE_VALID)) return ~0ull;
    return (pte & PTE_ADDR) | (gpu & 0xFFF);
}

/* for the VM contexts (gpu/polaris_vm.c): the card, the video memory as the
 * CPU and as the memory controller see it, the dummy page, the flushes */
radeon_t* pol_gmc_card(void) { return g_up ? g_r : NULL; }
uintptr_t pol_gmc_vram_cpu(void) { return g_vram_cpu; }
uint64_t pol_gmc_vram_start(void) { return g_vram_start; }
uint64_t pol_gmc_visible(void) { return g_visible; }
uint64_t pol_gmc_vram_size(void) { return (uint64_t)g_vram_mb << 20; }
uint64_t pol_gmc_dummy(void) { return (uint64_t)(uintptr_t)g_dummy & PTE_ADDR; }
void pol_gmc_hdp_flush(void) { hdp_flush(); }
