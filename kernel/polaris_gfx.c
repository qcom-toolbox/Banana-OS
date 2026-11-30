/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Polaris (RX 400 / 500): the graphics engine - GPU.md, section 9, step 3.
 * After Linux 4.19's gfx_v8_0.c (MIT), the direct firmware loading amdgpu
 * offered for Polaris then (amdgpu.fw_load_type=0): rlc_resume and
 * rlc_load_microcode, cp_gfx_load_microcode, cp_gfx_resume, cp_gfx_start,
 * ring_test_ring, ring_test_ib, ring_emit_fence_gfx and ring_emit_ib_gfx.
 * Register fields from AMD's headers (third_party/amdgpu), the clear state
 * from clearstate_vi.h. Polled, no interrupts; no compute queues, SDMA,
 * golden registers or tiling tables yet - those are drawing's, not needed
 * to prove the engine runs commands. Experimental (gpu experimental on). */
#include "polaris_gfx.h"
#include "polaris_gmc.h"
#include "kheap.h"
#include "kstring.h"
#include "timer.h"
#include "serial.h"
#include "../third_party/amdgpu/gfx_8_0_d.h"
#include "../third_party/amdgpu/gfx_8_0_sh_mask.h"
#include "../third_party/amdgpu/vid.h"
#include "../third_party/amdgpu/clearstate_defs.h"
#include "../third_party/amdgpu/clearstate_vi.h"

#define CACHE_FLUSH_AND_INV_TS_EVENT 0x14      /* (gfx_8_0_enum.h, VGT_EVENT_TYPE) */
/* vid.h's PACKET3, unsigned (its signed 3 << 30 overflows int) */
#define PKT3(op, n) ((3u << 30) | (((uint32_t)(op) & 0xFFu) << 8) | (((uint32_t)(n) & 0x3FFFu) << 16))
#define MAX_HW_CONTEXTS 8                      /* (gfx_v8_0_gpu_early_init: every VI part) */

#define SETF(v, reg, field, x) \
    (((v) & ~(uint32_t)reg##__##field##_MASK) | (((uint32_t)(x) << reg##__##field##__SHIFT) & (uint32_t)reg##__##field##_MASK))

/* the firmware (firmware/amd, AMD's licence: firmware/amd/LICENSE.amdgpu) */
#ifndef POLARIS_MODEL
#define FW(name, file)                                                        \
    __asm__(".section .rodata\n.balign 4\n"                                   \
            ".global " #name "\n" #name ":\n"                                 \
            ".incbin \"firmware/amd/" file "\"\n"                             \
            ".global " #name "_end\n" #name "_end:\n.byte 0\n.previous\n");
FW(pol_fw_pfp, "polaris10_pfp.bin")
FW(pol_fw_me,  "polaris10_me.bin")
FW(pol_fw_ce,  "polaris10_ce.bin")
FW(pol_fw_rlc, "polaris10_rlc.bin")
FW(pol_fw_licence, "LICENSE.amdgpu")
#endif
extern const uint8_t pol_fw_licence[], pol_fw_licence_end[];

const char* pol_fw_notice(uint32_t* len) {
    *len = (uint32_t)(pol_fw_licence_end - pol_fw_licence);
    return (const char*)pol_fw_licence;
}

/* the system memory the engine uses, through the GART: the ring, the
 * writeback page (the read pointer, fences, the IB test's word), the IB */
#define RING_BYTES   (64u << 10)
#define RING_DW      (RING_BYTES / 4)
#define GART_FIRST   0u                         /* (GART pages 0 .. 17: the kernel's) */
#define NPAGES       (RING_BYTES / 4096 + 2)
#define WB_RPTR      0                          /* (writeback dwords) */
#define WB_FENCE     8
#define WB_IB_TEST   16

static radeon_t* g_r;
static int g_up;
static char g_status[200] = "not started (gpu radeon 3d)";
static volatile uint32_t* g_ring;               /* (system memory: the CPU's address) */
static volatile uint32_t* g_wb;
static volatile uint32_t* g_ib;
static uint8_t* g_mem;                          /* all three, one allocation */
static uint64_t g_ring_gpu, g_wb_gpu, g_ib_gpu;
static uint32_t g_wptr;                         /* in dwords */
static uint32_t g_seq;
static uint32_t g_ring_us, g_fence_us, g_ib_us;

static uint32_t R(uint32_t reg) { return rad_rd(g_r, reg * 4); }
static void W(uint32_t reg, uint32_t v) { rad_wr(g_r, reg * 4, v); }
static void udelay_ish(uint32_t us) { timer_sleep_ms(us >= 1000 ? us / 1000 : 1); }

/* ── the firmware's header (amdgpu_ucode.h: common_firmware_header) ── */
typedef struct { const uint32_t* words; uint32_t n, version; } ucode_t;
static uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static int ucode(const uint8_t* b, const uint8_t* end, ucode_t* u) {
    uint32_t len = (uint32_t)(end - b);
    if (len < 32) return -1;
    uint32_t size = le32(b), ip_major = (uint32_t)(b[12] | b[13] << 8);
    uint32_t ver = le32(b + 16), usize = le32(b + 20), uoff = le32(b + 24);
    if (size > len || ip_major != 8 || !usize || usize % 4 || uoff % 4 || uoff > size || usize > size - uoff) return -1;
    u->words = (const uint32_t*)(b + uoff);
    u->n = usize / 4;
    u->version = ver;
    return 0;
}

/* ── the RLC (gfx_v8_0_rlc_resume, its PG and CG off) ── */
static void select_all_se_sh(void) {
    W(mmGRBM_GFX_INDEX, GRBM_GFX_INDEX__SE_BROADCAST_WRITES_MASK | GRBM_GFX_INDEX__SH_BROADCAST_WRITES_MASK |
                        GRBM_GFX_INDEX__INSTANCE_BROADCAST_WRITES_MASK);
}
static void gui_idle_irq(int on) {
    uint32_t t = R(mmCP_INT_CNTL_RING0);
    t = SETF(t, CP_INT_CNTL_RING0, CNTX_BUSY_INT_ENABLE, on);
    t = SETF(t, CP_INT_CNTL_RING0, CNTX_EMPTY_INT_ENABLE, on);
    t = SETF(t, CP_INT_CNTL_RING0, CMP_BUSY_INT_ENABLE, on);
    t = SETF(t, CP_INT_CNTL_RING0, GFX_IDLE_INT_ENABLE, on);
    W(mmCP_INT_CNTL_RING0, t);
}
static int rlc_serdes_idle(void) {
    const uint32_t noncu = RLC_SERDES_NONCU_MASTER_BUSY__SE_MASTER_BUSY_MASK | RLC_SERDES_NONCU_MASTER_BUSY__GC_MASTER_BUSY_MASK |
                           RLC_SERDES_NONCU_MASTER_BUSY__TC0_MASTER_BUSY_MASK | RLC_SERDES_NONCU_MASTER_BUSY__TC1_MASTER_BUSY_MASK;
    select_all_se_sh();
    uint32_t t0 = timer_ms();
    while (R(mmRLC_SERDES_CU_MASTER_BUSY) || (R(mmRLC_SERDES_NONCU_MASTER_BUSY) & noncu)) {
        if (timer_ms() - t0 > 100) return -1;
        timer_sleep_ms(1);
    }
    return 0;
}
static void rlc_stop(void) {
    W(mmRLC_CNTL, SETF(R(mmRLC_CNTL), RLC_CNTL, RLC_ENABLE_F32, 0));
    gui_idle_irq(0);
    if (rlc_serdes_idle() != 0) klog("radeon: Polaris RLC serdes still busy\n");
}
static int rlc_resume(const ucode_t* rlc) {
    rlc_stop();
    W(mmRLC_CGCG_CGLS_CTRL, R(mmRLC_CGCG_CGLS_CTRL) & ~(RLC_CGCG_CGLS_CTRL__CGCG_EN_MASK | RLC_CGCG_CGLS_CTRL__CGLS_EN_MASK));
    W(mmRLC_CGCG_CGLS_CTRL_3D, R(mmRLC_CGCG_CGLS_CTRL_3D) & ~3u);      /* (Polaris) */
    W(mmRLC_PG_CNTL, 0);
    W(mmGRBM_SOFT_RESET, SETF(R(mmGRBM_SOFT_RESET), GRBM_SOFT_RESET, SOFT_RESET_RLC, 1));
    udelay_ish(50);
    W(mmGRBM_SOFT_RESET, SETF(R(mmGRBM_SOFT_RESET), GRBM_SOFT_RESET, SOFT_RESET_RLC, 0));
    udelay_ish(50);
    /* (Polaris 10 sets no power-gating lists: gfx_v8_0_init_pg) */
    W(mmRLC_GPM_UCODE_ADDR, 0);
    for (uint32_t i = 0; i < rlc->n; i++) W(mmRLC_GPM_UCODE_DATA, rlc->words[i]);
    W(mmRLC_GPM_UCODE_ADDR, rlc->version);
    W(mmRLC_CNTL, SETF(R(mmRLC_CNTL), RLC_CNTL, RLC_ENABLE_F32, 1));
    udelay_ish(50);
    return 0;
}

/* ── the command processor ── */
static void cp_halt(int halt) {
    uint32_t t = R(mmCP_ME_CNTL);
    t = SETF(t, CP_ME_CNTL, ME_HALT, halt);
    t = SETF(t, CP_ME_CNTL, PFP_HALT, halt);
    t = SETF(t, CP_ME_CNTL, CE_HALT, halt);
    W(mmCP_ME_CNTL, t);
    udelay_ish(50);
}
static void cp_load(const ucode_t* pfp, const ucode_t* ce, const ucode_t* me) {
    cp_halt(1);
    W(mmCP_PFP_UCODE_ADDR, 0);
    for (uint32_t i = 0; i < pfp->n; i++) W(mmCP_PFP_UCODE_DATA, pfp->words[i]);
    W(mmCP_PFP_UCODE_ADDR, pfp->version);
    W(mmCP_CE_UCODE_ADDR, 0);
    for (uint32_t i = 0; i < ce->n; i++) W(mmCP_CE_UCODE_DATA, ce->words[i]);
    W(mmCP_CE_UCODE_ADDR, ce->version);
    W(mmCP_ME_RAM_WADDR, 0);
    for (uint32_t i = 0; i < me->n; i++) W(mmCP_ME_RAM_DATA, me->words[i]);
    W(mmCP_ME_RAM_WADDR, me->version);
}

static void ring_put(uint32_t v) { g_ring[g_wptr] = v; g_wptr = (g_wptr + 1) & (RING_DW - 1); }
static void ring_commit(void) {
    __sync_synchronize();                       /* (the ring's words before the write pointer) */
    W(mmCP_RB0_WPTR, g_wptr);
}

/* gfx_v8_0_cp_gfx_start: the clear state, the raster configuration, the CE's partitions */
static void cp_gfx_start(void) {
    W(mmCP_MAX_CONTEXT, MAX_HW_CONTEXTS - 1);
    W(mmCP_ENDIAN_SWAP, 0);
    W(mmCP_DEVICE_ID, 1);
    cp_halt(0);
    ring_put(PKT3(PACKET3_PREAMBLE_CNTL, 0));
    ring_put(PACKET3_PREAMBLE_BEGIN_CLEAR_STATE);
    ring_put(PKT3(PACKET3_CONTEXT_CONTROL, 1));
    ring_put(0x80000000);
    ring_put(0x80000000);
    for (const struct cs_section_def* s = vi_cs_data; s->section; s++)
        for (const struct cs_extent_def* e = s->section; e->extent; e++) {
            if (s->id != SECT_CONTEXT) continue;
            ring_put(PKT3(PACKET3_SET_CONTEXT_REG, e->reg_count));
            ring_put(e->reg_index - PACKET3_SET_CONTEXT_REG_START);
            for (uint32_t i = 0; i < e->reg_count; i++) ring_put(e->extent[i]);
        }
    /* (Polaris 10 with all its render backends: gfx_v8_0_raster_config - a
     *  harvested RX 570 / 580 2048SP adjusts it, drawing's concern) */
    uint32_t rc = RB_MAP_PKR0(2) | RB_XSEL2(1) | SE_MAP(2) | SE_XSEL(1) | SE_YSEL(1);
    uint32_t rc1 = RAD_IS_POLARIS(g_r->family) && g_r->family == CHIP_POLARIS10 ? (SE_PAIR_MAP(2) | SE_PAIR_XSEL(2) | SE_PAIR_YSEL(2)) : 0;
    ring_put(PKT3(PACKET3_SET_CONTEXT_REG, 2));
    ring_put(mmPA_SC_RASTER_CONFIG - PACKET3_SET_CONTEXT_REG_START);
    ring_put(rc);
    ring_put(rc1);
    ring_put(PKT3(PACKET3_PREAMBLE_CNTL, 0));
    ring_put(PACKET3_PREAMBLE_END_CLEAR_STATE);
    ring_put(PKT3(PACKET3_CLEAR_STATE, 0));
    ring_put(0);
    ring_put(PKT3(PACKET3_SET_BASE, 2));
    ring_put(PACKET3_BASE_INDEX(CE_PARTITION_BASE));
    ring_put(0x8000);
    ring_put(0x8000);
    ring_commit();
}

/* gfx_v8_0_cp_gfx_resume: the ring, its read pointer written back, no doorbell */
static void cp_gfx_resume(void) {
    W(mmCP_RB_WPTR_DELAY, 0);
    W(mmCP_RB_VMID, 0);
    uint32_t bufsz = 0;
    while ((1u << bufsz) < RING_BYTES / 8) bufsz++;     /* (order_base_2) */
    uint32_t t = SETF(0, CP_RB0_CNTL, RB_BUFSZ, bufsz);
    t = SETF(t, CP_RB0_CNTL, RB_BLKSZ, bufsz - 2);
    t = SETF(t, CP_RB0_CNTL, MTYPE, 3);
    t = SETF(t, CP_RB0_CNTL, MIN_IB_AVAILSZ, 1);
    W(mmCP_RB0_CNTL, t | CP_RB0_CNTL__RB_RPTR_WR_ENA_MASK);
    g_wptr = 0;
    W(mmCP_RB0_WPTR, 0);
    uint64_t rptr = g_wb_gpu + WB_RPTR * 4;
    W(mmCP_RB0_RPTR_ADDR, (uint32_t)rptr);
    W(mmCP_RB0_RPTR_ADDR_HI, (uint32_t)(rptr >> 32) & 0xFF);
    uint64_t wpoll = g_wb_gpu + (WB_RPTR + 1) * 4;
    W(mmCP_RB_WPTR_POLL_ADDR_LO, (uint32_t)wpoll);
    W(mmCP_RB_WPTR_POLL_ADDR_HI, (uint32_t)(wpoll >> 32));
    timer_sleep_ms(1);
    W(mmCP_RB0_CNTL, t);
    W(mmCP_RB0_BASE, (uint32_t)(g_ring_gpu >> 8));
    W(mmCP_RB0_BASE_HI, (uint32_t)(g_ring_gpu >> 40));
    W(mmCP_RB_DOORBELL_CONTROL, SETF(R(mmCP_RB_DOORBELL_CONTROL), CP_RB_DOORBELL_CONTROL, DOORBELL_EN, 0));
    W(mmCP_RB_DOORBELL_RANGE_LOWER, 0);
    W(mmCP_RB_DOORBELL_RANGE_UPPER, CP_RB_DOORBELL_RANGE_UPPER__DOORBELL_RANGE_UPPER_MASK);
    for (uint32_t i = 0; i < RING_DW; i++) g_ring[i] = PKT3(PACKET3_NOP, 0x3FFF);   /* (amdgpu_ring_clear_ring: gfx 8's nop) */
    cp_gfx_start();
}

/* ── the proofs ── */
static int wait_us(volatile uint32_t* p, uint32_t want, uint32_t ms, uint32_t* took_us) {
    uint32_t t0 = timer_ms();
    while (*p != want) {
        if (timer_ms() - t0 > ms) return -1;
        timer_sleep_ms(1);
    }
    *took_us = (timer_ms() - t0) * 1000u;
    return 0;
}

/* gfx_v8_0_ring_test_ring: a scratch register set from the ring */
static int test_ring(void) {
    W(mmSCRATCH_REG0, 0xCAFEDEAD);
    ring_put(PKT3(PACKET3_SET_UCONFIG_REG, 1));
    ring_put(mmSCRATCH_REG0 - PACKET3_SET_UCONFIG_REG_START);
    ring_put(0xDEADBEEF);
    ring_commit();
    uint32_t t0 = timer_ms();
    while (R(mmSCRATCH_REG0) != 0xDEADBEEF) {
        if (timer_ms() - t0 > 100) return -1;
        timer_sleep_ms(1);
    }
    g_ring_us = (timer_ms() - t0) * 1000u;
    return 0;
}

/* gfx_v8_0_ring_emit_fence_gfx: the sequence number written back at the end of the pipe */
static void emit_fence(uint32_t seq) {
    uint64_t a = g_wb_gpu + WB_FENCE * 4;
    ring_put(PKT3(PACKET3_EVENT_WRITE_EOP, 4));
    ring_put(EOP_TCL1_ACTION_EN | EOP_TC_ACTION_EN | EOP_TC_WB_ACTION_EN |
             EVENT_TYPE(CACHE_FLUSH_AND_INV_TS_EVENT) | EVENT_INDEX(5));
    ring_put((uint32_t)a & 0xFFFFFFFCu);
    ring_put(((uint32_t)(a >> 32) & 0xFFFF) | DATA_SEL(1) | INT_SEL(0));
    ring_put(seq);
    ring_put(0);
}
static int test_fence(void) {
    g_wb[WB_FENCE] = 0;
    emit_fence(++g_seq);
    ring_commit();
    return wait_us(&g_wb[WB_FENCE], g_seq, 100, &g_fence_us);
}

/* gfx_v8_0_ring_test_ib: an indirect buffer in system memory, fetched through
 * the GART, writes a word back (WRITE_DATA to memory); a fence after it */
static int test_ib(void) {
    uint64_t dst = g_wb_gpu + WB_IB_TEST * 4;
    g_wb[WB_IB_TEST] = 0xCAFEDEAD;
    g_ib[0] = PKT3(PACKET3_WRITE_DATA, 3);
    g_ib[1] = WRITE_DATA_DST_SEL(5) | WR_CONFIRM;
    g_ib[2] = (uint32_t)dst;
    g_ib[3] = (uint32_t)(dst >> 32);
    g_ib[4] = 0xDEADBEEF;
    ring_put(PKT3(PACKET3_INDIRECT_BUFFER, 2));
    ring_put((uint32_t)g_ib_gpu & 0xFFFFFFFCu);
    ring_put((uint32_t)(g_ib_gpu >> 32) & 0xFFFF);
    ring_put(5u | (0u << 24));                  /* (5 dwords, VMID 0) */
    emit_fence(++g_seq);
    ring_commit();
    if (wait_us(&g_wb[WB_FENCE], g_seq, 1000, &g_ib_us) != 0) return -1;
    return g_wb[WB_IB_TEST] == 0xDEADBEEF ? 0 : -2;
}

static int fail(const char* what, char* why, int cap) {
    cp_halt(1);
    W(mmRLC_CNTL, SETF(R(mmRLC_CNTL), RLC_CNTL, RLC_ENABLE_F32, 0));
    if (g_mem) pol_gart_unbind(GART_FIRST, NPAGES);
    ksnprintf(g_status, sizeof(g_status), "failed: %s (GRBM_STATUS %08x, CP_RB0_RPTR %u, wptr %u)",
              what, R(mmGRBM_STATUS), R(mmCP_RB0_RPTR), g_wptr);
    kstrlcpy(why, g_status, (size_t)cap);
    klog("radeon: Polaris graphics engine %s\n", g_status);
    return -1;
}

int pol_gfx_init(radeon_t* r, char* why, int cap) {
    if (g_up) { kstrlcpy(why, g_status, (size_t)cap); return 0; }
    g_r = r;
    if (!pol_gmc_ready()) { kstrlcpy(why, "the GART is not on", (size_t)cap); return -1; }
    ucode_t pfp, me, ce, rlc;
    if (ucode(pol_fw_pfp, pol_fw_pfp_end, &pfp) || ucode(pol_fw_me, pol_fw_me_end, &me) ||
        ucode(pol_fw_ce, pol_fw_ce_end, &ce) || ucode(pol_fw_rlc, pol_fw_rlc_end, &rlc)) {
        kstrlcpy(why, "a firmware image's header is not a GFX 8 one", (size_t)cap);
        return -1;
    }
    /* the ring, the writeback page and the IB: system memory, in the GART */
    if (!g_mem) g_mem = kmalloc_aligned(NPAGES * 4096u, 4096);
    if (!g_mem) { kstrlcpy(why, "out of memory", (size_t)cap); return -1; }
    memset(g_mem, 0, NPAGES * 4096u);
    uint64_t phys[NPAGES];
    for (uint32_t i = 0; i < NPAGES; i++) phys[i] = (uint64_t)(uintptr_t)(g_mem + i * 4096u);
    uint64_t base = pol_gart_bind(GART_FIRST, phys, NPAGES);
    if (!base) { kstrlcpy(why, "the GART refused the ring's pages", (size_t)cap); return -1; }
    g_ring = (volatile uint32_t*)g_mem;
    g_wb = (volatile uint32_t*)(g_mem + RING_BYTES);
    g_ib = (volatile uint32_t*)(g_mem + RING_BYTES + 4096u);
    g_ring_gpu = base;
    g_wb_gpu = base + RING_BYTES;
    g_ib_gpu = base + RING_BYTES + 4096u;
    g_seq = 0;

    rlc_resume(&rlc);
    cp_load(&pfp, &ce, &me);
    cp_gfx_resume();
    if (test_ring() != 0) return fail("the ring's scratch register was not set (the CP does not run)", why, cap);
    if (test_fence() != 0) return fail("no fence was written back", why, cap);
    int rc = test_ib();
    if (rc == -1) return fail("the indirect buffer's fence never came", why, cap);
    if (rc == -2) return fail("the indirect buffer ran but its write did not land", why, cap);
    g_up = 1;
    ksnprintf(g_status, sizeof(g_status), "running: firmware PFP %u ME %u CE %u RLC %u; ring %u us, fence %u us, IB %u us",
              pfp.version, me.version, ce.version, rlc.version, g_ring_us, g_fence_us, g_ib_us);
    kstrlcpy(why, g_status, (size_t)cap);
    klog("radeon: Polaris graphics engine %s\n", g_status);
    return 0;
}

int pol_gfx_ready(void) { return g_up; }
const char* pol_gfx_status(void) { return g_status; }

/* ── jobs (step 4: an app's address space) ──
 * An indirect buffer of ndw dwords at ib_va, run in VM context vmid (0: the
 * kernel's GART; 1-15: an app's, kernel/polaris_vm.c), then a fence written
 * back (by the ring, in context 0). The context's page directory and TLB are
 * kept current by polaris_vm.c when it changes them. Its fence, 0 if not up. */
uint32_t pol_gfx_submit(uint32_t vmid, uint64_t ib_va, uint32_t ndw) {
    if (!g_up || vmid > 15 || !ndw || ndw > 0xFFFFF) return 0;
    ring_put(PKT3(PACKET3_INDIRECT_BUFFER, 2));
    ring_put((uint32_t)ib_va & 0xFFFFFFFCu);
    ring_put((uint32_t)(ib_va >> 32) & 0xFFFF);
    ring_put(ndw | (vmid << 24));
    emit_fence(++g_seq);
    ring_commit();
    return g_seq;
}

/* fence seq written back within ms: 0, or -1 */
int pol_gfx_wait(uint32_t seq, uint32_t ms) {
    if (!g_up || !seq) return -1;
    uint32_t t0 = timer_ms();
    while ((int32_t)(g_wb[WB_FENCE] - seq) < 0) {
        if (timer_ms() - t0 > ms) return -1;
        timer_sleep_ms(1);
    }
    return 0;
}
