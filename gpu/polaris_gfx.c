/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Polaris (RX 400 / 500): the graphics engine - GPU.md, section 9, step 3.
 * After Linux 4.19's gfx_v8_0.c (MIT), the direct firmware loading amdgpu
 * offered for Polaris then (amdgpu.fw_load_type=0): rlc_resume and
 * rlc_load_microcode, cp_gfx_load_microcode, cp_gfx_resume, cp_gfx_start,
 * ring_test_ring, ring_test_ib, ring_emit_fence_gfx and ring_emit_ib_gfx.
 * Register fields from AMD's headers (third_party/amdgpu), the clear state
 * from clearstate_vi.h. Polled, no interrupts. (The compute queue and the
 * SDMA engines: gpu/polaris_rings.c.)
 * Step 5 adds what drawing needs set up first (gpu_setup: golden registers,
 * tiling tables, render backends, compute units) - what apps read back
 * through gpu/amdgpu_drm.c. Experimental (gpu experimental on). */
#include "polaris_gfx.h"
#include "polaris_gmc.h"
#include "kheap.h"
#include "kstring.h"
#include "timer.h"
#include "serial.h"
#include "pci.h"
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
#define IX_CG_ACLK_CNTL 0xC05000DCu            /* (smu_7_1_3_d.h) */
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
static pol_gfx_cfg_t g_cfg;                     /* (gpu_setup's) */
static pol_fw_t g_fw[4];                        /* ME, PFP, CE, RLC */

static uint32_t R(uint32_t reg) { return rad_rd(g_r, reg * 4); }
static void W(uint32_t reg, uint32_t v) { rad_wr(g_r, reg * 4, v); }
static void udelay_ish(uint32_t us) { timer_sleep_ms(us >= 1000 ? us / 1000 : 1); }

/* ── the firmware's header (amdgpu_ucode.h: common_firmware_header) ── */
typedef struct { const uint32_t* words; uint32_t n, version, feature; } ucode_t;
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
    u->feature = size >= 36 ? le32(b + 32) : 0;   /* (gfx / rlc_firmware_header: ucode_feature_version) */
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
/* amdgpu_ring_commit: padded with the one-dword NOP to a multiple of 256
 * dwords - the CP fetches the ring in blocks that size */
#define RING_ALIGN 256u
static void ring_commit(void) {
    while (g_wptr & (RING_ALIGN - 1)) ring_put(PKT3(PACKET3_NOP, 0x3FFF));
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
    /* (the raster configuration gpu_setup worked out: shader engine 0's) */
    ring_put(PKT3(PACKET3_SET_CONTEXT_REG, 2));
    ring_put(mmPA_SC_RASTER_CONFIG - PACKET3_SET_CONTEXT_REG_START);
    ring_put(g_cfg.raster[0][0]);
    ring_put(g_cfg.raster_1[0][0]);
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
    W(mmCP_RB0_CNTL, t);
    W(mmCP_RB0_CNTL, t | CP_RB0_CNTL__RB_RPTR_WR_ENA_MASK);   /* (the read pointer set to 0) */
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

/* gfx_v8_0_ring_emit_fence_gfx: the value written at the end of the pipe, the
 * caches flushed - twice, the first time with the value one below (newer
 * Linux's, 6.6 looked at: a "workaround for cache flush problems") */
static void emit_eop(uint64_t a, uint64_t v, int wide) {
    for (int last = 0; last < 2; last++) {
        uint64_t x = last ? v : v - 1;
        ring_put(PKT3(PACKET3_EVENT_WRITE_EOP, 4));
        ring_put(EOP_TCL1_ACTION_EN | EOP_TC_ACTION_EN | EOP_TC_WB_ACTION_EN |
                 EVENT_TYPE(CACHE_FLUSH_AND_INV_TS_EVENT) | EVENT_INDEX(5));
        ring_put((uint32_t)a & 0xFFFFFFFCu);
        ring_put(((uint32_t)(a >> 32) & 0xFFFF) | DATA_SEL(last && wide ? 2 : 1) | INT_SEL(0));
        ring_put((uint32_t)x);
        ring_put((uint32_t)(x >> 32));
    }
}
static void emit_fence(uint32_t seq) { emit_eop(g_wb_gpu + WB_FENCE * 4, seq, 0); }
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

/* ── the engine set up for drawing (step 5) ──
 * gfx_v8_0_init_golden_registers, gpu_early_init and gpu_init: AMD's
 * recommended settings, the address configuration, the tiling tables, the
 * render backends (and the raster configuration of a card with some of them
 * fused off), the compute units, each VM context's shader memory. Done before
 * the RLC and the CP start, as Linux. Its values are what apps read back
 * (gpu/amdgpu_drm.c: AMDGPU_INFO). */
#define mmMC_ARB_RAMCFG_    0x9d8               /* (gmc_8_1_d.h) */
#define MC_ARB_RAMCFG__NOOFCOLS_MASK_ 0xc0
#define mmSRBM_GFX_CNTL_    0x391               /* (oss_3_0_d.h) */
#define SRBM_GFX_CNTL__VMID__SHIFT_ 4
#define mmHDP_ADDR_CONFIG_  0xbd2
#define mmDMIF_ADDR_CALC_   0x303               /* (dce_11_2_d.h) */
#define MTYPE_NC_ 1                             /* (vid.h's MTYPE: 0 CC... as gfx_v8_0.c uses them) */
#define MTYPE_UC_ 3
#define SH_MEM_BASES_SHARED 0x2000u             /* (gmc_v8_0: the shared aperture at 0x2000'0000'0000'0000, >> 48) */

/* Linux's tables for Polaris 10 and for Polaris 11 / 12 - gfx_v8_0.c's,
 * evaluated (tools/tests/polaris_gfx.c checks entries against the macros) */
static const uint32_t P10_TILE[32] = {
    0x00800310, 0x00800b10, 0x00801310, 0x00801b10, 0x00802b10, 0x00802b08,
    0x00802b14, 0x00802954, 0x00000304, 0x02000308, 0x02000310, 0x06000314,
    0x06000154, 0x02400308, 0x02400310, 0x02400330, 0x06400314, 0x06400154,
    0x0040030c, 0x0100030c, 0x0100031c, 0x01000334, 0x01000324, 0x01000164,
    0x0040031c, 0x01000320, 0x01000338, 0x02c00308, 0x02c00310, 0x06c00314,
    0x06c00154, 0x00000000,
};
static const uint32_t P10_MACRO[16] = {
    0x000000e8, 0x000000e8, 0x000000e8, 0x000000e8, 0x000000d4, 0x000000c0,
    0x000000c0, 0x00000000, 0x000000ec, 0x000000e8, 0x000000d4, 0x000000d0,
    0x00000080, 0x00000040, 0x00000040, 0x00000000,
};
static const uint32_t P11_TILE[32] = {
    0x00800150, 0x00800950, 0x00801150, 0x00801950, 0x00802950, 0x00802948,
    0x00802954, 0x00802954, 0x00000144, 0x02000148, 0x02000150, 0x06000154,
    0x06000154, 0x02400148, 0x02400150, 0x02400170, 0x06400154, 0x06400154,
    0x0040014c, 0x0100014c, 0x0100015c, 0x01000174, 0x01000164, 0x01000164,
    0x0040015c, 0x01000160, 0x01000178, 0x02c00148, 0x02c00150, 0x06c00154,
    0x06c00154, 0x00000000,
};
static const uint32_t P11_MACRO[16] = {
    0x000000e8, 0x000000e8, 0x000000e8, 0x000000e4, 0x000000d0, 0x000000d0,
    0x000000d0, 0x00000000, 0x000000ed, 0x000000e9, 0x000000e8, 0x000000e4,
    0x000000d0, 0x00000090, 0x00000040, 0x00000000,
};
/* golden_settings_polaris{10,11}_a11 and polaris{10,11}_golden_common_all: register, mask, value */
static const uint32_t P10_GOLDEN[] = {
    0x0cd4, 0x000c0fc0, 0x000c0200,   0x2684, 0x0001f3cf, 0x00007208,   0x2686, 0x0f000000, 0x0f000000,
    0x2683, 0x000001ff, 0x00000040,   0x260d, 0xf00fffff, 0x00000400,   0x22fc, 0xffffffff, 0x20000001,
    0xc281, 0x0000ff0f, 0x00000000,   0xa0d4, 0x3f3fffff, 0x16000012,   0xa0d5, 0x0000003f, 0x0000002a,
    0xec49, 0x00000003, 0x0001003c,   0xec9d, 0xffffffff, 0x0001003c,   0x2300, 0x07f80000, 0x07180000,
    0x2542, 0x000f000f, 0x000b0000,   0x2b80, 0x00100000, 0xf31fff7f,   0x2b05, 0x000003ff, 0x000000f7,
    0x2b04, 0xffffffff, 0x00000000,   0x2232, 0x00000004, 0x00000004,
    /* (common) */
    0xc200, 0xffffffff, 0xe0000000,   0xa0d4, 0xffffffff, 0x16000012,   0xa0d5, 0xffffffff, 0x0000002a,
    0x263e, 0xffffffff, 0x22011003,   0x31dc, 0xffffffff, 0x00000800,   0x31dd, 0xffffffff, 0x00000800,
    0x31e6, 0xffffffff, 0x00ff7fbf,   0x31e7, 0xffffffff, 0x00ff7faf,
};
static const uint32_t P11_GOLDEN[] = {
    0x2684, 0x0000f3cf, 0x00007208,   0x2686, 0x0f000000, 0x0f000000,   0x2683, 0x000001ff, 0x00000040,
    0x260d, 0xf00fffff, 0x00000400,   0x22fc, 0xffffffff, 0x20000001,   0xc281, 0x0000ff0f, 0x00000000,
    0xa0d4, 0x3f3fffff, 0x16000012,   0xa0d5, 0x0000003f, 0x00000000,   0xec49, 0x00000003, 0x0001003c,
    0xec9d, 0xffffffff, 0x0001003c,   0x2300, 0x07f80000, 0x01180000,   0x2542, 0x000f000f, 0x000b0000,
    0x2b80, 0x00100000, 0xf31fff7f,   0x2b05, 0x000003ff, 0x000000f3,   0x2b04, 0xffffffff, 0x00000000,
    0x2b03, 0xffffffff, 0x00003210,   0x2232, 0x00000004, 0x00000004,
    /* (common) */
    0xc200, 0xffffffff, 0xe0000000,   0x263e, 0xffffffff, 0x22011002,   0x31dc, 0xffffffff, 0x00000800,
    0x31dd, 0xffffffff, 0x00000800,   0x31e6, 0xffffffff, 0x00ff7fbf,   0x31e7, 0xffffffff, 0x00ff7faf,
};

/* amdgpu_device_program_register_sequence: the value's bits outside its mask
 * set too (Linux keeps to the mask from Vega on only) - the L2 cache's
 * control (TCC_CTRL: mask 00100000, value f31fff7f) comes from them */
static void golden(const uint32_t* t, uint32_t n) {
    for (uint32_t i = 0; i + 2 < n; i += 3) {
        uint32_t v = t[i + 1] == 0xFFFFFFFFu ? t[i + 2] : ((R(t[i]) & ~t[i + 1]) | t[i + 2]);
        W(t[i], v);
    }
}
static void select_se_sh(uint32_t se, uint32_t sh) {      /* (0xFFFFFFFF: all) */
    uint32_t d = GRBM_GFX_INDEX__INSTANCE_BROADCAST_WRITES_MASK;
    d |= se == 0xFFFFFFFFu ? GRBM_GFX_INDEX__SE_BROADCAST_WRITES_MASK : se << GRBM_GFX_INDEX__SE_INDEX__SHIFT;
    d |= sh == 0xFFFFFFFFu ? GRBM_GFX_INDEX__SH_BROADCAST_WRITES_MASK : sh << GRBM_GFX_INDEX__SH_INDEX__SHIFT;
    W(mmGRBM_GFX_INDEX, d);
}
static uint32_t popcount(uint32_t v) { uint32_t n = 0; while (v) { n += v & 1; v >>= 1; } return n; }

/* gfx_v8_0_write_harvested_raster_configs */
static void harvested_raster(uint32_t rc, uint32_t rc1, uint32_t rb_mask, uint32_t num_rb) {
    uint32_t sh_per_se = g_cfg.sh_per_se ? g_cfg.sh_per_se : 1, num_se = g_cfg.num_se ? g_cfg.num_se : 1;
    uint32_t rb_per_pkr = num_rb / num_se / sh_per_se < 2 ? num_rb / num_se / sh_per_se : 2;
    uint32_t rb_per_se = num_rb / num_se;
    uint32_t se_mask[4];
    se_mask[0] = ((1u << rb_per_se) - 1) & rb_mask;
    se_mask[1] = (se_mask[0] << rb_per_se) & rb_mask;
    se_mask[2] = (se_mask[1] << rb_per_se) & rb_mask;
    se_mask[3] = (se_mask[2] << rb_per_se) & rb_mask;
    if (num_se > 2 && ((!se_mask[0] && !se_mask[1]) || (!se_mask[2] && !se_mask[3]))) {
        rc1 &= ~(uint32_t)SE_PAIR_MAP_MASK;
        rc1 |= SE_PAIR_MAP(!se_mask[0] && !se_mask[1] ? 3 : 0);
    }
    for (uint32_t se = 0; se < num_se; se++) {
        uint32_t r = rc;
        uint32_t pkr0 = ((1u << rb_per_pkr) - 1) << (se * rb_per_se), pkr1 = pkr0 << rb_per_pkr;
        uint32_t idx = (se / 2) * 2;
        if (num_se > 1 && (!se_mask[idx] || !se_mask[idx + 1])) {
            r &= ~(uint32_t)SE_MAP_MASK;
            r |= SE_MAP(!se_mask[idx] ? 3 : 0);
        }
        pkr0 &= rb_mask; pkr1 &= rb_mask;
        if (rb_per_se > 2 && (!pkr0 || !pkr1)) {
            r &= ~(uint32_t)PKR_MAP_MASK;
            r |= PKR_MAP(!pkr0 ? 3 : 0);
        }
        if (rb_per_se >= 2) {
            uint32_t rb0 = (1u << (se * rb_per_se)) & rb_mask, rb1 = (1u << (se * rb_per_se + 1)) & rb_mask;
            if (!rb0 || !rb1) { r &= ~(uint32_t)RB_MAP_PKR0_MASK; r |= RB_MAP_PKR0(!rb0 ? 3 : 0); }
            if (rb_per_se > 2) {
                rb0 = (1u << (se * rb_per_se + rb_per_pkr)) & rb_mask;
                rb1 = (1u << (se * rb_per_se + rb_per_pkr + 1)) & rb_mask;
                if (!rb0 || !rb1) { r &= ~(uint32_t)RB_MAP_PKR1_MASK; r |= RB_MAP_PKR1(!rb0 ? 3 : 0); }
            }
        }
        select_se_sh(se, 0xFFFFFFFFu);
        W(mmPA_SC_RASTER_CONFIG, r);
        W(mmPA_SC_RASTER_CONFIG_1, rc1);
    }
    select_se_sh(0xFFFFFFFFu, 0xFFFFFFFFu);
}

static void gpu_setup(void) {
    int p10 = g_r->family == CHIP_POLARIS10;
    memset(&g_cfg, 0, sizeof(g_cfg));
    /* (Linux reads these from the video BIOS's GFX_Info table; the whole
     *  chips' - what is fused off is read from the registers below) */
    g_cfg.num_se = p10 ? 4 : 2;
    g_cfg.sh_per_se = 1;
    g_cfg.cu_per_sh = p10 ? 9 : g_r->family == CHIP_POLARIS11 ? 8 : 5;
    g_cfg.rb_per_se = 2;
    g_cfg.tile_pipes = p10 ? 8 : 4;
    g_cfg.tcc = p10 ? 8 : 4;
    if (p10) {
        golden(P10_GOLDEN, sizeof(P10_GOLDEN) / 4);
        rad_smc_wr(g_r, IX_CG_ACLK_CNTL, (rad_smc_rd(g_r, IX_CG_ACLK_CNTL) & ~0x7Fu) | 0x18u);   /* (ACLK_DIVIDER) */
    } else {
        golden(P11_GOLDEN, sizeof(P11_GOLDEN) / 4);
    }
    /* the address configuration: the golden one, its row size the memory's */
    uint32_t gb = p10 ? 0x22011003u : 0x22011002u;     /* (TONGA_ / POLARIS11_GB_ADDR_CONFIG_GOLDEN) */
    g_cfg.mc_arb_ramcfg = R(mmMC_ARB_RAMCFG_);
    uint32_t kb = (4u * (1u << (8 + ((g_cfg.mc_arb_ramcfg & MC_ARB_RAMCFG__NOOFCOLS_MASK_) >> 6)))) / 1024;
    if (kb > 4) kb = 4;
    gb = SETF(gb, GB_ADDR_CONFIG, ROW_SIZE, kb == 4 ? 2 : kb == 2 ? 1 : 0);
    g_cfg.gb_addr_config = gb;
    W(mmGRBM_CNTL, SETF(R(mmGRBM_CNTL), GRBM_CNTL, READ_TIMEOUT, 0xFF));
    W(mmGB_ADDR_CONFIG, gb);
    W(mmHDP_ADDR_CONFIG_, gb);
    W(mmDMIF_ADDR_CALC_, gb);
    /* the tiling tables (the macro table's entry 7 is never written) */
    for (int i = 0; i < 32; i++) { g_cfg.tile_mode[i] = p10 ? P10_TILE[i] : P11_TILE[i]; W(mmGB_TILE_MODE0 + i, g_cfg.tile_mode[i]); }
    for (int i = 0; i < 16; i++) {
        g_cfg.macrotile_mode[i] = p10 ? P10_MACRO[i] : P11_MACRO[i];
        if (i != 7) W(mmGB_MACROTILE_MODE0 + i, g_cfg.macrotile_mode[i]);
    }
    /* the render backends (gfx_v8_0_setup_rb) */
    uint32_t per_sh = g_cfg.rb_per_se / g_cfg.sh_per_se, active = 0;
    for (uint32_t se = 0; se < g_cfg.num_se; se++)
        for (uint32_t sh = 0; sh < g_cfg.sh_per_se; sh++) {
            select_se_sh(se, sh);
            uint32_t d = (R(mmCC_RB_BACKEND_DISABLE) | R(mmGC_USER_RB_BACKEND_DISABLE)) & GC_USER_RB_BACKEND_DISABLE__BACKEND_DISABLE_MASK;
            d >>= GC_USER_RB_BACKEND_DISABLE__BACKEND_DISABLE__SHIFT;
            active |= (~d & ((1u << per_sh) - 1)) << ((se * g_cfg.sh_per_se + sh) * per_sh);
        }
    select_se_sh(0xFFFFFFFFu, 0xFFFFFFFFu);
    g_cfg.rb_mask = active;
    g_cfg.num_rbs = popcount(active);
    uint32_t num_rb_pipes = g_cfg.rb_per_se * g_cfg.num_se < 16 ? g_cfg.rb_per_se * g_cfg.num_se : 16;
    uint32_t rc = RB_MAP_PKR0(2) | RB_XSEL2(1) | SE_MAP(2) | SE_XSEL(1) | SE_YSEL(1);
    uint32_t rc1 = p10 ? (SE_PAIR_MAP(2) | SE_PAIR_XSEL(2) | SE_PAIR_YSEL(2)) : 0;
    if (!active || g_cfg.num_rbs >= num_rb_pipes) { W(mmPA_SC_RASTER_CONFIG, rc); W(mmPA_SC_RASTER_CONFIG_1, rc1); }
    else harvested_raster(rc, rc1, active, num_rb_pipes);
    for (uint32_t se = 0; se < g_cfg.num_se; se++)          /* (kept for apps: AMDGPU_INFO_READ_MMR_REG) */
        for (uint32_t sh = 0; sh < g_cfg.sh_per_se; sh++) {
            select_se_sh(se, sh);
            g_cfg.rb_disable[se][sh] = R(mmCC_RB_BACKEND_DISABLE);
            g_cfg.user_rb_disable[se][sh] = R(mmGC_USER_RB_BACKEND_DISABLE);
            g_cfg.raster[se][sh] = R(mmPA_SC_RASTER_CONFIG);
            g_cfg.raster_1[se][sh] = R(mmPA_SC_RASTER_CONFIG_1);
        }
    select_se_sh(0xFFFFFFFFu, 0xFFFFFFFFu);
    /* the compute units (gfx_v8_0_get_cu_info: every one "always on" on a discrete card) */
    for (uint32_t se = 0; se < g_cfg.num_se; se++)
        for (uint32_t sh = 0; sh < g_cfg.sh_per_se; sh++) {
            select_se_sh(se, sh);
            uint32_t d = (R(mmCC_GC_SHADER_ARRAY_CONFIG) | R(mmGC_USER_SHADER_ARRAY_CONFIG)) & GC_USER_SHADER_ARRAY_CONFIG__INACTIVE_CUS_MASK;
            uint32_t bm = ~(d >> GC_USER_SHADER_ARRAY_CONFIG__INACTIVE_CUS__SHIFT) & ((1u << g_cfg.cu_per_sh) - 1);
            g_cfg.cu_bitmap[se][sh] = bm;
            g_cfg.ao_bitmap[se][sh] = bm;
            g_cfg.cu_active += popcount(bm);
            if (se < 2) g_cfg.ao_mask |= bm << (se * 16 + sh * 8);
        }
    select_se_sh(0xFFFFFFFFu, 0xFFFFFFFFu);
    /* each context's shader memory: the kernel's uncached, the apps' (1-15:
     * Banana OS has no compute-only contexts) non-coherent - unaligned access */
    W(mmSH_STATIC_MEM_CONFIG, (1u << SH_STATIC_MEM_CONFIG__SWIZZLE_ENABLE__SHIFT) | (1u << SH_STATIC_MEM_CONFIG__ELEMENT_SIZE__SHIFT) |
                              (3u << SH_STATIC_MEM_CONFIG__INDEX_STRIDE__SHIFT));
    for (uint32_t v = 0; v < 16; v++) {
        W(mmSRBM_GFX_CNTL_, v << SRBM_GFX_CNTL__VMID__SHIFT_);
        uint32_t t = SETF(0, SH_MEM_CONFIG, DEFAULT_MTYPE, v ? MTYPE_NC_ : MTYPE_UC_);
        t = SETF(t, SH_MEM_CONFIG, APE1_MTYPE, MTYPE_UC_);
        t = SETF(t, SH_MEM_CONFIG, ALIGNMENT_MODE, 3);       /* (SH_MEM_ALIGNMENT_MODE_UNALIGNED) */
        W(mmSH_MEM_CONFIG, t);
        W(mmSH_MEM_BASES, v ? SH_MEM_BASES_SHARED : 0);
        W(mmSH_MEM_APE1_BASE, 1);
        W(mmSH_MEM_APE1_LIMIT, 0);
    }
    W(mmSRBM_GFX_CNTL_, 0);
    select_se_sh(0xFFFFFFFFu, 0xFFFFFFFFu);
    W(mmPA_SC_FIFO_SIZE, (0x20u << PA_SC_FIFO_SIZE__SC_FRONTEND_PRIM_FIFO_SIZE__SHIFT) |
                         (0x100u << PA_SC_FIFO_SIZE__SC_BACKEND_PRIM_FIFO_SIZE__SHIFT) |
                         (0x30u << PA_SC_FIFO_SIZE__SC_HIZ_TILE_FIFO_SIZE__SHIFT) |
                         (0x130u << PA_SC_FIFO_SIZE__SC_EARLYZ_TILE_FIFO_SIZE__SHIFT));
    uint32_t t = R(mmSPI_ARB_PRIORITY);
    t = SETF(t, SPI_ARB_PRIORITY, PIPE_ORDER_TS0, 2);
    t = SETF(t, SPI_ARB_PRIORITY, PIPE_ORDER_TS1, 2);
    t = SETF(t, SPI_ARB_PRIORITY, PIPE_ORDER_TS2, 2);
    t = SETF(t, SPI_ARB_PRIORITY, PIPE_ORDER_TS3, 2);
    W(mmSPI_ARB_PRIORITY, t);
}

const pol_gfx_cfg_t* pol_gfx_config(void) { return g_up ? &g_cfg : NULL; }

static int fail(const char* what, char* why, int cap) {
    /* the state as it stopped, before anything is halted: which unit waits
     * (Linux's gfx_v8_0 status dump) and whether the CP's fetch faulted in
     * the GART (VM context 0) - the first real RX 580 stopped mid-ring */
    uint32_t grbm = R(mmGRBM_STATUS), rptr = R(mmCP_RB0_RPTR);
    /* (in pieces: a log line holds 256 bytes) */
    klog("radeon: Polaris CP stopped: GRBM_STATUS %08x STATUS2 %08x, SRBM_STATUS %08x STATUS2 %08x, CP_STAT %08x BUSY %08x "
         "STALLED %08x %08x %08x\n",
         grbm, R(mmGRBM_STATUS2), R(0x394), R(0x393), R(mmCP_STAT), R(mmCP_BUSY_STAT),
         R(mmCP_STALLED_STAT1), R(mmCP_STALLED_STAT2), R(mmCP_STALLED_STAT3));
    klog("radeon: Polaris CP stopped: CPF_STATUS %08x STALLED %08x, ME_CNTL %08x, ME_HEADER %08x PFP_HEADER %08x CE_HEADER %08x, "
         "RLC_STAT %08x RLC_CNTL %08x\n",
         R(mmCP_CPF_STATUS), R(mmCP_CPF_STALLED_STAT1), R(mmCP_ME_CNTL), R(mmCP_ME_HEADER_DUMP), R(mmCP_PFP_HEADER_DUMP),
         R(mmCP_CE_HEADER_DUMP), R(mmRLC_STAT), R(mmRLC_CNTL));
    klog("radeon: Polaris CP stopped: VM0 fault status %08x addr %08x, RB0 rptr %u wptr %u (ours %u) base %08x cntl %08x, "
         "PCI command %04x status %04x\n",
         R(0x536), R(0x53e), rptr, R(mmCP_RB0_WPTR), g_wptr, R(mmCP_RB0_BASE), R(mmCP_RB0_CNTL),
         pci_read16(g_r->pci.bus, g_r->pci.dev, g_r->pci.fn, 0x04), pci_read16(g_r->pci.bus, g_r->pci.dev, g_r->pci.fn, 0x06));
    cp_halt(1);
    W(mmCP_INT_CNTL_RING0, 0);                  /* (no interrupt of its own after this) */
    W(mmRLC_CNTL, SETF(R(mmRLC_CNTL), RLC_CNTL, RLC_ENABLE_F32, 0));
    if (g_mem) pol_gart_unbind(GART_FIRST, NPAGES);
    ksnprintf(g_status, sizeof(g_status), "failed: %s (GRBM_STATUS %08x, CP_RB0_RPTR %u, wptr %u; the details: dmesg | grep CP)",
              what, grbm, rptr, g_wptr);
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

    /* a CP left busy (an earlier try that stopped mid-ring): reset as
     * Linux's gfx_v8_0_soft_reset, or the next try never gets a read */
    if (R(mmGRBM_STATUS) & GRBM_STATUS__GUI_ACTIVE_MASK) {
        cp_halt(1);
        uint32_t t = R(mmGRBM_SOFT_RESET) | GRBM_SOFT_RESET__SOFT_RESET_CP_MASK | GRBM_SOFT_RESET__SOFT_RESET_GFX_MASK;
        W(mmGRBM_SOFT_RESET, t);
        (void)R(mmGRBM_SOFT_RESET);
        udelay_ish(50);
        W(mmGRBM_SOFT_RESET, t & ~(GRBM_SOFT_RESET__SOFT_RESET_CP_MASK | GRBM_SOFT_RESET__SOFT_RESET_GFX_MASK));
        (void)R(mmGRBM_SOFT_RESET);
        udelay_ish(50);
        klog("radeon: Polaris graphics engine was busy (GRBM_STATUS %08x) - CP and GFX reset\n", R(mmGRBM_STATUS));
    }
    g_fw[0] = (pol_fw_t){ me.version, me.feature };
    g_fw[1] = (pol_fw_t){ pfp.version, pfp.feature };
    g_fw[2] = (pol_fw_t){ ce.version, ce.feature };
    g_fw[3] = (pol_fw_t){ rlc.version, rlc.feature };
    gpu_setup();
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

/* ── jobs (steps 4 and 5) ──
 * As Linux's amdgpu_ib_schedule on GFX 8: the ring's last job waited for, the
 * context's TLB invalidated and waited for, the buffers switched twice (the
 * constant engine kept behind), the HDP flushed (the CPU's writes to video
 * memory seen),
 * CONTEXT_CONTROL (on a switch between apps' contexts: the VGT flushed and
 * the state reloaded), the IBs in that context, the HDP invalidated (the
 * GPU's writes seen by the CPU), the app's own fence (64-bit) if it asked,
 * the ring's fence. The context's page directory is set by polaris_vm.c. */
#define VS_PARTIAL_FLUSH_EV 0x0f              /* (gfx_8_0_enum.h, VGT_EVENT_TYPE) */
#define VGT_FLUSH_EV        0x07
#define PACKET3_SWITCH_BUFFER_ 0x8B            /* (vid.h) */
#define WAIT_REG_MEM_MEM_SPACE_(x) ((x) << 4)
#define mmVM_INVALIDATE_REQUEST_ 0x51e         /* (gmc_8_1_d.h) */
#define mmHDP_DEBUG0_       0xbcc              /* (oss_3_0_d.h) */
#define mmGPU_HDP_FLUSH_REQ_  0x1537           /* (bif_5_0_d.h) */
#define mmGPU_HDP_FLUSH_DONE_ 0x1538
static uint64_t g_ctx_last;                    /* (the last job's context: a switch reloads the state) */
static uint32_t g_ring_full;

/* room for n dwords and their padding: the CP past what is overwritten (its
 * read pointer written back) - 0, or -1 */
static int ring_room(uint32_t n) {
    n += RING_ALIGN;
    uint32_t t0 = timer_ms();
    for (;;) {
        uint32_t used = (g_wptr - g_wb[WB_RPTR]) & (RING_DW - 1);
        if (RING_DW - 1 - used >= n) return 0;
        if (timer_ms() - t0 > 2000) { g_ring_full++; return -1; }
        timer_sleep_ms(1);
    }
}
static void emit_wreg(uint32_t reg, uint32_t v) {
    ring_put(PKT3(PACKET3_WRITE_DATA, 3));
    ring_put(WRITE_DATA_ENGINE_SEL(1) | WR_CONFIRM);   /* (to a register) */
    ring_put(reg);
    ring_put(0);
    ring_put(v);
}
static void emit_wait(uint32_t op_fn_eng, uint32_t reg0, uint32_t reg1, uint32_t ref, uint32_t mask, uint32_t interval) {
    ring_put(PKT3(PACKET3_WAIT_REG_MEM, 5));
    ring_put(op_fn_eng);
    ring_put(reg0);
    ring_put(reg1);
    ring_put(ref);
    ring_put(mask);
    ring_put(interval);
}
static void emit_wait_reg(uint32_t op_fn_eng, uint32_t reg0, uint32_t reg1, uint32_t ref, uint32_t mask) {
    emit_wait(op_fn_eng, reg0, reg1, ref, mask, 0x20);
}
/* gfx_v8_0_ring_emit_pipeline_sync: the PFP waits for the ring's last fence -
 * no job of the context is left running while its translations go */
static void emit_pipeline_sync(void) {
    uint64_t a = g_wb_gpu + WB_FENCE * 4;
    emit_wait(WAIT_REG_MEM_MEM_SPACE_(1) | WAIT_REG_MEM_FUNCTION(3) | WAIT_REG_MEM_ENGINE(1),
              (uint32_t)a & 0xFFFFFFFCu, (uint32_t)(a >> 32), g_seq, 0xFFFFFFFFu, 4);
}
static void emit_switch_buffer(void) {          /* (gfx_v8_ring_emit_sb) */
    ring_put(PKT3(PACKET3_SWITCH_BUFFER_, 0));
    ring_put(0);
}

uint32_t pol_gfx_run(uint32_t vmid, uint64_t ctx, const pol_ib_t* ib, uint32_t n, uint64_t user_fence, uint64_t uf_value) {
    if (!g_up || vmid > 15 || !n || n > POL_MAX_IBS) return 0;
    for (uint32_t i = 0; i < n; i++) if (!ib[i].ndw || ib[i].ndw > 0xFFFFF || (ib[i].va & 3)) return 0;
    if (ring_room(96 + 4 * n) != 0) return 0;
    int sw = ctx != g_ctx_last, preamble = 0;     /* (preamble 2: the context's first) */
    for (uint32_t i = 0; i < n; i++) if ((int)ib[i].preamble > preamble) preamble = (int)ib[i].preamble;
    if (vmid) {                                   /* (amdgpu_vm_flush: gfx_v8_0_ring_emit_vm_flush) */
        emit_pipeline_sync();
        emit_wreg(mmVM_INVALIDATE_REQUEST_, 1u << vmid);
        emit_wait_reg(WAIT_REG_MEM_OPERATION(0) | WAIT_REG_MEM_FUNCTION(0) | WAIT_REG_MEM_ENGINE(0),
                      mmVM_INVALIDATE_REQUEST_, 0, 0, 0);
        ring_put(PKT3(PACKET3_PFP_SYNC_ME, 0));
        ring_put(0);
        emit_switch_buffer();
        emit_switch_buffer();
    }
    /* gfx_v8_0_ring_emit_hdp_flush: the PFP asks the HDP to flush and waits for it */
    emit_wait_reg(WAIT_REG_MEM_OPERATION(1) | WAIT_REG_MEM_FUNCTION(3) | WAIT_REG_MEM_ENGINE(1),
                  mmGPU_HDP_FLUSH_REQ_, mmGPU_HDP_FLUSH_DONE_, 1, 1);
    uint32_t dw2 = 0x80000000u;                   /* (gfx_v8_ring_emit_cntxcntl) */
    if (sw) {
        ring_put(PKT3(PACKET3_EVENT_WRITE, 0));
        ring_put(EVENT_TYPE(VS_PARTIAL_FLUSH_EV) | EVENT_INDEX(4));
        ring_put(PKT3(PACKET3_EVENT_WRITE, 0));
        ring_put(EVENT_TYPE(VGT_FLUSH_EV) | EVENT_INDEX(0));
        dw2 |= 0x8001u | 0x01000000u | 0x10002u;
    }
    if (sw ? preamble : preamble == 2) dw2 |= 0x10000000u;   /* (load_ce_ram) */
    ring_put(PKT3(PACKET3_CONTEXT_CONTROL, 1));
    ring_put(dw2);
    ring_put(0);
    for (uint32_t i = 0; i < n; i++) {
        if (ib[i].preamble && !sw && preamble != 2) continue;   /* (a preamble on a switch, or a context's first) */
        ring_put(PKT3(PACKET3_INDIRECT_BUFFER, 2));
        ring_put((uint32_t)ib[i].va & 0xFFFFFFFCu);
        ring_put((uint32_t)(ib[i].va >> 32) & 0xFFFF);
        ring_put(ib[i].ndw | (vmid << 24));
    }
    emit_wreg(mmHDP_DEBUG0_, 1);                  /* (vi_invalidate_hdp) */
    if (user_fence) emit_eop(user_fence, uf_value, 1);
    emit_fence(++g_seq);
    if (vmid) emit_switch_buffer();
    ring_commit();
    g_ctx_last = ctx;
    return g_seq;
}

uint32_t pol_gfx_submit(uint32_t vmid, uint64_t ib_va, uint32_t ndw) {
    pol_ib_t ib = { ib_va, ndw, 0 };
    return pol_gfx_run(vmid, 0, &ib, 1, 0, 0);
}

/* video memory filled by the CP (DMA_DATA, its data the value) from context 0,
 * where the MC addresses of video memory are reachable: what the CPU cannot clear */
uint32_t pol_gfx_fill(uint64_t mc, uint64_t bytes, uint32_t value) {
    if (!g_up || !bytes || (mc & 3) || (bytes & 3)) return 0;
    const uint64_t step = 1u << 20;              /* (well below the 2 MiB a packet counts) */
    uint32_t packets = (uint32_t)((bytes + step - 1) / step);
    for (uint32_t i = 0; i < packets; i++) {
        if (ring_room(16) != 0) return 0;
        uint64_t a = mc + (uint64_t)i * step, left = bytes - (uint64_t)i * step;
        uint32_t c = (uint32_t)(left < step ? left : step);
        ring_put(PKT3(PACKET3_DMA_DATA, 5));
        ring_put(PACKET3_DMA_DATA_ENGINE(0) | PACKET3_DMA_DATA_DST_SEL(0) | PACKET3_DMA_DATA_SRC_SEL(2) |
                 (i + 1 == packets ? 0x80000000u : 0));      /* (CP_SYNC: vid.h's 1 << 31 overflows int) */
        ring_put(value);
        ring_put(0);
        ring_put((uint32_t)a);
        ring_put((uint32_t)(a >> 32));
        ring_put(c);
        if (i % 32 == 31) ring_commit();         /* (32 packets: a block of the ring) */
    }
    if (ring_room(16) != 0) return 0;
    emit_fence(++g_seq);
    ring_commit();
    return g_seq;
}

uint32_t pol_gfx_ring_full(void) { return g_ring_full; }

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

int pol_gfx_done(uint32_t seq) { return g_up && (int32_t)(g_wb[WB_FENCE] - seq) >= 0; }
uint32_t pol_gfx_last(void) { return g_seq; }

int pol_gfx_fw(int which, pol_fw_t* f) {
    if (!g_up || which < 0 || which > 3) return -1;
    *f = g_fw[which];
    return 0;
}

/* gfx_v8_0_get_gpu_clock_counter */
uint64_t pol_gfx_clock(void) {
    if (!g_up) return 0;
    W(mmRLC_CAPTURE_GPU_CLOCK_COUNT, 1);
    return (uint64_t)R(mmRLC_GPU_CLOCK_COUNT_LSB) | (uint64_t)R(mmRLC_GPU_CLOCK_COUNT_MSB) << 32;
}

/* vi_read_register: the registers apps may read (vi_allowed_read_registers) -
 * the configuration as gpu_setup left it, the status ones as they are now */
int pol_gfx_read_reg(uint32_t reg, uint32_t se, uint32_t sh, uint32_t* v) {
    if (!g_up) return -1;
    uint32_t si = se == 0xFFFFFFFFu ? 0 : se, hi = sh == 0xFFFFFFFFu ? 0 : sh;
    if (si > 3 || hi > 1) return -1;
    switch (reg) {
    case mmCC_RB_BACKEND_DISABLE: *v = g_cfg.rb_disable[si][hi]; return 0;      /* (per shader engine) */
    case mmGC_USER_RB_BACKEND_DISABLE: *v = g_cfg.user_rb_disable[si][hi]; return 0;
    case mmPA_SC_RASTER_CONFIG: *v = g_cfg.raster[si][hi]; return 0;
    case mmPA_SC_RASTER_CONFIG_1: *v = g_cfg.raster_1[si][hi]; return 0;
    case mmGB_ADDR_CONFIG: *v = g_cfg.gb_addr_config; return 0;
    case mmMC_ARB_RAMCFG_: *v = g_cfg.mc_arb_ramcfg; return 0;
    }
    if (reg >= mmGB_TILE_MODE0 && reg < mmGB_TILE_MODE0 + 32) { *v = g_cfg.tile_mode[reg - mmGB_TILE_MODE0]; return 0; }
    if (reg >= mmGB_MACROTILE_MODE0 && reg < mmGB_MACROTILE_MODE0 + 16) { *v = g_cfg.macrotile_mode[reg - mmGB_MACROTILE_MODE0]; return 0; }
    static const uint32_t live[] = {
        mmGRBM_STATUS, mmGRBM_STATUS2, mmGRBM_STATUS_SE0, mmGRBM_STATUS_SE1, mmGRBM_STATUS_SE2, mmGRBM_STATUS_SE3,
        0x394, 0x393, 0x395,                       /* (SRBM_STATUS, _2, _3: oss_3_0_d.h) */
        0x340d, 0x360d,                            /* (SDMA0_STATUS_REG, SDMA1's) */
        mmCP_STAT, mmCP_STALLED_STAT1, mmCP_STALLED_STAT2, mmCP_STALLED_STAT3, mmCP_CPF_BUSY_STAT,
        mmCP_CPF_STALLED_STAT1, mmCP_CPF_STATUS, mmCP_CPC_BUSY_STAT, mmCP_CPC_STALLED_STAT1, mmCP_CPC_STATUS, mmGB_BACKEND_MAP,
    };
    for (uint32_t i = 0; i < sizeof(live) / sizeof(live[0]); i++)
        if (live[i] == reg) { *v = R(reg); return 0; }
    return -1;
}
