/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Polaris's graphics engine bring-up (kernel/polaris_gfx.c) on a model card:
 * the registers an array; a model RLC and command processor that take the
 * microcode word by word through their data ports, run only once the RLC is
 * on, the CP unhalted and its firmware all there, and then execute the ring's
 * PM4 packets - every GPU address walked through the real GART page table
 * (kernel/polaris_gmc.c). The real firmware files are used.
 *   sh tools/tests/polaris_gfx.sh */
#include "../../kernel/types.h"
#include "../../kernel/kstring.h"
extern int printf(const char*, ...);
extern void exit(int);
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

/* memory below 2^40 (the page table's addresses): a static arena, the test built -no-pie */
static uint8_t g_arena[24u << 20] __attribute__((aligned(4096)));
static size_t g_used;
void* kmalloc_aligned(size_t n, size_t a) {
    g_used = (g_used + a - 1) / a * a;
    if (g_used + n > sizeof(g_arena)) return 0;
    void* p = g_arena + g_used;
    g_used += n;
    memset(p, 0, n);
    return p;
}
void* kmalloc(size_t n) { return kmalloc_aligned(n, 16); }
void kfree(void* p) { (void)p; }
void klog(const char* fmt, ...) { (void)fmt; }
#define SERIAL_H
static uint32_t g_ms;
uint32_t timer_ms(void) { return g_ms; }
void timer_sleep_ms(uint32_t ms) { g_ms += ms; }

/* the real firmware */
#define FW(name, file)                                                        \
    __asm__(".section .rodata\n.balign 4\n.global " #name "\n" #name ":\n"    \
            ".incbin \"firmware/amd/" file "\"\n.global " #name "_end\n" #name "_end:\n.byte 0\n.previous\n");
FW(pol_fw_pfp, "polaris10_pfp.bin")
FW(pol_fw_me,  "polaris10_me.bin")
FW(pol_fw_ce,  "polaris10_ce.bin")
FW(pol_fw_rlc, "polaris10_rlc.bin")
FW(pol_fw_licence, "LICENSE.amdgpu")
#define POLARIS_MODEL

#include "../../kernel/radeon.h"
static uint32_t g_regs[(256u << 10) / 4];
uint32_t rad_rd(radeon_t* r, uint32_t reg) { return reg + 4 <= r->mmio_size ? g_regs[reg / 4] : 0; }
void rad_wr(radeon_t* r, uint32_t reg, uint32_t v);
#include "../../kernel/polaris_gfx.c"      /* (polaris_gmc.c: its own object, linked) */
#include "../../third_party/amdgpu/gmc_8_1_d.h"
#include "../../third_party/amdgpu/bif_5_0_d.h"
#define MC_VM_FB_LOCATION__FB_TOP__SHIFT 0x10    /* (gmc_8_1_sh_mask.h) */
#define VM_CONTEXT1_PROTECTION_FAULT_STATUS__VMID__SHIFT 0x19
#define VM_CONTEXT1_CNTL__ENABLE_CONTEXT_MASK 0x1
#define VM_CONTEXT1_CNTL__PAGE_TABLE_DEPTH_MASK 0x6
#include "../../kernel/polaris_vm.h"             /* (polaris_vm.c: its own object, linked) */

/* ── the model card ── */
static int g_alive = 1;                    /* 0: the engine never runs anything */
static uint32_t g_n_pfp, g_n_ce, g_n_me, g_n_rlc, g_bad_word, g_fault, g_unknown, g_packets, g_ctx_regs;
static uint32_t g_rptr;

static uint32_t* host(uint64_t gpu) {      /* a GPU address, as the card would reach it */
    uint64_t p = pol_gart_translate(gpu);
    if (p == ~0ull) { g_fault++; return 0; }
    return (uint32_t*)(uintptr_t)p;
}
static uint32_t fw_word(const ucode_t* u, uint32_t i) { return i < u->n ? u->words[i] : 0xFFFFFFFFu; }

/* contexts 1-15: the card's MMU - the page directory and table in video memory
 * (the model's buffer, from MC 0), each level's valid bit, writes only where
 * the entry allows; a miss is reported in the shared fault registers and the
 * access goes to the dummy page (here: nowhere) */
static uint8_t* g_vram;
static uint32_t g_vm_faults;
#define M_PTE_ADDR 0x000000FFFFFFF000ull
static uint32_t* vm_host(uint32_t vmid, uint64_t va, int write) {
    if (!vmid) return host(va);
    uint32_t breg = vmid < 8 ? mmVM_CONTEXT0_PAGE_TABLE_BASE_ADDR + vmid : mmVM_CONTEXT8_PAGE_TABLE_BASE_ADDR + vmid - 8;
    uint64_t pfn = va >> 12;
    CHECK(g_regs[mmVM_CONTEXT1_CNTL] & VM_CONTEXT1_CNTL__ENABLE_CONTEXT_MASK);
    CHECK((g_regs[mmVM_CONTEXT1_CNTL] & VM_CONTEXT1_CNTL__PAGE_TABLE_DEPTH_MASK) == 1u << 1);    /* (two levels) */
    if (pfn <= g_regs[mmVM_CONTEXT1_PAGE_TABLE_END_ADDR]) {
        uint64_t pde = ((const uint64_t*)(g_vram + ((uint64_t)g_regs[breg] << 12)))[pfn >> 9];
        if (pde & 1) {
            uint64_t pte = ((const uint64_t*)(g_vram + (pde & M_PTE_ADDR)))[pfn & 511];
            if ((pte & 1) && (!write || (pte & (1u << 6)))) return (uint32_t*)(uintptr_t)((pte & M_PTE_ADDR) | (va & 0xFFF));
        }
    }
    g_regs[mmVM_CONTEXT1_PROTECTION_FAULT_STATUS] = vmid << VM_CONTEXT1_PROTECTION_FAULT_STATUS__VMID__SHIFT | 1u;
    g_regs[mmVM_CONTEXT1_PROTECTION_FAULT_ADDR] = (uint32_t)pfn;
    g_vm_faults++;
    return 0;
}

static void run(uint64_t gpu, uint32_t ndw, int depth, uint32_t vmid);
static void packet(const uint32_t* p, uint32_t* used, int depth, uint32_t vmid) {
    uint32_t h = p[0];
    if (h == CP_PACKET2) { *used = 1; return; }
    if (h == PKT3(PACKET3_NOP, 0x3FFF)) { g_unknown++; *used = 1; return; }   /* (the ring's filler: never reached) */
    if ((h >> 30) != 3) { g_unknown++; *used = 1; return; }
    uint32_t op = (h >> 8) & 0xFF, n = ((h >> 16) & 0x3FFF) + 1;
    const uint32_t* b = p + 1;
    *used = n + 1;
    g_packets++;
    switch (op) {
    case PACKET3_SET_UCONFIG_REG:
        for (uint32_t i = 1; i < n; i++) g_regs[PACKET3_SET_UCONFIG_REG_START + b[0] + i - 1] = b[i];
        break;
    case PACKET3_SET_CONTEXT_REG:
        CHECK(PACKET3_SET_CONTEXT_REG_START + b[0] + n - 1 <= PACKET3_SET_CONTEXT_REG_END + 1);
        g_ctx_regs += n - 1;
        for (uint32_t i = 1; i < n; i++) g_regs[PACKET3_SET_CONTEXT_REG_START + b[0] + i - 1] = b[i];
        break;
    case PACKET3_EVENT_WRITE_EOP: {
        CHECK(n == 5);
        uint32_t* d = host((uint64_t)b[1] | (uint64_t)(b[2] & 0xFFFF) << 32);
        if (d) *d = b[3];
        break; }
    case PACKET3_WRITE_DATA: {
        CHECK(((b[0] >> 8) & 0xF) == 5);              /* (to memory) */
        uint32_t* d = vm_host(vmid, (uint64_t)b[1] | (uint64_t)b[2] << 32, 1);
        for (uint32_t i = 3; d && i < n; i++) d[i - 3] = b[i];
        break; }
    case PACKET3_INDIRECT_BUFFER:
        CHECK(depth == 0);                              /* (no chaining) */
        run((uint64_t)b[0] | (uint64_t)(b[1] & 0xFFFF) << 32, b[2] & 0xFFFFF, depth + 1, (b[2] >> 24) & 0xF);
        break;
    case PACKET3_PREAMBLE_CNTL: case PACKET3_CONTEXT_CONTROL: case PACKET3_CLEAR_STATE: case PACKET3_SET_BASE:
        break;
    default:
        g_unknown++;
    }
}
static void run(uint64_t gpu, uint32_t ndw, int depth, uint32_t vmid) {
    uint32_t* p = vm_host(vmid, gpu, 0);           /* (an IB is fetched in its job's context) */
    for (uint32_t i = 0; p && i < ndw; ) { uint32_t u; packet(p + i, &u, depth, vmid); i += u; }
}

static ucode_t M_PFP, M_ME, M_CE, M_RLC;
void rad_wr(radeon_t* r, uint32_t reg, uint32_t v) {
    if (reg + 4 > r->mmio_size) return;
    uint32_t i = reg / 4;
    /* the microcode ports: each word compared with the file's */
    if (i == mmCP_PFP_UCODE_DATA) { if (v != fw_word(&M_PFP, g_n_pfp)) g_bad_word++; g_n_pfp++; return; }
    if (i == mmCP_CE_UCODE_DATA)  { if (v != fw_word(&M_CE, g_n_ce)) g_bad_word++; g_n_ce++; return; }
    if (i == mmCP_ME_RAM_DATA)    { if (v != fw_word(&M_ME, g_n_me)) g_bad_word++; g_n_me++; return; }
    if (i == mmRLC_GPM_UCODE_DATA){ if (v != fw_word(&M_RLC, g_n_rlc)) g_bad_word++; g_n_rlc++; return; }
    if (i == mmCP_PFP_UCODE_ADDR && v == 0) g_n_pfp = 0;
    if (i == mmCP_CE_UCODE_ADDR && v == 0) g_n_ce = 0;
    if (i == mmCP_ME_RAM_WADDR && v == 0) g_n_me = 0;
    if (i == mmRLC_GPM_UCODE_ADDR && v == 0) g_n_rlc = 0;
    g_regs[i] = v;
    if (i == mmVM_CONTEXT1_CNTL2 && (v & 1)) {      /* (the fault report cleared) */
        g_regs[mmVM_CONTEXT1_PROTECTION_FAULT_STATUS] = g_regs[mmVM_CONTEXT1_PROTECTION_FAULT_ADDR] = 0;
        g_regs[i] = v & ~1u;
    }
    if (i == mmCP_RB0_CNTL && (v & CP_RB0_CNTL__RB_RPTR_WR_ENA_MASK)) g_rptr = 0;
    if (i != mmCP_RB0_WPTR) return;
    /* the CP runs the ring - if it can */
    int halted = g_regs[mmCP_ME_CNTL] & (CP_ME_CNTL__ME_HALT_MASK | CP_ME_CNTL__PFP_HALT_MASK | CP_ME_CNTL__CE_HALT_MASK);
    int fw = g_n_pfp == M_PFP.n && g_n_ce == M_CE.n && g_n_me == M_ME.n && g_n_rlc == M_RLC.n;
    if (!g_alive || halted || !fw || !(g_regs[mmRLC_CNTL] & RLC_CNTL__RLC_ENABLE_F32_MASK)) return;
    uint64_t base = ((uint64_t)g_regs[mmCP_RB0_BASE] | (uint64_t)g_regs[mmCP_RB0_BASE_HI] << 32) << 8;
    uint32_t size_dw = 2u << (g_regs[mmCP_RB0_CNTL] & CP_RB0_CNTL__RB_BUFSZ_MASK);   /* (2^(BUFSZ+1) dwords) */
    uint32_t* ring = host(base);
    while (ring && g_rptr != v) {
        uint32_t u;
        packet(ring + g_rptr, &u, 0, 0);
        g_rptr = (g_rptr + u) & (size_dw - 1);
    }
    g_regs[mmCP_RB0_RPTR] = g_rptr;
    uint32_t* wb = host((uint64_t)g_regs[mmCP_RB0_RPTR_ADDR] | (uint64_t)(g_regs[mmCP_RB0_RPTR_ADDR_HI] & 0xFF) << 32);
    if (wb) *wb = g_rptr;
}

int main(void) {
    CHECK(ucode(pol_fw_pfp, pol_fw_pfp_end, &M_PFP) == 0 && ucode(pol_fw_me, pol_fw_me_end, &M_ME) == 0);
    CHECK(ucode(pol_fw_ce, pol_fw_ce_end, &M_CE) == 0 && ucode(pol_fw_rlc, pol_fw_rlc_end, &M_RLC) == 0);
    CHECK(M_PFP.n == 16788 / 4 && M_CE.n == 8596 / 4 && M_RLC.n == 16404 / 4);
    uint32_t lic;
    CHECK(pol_fw_notice(&lic) && lic > 100);
    /* a header that is not GFX 8's: refused */
    static uint8_t bad[300];
    memcpy(bad, pol_fw_pfp, sizeof(bad));
    bad[12] = 7;
    ucode_t u;
    CHECK(ucode(bad, bad + sizeof(bad), &u) == -1);

    radeon_t r;
    memset(&r, 0, sizeof(r));
    r.family = CHIP_POLARIS10;
    r.mmio = (volatile uint8_t*)g_regs;
    r.mmio_size = sizeof(g_regs);
    char why[200];
    CHECK(pol_gfx_init(&r, why, sizeof(why)) == -1 && strstr(why, "GART"));      /* (no GART yet) */

    /* the GART (an RX 580 8 GB, as tools/tests/polaris_gmc.c) */
    g_regs[mmMC_VM_FB_LOCATION] = 0x1FFu << MC_VM_FB_LOCATION__FB_TOP__SHIFT;
    g_regs[mmCONFIG_MEMSIZE] = 8192;
    uint8_t* vram = kmalloc_aligned(8u << 20, 4096);
    g_vram = vram;
    CHECK(pol_gmc_init(&r, (uintptr_t)vram, 8u << 20, 1u << 20, why, sizeof(why)) == 0);

    /* an engine that never runs: the first proof fails, the engine is halted again,
     * its pages unbound - and nothing waited forever */
    g_alive = 0;
    g_ms = 0;
    CHECK(pol_gfx_init(&r, why, sizeof(why)) == -1 && strstr(why, "scratch register") && g_ms < 1000);
    CHECK((g_regs[mmCP_ME_CNTL] & CP_ME_CNTL__ME_HALT_MASK) && !(g_regs[mmRLC_CNTL] & RLC_CNTL__RLC_ENABLE_F32_MASK));
    CHECK(!pol_gfx_ready() && pol_gart_translate(pol_gart_start()) != (uint64_t)(uintptr_t)g_mem);

    /* a working one */
    g_alive = 1;
    g_bad_word = 0;
    CHECK(pol_gfx_init(&r, why, sizeof(why)) == 0);
    CHECK(pol_gfx_ready() && strstr(why, "running"));
    /* the microcode: every word, in order, and the version written after it */
    CHECK(g_bad_word == 0 && g_n_pfp == M_PFP.n && g_n_ce == M_CE.n && g_n_me == M_ME.n && g_n_rlc == M_RLC.n);
    CHECK(g_regs[mmCP_PFP_UCODE_ADDR] == M_PFP.version && g_regs[mmCP_ME_RAM_WADDR] == M_ME.version);
    CHECK(g_regs[mmCP_CE_UCODE_ADDR] == M_CE.version && g_regs[mmRLC_GPM_UCODE_ADDR] == M_RLC.version);
    /* the RLC: on, clock and power gating off */
    CHECK((g_regs[mmRLC_CNTL] & RLC_CNTL__RLC_ENABLE_F32_MASK) && g_regs[mmRLC_PG_CNTL] == 0);
    CHECK(!(g_regs[mmRLC_CGCG_CGLS_CTRL] & (RLC_CGCG_CGLS_CTRL__CGCG_EN_MASK | RLC_CGCG_CGLS_CTRL__CGLS_EN_MASK)));
    /* the ring: 64 KiB (BUFSZ 13), in the GART, its read pointer written back */
    CHECK((g_regs[mmCP_RB0_CNTL] & CP_RB0_CNTL__RB_BUFSZ_MASK) == 13 && !(g_regs[mmCP_RB0_CNTL] & CP_RB0_CNTL__RB_RPTR_WR_ENA_MASK));
    CHECK(((uint64_t)g_regs[mmCP_RB0_BASE] << 8) == (pol_gart_start() & 0xFFFFFFFFFFull) &&
          (g_regs[mmCP_RB0_BASE_HI] == (uint32_t)(pol_gart_start() >> 40)));
    CHECK(g_wb[WB_RPTR] == g_wptr && g_regs[mmCP_RB_VMID] == 0 && g_regs[mmCP_MAX_CONTEXT] == 7);
    CHECK(!(g_regs[mmCP_RB_DOORBELL_CONTROL] & CP_RB_DOORBELL_CONTROL__DOORBELL_EN_MASK));
    /* what ran: the clear state (its context registers), the raster configuration, the proofs */
    CHECK(g_unknown == 0 && g_fault == 0 && g_ctx_regs > 100);
    CHECK(g_regs[mmPA_SC_RASTER_CONFIG] == (RB_MAP_PKR0(2) | RB_XSEL2(1) | SE_MAP(2) | SE_XSEL(1) | SE_YSEL(1)));
    CHECK(g_regs[mmSCRATCH_REG0] == 0xDEADBEEF && g_wb[WB_FENCE] == g_seq && g_seq == 2 && g_wb[WB_IB_TEST] == 0xDEADBEEF);
    /* step 4: the apps' address spaces */
    char vwhy[200];
    CHECK(pol_vm_selftest(vwhy, sizeof(vwhy)) == -1);                       /* (contexts not set up yet) */
    CHECK(pol_vm_init(6u << 20, 4096, vwhy, sizeof(vwhy)) == -1 && strstr(vwhy, "no room"));
    CHECK(pol_vm_init(1536u << 10, 6u << 20, vwhy, sizeof(vwhy)) == 0);
    CHECK(g_regs[mmVM_CONTEXT1_PAGE_TABLE_START_ADDR] == 0 && g_regs[mmVM_CONTEXT1_PAGE_TABLE_END_ADDR] == (uint32_t)((POL_VM_SIZE >> 12) - 1));
    CHECK(g_regs[mmVM_CONTEXT1_PROTECTION_FAULT_DEFAULT_ADDR] == (uint32_t)(pol_gmc_dummy() >> 12));
    uint32_t empty = g_regs[mmVM_CONTEXT0_PAGE_TABLE_BASE_ADDR + 1];
    for (uint32_t v = 1; v < 16; v++)
        CHECK(g_regs[v < 8 ? mmVM_CONTEXT0_PAGE_TABLE_BASE_ADDR + v : mmVM_CONTEXT8_PAGE_TABLE_BASE_ADDR + v - 8] == empty);
    CHECK(g_regs[mmVM_CONTEXT0_PAGE_TABLE_BASE_ADDR] == (uint32_t)((1u << 20) >> 12));       /* (the GART's untouched) */
    /* the proof: two spaces kept apart, a stray write faulted and lost */
    g_vm_faults = 0;
    CHECK(pol_vm_selftest(vwhy, sizeof(vwhy)) == 0);
    CHECK(strstr(vwhy, "kept apart") && g_vm_faults == 1 && g_unknown == 0 && g_fault == 0);
    CHECK(!g_regs[mmVM_CONTEXT1_PROTECTION_FAULT_STATUS]);                    /* (its report read and cleared) */
    for (uint32_t v = 1; v < 16; v++)                                       /* (both spaces gone: back on the empty directory) */
        CHECK(g_regs[v < 8 ? mmVM_CONTEXT0_PAGE_TABLE_BASE_ADDR + v : mmVM_CONTEXT8_PAGE_TABLE_BASE_ADDR + v - 8] == empty);
    /* all fifteen at once, then no more; the refusals; mappings each its own */
    pol_vm_t* vms[15];
    for (int i = 0; i < 15; i++) { vms[i] = pol_vm_create(); CHECK(vms[i] && pol_vm_id(vms[i]) == (uint32_t)i + 1); }
    CHECK(pol_vm_create() == NULL);
    uint64_t ph = 0x00ABC000ull;
    CHECK(pol_vm_map(vms[0], POL_VM_SIZE, &ph, 1, 1) == -1 && pol_vm_map(vms[0], 0x123, &ph, 1, 1) == -1);
    CHECK(pol_vm_map(vms[0], POL_VM_SIZE - 4096, &ph, 2, 1) == -1);
    CHECK(pol_vm_map(vms[0], 0x5000, &ph, 1, 0) == 0 && pol_vm_translate(vms[0], 0x5008) == 0x00ABC008ull);
    CHECK(pol_vm_translate(vms[1], 0x5008) == ~0ull && pol_vm_translate(vms[0], 0x6000) == ~0ull);
    CHECK(pol_vm_map(vms[14], POL_VM_SIZE - 4096, &ph, 1, 1) == 0 && pol_vm_translate(vms[14], POL_VM_SIZE - 4096) == ph);
    pol_vm_unmap(vms[0], 0x5000, 1);
    CHECK(pol_vm_translate(vms[0], 0x5008) == ~0ull);
    for (int i = 0; i < 15; i++) pol_vm_destroy(vms[i]);
    CHECK(pol_vm_create() != NULL);                                         /* (their pool and contexts given back) */
    printf("PASS: Polaris VM contexts model (two address spaces apart, a stray write faulted, 15 contexts)\n");
    printf("PASS: Polaris graphics engine model (%u packets, %u context registers of clear state; PFP %u ME %u CE %u RLC %u words)\n",
           g_packets, g_ctx_regs, M_PFP.n, M_ME.n, M_CE.n, M_RLC.n);
    return 0;
}
