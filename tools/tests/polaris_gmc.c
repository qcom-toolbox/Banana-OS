/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Polaris's memory controller and GART (kernel/polaris_gmc.c) against a model:
 * the registers a plain array, the video memory a buffer. Checks what is
 * programmed (as gmc_v8_0.c does), where the GART goes, the page table's
 * entries and what the GPU reaches through them, and the refusals.
 *   sh tools/tests/polaris_gmc.sh */
#include "../../kernel/types.h"
#include "../../kernel/kstring.h"
extern int printf(const char*, ...);
extern void* calloc(size_t, size_t);
extern void* aligned_alloc(size_t, size_t);
extern void free(void*);
extern void exit(int);
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

void* kmalloc(size_t n) { return calloc(1, n ? n : 1); }
void* kmalloc_aligned(size_t n, size_t a) { void* p = aligned_alloc(a, (n + a - 1) / a * a); if (p) memset(p, 0, n); return p; }
void kfree(void* p) { free(p); }
void klog(const char* fmt, ...) { (void)fmt; }
#define SERIAL_H                                  /* (klog above stands in for kernel/serial.h) */
static uint32_t g_ms;
uint32_t timer_ms(void) { return g_ms; }
void timer_sleep_ms(uint32_t ms) { g_ms += ms; }

#define RADEON_MODEL
#include "../../kernel/radeon.h"
static uint32_t g_regs[(256u << 10) / 4];
uint32_t rad_rd(radeon_t* r, uint32_t reg) { return reg + 4 <= r->mmio_size ? *(volatile uint32_t*)(r->mmio + reg) : 0; }
void rad_wr(radeon_t* r, uint32_t reg, uint32_t v) { if (reg + 4 <= r->mmio_size) *(volatile uint32_t*)(r->mmio + reg) = v; }
#include "../../kernel/polaris_gmc.c"

#define REG(x) g_regs[(x)]

int main(void) {
    radeon_t r;
    memset(&r, 0, sizeof(r));
    r.family = CHIP_POLARIS10;
    r.mmio = (volatile uint8_t*)g_regs;
    r.mmio_size = sizeof(g_regs);
    /* an RX 580 8 GB as its BIOS leaves it: video memory at 0 .. 8 GiB */
    REG(mmMC_VM_FB_LOCATION) = (0x1FFu << MC_VM_FB_LOCATION__FB_TOP__SHIFT) | 0;
    REG(mmCONFIG_MEMSIZE) = 8192;
    const uint64_t visible = 4u << 20, table_off = 1u << 20;
    uint8_t* vram = kmalloc_aligned(visible, 4096);
    char why[160];

    /* refused: no room for the table; a memory controller that reads back nothing */
    CHECK(pol_gmc_init(&r, (uintptr_t)vram, visible, visible - 4096, why, sizeof(why)) == -1 && strstr(why, "no room"));
    REG(mmMC_VM_FB_LOCATION) = 0;
    CHECK(pol_gmc_init(&r, (uintptr_t)vram, visible, table_off, why, sizeof(why)) == -1 && strstr(why, "reads back nothing"));
    REG(mmMC_VM_FB_LOCATION) = 0x1FFu << MC_VM_FB_LOCATION__FB_TOP__SHIFT;
    /* refused: a memory controller that stays busy (and it did not hang: 100 ms) */
    REG(mmSRBM_STATUS) = SRBM_STATUS__VMC_BUSY_MASK;
    g_ms = 0;
    CHECK(pol_gmc_init(&r, (uintptr_t)vram, visible, table_off, why, sizeof(why)) == -1 && strstr(why, "busy") && g_ms <= 110);
    CHECK(!pol_gmc_ready());
    REG(mmSRBM_STATUS) = 0;

    CHECK(pol_gmc_init(&r, (uintptr_t)vram, visible, table_off, why, sizeof(why)) == 0);
    CHECK(pol_gmc_ready() && strstr(why, "GART of 256 MiB"));
    /* the GART: the video memory sits at the bottom, so at the top of the 40-bit space, on 4 GiB */
    uint64_t gs = pol_gart_start();
    CHECK(gs == 0xFF00000000ull && (gs & 0xFFFFFFFFull) == 0 && pol_gart_pages() == 65536);
    /* the memory controller (gmc_v8_0_mc_program) */
    CHECK(REG(mmMC_VM_SYSTEM_APERTURE_LOW_ADDR) == 0 && REG(mmMC_VM_SYSTEM_APERTURE_HIGH_ADDR) == (uint32_t)(((8ull << 30) - 1) >> 12));
    CHECK(REG(mmMC_VM_AGP_TOP) < REG(mmMC_VM_AGP_BOT));                       /* (no AGP aperture) */
    CHECK(REG(mmBIF_FB_EN) == (BIF_FB_EN__FB_READ_EN_MASK | BIF_FB_EN__FB_WRITE_EN_MASK));
    /* the TLB and the L2 cache (gmc_v8_0_gart_enable) */
    uint32_t l1 = REG(mmMC_VM_MX_L1_TLB_CNTL);
    CHECK(GETF(l1, MC_VM_MX_L1_TLB_CNTL, ENABLE_L1_TLB) && GETF(l1, MC_VM_MX_L1_TLB_CNTL, SYSTEM_ACCESS_MODE) == 3);
    CHECK(GETF(l1, MC_VM_MX_L1_TLB_CNTL, ENABLE_ADVANCED_DRIVER_MODEL) && !GETF(l1, MC_VM_MX_L1_TLB_CNTL, SYSTEM_APERTURE_UNMAPPED_ACCESS));
    uint32_t l2 = REG(mmVM_L2_CNTL);
    CHECK(GETF(l2, VM_L2_CNTL, ENABLE_L2_CACHE) && GETF(l2, VM_L2_CNTL, EFFECTIVE_L2_QUEUE_SIZE) == 7);
    CHECK(GETF(REG(mmVM_L2_CNTL3), VM_L2_CNTL3, BANK_SELECT) == 4 && GETF(REG(mmVM_L2_CNTL3), VM_L2_CNTL3, L2_CACHE_BIGK_FRAGMENT_SIZE) == 4);
    CHECK(REG(mmVM_L2_CNTL4) == 0);                                          /* (tables in video memory) */
    /* context 0: the window, its table, on; context 1: off */
    CHECK(REG(mmVM_CONTEXT0_PAGE_TABLE_START_ADDR) == (uint32_t)(gs >> 12));
    CHECK(REG(mmVM_CONTEXT0_PAGE_TABLE_END_ADDR) == (uint32_t)((gs + (256ull << 20) - 1) >> 12));
    CHECK(REG(mmVM_CONTEXT0_PAGE_TABLE_BASE_ADDR) == (uint32_t)(table_off >> 12));
    uint32_t c0 = REG(mmVM_CONTEXT0_CNTL);
    CHECK(GETF(c0, VM_CONTEXT0_CNTL, ENABLE_CONTEXT) && GETF(c0, VM_CONTEXT0_CNTL, PAGE_TABLE_DEPTH) == 0);
    CHECK(GETF(c0, VM_CONTEXT0_CNTL, RANGE_PROTECTION_FAULT_ENABLE_DEFAULT));
    CHECK(!GETF(REG(mmVM_CONTEXT1_CNTL), VM_CONTEXT1_CNTL, ENABLE_CONTEXT));
    CHECK(REG(mmVM_INVALIDATE_REQUEST) & 1);
    CHECK(REG(mmHDP_MEM_COHERENCY_FLUSH_CNTL) == 1);
    /* the table: every page the dummy one, readable by nothing but valid (no faults) */
    const uint64_t* table = (const uint64_t*)(vram + table_off);
    uint64_t dummy = table[0] & PTE_ADDR;
    CHECK(dummy && (dummy & 0xFFF) == 0 && table[65535] == table[0]);
    CHECK(REG(mmVM_CONTEXT0_PROTECTION_FAULT_DEFAULT_ADDR) == (uint32_t)(dummy >> 12));
    CHECK(pol_gart_translate(gs + 5 * 4096 + 12) == dummy + 12);
    /* bound pages: where the GPU's accesses go; out of range: refused */
    uint64_t phys[3] = { 0x12345000ull, 0xABCDE000ull, 0x7F0001000ull };
    uint64_t a = pol_gart_bind(100, phys, 3);
    CHECK(a == gs + 100 * 4096);
    CHECK(pol_gart_translate(a) == 0x12345000ull && pol_gart_translate(a + 4096 + 0x80) == 0xABCDE080ull);
    CHECK(pol_gart_translate(a + 2 * 4096) == 0x7F0001000ull);
    CHECK((table[100] & (PTE_VALID | PTE_SYSTEM | PTE_SNOOPED | PTE_READABLE | PTE_WRITEABLE)) ==
          (PTE_VALID | PTE_SYSTEM | PTE_SNOOPED | PTE_READABLE | PTE_WRITEABLE));
    CHECK(pol_gart_bind(65535, phys, 2) == 0 && pol_gart_bind(70000, phys, 1) == 0);
    CHECK(pol_gart_translate(gs - 4096) == ~0ull && pol_gart_translate(gs + (256ull << 20)) == ~0ull);
    REG(mmVM_INVALIDATE_REQUEST) = 0;
    pol_gart_unbind(100, 3);
    CHECK(pol_gart_translate(a) == dummy && (REG(mmVM_INVALIDATE_REQUEST) & 1));
    printf("PASS: Polaris memory controller and GART model (GART at 0x%llx, table at MC 0x%llx)\n",
           (unsigned long long)gs, (unsigned long long)table_off);
    return 0;
}
