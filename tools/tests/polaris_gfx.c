/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Polaris's graphics engine bring-up (gpu/polaris_gfx.c) on a model card:
 * the registers an array; a model RLC and command processor that take the
 * microcode word by word through their data ports, run only once the RLC is
 * on, the CP unhalted and its firmware all there, and then execute the ring's
 * PM4 packets - every GPU address walked through the real GART page table
 * (gpu/polaris_gmc.c). The real firmware files are used.
 *   sh tools/tests/polaris_gfx.sh
 * tools/tests/amdgpu_host includes it with POLARIS_PRELOAD (its own arena,
 * a bigger card, no main) to run Mesa's radeonsi on the same model. */
#include "../../kernel/types.h"
#include "../../kernel/kstring.h"
extern int printf(const char*, ...);
extern void exit(int);
#ifdef POLARIS_PRELOAD               /* (inside a driver: no exit handlers - they would call back in) */
extern int fflush(void*);
extern void _exit(int);
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fflush(0); _exit(1); } } while (0)
#else
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
#endif

/* memory below 2^40 (the page table's addresses): a static arena, the test built -no-pie
 * (amdgpu_host: one the preload maps low) */
#ifdef POLARIS_PRELOAD
#define ARENA_BYTES POLARIS_PRELOAD_ARENA
static uint8_t* g_arena;
#else
#define ARENA_BYTES (48u << 20)
static uint8_t g_arena[ARENA_BYTES] __attribute__((aligned(4096)));
#endif
static size_t g_used;
void* kmalloc_aligned(size_t n, size_t a) {
    g_used = (g_used + a - 1) / a * a;
    if (g_used + n > ARENA_BYTES) return 0;
    void* p = g_arena + g_used;
    g_used += n;
    memset(p, 0, n);
    return p;
}
void* kmalloc(size_t n) { return kmalloc_aligned(n, 16); }
void kfree(void* p) { (void)p; }
void klog(const char* fmt, ...) { (void)fmt; }
uint16_t pci_read16(uint8_t b, uint8_t d, uint8_t f, uint8_t off) { (void)b; (void)d; (void)f; (void)off; return 0; }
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
FW(pol_fw_mec, "polaris10_mec.bin")
FW(pol_fw_sdma0, "polaris10_sdma.bin")
FW(pol_fw_sdma1, "polaris10_sdma1.bin")
FW(pol_fw_licence, "LICENSE.amdgpu")
#define POLARIS_MODEL

#include "../../gpu/radeon.h"
static uint32_t g_regs[(256u << 10) / 4];
uint32_t rad_rd(radeon_t* r, uint32_t reg) { return reg + 4 <= r->mmio_size ? g_regs[reg / 4] : 0; }
void rad_wr(radeon_t* r, uint32_t reg, uint32_t v);
static uint32_t g_aclk = 0x1FF1C;             /* (the SMC's CG_ACLK_CNTL) */
uint32_t rad_smc_rd(radeon_t* r, uint32_t ix) { (void)r; return ix == 0xC05000DCu ? g_aclk : 0; }
void rad_smc_wr(radeon_t* r, uint32_t ix, uint32_t v) { (void)r; if (ix == 0xC05000DCu) g_aclk = v; }
#include "../../gpu/polaris_gfx.c"      /* (polaris_gmc.c: its own object, linked) */
#include "../../third_party/amdgpu/gmc_8_1_d.h"
#include "../../third_party/amdgpu/bif_5_0_d.h"
#define MC_VM_FB_LOCATION__FB_TOP__SHIFT 0x10    /* (gmc_8_1_sh_mask.h) */
#define VM_CONTEXT1_PROTECTION_FAULT_STATUS__VMID__SHIFT 0x19
#define VM_CONTEXT1_CNTL__ENABLE_CONTEXT_MASK 0x1
#define VM_CONTEXT1_CNTL__PAGE_TABLE_DEPTH_MASK 0x6
#include "../../gpu/polaris_vm.h"             /* (polaris_vm.c: its own object, linked) */
#include "../../third_party/amdgpu/oss_3_0_d.h"
#include "../../third_party/amdgpu/oss_3_0_sh_mask.h"
/* gfx_v8_0.c's tiling macros and gfx_8_0_enum.h's values, to check the tables */
#define ARRAY_MODE(x) ((x) << GB_TILE_MODE0__ARRAY_MODE__SHIFT)
#define PIPE_CONFIG(x) ((x) << GB_TILE_MODE0__PIPE_CONFIG__SHIFT)
#define TILE_SPLIT(x) ((x) << GB_TILE_MODE0__TILE_SPLIT__SHIFT)
#define MICRO_TILE_MODE_NEW(x) ((x) << GB_TILE_MODE0__MICRO_TILE_MODE_NEW__SHIFT)
#define BANK_WIDTH(x) ((x) << GB_MACROTILE_MODE0__BANK_WIDTH__SHIFT)
#define BANK_HEIGHT(x) ((x) << GB_MACROTILE_MODE0__BANK_HEIGHT__SHIFT)
#define MACRO_TILE_ASPECT(x) ((x) << GB_MACROTILE_MODE0__MACRO_TILE_ASPECT__SHIFT)
#define NUM_BANKS(x) ((x) << GB_MACROTILE_MODE0__NUM_BANKS__SHIFT)
enum { ARRAY_LINEAR_ALIGNED = 1, ARRAY_2D_TILED_THIN1 = 4, ADDR_SURF_DEPTH_MICRO_TILING = 2, ADDR_SURF_TILE_SPLIT_64B = 0,
       ADDR_SURF_P8_32x32_16x16 = 12, ADDR_SURF_16_BANK = 3, ADDR_SURF_BANK_WIDTH_1 = 0, ADDR_SURF_BANK_HEIGHT_4 = 2,
       ADDR_SURF_MACRO_ASPECT_4 = 2 };

/* ── the model card ── */
static int g_alive = 1;                    /* 0: the engine never runs anything */
static uint32_t g_n_pfp, g_n_ce, g_n_me, g_n_rlc, g_bad_word, g_fault, g_unknown, g_packets, g_ctx_regs;
static uint32_t g_rptr;

static uint32_t* host(uint64_t gpu) {      /* a GPU address, as the card would reach it */
    uint64_t p = pol_gart_translate(gpu);
    if (p == ~0ull) { g_fault++; return 0; }
    return (uint32_t*)(uintptr_t)p;
}
#ifndef M_VRAM_BYTES
#define M_VRAM_BYTES (16u << 20)
#endif
static uint8_t* g_vram;
static uint32_t* host0(uint64_t gpu) {     /* context 0: video memory (MC from 0 in the model), else the GART */
    return gpu < M_VRAM_BYTES ? (uint32_t*)(g_vram + gpu) : host(gpu);
}
static uint64_t g_fill_far;
static uint32_t g_hdp_flush, g_hdp_inval, g_tlb_inval, g_vgt_flush, g_ctx_reload, g_pfp_sync, g_fills;
/* how jobs are framed: waits for the ring's last fence, buffer switches, the
 * constant engine's memory loaded; what is out of place - a write pointer off
 * a fetch block, a TLB flush with a job left running or after the HDP's flush */
static uint32_t g_pipe_sync, g_switch_buf, g_ce_load, g_unpadded, g_misordered, g_synced, g_hdp_open;
static void saw_tlb_inval(void) { g_tlb_inval++; if (!g_synced || g_hdp_open) g_misordered++; g_synced = 0; }
/* amdgpu_host: a driver's own jobs - draws (skipped), CP DMA, fences and
 * waits from inside an IB, chained IBs - taken, not checked as the kernel's */
static int g_lenient;
static int g_on_compute;                  /* (running the compute queue: its NOP padding, RELEASE_MEM) */
static uint32_t g_releases;
static uint32_t g_eops, g_cp_dma, g_cp_dma_bytes, g_ib_waits, g_draws, g_ops[256];
static uint32_t fw_word(const ucode_t* u, uint32_t i) { return i < u->n ? u->words[i] : 0xFFFFFFFFu; }

/* contexts 1-15: the card's MMU - the page directory and table in video memory
 * (the model's buffer, from MC 0), each level's valid bit, writes only where
 * the entry allows; a miss is reported in the shared fault registers and the
 * access goes to the dummy page (here: nowhere) */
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
            if ((pte & 1) && (!write || (pte & (1u << 6))))         /* (system memory, or video memory: its MC address) */
            {
                if (pte & 2) return (uint32_t*)(uintptr_t)((pte & M_PTE_ADDR) | (va & 0xFFF));
                uint64_t off = (pte & M_PTE_ADDR) - pol_gmc_vram_start();
                if (off < M_VRAM_BYTES || !g_lenient) return (uint32_t*)(g_vram + off + (va & 0xFFF));
                g_fault++;                                  /* (amdgpu_host: past the model's backing) */
                return 0;
            }
        }
    }
    g_regs[mmVM_CONTEXT1_PROTECTION_FAULT_STATUS] = vmid << VM_CONTEXT1_PROTECTION_FAULT_STATUS__VMID__SHIFT | 1u;
    g_regs[mmVM_CONTEXT1_PROTECTION_FAULT_ADDR] = (uint32_t)pfn;
    g_vm_faults++;
    return 0;
}

static void run(uint64_t gpu, uint32_t ndw, int depth, uint32_t vmid);
/* CP DMA (DMA_DATA from a job, radeonsi's buffer clears and copies): through the
 * job's context, page by page; SRC_SEL 0 / 3 memory, 2 the data; DST_SEL 0 / 3 */
static void cp_dma(uint32_t vmid, const uint32_t* b) {
    uint32_t ss = (b[0] >> 29) & 3, ds = (b[0] >> 20) & 3, c = b[5] & 0x1FFFFF;
    uint64_t src = (uint64_t)b[1] | (uint64_t)b[2] << 32, dst = (uint64_t)b[3] | (uint64_t)b[4] << 32;
    g_cp_dma++;
    if ((ds != 0 && ds != 3) || ss == 1) return;           /* (GDS: not modelled) */
    for (uint32_t i = 0; i < c; ) {
        uint32_t k = 4096 - (uint32_t)((dst + i) & 0xFFF);
        if (ss != 2 && 4096 - (uint32_t)((src + i) & 0xFFF) < k) k = 4096 - (uint32_t)((src + i) & 0xFFF);
        if (k > c - i) k = c - i;
        uint8_t* d = (uint8_t*)vm_host(vmid, dst + i, 1);
        if (ss == 2) { for (uint32_t j = 0; d && j + 4 <= k; j += 4) memcpy(d + j, &b[1], 4); }
        else {
            const uint8_t* q = (const uint8_t*)vm_host(vmid, src + i, 0);
            if (d && q) memmove(d, q, k);
        }
        i += k;
    }
    g_cp_dma_bytes += c;
}
static void packet(const uint32_t* p, uint32_t* used, int depth, uint32_t vmid) {
    uint32_t h = p[0];
    if (h == CP_PACKET2) { *used = 1; return; }
    if (h == PKT3(PACKET3_NOP, 0x3FFF)) { if (!g_lenient && depth) g_unknown++; *used = 1; return; }   /* (a ring's padding, a driver's IB's) */
    if ((h >> 30) != 3) { g_unknown++; *used = 1; return; }
    uint32_t op = (h >> 8) & 0xFF, n = ((h >> 16) & 0x3FFF) + 1;
    const uint32_t* b = p + 1;
    *used = n + 1;
    g_packets++;
    switch (op) {
    case PACKET3_SET_UCONFIG_REG:
        for (uint32_t i = 1; i < n; i++) g_regs[PACKET3_SET_UCONFIG_REG_START + (b[0] & 0xFFFF) + i - 1] = b[i];   /* (bits 28-31: an index) */
        break;
    case PACKET3_SET_CONTEXT_REG:
        CHECK(PACKET3_SET_CONTEXT_REG_START + (b[0] & 0xFFFF) + n - 1 <= PACKET3_SET_CONTEXT_REG_END + 1);
        g_ctx_regs += n - 1;
        for (uint32_t i = 1; i < n; i++) g_regs[PACKET3_SET_CONTEXT_REG_START + (b[0] & 0xFFFF) + i - 1] = b[i];
        break;
    case PACKET3_EVENT_WRITE_EOP: {
        CHECK(n == 5 && (depth == 0 || g_lenient));
        uint32_t sel = (b[2] >> 29) & 7;                /* (DATA_SEL: 1 32-bit, 2 64-bit; a driver's: 0 none, 3 the clock) */
        CHECK(sel == 1 || sel == 2 || (g_lenient && (sel == 0 || sel == 3)));
        uint64_t a = (uint64_t)b[1] | (uint64_t)(b[2] & 0xFFFF) << 32;
        uint32_t* d = sel == 0 ? 0 : depth ? vm_host(vmid, a, 1) : host0(a);
        if (d && sel == 3) { uint64_t t = (uint64_t)g_ms * 100000; d[0] = (uint32_t)t; d[1] = (uint32_t)(t >> 32); }
        else if (d) { d[0] = b[3]; if (sel == 2) d[1] = b[4]; }
        g_eops++;
        break; }
    case PACKET3_WRITE_DATA: {
        uint32_t dst = (b[0] >> 8) & 0xF;
        if (g_lenient && dst == 2) dst = 5;              /* (TC L2: memory too) */
        if (g_lenient && depth && dst != 5) break;      /* (a driver's register writes: not modelled) */
        CHECK(dst == 5 || dst == 0);                    /* (memory, or a register: only the ring's) */
        if (dst == 0) {
            CHECK(depth == 0 && n == 4);
            if (b[1] == mmVM_INVALIDATE_REQUEST) saw_tlb_inval();
            else if (b[1] == 0xbcc) { g_hdp_inval++; g_hdp_open = 0; }   /* (HDP_DEBUG0) */
            else CHECK(0);
            break;
        }
        uint32_t* d = vm_host(vmid, (uint64_t)b[1] | (uint64_t)b[2] << 32, 1);
        for (uint32_t i = 3; d && i < n; i++) d[i - 3] = b[i];
        break; }
    case PACKET3_WAIT_REG_MEM:
        if (g_lenient && depth) { g_ib_waits++; break; }   /* (everything before it is done: one CP, in order) */
        CHECK(depth == 0 && n == 6);
        if ((b[0] >> 4) & 1) {                          /* (memory: the ring's last fence, there already) */
            uint32_t* f = host((uint64_t)b[1] | (uint64_t)b[2] << 32);
            CHECK(f && *f == b[3] && b[4] == 0xFFFFFFFFu && (b[0] & 7) == 3 && ((b[0] >> 8) & 1) == !g_on_compute);
            g_pipe_sync++;
            g_synced = 1;
            break;
        }
        if (b[1] == mmGPU_HDP_FLUSH_REQ) { g_hdp_flush++; g_hdp_open = 1; }
        else CHECK(b[1] == mmVM_INVALIDATE_REQUEST);
        break;
    case PACKET3_PFP_SYNC_ME: CHECK(!g_on_compute); g_pfp_sync++; break;   /* (the MEC has no PFP) */
    case 0x8B: CHECK(!g_on_compute && n == 1); if (!depth) g_switch_buf++; break;   /* (SWITCH_BUFFER) */
    case PACKET3_RELEASE_MEM: {                         /* (the compute queue's fences) */
        CHECK(n == 6 && (g_on_compute || g_lenient));
        uint32_t sel = (b[1] >> 29) & 7;
        uint64_t a = (uint64_t)b[2] | (uint64_t)b[3] << 32;
        uint32_t* d = sel == 0 ? 0 : depth ? vm_host(vmid, a, 1) : host0(a);
        if (d) { d[0] = b[4]; if (sel == 2) d[1] = b[5]; }
        g_releases++;
        break; }
    case PACKET3_EVENT_WRITE: if (((b[0]) & 0x3F) == 0x07) g_vgt_flush++; break;
    case PACKET3_DMA_DATA: {                            /* (a fill: data to video memory, context 0) */
        if (g_lenient && depth) { cp_dma(vmid, b); break; }
        CHECK(depth == 0 && n == 6 && ((b[0] >> 29) & 3) == 2 && ((b[0] >> 20) & 3) == 0);
        uint64_t a = (uint64_t)b[3] | (uint64_t)b[4] << 32;        /* (control, data, -, destination, count) */
        uint32_t c = b[5] & 0x1FFFFF;
        if (a + c <= M_VRAM_BYTES) for (uint32_t i = 0; i < c / 4; i++) ((uint32_t*)(g_vram + a))[i] = b[1];
        else g_fill_far = a;                            /* (past the model's backing: where it went, kept) */
        g_fills++;
        break; }
    case PACKET3_INDIRECT_BUFFER:
        CHECK(depth == 0 || (g_lenient && depth < 64));   /* (no chaining - but a driver's IBs chain) */
        run((uint64_t)b[0] | (uint64_t)(b[1] & 0xFFFF) << 32, b[2] & 0xFFFFF, depth + 1, depth ? vmid : (b[2] >> 24) & 0xF);
        break;
    case PACKET3_CONTEXT_CONTROL:
        if (b[0] & 0x8001) g_ctx_reload++;
        if (b[0] & 0x10000000) g_ce_load++;
        break;
    case PACKET3_PREAMBLE_CNTL: case PACKET3_CLEAR_STATE: case PACKET3_SET_BASE:
        break;
    case 0x24: case 0x25: case 0x27: case 0x2C: case 0x2D: case 0x2E: case 0x30: case 0x35: case 0x38:   /* (the DRAW_ packets) */
        if (!g_lenient) { g_unknown++; break; }
        g_draws++;
        break;
    default:
        if (g_lenient) g_ops[op]++;                     /* (state, syncs, the rest of drawing: kept count of) */
        else g_unknown++;
    }
}
static void run(uint64_t gpu, uint32_t ndw, int depth, uint32_t vmid) {
    uint32_t* p = vm_host(vmid, gpu, 0);           /* (an IB is fetched in its job's context) */
    for (uint32_t i = 0; p && i < ndw; ) { uint32_t u; packet(p + i, &u, depth, vmid); i += u; }
}

static ucode_t M_PFP, M_ME, M_CE, M_RLC, M_MEC, M_SDMA[2];
/* (SDMA's microcode: IP version 3, not GFX 8 - the same header otherwise) */
static int ucode_sdma(const uint8_t* b, const uint8_t* end, ucode_t* u) {
    uint32_t size = le32(b), usize = le32(b + 20), uoff = le32(b + 24);
    if ((uint32_t)(end - b) < 36 || size > (uint32_t)(end - b) || (b[12] | b[13] << 8) != 3 || uoff + usize > size) return -1;
    u->words = (const uint32_t*)(b + uoff); u->n = usize / 4; u->version = le32(b + 16); u->feature = le32(b + 32);
    return 0;
}

/* ── the compute queue and the SDMA engines (gpu/polaris_rings.c) ──
 * the MEC runs its queue once its microcode is all in, the queue active,
 * its doorbell on and rung, the doorbell aperture open - every queue
 * register written while SRBM_GFX_CNTL selects ME 1, pipe 0, queue 0. An
 * SDMA engine runs its ring once its microcode is in, it is unhalted and
 * the ring on (its write pointer register, in bytes). */
static uint32_t g_n_mec, g_n_sdma[2], g_hqd_sel_bad, g_cp_rptr, g_dma_rptr[2];
static uint32_t g_cp_runs, g_dma_runs, g_dma_writes, g_dma_fences, g_doorbells;
static const uint32_t DMA_OFF_[2] = { 0, 0x200 };
static void dma_run(int e, uint64_t gpu, uint32_t ndw, int depth, uint32_t vmid);
static uint32_t* dma_host(uint32_t vmid, uint64_t a, int depth, int write) { return depth ? vm_host(vmid, a, write) : host(a); }
static void dma_copy(uint32_t vmid, int depth, uint64_t dst, uint64_t src, uint32_t bytes, int fill, uint32_t value) {
    for (uint32_t i = 0; i < bytes; ) {
        uint32_t k = 4096 - (uint32_t)((dst + i) & 0xFFF);
        if (!fill && 4096 - (uint32_t)((src + i) & 0xFFF) < k) k = 4096 - (uint32_t)((src + i) & 0xFFF);
        if (k > bytes - i) k = bytes - i;
        uint8_t* d = (uint8_t*)dma_host(vmid, dst + i, depth, 1);
        if (fill) { for (uint32_t j = 0; d && j + 4 <= k; j += 4) memcpy(d + j, &value, 4); }
        else { const uint8_t* q = (const uint8_t*)dma_host(vmid, src + i, depth, 0); if (d && q) memmove(d, q, k); }
        i += k;
    }
}
static void dma_packet(int e, const uint32_t* p, uint32_t* used, int depth, uint32_t vmid) {
    uint32_t h = p[0], op = h & 0xFF, sub = (h >> 8) & 0xFF;
    const uint32_t* b = p + 1;
    g_packets++;
    switch (op) {
    case 0: *used = 1 + ((h >> 16) & 0x3FFF); break;                      /* NOP (and its count) */
    case 2: {                                                             /* WRITE linear */
        CHECK(sub == 0);
        uint32_t c = b[2] & 0x3FFFFF;
        uint32_t* d = dma_host(vmid, (uint64_t)b[0] | (uint64_t)b[1] << 32, depth, 1);
        for (uint32_t k = 0; d && k < c; k++) d[k] = b[3 + k];
        g_dma_writes++;
        *used = 4 + c;
        break; }
    case 1:                                                               /* COPY linear */
        CHECK(sub == 0);
        dma_copy(vmid, depth, (uint64_t)b[4] | (uint64_t)b[5] << 32, (uint64_t)b[2] | (uint64_t)b[3] << 32, b[0] & 0x3FFFFF, 0, 0);
        *used = 7;
        break;
    case 11:                                                              /* CONST_FILL */
        dma_copy(vmid, depth, (uint64_t)b[0] | (uint64_t)b[1] << 32, 0, b[3] & 0x3FFFFF, 1, b[2]);
        *used = 5;
        break;
    case 5: {                                                             /* FENCE */
        uint32_t* d = dma_host(vmid, (uint64_t)b[0] | (uint64_t)b[1] << 32, depth, 1);
        if (d) d[0] = b[2];
        g_dma_fences++;
        *used = 4;
        break; }
    case 6: *used = 2; break;                                             /* TRAP */
    case 4:                                                               /* INDIRECT */
        CHECK(depth == 0 && (b[0] & 0x1F) == 0);
        dma_run(e, (uint64_t)b[0] | (uint64_t)b[1] << 32, b[2] & 0xFFFFF, 1, (h >> 16) & 0xF);
        *used = 6;
        break;
    case 8:                                                               /* POLL_REGMEM */
        if ((h >> 26) & 1) { CHECK(b[0] == (uint32_t)mmGPU_HDP_FLUSH_DONE << 2 && b[2] == (e ? 0x800u : 0x400u)); g_hdp_flush++; g_hdp_open = 1; }
        else if (((h >> 31) & 1) && !depth) {                             /* (memory: the ring's last fence) */
            uint32_t* f = host((uint64_t)b[0] | (uint64_t)b[1] << 32);
            CHECK(f && *f == b[2] && b[3] == 0xFFFFFFFFu && ((h >> 28) & 7) == 3);
            g_pipe_sync++;
            g_synced = 1;
        } else CHECK(b[0] == (uint32_t)mmVM_INVALIDATE_REQUEST << 2 || ((h >> 31) & 1));
        *used = 6;
        break;
    case 14:                                                              /* SRBM_WRITE: only the ring's */
        CHECK(depth == 0);
        if (b[0] == mmVM_INVALIDATE_REQUEST) saw_tlb_inval();
        else if (b[0] == 0xbcc) { g_hdp_inval++; g_hdp_open = 0; }
        else CHECK(0);
        *used = 3;
        break;
    default:
        g_unknown++;
        *used = 1;
    }
}
static void dma_run(int e, uint64_t gpu, uint32_t ndw, int depth, uint32_t vmid) {
    uint32_t* p = vm_host(vmid, gpu, 0);
    for (uint32_t i = 0; p && i < ndw; ) { uint32_t u; dma_packet(e, p + i, &u, depth, vmid); i += u; }
}
static void dma_ring(int e, uint32_t wptr_bytes) {
    uint32_t o = DMA_OFF_[e];
    int on = !(g_regs[mmSDMA0_F32_CNTL + o] & 1) && (g_regs[mmSDMA0_GFX_RB_CNTL + o] & SDMA0_GFX_RB_CNTL__RB_ENABLE_MASK) &&
             g_n_sdma[e] == M_SDMA[e].n && g_regs[mmSDMA0_UCODE_ADDR + o] == M_SDMA[e].version;
    if (!g_alive || !on) return;
    uint64_t base = ((uint64_t)g_regs[mmSDMA0_GFX_RB_BASE + o] | (uint64_t)g_regs[mmSDMA0_GFX_RB_BASE_HI + o] << 32) << 8;
    uint32_t size = 1u << ((g_regs[mmSDMA0_GFX_RB_CNTL + o] & SDMA0_GFX_RB_CNTL__RB_SIZE_MASK) >> SDMA0_GFX_RB_CNTL__RB_SIZE__SHIFT);
    uint32_t* ring = host(base);
    g_dma_runs++;
    while (ring && g_dma_rptr[e] != wptr_bytes / 4) {
        uint32_t u;
        dma_packet(e, ring + g_dma_rptr[e], &u, 0, 0);
        g_dma_rptr[e] = (g_dma_rptr[e] + u) & (size - 1);
    }
    uint32_t* wb = host((uint64_t)g_regs[mmSDMA0_GFX_RB_RPTR_ADDR_LO + o] | (uint64_t)g_regs[mmSDMA0_GFX_RB_RPTR_ADDR_HI + o] << 32);
    if (wb) *wb = g_dma_rptr[e] << 2;
}
/* the doorbell (polaris_rings.c's hook): the compute queue's, if it is that one */
void pol_model_doorbell(uint32_t index, uint32_t v) {
    g_doorbells++;
    uint32_t dc = g_regs[mmCP_HQD_PQ_DOORBELL_CONTROL];
    int ours = ((dc & CP_HQD_PQ_DOORBELL_CONTROL__DOORBELL_OFFSET_MASK) >> CP_HQD_PQ_DOORBELL_CONTROL__DOORBELL_OFFSET__SHIFT) == index &&
               (dc & CP_HQD_PQ_DOORBELL_CONTROL__DOORBELL_EN_MASK);
    int on = g_alive && ours && (g_regs[mmCP_HQD_ACTIVE] & 1) && g_regs[mmCP_MEC_CNTL] == 0 && g_n_mec == M_MEC.n &&
             g_regs[mmCP_MEC_ME1_UCODE_ADDR] == M_MEC.version && (g_regs[mmCP_PQ_STATUS] & CP_PQ_STATUS__DOORBELL_ENABLE_MASK) &&
             (g_regs[mmBIF_DOORBELL_APER_EN] & 1) && index >= (g_regs[mmCP_MEC_DOORBELL_RANGE_LOWER] >> 2) &&
             index <= (g_regs[mmCP_MEC_DOORBELL_RANGE_UPPER] >> 2);
    if (!on) return;
    uint64_t base = ((uint64_t)g_regs[mmCP_HQD_PQ_BASE] | (uint64_t)g_regs[mmCP_HQD_PQ_BASE_HI] << 32) << 8;
    uint32_t size = 2u << (g_regs[mmCP_HQD_PQ_CONTROL] & CP_HQD_PQ_CONTROL__QUEUE_SIZE_MASK);
    uint32_t* ring = host(base);
    g_cp_runs++;
    g_on_compute = 1;
    while (ring && g_cp_rptr != (v & (size - 1))) {
        uint32_t u;
        packet(ring + g_cp_rptr, &u, 0, 0);
        g_cp_rptr = (g_cp_rptr + u) & (size - 1);
    }
    g_on_compute = 0;
    g_regs[mmCP_HQD_PQ_RPTR] = g_cp_rptr;
    uint32_t* wb = host((uint64_t)g_regs[mmCP_HQD_PQ_RPTR_REPORT_ADDR] | (uint64_t)(g_regs[mmCP_HQD_PQ_RPTR_REPORT_ADDR_HI] & 0xFFFF) << 32);
    if (wb) *wb = g_cp_rptr;
}

void rad_wr(radeon_t* r, uint32_t reg, uint32_t v) {
    if (reg + 4 > r->mmio_size) return;
    uint32_t i = reg / 4;
    /* the microcode ports: each word compared with the file's */
    if (i == mmCP_PFP_UCODE_DATA) { if (v != fw_word(&M_PFP, g_n_pfp)) g_bad_word++; g_n_pfp++; return; }
    if (i == mmCP_CE_UCODE_DATA)  { if (v != fw_word(&M_CE, g_n_ce)) g_bad_word++; g_n_ce++; return; }
    if (i == mmCP_ME_RAM_DATA)    { if (v != fw_word(&M_ME, g_n_me)) g_bad_word++; g_n_me++; return; }
    if (i == mmRLC_GPM_UCODE_DATA){ if (v != fw_word(&M_RLC, g_n_rlc)) g_bad_word++; g_n_rlc++; return; }
    if (i == mmCP_MEC_ME1_UCODE_DATA) { if (v != fw_word(&M_MEC, g_n_mec)) g_bad_word++; g_n_mec++; return; }
    for (int e = 0; e < 2; e++)
        if (i == mmSDMA0_UCODE_DATA + DMA_OFF_[e]) { if (v != fw_word(&M_SDMA[e], g_n_sdma[e])) g_bad_word++; g_n_sdma[e]++; return; }
    if (i == mmCP_MEC_ME1_UCODE_ADDR && v == 0) g_n_mec = 0;
    for (int e = 0; e < 2; e++) if (i == mmSDMA0_UCODE_ADDR + DMA_OFF_[e] && v == 0) g_n_sdma[e] = 0;
    if (i >= mmCP_MQD_BASE_ADDR && i <= mmCP_HQD_ERROR && g_regs[mmSRBM_GFX_CNTL] != (1u << SRBM_GFX_CNTL__MEID__SHIFT))
        g_hqd_sel_bad++;                                /* (a queue register while another queue is selected) */
    if (i == mmCP_HQD_DEQUEUE_REQUEST && (v & 1)) { g_regs[mmCP_HQD_ACTIVE] = 0; }   /* (drained at once) */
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
    if (i == mmCP_HQD_PQ_RPTR) g_cp_rptr = v;
    for (int e = 0; e < 2; e++) {
        if (i == mmSDMA0_GFX_RB_RPTR + DMA_OFF_[e]) g_dma_rptr[e] = v / 4;
        if (i == mmSDMA0_GFX_RB_WPTR + DMA_OFF_[e]) dma_ring(e, v);
    }
    if (i != mmCP_RB0_WPTR) return;
    /* the CP runs the ring - if it can */
    int halted = g_regs[mmCP_ME_CNTL] & (CP_ME_CNTL__ME_HALT_MASK | CP_ME_CNTL__PFP_HALT_MASK | CP_ME_CNTL__CE_HALT_MASK);
    int fw = g_n_pfp == M_PFP.n && g_n_ce == M_CE.n && g_n_me == M_ME.n && g_n_rlc == M_RLC.n;
    if (!g_alive || halted || !fw || !(g_regs[mmRLC_CNTL] & RLC_CNTL__RLC_ENABLE_F32_MASK)) return;
    uint64_t base = ((uint64_t)g_regs[mmCP_RB0_BASE] | (uint64_t)g_regs[mmCP_RB0_BASE_HI] << 32) << 8;
    uint32_t size_dw = 2u << (g_regs[mmCP_RB0_CNTL] & CP_RB0_CNTL__RB_BUFSZ_MASK);   /* (2^(BUFSZ+1) dwords) */
    uint32_t* ring = host(base);
    if (v & 0xFF) g_unpadded++;                     /* (the CP fetches 256 dwords at a time) */
    while (ring && g_rptr != v) {
        uint32_t u;
        packet(ring + g_rptr, &u, 0, 0);
        g_rptr = (g_rptr + u) & (size_dw - 1);
    }
    g_regs[mmCP_RB0_RPTR] = g_rptr;
    uint32_t* wb = host((uint64_t)g_regs[mmCP_RB0_RPTR_ADDR] | (uint64_t)(g_regs[mmCP_RB0_RPTR_ADDR_HI] & 0xFF) << 32);
    if (wb) *wb = g_rptr;
}


/* ── step 5: gpu/amdgpu_drm.c (its own object, built with AMDGPU_MODEL) ──
 * what it takes from the rest of the kernel, here */
#include "../../gpu/amd_drm.h"
#include "../../gpu/i915_uapi.h"
#include "../../third_party/amdgpu/amdgpu_drm.h"
typedef struct uspace uspace_t;
static radeon_t* g_card_p;
static int g_app;                          /* (the app making the request: its space below) */
static uint8_t g_fake_us[2];
void* kzalloc(size_t n) { return kmalloc(n); }
#ifndef MODEL_KHEAP
#define MODEL_KHEAP (64u << 20)
#endif
uint32_t kheap_total_bytes(void) { return MODEL_KHEAP; }
uint64_t hmem_total_bytes(void) { return 0; }
void* upage_alloc(void) { return kmalloc_aligned(4096, 4096); }
void upage_free(void* p) { (void)p; }
static void (*g_meanwhile)(uint64_t just_read);     /* ("another thread of the app's", right after each read of its memory) */
int app_user_read(void* k, uint64_t from, uint64_t n) {
    if (!n) return 1;
    if (!from) return 0;
    memcpy(k, (const void*)(uintptr_t)from, (size_t)n);
    if (g_meanwhile) g_meanwhile(from);
    return 1;
}
int app_user_write(uint64_t to, const void* k, uint64_t n) { if (!n) return 1; if (!to) return 0; memcpy((void*)(uintptr_t)to, k, (size_t)n); return 1; }
/* what was just read made a wild value, by "the other thread" */
static uint32_t* g_spoil;
static int g_spoiled;
static void spoil(uint64_t from) { if (from == (uint64_t)(uintptr_t)g_spoil) { *g_spoil = 0x7FFFFFF0u; g_spoiled++; } }
uspace_t* app_user_space(void) { return (uspace_t*)&g_fake_us[g_app & 1]; }
static uint32_t g_maps, g_unmaps;
uintptr_t uvm_map_frames(uspace_t* us, const uint64_t* f, uint32_t n, int prot, int wc) {
    (void)us; (void)prot; (void)wc;
    for (uint32_t i = 1; i < n; i++) if (f[i] != f[0] + (uint64_t)i * 4096) return 0;   /* (the model's: in a row) */
    g_maps++;
    return (uintptr_t)f[0];
}
int uvm_forget_frames(uspace_t* us, uintptr_t a, const uint64_t* f, uint32_t n) { (void)us; (void)a; (void)n; (void)f; g_unmaps++; return 0; }
void task_yield(void) {}
static void (*g_asleep)(void);                     /* ("another thread of the app's", while this one waits) */
void task_sleep_ms(uint32_t ms) { g_ms += ms; if (g_asleep) g_asleep(); }
static uint64_t g_tick;                     /* (a counter that moves on each read: busy-wait delays end) */
uint64_t timer_counter(void) { g_tick += 1000; return (uint64_t)g_ms * 1000000 + g_tick; }
int mmio_map(uint64_t p, uint64_t n) { (void)p; (void)n; return 1; }
radeon_t* gpu_radeon_card(void) { return g_card_p; }
int gpu_radeon_3d(char* m, int c) { (void)m; (void)c; return 0; }
uint64_t gpu_radeon_display_end(void) { return 0; }
uint32_t pci_read32(uint8_t b, uint8_t d, uint8_t f, uint8_t o) { (void)b; (void)d; (void)f; return o == 8 ? 0xC7 : 0; }

static int io(int owner, unsigned long req, void* arg) { g_app = owner; return amd_drm_ioctl(owner, req, arg); }
#define IOC(dir, nr, type) DRM_IOC_(dir, nr, sizeof(type))
static uint32_t bo_new(int owner, uint64_t size, uint64_t dom, uint64_t flags) {
    union drm_amdgpu_gem_create c;
    memset(&c, 0, sizeof(c));
    c.in.bo_size = size; c.in.domains = dom; c.in.domain_flags = flags; c.in.alignment = 4096;
    CHECK(io(owner, DRM_IOCTL_AMDGPU_GEM_CREATE, &c) == 0 && c.out.handle);
    return c.out.handle;
}
static uint32_t* bo_map(int owner, uint32_t h) {
    union drm_amdgpu_gem_mmap m;
    memset(&m, 0, sizeof(m));
    m.in.handle = h;
    CHECK(io(owner, DRM_IOCTL_AMDGPU_GEM_MMAP, &m) == 0 && m.out.addr_ptr);
    return (uint32_t*)(uintptr_t)m.out.addr_ptr;
}
static int va(int owner, uint32_t h, uint32_t op, uint64_t at, uint64_t off, uint64_t size, uint32_t flags) {
    struct drm_amdgpu_gem_va v = { h, 0, op, flags, at, off, size };
    return io(owner, DRM_IOCTL_AMDGPU_GEM_VA, &v);
}
static int query(int owner, uint32_t what, void* out, uint32_t size, uint32_t a, uint32_t b) {
    struct drm_amdgpu_info q;
    memset(&q, 0, sizeof(q));
    q.return_pointer = (uint64_t)(uintptr_t)out; q.return_size = size; q.query = what;
    q.read_mmr_reg.dword_offset = a; q.read_mmr_reg.count = b;           /* (the union's first words) */
    if (what == AMDGPU_INFO_READ_MMR_REG) q.read_mmr_reg.instance = 0xFFFF;
    return io(owner, DRM_IOCTL_AMDGPU_INFO, &q);
}
/* the other thread gives a buffer's handle to a smaller one while the first waits to map it */
static uint32_t g_swap_h, g_swap_new;
static radeon_t* g_swap_card;
static void swap_bo(void) {
    g_asleep = NULL;
    g_alive = 1;                                                              /* (the stalled ring moves on) */
    rad_wr(g_swap_card, mmCP_RB0_WPTR * 4, g_regs[mmCP_RB0_WPTR]);
    struct drm_gem_close c = { g_swap_h, 0 };
    CHECK(io(1, IOC(1, 0x09, struct drm_gem_close), &c) == 0);
    g_swap_new = bo_new(1, 4096, AMDGPU_GEM_DOMAIN_GTT, 0);
}
/* a job: one IB (va, ndw), the buffers it names, optionally its own fence and a syncobj */
static uint32_t g_sub_ring, g_sub_in;              /* (the next submit's ring and syncobj in) */
static int submit(int owner, uint32_t ctx, uint64_t ib_va, uint32_t ndw, uint32_t ib_flags, uint32_t ip,
                  const uint32_t* bos, uint32_t nbo, uint32_t fence_bo, uint32_t sync_out, uint64_t* seq) {
    struct drm_amdgpu_cs_chunk_ib ib = { 0, ib_flags, ib_va, ndw * 4, ip, 0, g_sub_ring };
    struct drm_amdgpu_bo_list_entry ent[8];
    for (uint32_t i = 0; i < nbo; i++) ent[i] = (struct drm_amdgpu_bo_list_entry){ bos[i], 0 };
    struct drm_amdgpu_bo_list_in bl = { 0, 0, nbo, sizeof(ent[0]), (uint64_t)(uintptr_t)ent };
    struct drm_amdgpu_cs_chunk_fence fc = { fence_bo, 8 };
    struct drm_amdgpu_cs_chunk_sem so = { sync_out }, si = { g_sub_in };
    struct drm_amdgpu_cs_chunk ch[5];
    uint64_t ptr[5];
    uint32_t n = 0;
    ch[n++] = (struct drm_amdgpu_cs_chunk){ AMDGPU_CHUNK_ID_IB, sizeof(ib) / 4, (uint64_t)(uintptr_t)&ib };
    if (nbo) ch[n++] = (struct drm_amdgpu_cs_chunk){ AMDGPU_CHUNK_ID_BO_HANDLES, sizeof(bl) / 4, (uint64_t)(uintptr_t)&bl };
    if (fence_bo) ch[n++] = (struct drm_amdgpu_cs_chunk){ AMDGPU_CHUNK_ID_FENCE, sizeof(fc) / 4, (uint64_t)(uintptr_t)&fc };
    if (sync_out) ch[n++] = (struct drm_amdgpu_cs_chunk){ AMDGPU_CHUNK_ID_SYNCOBJ_OUT, 1, (uint64_t)(uintptr_t)&so };
    if (g_sub_in) ch[n++] = (struct drm_amdgpu_cs_chunk){ AMDGPU_CHUNK_ID_SYNCOBJ_IN, 1, (uint64_t)(uintptr_t)&si };
    for (uint32_t i = 0; i < n; i++) ptr[i] = (uint64_t)(uintptr_t)&ch[i];
    union drm_amdgpu_cs cs;
    memset(&cs, 0, sizeof(cs));
    cs.in.ctx_id = ctx; cs.in.num_chunks = n; cs.in.chunks = (uint64_t)(uintptr_t)ptr;
    int r = io(owner, DRM_IOCTL_AMDGPU_CS, &cs);
    if (seq) *seq = cs.out.handle;
    return r;
}
static uint32_t write_ib(uint32_t* ib, uint64_t dst, uint32_t value) {
    ib[0] = PKT3(PACKET3_WRITE_DATA, 3);
    ib[1] = WRITE_DATA_DST_SEL(5) | WR_CONFIRM;
    ib[2] = (uint32_t)dst;
    ib[3] = (uint32_t)(dst >> 32);
    ib[4] = value;
    return 5;
}

#ifndef POLARIS_PRELOAD
int main(void) {
    CHECK(ucode(pol_fw_pfp, pol_fw_pfp_end, &M_PFP) == 0 && ucode(pol_fw_me, pol_fw_me_end, &M_ME) == 0);
    CHECK(ucode(pol_fw_ce, pol_fw_ce_end, &M_CE) == 0 && ucode(pol_fw_rlc, pol_fw_rlc_end, &M_RLC) == 0);
    CHECK(M_PFP.n == 16788 / 4 && M_CE.n == 8596 / 4 && M_RLC.n == 16404 / 4);
    CHECK(ucode(pol_fw_mec, pol_fw_mec_end, &M_MEC) == 0 && ucode_sdma(pol_fw_sdma0, pol_fw_sdma0_end, &M_SDMA[0]) == 0 &&
          ucode_sdma(pol_fw_sdma1, pol_fw_sdma1_end, &M_SDMA[1]) == 0);
    CHECK(M_MEC.n == 262568 / 4 && M_SDMA[0].n == 12436 / 4 && M_MEC.version == 705 && M_SDMA[0].version == 58);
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
    uint8_t* vram = kmalloc_aligned(M_VRAM_BYTES, 4096);
    g_vram = vram;
    CHECK(pol_gmc_init(&r, (uintptr_t)vram, M_VRAM_BYTES, 1u << 20, why, sizeof(why)) == 0);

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
    CHECK(g_unknown == 0 && g_fault == 0 && g_ctx_regs > 100 && g_unpadded == 0 && g_wptr && !(g_wptr & 0xFF));
    CHECK(g_regs[mmPA_SC_RASTER_CONFIG] == (RB_MAP_PKR0(2) | RB_XSEL2(1) | SE_MAP(2) | SE_XSEL(1) | SE_YSEL(1)));
    CHECK(g_regs[mmSCRATCH_REG0] == 0xDEADBEEF && g_wb[WB_FENCE] == g_seq && g_seq == 2 && g_wb[WB_IB_TEST] == 0xDEADBEEF);
    /* step 5: set up for drawing first - Polaris 10's golden settings, its address
     * configuration (1 KiB rows: MC_ARB_RAMCFG's columns), tiling tables, all
     * 8 render backends and 36 compute units, each context's shader memory */
    const pol_gfx_cfg_t* cf = pol_gfx_config();
    CHECK(cf && cf->num_se == 4 && cf->cu_per_sh == 9 && cf->cu_active == 36 && cf->num_rbs == 8 && cf->rb_mask == 0xFF);
    CHECK(cf->gb_addr_config == 0x02011003 && g_regs[mmGB_ADDR_CONFIG] == 0x02011003);
    CHECK(g_regs[mmGB_TILE_MODE0] == (ARRAY_MODE(ARRAY_2D_TILED_THIN1) | PIPE_CONFIG(ADDR_SURF_P8_32x32_16x16) |
                                     TILE_SPLIT(ADDR_SURF_TILE_SPLIT_64B) | MICRO_TILE_MODE_NEW(ADDR_SURF_DEPTH_MICRO_TILING)));
    CHECK(g_regs[mmGB_TILE_MODE0 + 8] == (ARRAY_MODE(ARRAY_LINEAR_ALIGNED) | PIPE_CONFIG(ADDR_SURF_P8_32x32_16x16)));
    CHECK(g_regs[mmGB_MACROTILE_MODE0 + 9] == (BANK_WIDTH(ADDR_SURF_BANK_WIDTH_1) | BANK_HEIGHT(ADDR_SURF_BANK_HEIGHT_4) |
                                          MACRO_TILE_ASPECT(ADDR_SURF_MACRO_ASPECT_4) | NUM_BANKS(ADDR_SURF_16_BANK)));
    for (int i = 0; i < 32; i++) CHECK(cf->tile_mode[i] == g_regs[mmGB_TILE_MODE0 + i]);
    CHECK(g_regs[mmSQ_CONFIG] == 0x07180000 && g_regs[mmTCP_ADDR_CONFIG] == 0xf7 && g_regs[mmSPI_RESOURCE_RESERVE_EN_CU_1] == 0x00FF7FAF);
    CHECK(g_regs[mmPA_SC_RASTER_CONFIG] == 0x16000012 && g_regs[mmPA_SC_RASTER_CONFIG_1] == 0x2A);   /* (= Linux's golden) */
    /* the golden values' bits outside their masks (the L2 cache's control), the SMC's ACLK divider,
     * the memory controller's own golden settings */
    CHECK(g_regs[mmTCC_CTRL] == 0xF31FFF7F && (g_regs[mmRLC_CGCG_CGLS_CTRL] & 0x0001003C) == 0x0001003C && g_aclk == 0x1FF18);
    for (int i = 0; i < 4; i++) CHECK(g_regs[mmVM_PRT_APERTURE0_LOW_ADDR + i] == 0x0FFFFFFF);
    CHECK(g_regs[mmSH_MEM_BASES] == 0x2000 && g_regs[mmSRBM_GFX_CNTL] == 0 && (g_regs[mmSH_MEM_CONFIG] >> 3 & 3) == 3);
    /* 1 KiB -> 4 KiB rows; an RX 570: one compute unit and one render backend
     * of each shader engine fused off - the raster configuration steered round them */
    g_regs[mmMC_ARB_RAMCFG] = 2u << 6;
    g_regs[mmCC_GC_SHADER_ARRAY_CONFIG] = 1u << (16 + 8);
    g_regs[mmCC_RB_BACKEND_DISABLE] = 2u << 16;
    gpu_setup();
    CHECK(g_cfg.gb_addr_config == 0x22011003 && g_cfg.cu_active == 32 && g_cfg.cu_bitmap[3][0] == 0xFF && g_cfg.ao_mask == 0xFF00FF);
    CHECK(g_cfg.rb_mask == 0x55 && g_cfg.num_rbs == 4);
    CHECK(g_cfg.raster[2][0] == (RB_XSEL2(1) | SE_MAP(2) | SE_XSEL(1) | SE_YSEL(1)) && g_cfg.raster_1[0][0] == 0x2A);
    g_regs[mmMC_ARB_RAMCFG] = g_regs[mmCC_GC_SHADER_ARRAY_CONFIG] = g_regs[mmCC_RB_BACKEND_DISABLE] = 0;
    gpu_setup();
    CHECK(g_cfg.num_rbs == 8 && g_cfg.cu_active == 36 && g_cfg.raster[0][0] == 0x16000012);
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
    pol_vm_t* back = pol_vm_create();                                       /* (their pool and contexts given back) */
    CHECK(back && pol_vm_id(back) == 1);
    pol_vm_destroy(back);
    /* ── step 5: the amdgpu interface (gpu/amdgpu_drm.c), as an app's libdrm drives it ── */
    g_card_p = &r;
    r.pci.device = 0x67DF;                                                  /* (an RX 580) */
    r.clk.ref_freq = 10000; r.clk.default_sclk = 134000; r.clk.default_mclk = 200000;
    g_regs[0xfc3] = 1u << 28;                                               /* (PCIE_EFUSE4: revision 1) */
    g_regs[mmMC_SHARED_CHMAP] = 3u << 12;                                   /* (8 channels of 32 bits: 256) */
    CHECK(amd_drm_active());
    /* the device */
    struct drm_version ver;
    char name[16] = { 0 };
    memset(&ver, 0, sizeof(ver));
    ver.name_len = sizeof(name) - 1; ver.name = (uint64_t)(uintptr_t)name;
    CHECK(io(1, IOC(3, 0x00, struct drm_version), &ver) == 0 && !strcmp(name, "amdgpu") && ver.version_major == 3 && ver.version_minor >= 27);
    struct drm_get_cap cap = { DRM_CAP_SYNCOBJ, 0 };
    CHECK(io(1, IOC(3, 0x0C, struct drm_get_cap), &cap) == 0 && cap.value == 1);
    struct drm_amdgpu_info_device dev;
    CHECK(query(1, AMDGPU_INFO_DEV_INFO, &dev, sizeof(dev), 0, 0) == 0);
    CHECK(dev.device_id == 0x67DF && dev.family == AMDGPU_FAMILY_VI && dev.chip_rev == 1 && dev.external_rev == 0x51 && dev.pci_rev == 0xC7);
    CHECK(dev.num_shader_engines == 4 && dev.cu_active_number == 36 && dev.num_cu_per_sh == 9 && dev.cu_bitmap[3][0] == 0x1FF);
    CHECK(dev.num_rb_pipes == 8 && dev.enabled_rb_pipes_mask == 0xFF && dev.gpu_counter_freq == 100000 && dev.max_engine_clock == 1340000);
    CHECK(dev.virtual_address_offset == (2u << 20) && dev.virtual_address_max == POL_VM_SIZE - (2u << 20) && dev.vram_bit_width == 256);
    struct drm_amdgpu_info_hw_ip ip;
    CHECK(query(1, AMDGPU_INFO_HW_IP_INFO, &ip, sizeof(ip), AMDGPU_HW_IP_GFX, 0) == 0 && ip.available_rings == 1 && ip.hw_ip_version_major == 8);
    CHECK(query(1, AMDGPU_INFO_HW_IP_INFO, &ip, sizeof(ip), AMDGPU_HW_IP_DMA, 0) == 0 && ip.available_rings == 0);
    CHECK(query(1, AMDGPU_INFO_HW_IP_INFO, &ip, sizeof(ip), 99, 0) == -22);
    uint32_t regs[32];
    CHECK(query(1, AMDGPU_INFO_READ_MMR_REG, regs, 4, mmGB_ADDR_CONFIG, 1) == 0 && regs[0] == pol_gfx_config()->gb_addr_config);
    CHECK(query(1, AMDGPU_INFO_READ_MMR_REG, regs, 128, mmGB_TILE_MODE0, 32) == 0 && regs[13] == P10_TILE[13]);
    CHECK(query(1, AMDGPU_INFO_READ_MMR_REG, regs, 4, mmCP_RB0_BASE, 1) == -14);           /* (not for apps: EFAULT, as Linux) */
    struct drm_amdgpu_info_firmware fw;
    CHECK(query(1, AMDGPU_INFO_FW_VERSION, &fw, sizeof(fw), AMDGPU_INFO_FW_GFX_ME, 0) == 0 && fw.ver == M_ME.version && fw.feature);
    struct drm_amdgpu_memory_info mem;
    CHECK(query(1, AMDGPU_INFO_MEMORY, &mem, sizeof(mem), 0, 0) == 0 && mem.cpu_accessible_vram.total_heap_size == (8u << 20));
    CHECK(mem.vram.total_heap_size == (8192ull << 20) - (8u << 20) && mem.gtt.total_heap_size == (32u << 20) && mem.vram.heap_usage == 0);

    /* buffers: system memory, CPU-visible video memory, video memory the CPU never maps (the GPU clears it) */
    uint32_t fills0 = g_fills;
    uint32_t gtt = bo_new(1, 8192, AMDGPU_GEM_DOMAIN_GTT, 0);
    uint32_t vis = bo_new(1, 65536, AMDGPU_GEM_DOMAIN_VRAM, AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED);
    uint32_t inv = bo_new(1, 1u << 20, AMDGPU_GEM_DOMAIN_VRAM, AMDGPU_GEM_CREATE_NO_CPU_ACCESS);
    uint32_t ibo = bo_new(1, 4096, AMDGPU_GEM_DOMAIN_GTT, 0);
    uint32_t fbo = bo_new(1, 4096, AMDGPU_GEM_DOMAIN_GTT, 0);
    CHECK(g_fills == fills0 + 1 && g_fill_far == pol_gmc_vram_start() + (16u << 20));   /* (past the CPU's window: cleared by the CP) */
    union drm_amdgpu_gem_create badc;
    memset(&badc, 0, sizeof(badc)); badc.in.bo_size = 4096; badc.in.domains = AMDGPU_GEM_DOMAIN_GDS;
    CHECK(io(1, DRM_IOCTL_AMDGPU_GEM_CREATE, &badc) == -22);
    memset(&badc, 0, sizeof(badc)); badc.in.domains = AMDGPU_GEM_DOMAIN_GTT;
    CHECK(io(1, DRM_IOCTL_AMDGPU_GEM_CREATE, &badc) == -22);
    uint32_t *pg = bo_map(1, gtt), *pv = bo_map(1, vis), *pib = bo_map(1, ibo), *pf = bo_map(1, fbo);
    CHECK(pv == (uint32_t*)(g_vram + (8u << 20)) && pv[100] == 0);         /* (the first buffer past the page tables, cleared) */
    union drm_amdgpu_gem_mmap mm;
    memset(&mm, 0, sizeof(mm)); mm.in.handle = inv;
    CHECK(io(1, DRM_IOCTL_AMDGPU_GEM_MMAP, &mm) == -22);
    CHECK(query(1, AMDGPU_INFO_MEMORY, &mem, sizeof(mem), 0, 0) == 0 && mem.vram.heap_usage == (1u << 20) + 65536 && mem.gtt.heap_usage == 16384);

    /* the app's address space */
    union drm_amdgpu_ctx ctx;
    memset(&ctx, 0, sizeof(ctx)); ctx.in.op = AMDGPU_CTX_OP_ALLOC_CTX;
    CHECK(io(1, DRM_IOCTL_AMDGPU_CTX, &ctx) == 0 && ctx.out.alloc.ctx_id);
    uint32_t c1 = ctx.out.alloc.ctx_id;
    const uint32_t RW = AMDGPU_VM_PAGE_READABLE | AMDGPU_VM_PAGE_WRITEABLE, RX = AMDGPU_VM_PAGE_READABLE | AMDGPU_VM_PAGE_EXECUTABLE;
    CHECK(va(1, gtt, AMDGPU_VA_OP_MAP, 0x400000, 0, 8192, RW) == 0);
    CHECK(va(1, vis, AMDGPU_VA_OP_MAP, 0x800000, 0, 65536, RW) == 0);
    CHECK(va(1, inv, AMDGPU_VA_OP_MAP, 0xC00000, 0, 1u << 20, RW) == 0);
    CHECK(va(1, ibo, AMDGPU_VA_OP_MAP, 0x1000000, 0, 4096, RX) == 0);
    CHECK(va(1, fbo, AMDGPU_VA_OP_MAP, 0x1001000, 0, 4096, RW) == 0);
    CHECK(va(1, gtt, AMDGPU_VA_OP_MAP, 0x401000, 0, 4096, RW) == -22);     /* (on top of another) */
    CHECK(va(1, gtt, AMDGPU_VA_OP_MAP, 0x1000, 0, 4096, RW) == -22);       /* (below 2 MiB) */
    CHECK(va(1, gtt, AMDGPU_VA_OP_MAP, 0x2000000, 4096, 8192, RW) == -22);  /* (past the buffer's end) */
    CHECK(va(2, gtt, AMDGPU_VA_OP_MAP, 0x400000, 0, 4096, RW) == -2);      /* (another app's handle: none) */
    uint32_t vm1 = 0;
    for (uint32_t v = 1; v < 16 && !vm1; v++) if (vm_host(v, 0x400000, 0) == (uint32_t*)pg) vm1 = v;
    CHECK(vm1 && vm_host(vm1, 0x800004, 0) == pv + 1 && vm_host(vm1, 0xC00000, 0) == (uint32_t*)(g_vram + (16u << 20)));
    g_vm_faults = 0;

    /* a job: a word into each buffer, one where nothing is mapped (a fault, landing nowhere);
     * the buffers it names, its own fence, a syncobj */
    uint32_t n = 0;
    n += write_ib(pib + n, 0x400010, 0xCAFE0001);
    n += write_ib(pib + n, 0x800020, 0xCAFE0002);
    n += write_ib(pib + n, 0x3000000, 0xBAD);
    struct drm_syncobj_create sc = { 0, 0 };
    CHECK(io(1, IOC(3, 0xBF, struct drm_syncobj_create), &sc) == 0 && sc.handle);
    uint32_t list[4] = { gtt, vis, ibo, fbo };
    uint64_t seq = 0;
    uint32_t reload0 = g_ctx_reload, tlb0 = g_tlb_inval, hdp0 = g_hdp_flush, sync0 = g_pipe_sync, sb0 = g_switch_buf;
    CHECK(submit(1, c1, 0x1000000, n, 0, AMDGPU_HW_IP_GFX, list, 4, fbo, sc.handle, &seq) == 0 && seq == g_seq);
    CHECK(pg[4] == 0xCAFE0001 && pv[8] == 0xCAFE0002 && g_vm_faults == 1);
    CHECK(pf[2] == (uint32_t)seq && pf[3] == 0);                          /* (its fence: 64-bit, at offset 8) */
    CHECK(g_ctx_reload == reload0 + 1 && g_tlb_inval == tlb0 + 1 && g_hdp_flush == hdp0 + 1 && g_hdp_inval >= 1 && g_unknown == 0);
    CHECK(g_pipe_sync == sync0 + 1 && g_switch_buf == sb0 + 3 && g_misordered == 0 && g_unpadded == 0);
    char st[200];
    amd_drm_stats(st, sizeof(st));
    CHECK(strstr(st, "5 buffers") && strstr(st, "1 submissions") && strstr(st, "1 faults"));
    union drm_amdgpu_wait_cs wc;
    memset(&wc, 0, sizeof(wc)); wc.in.handle = seq; wc.in.ctx_id = c1; wc.in.timeout = ~0ull;
    CHECK(io(1, DRM_IOCTL_AMDGPU_WAIT_CS, &wc) == 0 && wc.out.status == 0);
    struct drm_amdgpu_fence fe = { c1, AMDGPU_HW_IP_GFX, 0, 0, seq };
    union drm_amdgpu_wait_fences wf;
    memset(&wf, 0, sizeof(wf)); wf.in.fences = (uint64_t)(uintptr_t)&fe; wf.in.fence_count = 1; wf.in.wait_all = 1;
    CHECK(io(1, DRM_IOCTL_AMDGPU_WAIT_FENCES, &wf) == 0 && wf.out.status == 1);
    union drm_amdgpu_gem_wait_idle wi;
    memset(&wi, 0, sizeof(wi)); wi.in.handle = gtt;
    CHECK(io(1, DRM_IOCTL_AMDGPU_GEM_WAIT_IDLE, &wi) == 0 && wi.out.status == 0 && wi.out.domain == AMDGPU_GEM_DOMAIN_GTT);
    struct drm_syncobj_wait sw;
    memset(&sw, 0, sizeof(sw)); sw.handles = (uint64_t)(uintptr_t)&sc.handle; sw.count_handles = 1;
    CHECK(io(1, IOC(3, 0xC3, struct drm_syncobj_wait), &sw) == 0);
    /* the same context again: no reload; the refusals */
    n = write_ib(pib, 0x400014, 0xCAFE0003);
    CHECK(submit(1, c1, 0x1000000, n, 0, AMDGPU_HW_IP_GFX, list, 4, 0, 0, &seq) == 0 && pg[5] == 0xCAFE0003 && g_ctx_reload == reload0 + 1);
    CHECK(submit(1, c1, 0x1000000, n, AMDGPU_IB_FLAG_CE, AMDGPU_HW_IP_GFX, list, 4, 0, 0, NULL) == -22);
    CHECK(submit(1, c1, 0x1000000, n, 0, AMDGPU_HW_IP_COMPUTE, list, 4, 0, 0, NULL) == -22);
    CHECK(submit(1, c1 + 1, 0x1000000, n, 0, AMDGPU_HW_IP_GFX, list, 4, 0, 0, NULL) == -22);
    CHECK(submit(1, c1, 0x1000002, n, 0, AMDGPU_HW_IP_GFX, list, 4, 0, 0, NULL) == -22);
    uint32_t stranger[1] = { 77 };
    CHECK(submit(1, c1, 0x1000000, n, 0, AMDGPU_HW_IP_GFX, stranger, 1, 0, 0, NULL) == -2);

    /* a second app: none of the first's handles, its own space - the same address there leads nowhere */
    memset(&ctx, 0, sizeof(ctx)); ctx.in.op = AMDGPU_CTX_OP_ALLOC_CTX;
    CHECK(io(2, DRM_IOCTL_AMDGPU_CTX, &ctx) == 0);
    uint32_t c2 = ctx.out.alloc.ctx_id;
    CHECK(submit(2, c1, 0x1000000, n, 0, AMDGPU_HW_IP_GFX, NULL, 0, 0, 0, NULL) == -22);  /* (the first app's context) */
    uint32_t ib2 = bo_new(2, 4096, AMDGPU_GEM_DOMAIN_GTT, 0);
    uint32_t* p2 = bo_map(2, ib2);
    CHECK(va(2, ib2, AMDGPU_VA_OP_MAP, 0x1000000, 0, 4096, RX) == 0);
    n = write_ib(p2, 0x400010, 0xEE11);
    g_vm_faults = 0;
    CHECK(submit(2, c2, 0x1000000, n, 0, AMDGPU_HW_IP_GFX, &ib2, 1, 0, 0, &seq) == 0);
    CHECK(pg[4] == 0xCAFE0001 && g_vm_faults == 1 && g_ctx_reload == reload0 + 2);   /* (kept apart; a switch: the state reloaded) */

    /* taking part of a mapping away: the pieces either side stay */
    uint32_t big = bo_new(1, 4 * 4096, AMDGPU_GEM_DOMAIN_GTT, 0);
    uint32_t* pbig = bo_map(1, big);
    CHECK(va(1, big, AMDGPU_VA_OP_MAP, 0x2000000, 0, 4 * 4096, RW) == 0);
    CHECK(va(1, 0, AMDGPU_VA_OP_CLEAR, 0x2001000, 0, 4096, 0) == 0);
    CHECK(vm_host(vm1, 0x2000000, 0) == pbig && vm_host(vm1, 0x2002000, 0) == pbig + 2048 && vm_host(vm1, 0x2003000, 0) == pbig + 3072);
    g_vm_faults = 0;
    CHECK(!vm_host(vm1, 0x2001000, 0) && g_vm_faults == 1);
    CHECK(va(1, big, AMDGPU_VA_OP_REPLACE, 0x2001000, 4096, 4096, RW) == 0 && vm_host(vm1, 0x2001000, 0) == pbig + 1024);
    CHECK(va(1, big, AMDGPU_VA_OP_UNMAP, 0x2000000, 0, 0, 0) == 0 && va(1, big, AMDGPU_VA_OP_UNMAP, 0x2000000, 0, 0, 0) == -2);
    /* sparse ranges: allowed, left unmapped */
    CHECK(va(1, 0, AMDGPU_VA_OP_MAP, 0x4000000, 0, 1u << 20, AMDGPU_VM_PAGE_PRT) == 0);
    /* metadata, what was asked for */
    struct drm_amdgpu_gem_metadata md;
    memset(&md, 0, sizeof(md)); md.handle = vis; md.op = AMDGPU_GEM_METADATA_OP_SET_METADATA;
    md.data.tiling_info = 0x1234; md.data.data_size_bytes = 8; md.data.data[1] = 0xABCD;
    CHECK(io(1, DRM_IOCTL_AMDGPU_GEM_METADATA, &md) == 0);
    memset(&md, 0, sizeof(md)); md.handle = vis; md.op = AMDGPU_GEM_METADATA_OP_GET_METADATA;
    CHECK(io(1, DRM_IOCTL_AMDGPU_GEM_METADATA, &md) == 0 && md.data.tiling_info == 0x1234 && md.data.data[1] == 0xABCD && md.data.data_size_bytes == 8);
    struct drm_amdgpu_gem_create_in made;
    struct drm_amdgpu_gem_op op = { inv, AMDGPU_GEM_OP_GET_GEM_CREATE_INFO, (uint64_t)(uintptr_t)&made };
    CHECK(io(1, DRM_IOCTL_AMDGPU_GEM_OP, &op) == 0 && made.bo_size == (1u << 20) && made.domain_flags == AMDGPU_GEM_CREATE_NO_CPU_ACCESS);

    /* ── the compute queue and the SDMA engines (gpu/polaris_rings.c) ── */
    uint32_t bad0 = g_bad_word;
    CHECK(pol_rings_init(&r, NULL, 0, why, sizeof(why)) == 0);
    CHECK(strstr(why, "compute queue running (MEC 705") && strstr(why, "SDMA 0 and 1 running (firmware 58"));
    /* the microcode: every word, in order; the queue's registers through ME 1 / pipe 0 / queue 0, then deselected */
    CHECK(g_bad_word == bad0 && g_n_mec == M_MEC.n && g_n_sdma[0] == M_SDMA[0].n && g_n_sdma[1] == M_SDMA[1].n);
    CHECK(g_regs[mmCP_MEC_ME1_UCODE_ADDR] == M_MEC.version && g_regs[mmSDMA0_UCODE_ADDR + 0x200] == M_SDMA[1].version);
    CHECK(g_hqd_sel_bad == 0 && g_regs[mmSRBM_GFX_CNTL] == 0 && g_regs[mmCP_HQD_ACTIVE] == 1 && g_regs[mmCP_MEC_CNTL] == 0);
    CHECK(((g_regs[mmCP_HQD_PQ_DOORBELL_CONTROL] & CP_HQD_PQ_DOORBELL_CONTROL__DOORBELL_OFFSET_MASK) >>
           CP_HQD_PQ_DOORBELL_CONTROL__DOORBELL_OFFSET__SHIFT) == 0x10 && (g_regs[mmBIF_DOORBELL_APER_EN] & 1));
    CHECK(g_regs[mmCP_MEC_DOORBELL_RANGE_LOWER] == 0 && g_regs[mmCP_MEC_DOORBELL_RANGE_UPPER] == 0x17u << 2);
    CHECK((g_regs[mmCP_HQD_PQ_CONTROL] & CP_HQD_PQ_CONTROL__QUEUE_SIZE_MASK) == 11 && (g_regs[mmCP_HQD_PQ_CONTROL] & CP_HQD_PQ_CONTROL__KMD_QUEUE_MASK));
    CHECK(g_regs[mmCP_HQD_EOP_CONTROL] == 8 && g_regs[mmCP_MQD_BASE_ADDR] == (uint32_t)pol_gart_start() + 22u * 4096u);
    for (int e = 0; e < 2; e++) {
        uint32_t o = DMA_OFF_[e];
        CHECK((g_regs[mmSDMA0_GFX_RB_CNTL + o] & SDMA0_GFX_RB_CNTL__RB_ENABLE_MASK) && (g_regs[mmSDMA0_GFX_IB_CNTL + o] & 1));
        CHECK(((g_regs[mmSDMA0_GFX_RB_CNTL + o] & SDMA0_GFX_RB_CNTL__RB_SIZE_MASK) >> 1) == 12 && !(g_regs[mmSDMA0_F32_CNTL + o] & 1));
        CHECK(g_regs[mmSDMA0_TILING_CONFIG + o] == (pol_gfx_config()->gb_addr_config & 0x70) && !(g_regs[mmSDMA0_GFX_DOORBELL + o] >> 28 & 1));
        CHECK((g_regs[mmSDMA0_CNTL + o] & SDMA0_CNTL__AUTO_CTXSW_ENABLE_MASK) && g_regs[mmSDMA0_PHASE0_QUANTUM + o] == 32u << 8);
        CHECK((g_regs[mmSDMA0_CHICKEN_BITS + o] & 0xfc910007) == 0x00810007);   /* (the golden settings) */
    }
    CHECK(g_cp_runs >= 2 && g_dma_runs >= 4 && g_unknown == 0 && g_fault == 0);   /* (each ring's two proofs) */
    CHECK(query(1, AMDGPU_INFO_HW_IP_INFO, &ip, sizeof(ip), AMDGPU_HW_IP_COMPUTE, 0) == 0 && ip.available_rings == 1 && ip.hw_ip_version_major == 8);
    CHECK(query(1, AMDGPU_INFO_HW_IP_INFO, &ip, sizeof(ip), AMDGPU_HW_IP_DMA, 0) == 0 && ip.available_rings == 3 && ip.hw_ip_version_major == 3);
    CHECK(query(1, AMDGPU_INFO_FW_VERSION, &fw, sizeof(fw), AMDGPU_INFO_FW_GFX_MEC, 0) == 0 && fw.ver == 705 && fw.feature == 46);
    struct drm_amdgpu_info q2;
    memset(&q2, 0, sizeof(q2)); q2.return_pointer = (uint64_t)(uintptr_t)&fw; q2.return_size = sizeof(fw);
    q2.query = AMDGPU_INFO_FW_VERSION; q2.query_fw.fw_type = AMDGPU_INFO_FW_SDMA; q2.query_fw.index = 1;
    CHECK(io(1, DRM_IOCTL_AMDGPU_INFO, &q2) == 0 && fw.ver == 58 && fw.feature == 0);
    /* a compute job in the app's space: its write, its own 64-bit fence (RELEASE_MEM), its wait */
    struct drm_syncobj_create sc2 = { 0, 0 };
    CHECK(io(1, IOC(3, 0xBF, struct drm_syncobj_create), &sc2) == 0);
    uint32_t list2[4] = { gtt, vis, ibo, fbo };
    n = write_ib(pib, 0x400020, 0xC0DE0001);
    uint32_t rel0 = g_releases, tlb1 = g_tlb_inval;
    g_sub_ring = 0;
    CHECK(submit(1, c1, 0x1000000, n, 0, AMDGPU_HW_IP_COMPUTE, list2, 4, fbo, sc2.handle, &seq) == 0 && seq == 2);
    CHECK(pg[8] == 0xC0DE0001 && pf[2] == 2 && pf[3] == 0 && g_releases == rel0 + 2 && g_tlb_inval == tlb1 + 1);
    memset(&wc, 0, sizeof(wc)); wc.in.handle = seq; wc.in.ctx_id = c1; wc.in.timeout = ~0ull; wc.in.ip_type = AMDGPU_HW_IP_COMPUTE;
    CHECK(io(1, DRM_IOCTL_AMDGPU_WAIT_CS, &wc) == 0 && wc.out.status == 0);
    wc.in.ring = 1;
    CHECK(io(1, DRM_IOCTL_AMDGPU_WAIT_CS, &wc) == -22);                       /* (one compute ring) */
    /* an SDMA job on engine 1, waiting for the compute job's syncobj: a WRITE into video memory */
    uint32_t* dib = pib + 64;                                                  /* (va 0x1000100: 32-byte aligned) */
    dib[0] = 2; dib[1] = 0x800040; dib[2] = 0; dib[3] = 1; dib[4] = 0x5D3A0001; dib[5] = dib[6] = dib[7] = 0;
    g_sub_ring = 1; g_sub_in = sc2.handle;
    uint32_t dw0 = g_dma_writes;
    CHECK(submit(1, c1, 0x1000100, 8, 0, AMDGPU_HW_IP_DMA, list2, 4, 0, 0, &seq) == 0 && seq == 2);
    CHECK(pv[16] == 0x5D3A0001 && g_dma_writes == dw0 + 1 && g_unknown == 0);
    g_sub_in = 0;
    CHECK(submit(1, c1, 0x1000104, 8, 0, AMDGPU_HW_IP_DMA, list2, 4, 0, 0, NULL) == -22);   /* (not 32-byte aligned) */
    g_sub_ring = 2;
    CHECK(submit(1, c1, 0x1000100, 8, 0, AMDGPU_HW_IP_DMA, list2, 4, 0, 0, NULL) == -22);   /* (two engines) */
    union drm_amdgpu_fence_to_handle fth;
    memset(&fth, 0, sizeof(fth));
    fth.in.fence = (struct drm_amdgpu_fence){ c1, AMDGPU_HW_IP_DMA, 0, 1, seq }; fth.in.what = AMDGPU_FENCE_TO_HANDLE_GET_SYNCOBJ;
    CHECK(io(1, DRM_IOCTL_AMDGPU_FENCE_TO_HANDLE, &fth) == 0 && fth.out.handle);
    memset(&sw, 0, sizeof(sw)); sw.handles = (uint64_t)(uintptr_t)&fth.out.handle; sw.count_handles = 1;
    CHECK(io(1, IOC(3, 0xC3, struct drm_syncobj_wait), &sw) == 0);
    /* a handle, a fence's context changed by another thread once they were read: what was read is used */
    uint32_t so_h = fth.out.handle;
    struct drm_syncobj_array sar;
    memset(&sar, 0, sizeof(sar)); sar.handles = (uint64_t)(uintptr_t)&so_h; sar.count_handles = 1;
    g_spoil = &so_h; g_spoiled = 0; g_meanwhile = spoil;
    CHECK(io(1, IOC(3, DRM_NR_SYNCOBJ_SIGNAL, struct drm_syncobj_array), &sar) == 0 && g_spoiled == 1);
    memset(&wf, 0, sizeof(wf)); wf.in.fences = (uint64_t)(uintptr_t)&fe; wf.in.fence_count = 1; wf.in.wait_all = 1;
    fe.seq_no = 1; g_spoil = &fe.ctx_id; g_spoiled = 0;
    CHECK(io(1, DRM_IOCTL_AMDGPU_WAIT_FENCES, &wf) == 0 && wf.out.status == 1 && g_spoiled == 1);
    g_meanwhile = NULL;
    fe.ctx_id = c1;
    /* across rings: a compute job naming a buffer the graphics ring has not finished with waits for it */
    g_sub_ring = 0;
    g_alive = 0;                                                              /* (the graphics ring stalls) */
    n = write_ib(pib, 0x400024, 0x6F780001);
    uint64_t gseq;
    CHECK(submit(1, c1, 0x1000000, n, 0, AMDGPU_HW_IP_GFX, list2, 4, 0, 0, &gseq) == 0 && pg[9] != 0x6F780001);
    n = write_ib(pib + 32, 0x400028, 0xC0DE0002);
    uint32_t ms0 = g_ms;
    CHECK(submit(1, c1, 0x1000080, n, 0, AMDGPU_HW_IP_COMPUTE, list2, 4, 0, 0, NULL) == -16 && pg[10] != 0xC0DE0002);
    CHECK(g_ms - ms0 >= 10000);                                               /* (it waited, 10 s) */
    g_alive = 1;
    rad_wr(&r, mmCP_RB0_WPTR * 4, g_regs[mmCP_RB0_WPTR]);                    /* (it moves on) */
    CHECK(pg[9] == 0x6F780001);
    CHECK(submit(1, c1, 0x1000080, n, 0, AMDGPU_HW_IP_COMPUTE, list2, 4, 0, 0, &seq) == 0 && pg[10] == 0xC0DE0002);
    g_sub_ring = 0;

    /* mapped over a place in use: waits for the app's jobs, and the handle is another buffer's after that */
    g_swap_h = bo_new(1, 65536, AMDGPU_GEM_DOMAIN_GTT, 0);
    g_swap_card = &r;
    g_alive = 0;
    n = write_ib(pib, 0x400024, 0x6F780003);
    CHECK(submit(1, c1, 0x1000000, n, 0, AMDGPU_HW_IP_GFX, list2, 4, 0, 0, NULL) == 0);
    g_asleep = swap_bo;
    CHECK(va(1, g_swap_h, AMDGPU_VA_OP_REPLACE, 0x3000000, 0, 65536, AMDGPU_VM_PAGE_READABLE) == -22 && !g_asleep && g_swap_new == g_swap_h);
    struct drm_gem_close gc_swap = (struct drm_gem_close){ g_swap_new, 0 };
    CHECK(io(1, IOC(1, 0x09, struct drm_gem_close), &gc_swap) == 0);

    /* a buffer closed: out of the app's space; an app gone: everything back */
    struct drm_gem_close gc = { gtt, 0 };
    CHECK(io(1, IOC(1, 0x09, struct drm_gem_close), &gc) == 0);
    g_vm_faults = 0;
    CHECK(!vm_host(vm1, 0x400000, 0) && g_vm_faults == 1);
    CHECK(io(1, IOC(1, 0x09, struct drm_gem_close), &gc) == -2);
    amd_drm_release(1);
    amd_drm_release(2);
    amd_drm_stats(st, sizeof(st));
    CHECK(strstr(st, "0 buffers, video memory 0 KiB, GTT 0 KiB; 0 apps' address spaces"));
    for (uint32_t v = 1; v < 16; v++)                                       /* (every context back on the empty directory) */
        CHECK(g_regs[v < 8 ? mmVM_CONTEXT0_PAGE_TABLE_BASE_ADDR + v : mmVM_CONTEXT8_PAGE_TABLE_BASE_ADDR + v - 8] == empty);
    printf("PASS: amdgpu interface model (INFO, buffers in RAM / video memory, an app's space, a job with its fence, two apps apart)\n");
    printf("PASS: Polaris compute queue and SDMA model (MEC %u words, SDMA %u + %u; compute and copy jobs in an app's space, across-ring waits)\n",
           M_MEC.n, M_SDMA[0].n, M_SDMA[1].n);
    printf("PASS: Polaris VM contexts model (two address spaces apart, a stray write faulted, 15 contexts)\n");
    printf("PASS: Polaris graphics engine model (%u packets, %u context registers of clear state; PFP %u ME %u CE %u RLC %u words)\n",
           g_packets, g_ctx_regs, M_PFP.n, M_ME.n, M_CE.n, M_RLC.n);
    return 0;
}
#endif
