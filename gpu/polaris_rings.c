/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Polaris (RX 400 / 500): the engines beside the graphics ring - a compute
 * queue on the MEC and the two SDMA (copy) engines. After Linux 4.19's
 * gfx_v8_0.c (cp_compute_load_microcode, cp_compute_enable, mqd_init,
 * mqd_commit, deactivate_hqd, set_mec_doorbell_range, the compute ring's
 * emit functions) and sdma_v3_0.c (init_golden_registers, load_microcode,
 * gfx_stop, enable, ctx_switch_enable, gfx_resume, the ring's emit
 * functions, ring_test_ring and ring_test_ib), with vi.c's
 * vi_enable_doorbell_aperture (MIT; the MQD's layout: third_party/amdgpu/
 * vi_structs.h, unchanged). Firmware loaded directly, as amdgpu did then
 * (fw_load_type=0).
 *   - the compute queue: ME 1, pipe 0, queue 0, its MQD and the queue's
 *     registers written straight through SRBM_GFX_CNTL - as Linux 4.19 does
 *     for its KIQ (and Linux 4.9 did for every compute ring): Banana OS
 *     hands no queues out, so there is no KIQ to map them. Its write pointer
 *     goes through a doorbell (BAR 2: compute queues have no other way);
 *   - the SDMA engines: their rings' write pointers through registers (the
 *     doorbell off, Linux's other path).
 * Jobs are framed as amdgpu_ib_schedule frames them on each: the HDP
 * flushed, the context's TLB invalidated, the IBs, the HDP invalidated, the
 * app's fence, the ring's fence - each ring's own sequence. Polled, no
 * interrupts. Experimental (gpu experimental on). */
#include "polaris_gfx.h"
#include "polaris_gmc.h"
#include "kheap.h"
#include "kstring.h"
#include "timer.h"
#include "serial.h"
#include "../third_party/amdgpu/gfx_8_0_d.h"
#include "../third_party/amdgpu/gfx_8_0_sh_mask.h"
#include "../third_party/amdgpu/oss_3_0_d.h"
#include "../third_party/amdgpu/oss_3_0_sh_mask.h"
#include "../third_party/amdgpu/bif_5_0_d.h"
#include "../third_party/amdgpu/bif_5_0_sh_mask.h"
#include "../third_party/amdgpu/vid.h"
#include "../third_party/amdgpu/vi_structs.h"

#define CACHE_FLUSH_AND_INV_TS_EVENT 0x14
#define PKT3(op, n) ((3u << 30) | (((uint32_t)(op) & 0xFFu) << 8) | (((uint32_t)(n) & 0x3FFFu) << 16))
#define SETF(v, reg, field, x) \
    (((v) & ~(uint32_t)reg##__##field##_MASK) | (((uint32_t)(x) << reg##__##field##__SHIFT) & (uint32_t)reg##__##field##_MASK))
#define mmVM_INVALIDATE_REQUEST_ 0x51e         /* (gmc_8_1_d.h) */

/* SDMA packets (tonga_sdma_pkt_open.h's fields) */
#define SDMA_OP_NOP 0
#define SDMA_OP_WRITE 2
#define SDMA_OP_INDIRECT 4
#define SDMA_OP_FENCE 5
#define SDMA_OP_TRAP 6
#define SDMA_OP_POLL_REGMEM 8
#define SDMA_OP_SRBM_WRITE 14
#define SDMA_HDR(op, sub) (((uint32_t)(op) & 0xFF) | ((uint32_t)(sub) & 0xFF) << 8)
#define SDMA_INDIRECT_VMID(x) (((uint32_t)(x) & 0xF) << 16)
#define SDMA_POLL_HDP_FLUSH(x) (((uint32_t)(x) & 1) << 26)
#define SDMA_POLL_FUNC(x) (((uint32_t)(x) & 7) << 28)
#define SDMA_POLL_DW5(retry, interval) (((uint32_t)(retry) & 0xFFF) << 16 | ((uint32_t)(interval) & 0xFFFF))
#define SDMA_SRBM_BYTE_EN(x) (((uint32_t)(x) & 0xF) << 28)
#define SDMA_NOP_COUNT(x) (((uint32_t)(x) & 0x3FFF) << 16)

/* the firmware (firmware/amd: linux-firmware's amdgpu/, AMD's licence) */
#if !defined(POLARIS_MODEL) && !defined(AMDGPU_MODEL)   /* (the model tests: tools/tests/polaris_gfx.c) */
#define FW(name, file)                                                        \
    __asm__(".section .rodata\n.balign 4\n"                                   \
            ".global " #name "\n" #name ":\n"                                 \
            ".incbin \"firmware/amd/" file "\"\n"                             \
            ".global " #name "_end\n" #name "_end:\n.byte 0\n.previous\n");
FW(pol_fw_mec,   "polaris10_mec.bin")
FW(pol_fw_sdma0, "polaris10_sdma.bin")
FW(pol_fw_sdma1, "polaris10_sdma1.bin")
#endif

/* the system memory these engines use, in the GART after the graphics ring's
 * pages (0 - 17) and before the apps' fence buffers (64 on) */
#define GART_FIRST   18u
#define CP_RING_DW   4096u                     /* (16 KiB: the compute queue's ring) */
#define DMA_RING_DW  4096u                     /* (each SDMA engine's) */
#define MEC_HPD_SIZE 2048u                     /* (GFX8_MEC_HPD_SIZE) */
#define NPAGES       (4 + 1 + 1 + 4 + 4 + 1 + 1)   /* compute ring, MQD, EOP, two SDMA rings, writeback, test IBs */
#define DOORBELL_MEC_RING0 0x010u              /* (amdgpu.h's AMDGPU_DOORBELL_MEC_RING0) */
#define DOORBELL_KIQ       0x000u
#define DOORBELL_MEC_RING7 0x017u
/* writeback dwords */
enum { WB_CP_RPTR = 0, WB_CP_WPTR = 2, WB_CP_FENCE = 4, WB_DMA_RPTR = 8, WB_DMA_FENCE = 12, WB_TEST = 24 };

typedef struct {
    int up;
    volatile uint32_t* ring;
    uint64_t gpu;
    uint32_t dw, wptr, seq, full;
    uint32_t fence_wb, rptr_wb;                /* (writeback dwords) */
    uint32_t ring_us, ib_us;
} ring_t;

static radeon_t* g_r;
static uint8_t* g_mem;
static volatile uint32_t* g_wb;
static volatile uint32_t* g_db;                /* the doorbells (BAR 2), NULL: none */
static uint32_t g_db_n;
static uint64_t g_wb_gpu, g_mqd_gpu, g_eop_gpu, g_ib_gpu;
static struct vi_mqd_allocation* g_mqd;
static ring_t g_cp, g_dma[2];
static pol_fw_t g_fw_mec, g_fw_dma[2];
static char g_status[240] = "not started (gpu radeon 3d)";
static const uint32_t DMA_OFF[2] = { SDMA0_REGISTER_OFFSET, SDMA1_REGISTER_OFFSET };

static uint32_t R(uint32_t reg) { return rad_rd(g_r, reg * 4); }
static void W(uint32_t reg, uint32_t v) { rad_wr(g_r, reg * 4, v); }
static void udelay(uint32_t us) {
    uint64_t end = timer_counter() + (uint64_t)us * 1000u;
    while (timer_counter() < end) __asm__ volatile("pause");
}

/* a doorbell rung: the 32-bit write to BAR 2 (WDOORBELL32) */
#if defined(POLARIS_MODEL) || defined(AMDGPU_MODEL)
void pol_model_doorbell(uint32_t index, uint32_t v);
static void doorbell(uint32_t index, uint32_t v) { pol_model_doorbell(index, v); }
#else
static void doorbell(uint32_t index, uint32_t v) {
    if (g_db && index < g_db_n) { __sync_synchronize(); g_db[index] = v; }
}
#endif

/* ── the microcode (common_firmware_header) ─────────────────────── */
typedef struct { const uint32_t* words; uint32_t n, version, feature; } ucode_t;
static uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static int ucode(const uint8_t* b, const uint8_t* end, uint32_t ip_major, ucode_t* u) {
    uint32_t len = (uint32_t)(end - b);
    if (len < 36) return -1;
    uint32_t size = le32(b), ipm = (uint32_t)(b[12] | b[13] << 8);
    uint32_t ver = le32(b + 16), usize = le32(b + 20), uoff = le32(b + 24);
    if (size > len || ipm != ip_major || !usize || usize % 4 || uoff % 4 || uoff > size || usize > size - uoff) return -1;
    u->words = (const uint32_t*)(b + uoff);
    u->n = usize / 4;
    u->version = ver;
    u->feature = le32(b + 32);                       /* (gfx / sdma_firmware_header: ucode_feature_version) */
    return 0;
}

static void srbm_select(uint32_t me, uint32_t pipe, uint32_t queue, uint32_t vmid) {   /* (vi_srbm_select) */
    uint32_t v = SETF(0, SRBM_GFX_CNTL, PIPEID, pipe);
    v = SETF(v, SRBM_GFX_CNTL, MEID, me);
    v = SETF(v, SRBM_GFX_CNTL, VMID, vmid);
    v = SETF(v, SRBM_GFX_CNTL, QUEUEID, queue);
    W(mmSRBM_GFX_CNTL, v);
}

static uint32_t order_base_2(uint32_t n) { uint32_t o = 0; while ((1u << o) < n) o++; return o; }

/* ── rings ─────────────────────────────────────────────────────────── */
static void put(ring_t* r, uint32_t v) { r->ring[r->wptr] = v; r->wptr = (r->wptr + 1) & (r->dw - 1); }
/* room for n dwords: the engine past what is overwritten - 0, or -1 */
static int room(ring_t* r, uint32_t n, int dma) {
    uint32_t t0 = timer_ms();
    for (;;) {
        uint32_t rp = g_wb[r->rptr_wb];
        if (dma) rp >>= 2;                             /* (SDMA's pointers are in bytes) */
        uint32_t used = (r->wptr - rp) & (r->dw - 1);
        if (r->dw - 1 - used >= n) return 0;
        if (timer_ms() - t0 > 2000) { r->full++; return -1; }
        timer_sleep_ms(1);
    }
}
static int done_seq(const ring_t* r, uint32_t seq) { return (int32_t)(g_wb[r->fence_wb] - seq) >= 0; }

/* the compute queue's write pointer: the shadow, then its doorbell (gfx_v8_0_ring_set_wptr_compute) */
static void cp_commit(void) {
    while (g_cp.wptr & 0xFF) put(&g_cp, PKT3(PACKET3_NOP, 0x3FFF));   /* (amdgpu_ring_commit: align_mask 0xff) */
    __sync_synchronize();
    g_wb[WB_CP_WPTR] = g_cp.wptr;
    doorbell(DOORBELL_MEC_RING0, g_cp.wptr);
}
/* an SDMA ring's write pointer, in bytes (sdma_v3_0_ring_set_wptr, no doorbell) */
static void dma_commit(int i) {
    ring_t* r = &g_dma[i];
    while (r->wptr & 0xF) put(r, SDMA_HDR(SDMA_OP_NOP, 0));             /* (align_mask 0xf) */
    __sync_synchronize();
    W(mmSDMA0_GFX_RB_WPTR + DMA_OFF[i], r->wptr << 2);
}

/* ── the compute queue ───────────────────────────────────────────── */
static void cp_wreg(uint32_t reg, uint32_t v) {          /* (gfx_v8_0_ring_emit_wreg: compute) */
    put(&g_cp, PKT3(PACKET3_WRITE_DATA, 3));
    put(&g_cp, WR_CONFIRM);
    put(&g_cp, reg);
    put(&g_cp, 0);
    put(&g_cp, v);
}
static void cp_wait_reg(uint32_t op_fn_eng, uint32_t reg0, uint32_t reg1, uint32_t ref, uint32_t mask, uint32_t interval) {
    put(&g_cp, PKT3(PACKET3_WAIT_REG_MEM, 5));
    put(&g_cp, op_fn_eng);
    put(&g_cp, reg0);
    put(&g_cp, reg1);
    put(&g_cp, ref);
    put(&g_cp, mask);
    put(&g_cp, interval);
}
static void cp_release_mem(uint64_t a, uint64_t v, int wide) {   /* (gfx_v8_0_ring_emit_fence_compute) */
    put(&g_cp, PKT3(PACKET3_RELEASE_MEM, 5));
    put(&g_cp, EOP_TCL1_ACTION_EN | EOP_TC_ACTION_EN | EOP_TC_WB_ACTION_EN |
               EVENT_TYPE(CACHE_FLUSH_AND_INV_TS_EVENT) | EVENT_INDEX(5));
    put(&g_cp, DATA_SEL(wide ? 2 : 1) | INT_SEL(0));
    put(&g_cp, (uint32_t)a & 0xFFFFFFFCu);
    put(&g_cp, (uint32_t)(a >> 32));
    put(&g_cp, (uint32_t)v);
    put(&g_cp, (uint32_t)(v >> 32));
}

/* gfx_v8_0_mqd_init: the queue's MQD, from its registers as they are (selected) */
static void mqd_init(void) {
    struct vi_mqd* m = &g_mqd->mqd;
    uint64_t eop = g_eop_gpu >> 8;
    m->header = 0xC0310800;
    m->compute_pipelinestat_enable = 1;
    m->compute_static_thread_mgmt_se0 = m->compute_static_thread_mgmt_se1 = 0xffffffff;
    m->compute_static_thread_mgmt_se2 = m->compute_static_thread_mgmt_se3 = 0xffffffff;
    m->compute_misc_reserved = 3;
    uint64_t cu_mask = g_mqd_gpu + __builtin_offsetof(struct vi_mqd_allocation, dynamic_cu_mask);
    m->dynamic_cu_mask_addr_lo = (uint32_t)cu_mask;
    m->dynamic_cu_mask_addr_hi = (uint32_t)(cu_mask >> 32);
    m->cp_hqd_eop_base_addr_lo = (uint32_t)eop;
    m->cp_hqd_eop_base_addr_hi = (uint32_t)(eop >> 32);
    m->cp_hqd_eop_control = SETF(R(mmCP_HQD_EOP_CONTROL), CP_HQD_EOP_CONTROL, EOP_SIZE, order_base_2(MEC_HPD_SIZE / 4) - 1);
    m->cp_mqd_base_addr_lo = (uint32_t)g_mqd_gpu & 0xfffffffc;
    m->cp_mqd_base_addr_hi = (uint32_t)(g_mqd_gpu >> 32);
    m->cp_mqd_control = SETF(R(mmCP_MQD_CONTROL), CP_MQD_CONTROL, VMID, 0);
    uint64_t pq = g_cp.gpu >> 8;
    m->cp_hqd_pq_base_lo = (uint32_t)pq;
    m->cp_hqd_pq_base_hi = (uint32_t)(pq >> 32);
    uint32_t t = R(mmCP_HQD_PQ_CONTROL);
    t = SETF(t, CP_HQD_PQ_CONTROL, QUEUE_SIZE, order_base_2(CP_RING_DW) - 1);
    t = SETF(t, CP_HQD_PQ_CONTROL, RPTR_BLOCK_SIZE, (order_base_2(4096 / 4) - 1) << 8);   /* (as Linux writes it) */
    t = SETF(t, CP_HQD_PQ_CONTROL, UNORD_DISPATCH, 0);
    t = SETF(t, CP_HQD_PQ_CONTROL, ROQ_PQ_IB_FLIP, 0);
    t = SETF(t, CP_HQD_PQ_CONTROL, PRIV_STATE, 1);
    t = SETF(t, CP_HQD_PQ_CONTROL, KMD_QUEUE, 1);
    m->cp_hqd_pq_control = t;
    uint64_t wb = g_wb_gpu + WB_CP_RPTR * 4;
    m->cp_hqd_pq_rptr_report_addr_lo = (uint32_t)wb & 0xfffffffc;
    m->cp_hqd_pq_rptr_report_addr_hi = (uint32_t)(wb >> 32) & 0xffff;
    wb = g_wb_gpu + WB_CP_WPTR * 4;
    m->cp_hqd_pq_wptr_poll_addr_lo = (uint32_t)wb & 0xfffffffc;
    m->cp_hqd_pq_wptr_poll_addr_hi = (uint32_t)(wb >> 32) & 0xffff;
    t = R(mmCP_HQD_PQ_DOORBELL_CONTROL);
    t = SETF(t, CP_HQD_PQ_DOORBELL_CONTROL, DOORBELL_OFFSET, DOORBELL_MEC_RING0);
    t = SETF(t, CP_HQD_PQ_DOORBELL_CONTROL, DOORBELL_EN, 1);
    t = SETF(t, CP_HQD_PQ_DOORBELL_CONTROL, DOORBELL_SOURCE, 0);
    t = SETF(t, CP_HQD_PQ_DOORBELL_CONTROL, DOORBELL_HIT, 0);
    m->cp_hqd_pq_doorbell_control = t;
    m->cp_hqd_pq_wptr = 0;
    m->cp_hqd_pq_rptr = R(mmCP_HQD_PQ_RPTR);
    m->cp_hqd_vmid = 0;
    m->cp_hqd_persistent_state = SETF(R(mmCP_HQD_PERSISTENT_STATE), CP_HQD_PERSISTENT_STATE, PRELOAD_SIZE, 0x53);
    t = SETF(R(mmCP_HQD_IB_CONTROL), CP_HQD_IB_CONTROL, MIN_IB_AVAIL_SIZE, 3);
    m->cp_hqd_ib_control = SETF(t, CP_HQD_IB_CONTROL, MTYPE, 3);
    m->cp_hqd_iq_timer = SETF(R(mmCP_HQD_IQ_TIMER), CP_HQD_IQ_TIMER, MTYPE, 3);
    m->cp_hqd_ctx_save_control = SETF(R(mmCP_HQD_CTX_SAVE_CONTROL), CP_HQD_CTX_SAVE_CONTROL, MTYPE, 3);
    m->cp_hqd_eop_rptr = R(mmCP_HQD_EOP_RPTR);
    m->cp_hqd_eop_wptr = R(mmCP_HQD_EOP_WPTR);
    m->cp_hqd_pipe_priority = R(mmCP_HQD_PIPE_PRIORITY);
    m->cp_hqd_queue_priority = R(mmCP_HQD_QUEUE_PRIORITY);
    m->cp_hqd_quantum = R(mmCP_HQD_QUANTUM);
    m->cp_hqd_ctx_save_base_addr_lo = R(mmCP_HQD_CTX_SAVE_BASE_ADDR_LO);
    m->cp_hqd_ctx_save_base_addr_hi = R(mmCP_HQD_CTX_SAVE_BASE_ADDR_HI);
    m->cp_hqd_cntl_stack_offset = R(mmCP_HQD_CNTL_STACK_OFFSET);
    m->cp_hqd_cntl_stack_size = R(mmCP_HQD_CNTL_STACK_SIZE);
    m->cp_hqd_wg_state_offset = R(mmCP_HQD_WG_STATE_OFFSET);
    m->cp_hqd_ctx_save_size = R(mmCP_HQD_CTX_SAVE_SIZE);
    m->cp_hqd_eop_done_events = R(mmCP_HQD_EOP_EVENTS);
    m->cp_hqd_error = R(mmCP_HQD_ERROR);
    m->cp_hqd_eop_wptr_mem = R(mmCP_HQD_EOP_WPTR_MEM);
    m->cp_hqd_eop_dones = R(mmCP_HQD_EOP_DONES);
    m->cp_hqd_active = 1;
}

/* gfx_v8_0_mqd_commit: the queue's registers from its MQD (selected) */
static void mqd_commit(void) {
    const uint32_t* d = &g_mqd->mqd.cp_mqd_base_addr_lo;
    W(mmCP_PQ_WPTR_POLL_CNTL, SETF(R(mmCP_PQ_WPTR_POLL_CNTL), CP_PQ_WPTR_POLL_CNTL, EN, 0));
    for (uint32_t reg = mmCP_HQD_VMID; reg <= mmCP_HQD_EOP_CONTROL; reg++) W(reg, d[reg - mmCP_MQD_BASE_ADDR]);
    W(mmCP_HQD_EOP_RPTR, g_mqd->mqd.cp_hqd_eop_rptr);        /* (not Tonga: these too) */
    W(mmCP_HQD_EOP_WPTR, g_mqd->mqd.cp_hqd_eop_wptr);
    W(mmCP_HQD_EOP_WPTR_MEM, g_mqd->mqd.cp_hqd_eop_wptr_mem);
    for (uint32_t reg = mmCP_HQD_EOP_EVENTS; reg <= mmCP_HQD_ERROR; reg++) W(reg, d[reg - mmCP_MQD_BASE_ADDR]);
    for (uint32_t reg = mmCP_MQD_BASE_ADDR; reg <= mmCP_HQD_ACTIVE; reg++) W(reg, d[reg - mmCP_MQD_BASE_ADDR]);
}

/* gfx_v8_0_deactivate_hqd: an active queue drained (the firmware's or a previous start) */
static int deactivate_hqd(void) {
    int r = 0;
    if (R(mmCP_HQD_ACTIVE) & CP_HQD_ACTIVE__ACTIVE_MASK) {
        W(mmCP_HQD_DEQUEUE_REQUEST, SETF(R(mmCP_HQD_DEQUEUE_REQUEST), CP_HQD_DEQUEUE_REQUEST, DEQUEUE_REQ, 1));
        int i;
        for (i = 0; i < 100000 && (R(mmCP_HQD_ACTIVE) & CP_HQD_ACTIVE__ACTIVE_MASK); i++) udelay(1);
        if (i == 100000) r = -1;
    }
    W(mmCP_HQD_DEQUEUE_REQUEST, 0);
    W(mmCP_HQD_PQ_RPTR, 0);
    W(mmCP_HQD_PQ_WPTR, 0);
    return r;
}

static int cp_start(const ucode_t* mec, char* why, int cap) {
    /* the microcode (gfx_v8_0_cp_compute_load_microcode: MEC1 only - MEC2 runs the same) */
    W(mmCP_MEC_CNTL, CP_MEC_CNTL__MEC_ME1_HALT_MASK | CP_MEC_CNTL__MEC_ME2_HALT_MASK);
    udelay(50);
    W(mmCP_MEC_ME1_UCODE_ADDR, 0);
    for (uint32_t i = 0; i < mec->n; i++) W(mmCP_MEC_ME1_UCODE_DATA, mec->words[i]);
    W(mmCP_MEC_ME1_UCODE_ADDR, mec->version);
    W(mmCP_MEC_CNTL, 0);                                       /* (gfx_v8_0_cp_compute_enable) */
    udelay(50);
    /* the doorbells (vi_enable_doorbell_aperture; BAR 2 mapped by gpu_radeon.c) */
    W(mmBIF_DOORBELL_APER_EN, SETF(R(mmBIF_DOORBELL_APER_EN), BIF_DOORBELL_APER_EN, BIF_DOORBELL_APER_EN, 1));
    /* the queue: its ring cleared, its MQD, its registers */
    for (uint32_t i = 0; i < CP_RING_DW; i++) g_cp.ring[i] = PKT3(PACKET3_NOP, 0x3FFF);
    memset(g_mqd, 0, sizeof(*g_mqd));
    g_mqd->dynamic_cu_mask = 0xFFFFFFFF;
    g_mqd->dynamic_rb_mask = 0xFFFFFFFF;
    srbm_select(1, 0, 0, 0);
    int dq = deactivate_hqd();
    mqd_init();
    mqd_commit();
    srbm_select(0, 0, 0, 0);
    if (dq) { kstrlcpy(why, "the compute queue left active did not drain", (size_t)cap); return -1; }
    /* gfx_v8_0_set_mec_doorbell_range */
    W(mmCP_MEC_DOORBELL_RANGE_LOWER, DOORBELL_KIQ << 2);
    W(mmCP_MEC_DOORBELL_RANGE_UPPER, DOORBELL_MEC_RING7 << 2);
    W(mmCP_PQ_STATUS, SETF(R(mmCP_PQ_STATUS), CP_PQ_STATUS, DOORBELL_ENABLE, 1));
    g_cp.wptr = 0;
    return 0;
}

/* ── the SDMA engines ────────────────────────────────────────────── */
static const uint32_t DMA_GOLDEN[] = {          /* (golden_settings_polaris10_a11 = _polaris11_a11) */
    mmSDMA0_CHICKEN_BITS, 0xfc910007, 0x00810007,
    mmSDMA0_CLK_CTRL, 0xff000fff, 0x00000000,
    mmSDMA0_GFX_IB_CNTL, 0x800f0111, 0x00000100,
    mmSDMA0_RLC0_IB_CNTL, 0x800f0111, 0x00000100,
    mmSDMA0_RLC1_IB_CNTL, 0x800f0111, 0x00000100,
    mmSDMA1_CHICKEN_BITS, 0xfc910007, 0x00810007,
    mmSDMA1_CLK_CTRL, 0xff000fff, 0x00000000,
    mmSDMA1_GFX_IB_CNTL, 0x800f0111, 0x00000100,
    mmSDMA1_RLC0_IB_CNTL, 0x800f0111, 0x00000100,
    mmSDMA1_RLC1_IB_CNTL, 0x800f0111, 0x00000100,
};
static void dma_halt(int halt) {                             /* (sdma_v3_0_enable; gfx_stop when halting) */
    for (int i = 0; i < 2; i++) {
        if (halt) {
            W(mmSDMA0_GFX_RB_CNTL + DMA_OFF[i], SETF(R(mmSDMA0_GFX_RB_CNTL + DMA_OFF[i]), SDMA0_GFX_RB_CNTL, RB_ENABLE, 0));
            W(mmSDMA0_GFX_IB_CNTL + DMA_OFF[i], SETF(R(mmSDMA0_GFX_IB_CNTL + DMA_OFF[i]), SDMA0_GFX_IB_CNTL, IB_ENABLE, 0));
        }
        W(mmSDMA0_F32_CNTL + DMA_OFF[i], SETF(R(mmSDMA0_F32_CNTL + DMA_OFF[i]), SDMA0_F32_CNTL, HALT, halt));
    }
}
static void dma_ctx_switch(int on) {                         /* (sdma_v3_0_ctx_switch_enable, amdgpu_sdma_phase_quantum 32) */
    uint32_t value = 32, unit = 0;
    while (value > (SDMA0_PHASE0_QUANTUM__VALUE_MASK >> SDMA0_PHASE0_QUANTUM__VALUE__SHIFT)) { value = (value + 1) >> 1; unit++; }
    uint32_t pq = value << SDMA0_PHASE0_QUANTUM__VALUE__SHIFT | unit << SDMA0_PHASE0_QUANTUM__UNIT__SHIFT;
    for (int i = 0; i < 2; i++) {
        uint32_t c = SETF(R(mmSDMA0_CNTL + DMA_OFF[i]), SDMA0_CNTL, AUTO_CTXSW_ENABLE, on ? 1 : 0);
        c = SETF(c, SDMA0_CNTL, ATC_L1_ENABLE, 1);
        if (on) { W(mmSDMA0_PHASE0_QUANTUM + DMA_OFF[i], pq); W(mmSDMA0_PHASE1_QUANTUM + DMA_OFF[i], pq); }
        W(mmSDMA0_CNTL + DMA_OFF[i], c);
    }
}
static void dma_start(const ucode_t* fw, uint32_t gb_addr_config) {
    for (uint32_t i = 0; i + 2 < sizeof(DMA_GOLDEN) / 4; i += 3) {       /* (amdgpu_device_program_register_sequence) */
        uint32_t v = DMA_GOLDEN[i + 1] == 0xFFFFFFFFu ? DMA_GOLDEN[i + 2]
                     : ((R(DMA_GOLDEN[i]) & ~DMA_GOLDEN[i + 1]) | DMA_GOLDEN[i + 2]);
        W(DMA_GOLDEN[i], v);
    }
    dma_halt(1);
    for (int i = 0; i < 2; i++) {                                         /* (sdma_v3_0_load_microcode) */
        W(mmSDMA0_UCODE_ADDR + DMA_OFF[i], 0);
        for (uint32_t k = 0; k < fw[i].n; k++) W(mmSDMA0_UCODE_DATA + DMA_OFF[i], fw[i].words[k]);
        W(mmSDMA0_UCODE_ADDR + DMA_OFF[i], fw[i].version);
    }
    dma_ctx_switch(0);
    dma_halt(1);
    for (int i = 0; i < 2; i++) {                                         /* (sdma_v3_0_gfx_resume) */
        ring_t* r = &g_dma[i];
        uint32_t o = DMA_OFF[i];
        for (uint32_t k = 0; k < r->dw; k++) r->ring[k] = SDMA_HDR(SDMA_OP_NOP, 0);
        for (uint32_t v = 0; v < 16; v++) {
            srbm_select(0, 0, 0, v);
            W(mmSDMA0_GFX_VIRTUAL_ADDR + o, 0);
            W(mmSDMA0_GFX_APE1_CNTL + o, 0);
        }
        srbm_select(0, 0, 0, 0);
        W(mmSDMA0_TILING_CONFIG + o, gb_addr_config & 0x70);
        W(mmSDMA0_SEM_WAIT_FAIL_TIMER_CNTL + o, 0);
        uint32_t rb = SETF(R(mmSDMA0_GFX_RB_CNTL + o), SDMA0_GFX_RB_CNTL, RB_SIZE, order_base_2(r->dw));
        W(mmSDMA0_GFX_RB_CNTL + o, rb);
        r->wptr = 0;
        W(mmSDMA0_GFX_RB_RPTR + o, 0);
        W(mmSDMA0_GFX_RB_WPTR + o, 0);
        W(mmSDMA0_GFX_IB_RPTR + o, 0);
        W(mmSDMA0_GFX_IB_OFFSET + o, 0);
        uint64_t rp = g_wb_gpu + r->rptr_wb * 4;
        W(mmSDMA0_GFX_RB_RPTR_ADDR_HI + o, (uint32_t)(rp >> 32));
        W(mmSDMA0_GFX_RB_RPTR_ADDR_LO + o, (uint32_t)rp & 0xFFFFFFFC);
        rb = SETF(rb, SDMA0_GFX_RB_CNTL, RPTR_WRITEBACK_ENABLE, 1);
        W(mmSDMA0_GFX_RB_BASE + o, (uint32_t)(r->gpu >> 8));
        W(mmSDMA0_GFX_RB_BASE_HI + o, (uint32_t)(r->gpu >> 40));
        W(mmSDMA0_GFX_DOORBELL + o, SETF(R(mmSDMA0_GFX_DOORBELL + o), SDMA0_GFX_DOORBELL, ENABLE, 0));
        uint64_t wp = g_wb_gpu + (r->rptr_wb + 1) * 4;
        W(mmSDMA0_GFX_RB_WPTR_POLL_ADDR_LO + o, (uint32_t)wp);
        W(mmSDMA0_GFX_RB_WPTR_POLL_ADDR_HI + o, (uint32_t)(wp >> 32));
        W(mmSDMA0_GFX_RB_WPTR_POLL_CNTL + o, SETF(R(mmSDMA0_GFX_RB_WPTR_POLL_CNTL + o), SDMA0_GFX_RB_WPTR_POLL_CNTL, ENABLE, 0));
        W(mmSDMA0_GFX_RB_CNTL + o, SETF(rb, SDMA0_GFX_RB_CNTL, RB_ENABLE, 1));
        W(mmSDMA0_GFX_IB_CNTL + o, SETF(R(mmSDMA0_GFX_IB_CNTL + o), SDMA0_GFX_IB_CNTL, IB_ENABLE, 1));
    }
    dma_halt(0);
    dma_ctx_switch(1);
}

/* SDMA packets */
static void dma_wreg(ring_t* r, uint32_t reg, uint32_t v) {           /* (sdma_v3_0_ring_emit_wreg) */
    put(r, SDMA_HDR(SDMA_OP_SRBM_WRITE, 0) | SDMA_SRBM_BYTE_EN(0xf));
    put(r, reg);
    put(r, v);
}
static void dma_fence(ring_t* r, uint64_t a, uint64_t v, int wide) {  /* (sdma_v3_0_ring_emit_fence) */
    put(r, SDMA_HDR(SDMA_OP_FENCE, 0));
    put(r, (uint32_t)a);
    put(r, (uint32_t)(a >> 32));
    put(r, (uint32_t)v);
    if (wide) {
        a += 4;
        put(r, SDMA_HDR(SDMA_OP_FENCE, 0));
        put(r, (uint32_t)a);
        put(r, (uint32_t)(a >> 32));
        put(r, (uint32_t)(v >> 32));
    }
    put(r, SDMA_HDR(SDMA_OP_TRAP, 0));
    put(r, 0);
}
static void dma_write(volatile uint32_t* p, uint32_t* n, uint64_t a, uint32_t v) {   /* (a WRITE_LINEAR of one dword) */
    p[(*n)++] = SDMA_HDR(SDMA_OP_WRITE, 0);
    p[(*n)++] = (uint32_t)a;
    p[(*n)++] = (uint32_t)(a >> 32);
    p[(*n)++] = 1;
    p[(*n)++] = v;
}

/* ── the proofs (ring_test_ring, ring_test_ib) ───────────────────── */
static int wait_word(volatile uint32_t* p, uint32_t want, uint32_t ms, uint32_t* took_us) {
    uint32_t t0 = timer_ms();
    while (*p != want) {
        if (timer_ms() - t0 > ms) return -1;
        timer_sleep_ms(1);
    }
    *took_us = (timer_ms() - t0) * 1000u;
    return 0;
}
static uint32_t run_dma(int i, uint32_t vmid, const pol_ib_t* ib, uint32_t n, uint64_t uf, uint64_t ufv);
static uint32_t run_cp(uint32_t vmid, const pol_ib_t* ib, uint32_t n, uint64_t uf, uint64_t ufv);

static int test_cp(char* why, int cap) {
    /* the ring: a scratch register set */
    W(mmSCRATCH_REG0, 0xCAFEDEAD);
    put(&g_cp, PKT3(PACKET3_SET_UCONFIG_REG, 1));
    put(&g_cp, mmSCRATCH_REG0 - PACKET3_SET_UCONFIG_REG_START);
    put(&g_cp, 0xDEADBEEF);
    cp_commit();
    uint32_t t0 = timer_ms();
    while (R(mmSCRATCH_REG0) != 0xDEADBEEF) {
        if (timer_ms() - t0 > 100) { kstrlcpy(why, "the compute queue did not set its scratch register (the MEC does not run)", (size_t)cap); return -1; }
        timer_sleep_ms(1);
    }
    g_cp.ring_us = (timer_ms() - t0) * 1000u;
    /* an IB: a word written to memory, then the fence */
    g_cp.up = 1;
    volatile uint32_t* ibp = (volatile uint32_t*)(g_wb + 1024);   /* (the test IB page: right after the writeback page) */
    uint64_t dst = g_wb_gpu + WB_TEST * 4;
    g_wb[WB_TEST] = 0xCAFEDEAD;
    ibp[0] = PKT3(PACKET3_WRITE_DATA, 3);
    ibp[1] = WRITE_DATA_DST_SEL(5) | WR_CONFIRM;
    ibp[2] = (uint32_t)dst;
    ibp[3] = (uint32_t)(dst >> 32);
    ibp[4] = 0xDEADBEEF;
    pol_ib_t ib = { g_ib_gpu, 5, 0 };
    uint32_t seq = run_cp(0, &ib, 1, 0, 0);
    if (!seq || pol_ring_wait(POL_RING_COMPUTE, seq, 1000) != 0) { g_cp.up = 0; kstrlcpy(why, "the compute queue's IB fence never came", (size_t)cap); return -1; }
    g_cp.ib_us = 0;
    if (g_wb[WB_TEST] != 0xDEADBEEF) { g_cp.up = 0; kstrlcpy(why, "the compute queue's IB ran but its write did not land", (size_t)cap); return -1; }
    return 0;
}

static int test_dma(int i, char* why, int cap) {
    ring_t* r = &g_dma[i];
    uint64_t dst = g_wb_gpu + (WB_TEST + 1) * 4;
    g_wb[WB_TEST + 1] = 0xCAFEDEAD;
    uint32_t n = 0;
    volatile uint32_t tmp[8];
    dma_write(tmp, &n, dst, 0xDEADBEEF);
    for (uint32_t k = 0; k < n; k++) put(r, tmp[k]);
    dma_commit(i);
    if (wait_word(&g_wb[WB_TEST + 1], 0xDEADBEEF, 100, &r->ring_us) != 0) {
        ksnprintf(why, (size_t)cap, "SDMA %d did not write its test word (the engine does not run)", i);
        return -1;
    }
    r->up = 1;
    volatile uint32_t* ibp = (volatile uint32_t*)(g_wb + 1024 + 64 * (1 + i));
    g_wb[WB_TEST + 2] = 0xCAFEDEAD;
    n = 0;
    dma_write(ibp, &n, g_wb_gpu + (WB_TEST + 2) * 4, 0xDEADBEEF);
    while (n < 8) ibp[n++] = SDMA_HDR(SDMA_OP_NOP, 0);
    pol_ib_t ib = { g_ib_gpu + 256u * (1 + i), 8, 0 };
    uint32_t seq = run_dma(i, 0, &ib, 1, 0, 0);
    if (!seq || pol_ring_wait(POL_RING_SDMA0 + i, seq, 1000) != 0) { r->up = 0; ksnprintf(why, (size_t)cap, "SDMA %d's IB fence never came", i); return -1; }
    if (g_wb[WB_TEST + 2] != 0xDEADBEEF) { r->up = 0; ksnprintf(why, (size_t)cap, "SDMA %d's IB ran but its write did not land", i); return -1; }
    return 0;
}

/* ── bring-up ──────────────────────────────────────────────────────── */
int pol_rings_init(radeon_t* r, volatile uint32_t* doorbells, uint32_t doorbell_bytes, char* why, int cap) {
    if (g_cp.up || g_dma[0].up) { kstrlcpy(why, g_status, (size_t)cap); return 0; }
    g_r = r;
    g_db = doorbells;
    g_db_n = doorbell_bytes / 4;
    const pol_gfx_cfg_t* cf = pol_gfx_config();
    if (!cf) { kstrlcpy(why, "the graphics engine is not running", (size_t)cap); return -1; }
    ucode_t mec, dma[2];
    if (ucode(pol_fw_mec, pol_fw_mec_end, 8, &mec) || ucode(pol_fw_sdma0, pol_fw_sdma0_end, 3, &dma[0]) ||
        ucode(pol_fw_sdma1, pol_fw_sdma1_end, 3, &dma[1])) {
        kstrlcpy(why, "the MEC or SDMA firmware's header is not GFX 8's / SDMA 3's", (size_t)cap);
        return -1;
    }
    if (!g_mem) g_mem = kmalloc_aligned(NPAGES * 4096u, 4096);
    if (!g_mem) { kstrlcpy(why, "out of memory", (size_t)cap); return -1; }
    memset(g_mem, 0, NPAGES * 4096u);
    uint64_t phys[NPAGES];
    for (uint32_t i = 0; i < NPAGES; i++) phys[i] = (uint64_t)(uintptr_t)(g_mem + i * 4096u);
    uint64_t base = pol_gart_bind(GART_FIRST, phys, NPAGES);
    if (!base) { kstrlcpy(why, "the GART refused the rings' pages", (size_t)cap); return -1; }
    /* the pages: compute ring (4), MQD (1), EOP (1), SDMA 0 and 1's rings (4 + 4), writeback (1), test IBs (1) */
    g_cp = (ring_t){ 0, (volatile uint32_t*)g_mem, base, CP_RING_DW, 0, 0, 0, WB_CP_FENCE, WB_CP_RPTR, 0, 0 };
    g_mqd = (struct vi_mqd_allocation*)(g_mem + 4 * 4096u);
    g_mqd_gpu = base + 4 * 4096u;
    g_eop_gpu = base + 5 * 4096u;
    for (int i = 0; i < 2; i++)
        g_dma[i] = (ring_t){ 0, (volatile uint32_t*)(g_mem + (6u + 4u * (uint32_t)i) * 4096u), base + (6u + 4u * (uint32_t)i) * 4096u,
                             DMA_RING_DW, 0, 0, 0, WB_DMA_FENCE + 2u * (uint32_t)i, WB_DMA_RPTR + 2u * (uint32_t)i, 0, 0 };
    g_wb = (volatile uint32_t*)(g_mem + 14 * 4096u);
    g_wb_gpu = base + 14 * 4096u;
    g_ib_gpu = base + 15 * 4096u;
    g_fw_mec = (pol_fw_t){ mec.version, mec.feature };
    g_fw_dma[0] = (pol_fw_t){ dma[0].version, dma[0].feature };
    g_fw_dma[1] = (pol_fw_t){ dma[1].version, dma[1].feature };
    char cwhy[120] = "", dwhy[120] = "";
    /* the copy engines */
    dma_start(dma, cf->gb_addr_config);
    int dma_ok = test_dma(0, dwhy, sizeof(dwhy)) == 0 && test_dma(1, dwhy, sizeof(dwhy)) == 0;
    if (!dma_ok) { dma_halt(1); g_dma[0].up = g_dma[1].up = 0; }
    /* the compute queue (doorbells needed) */
    int cp_ok = 0;
#if !defined(POLARIS_MODEL) && !defined(AMDGPU_MODEL)   /* (the model tests: tools/tests/polaris_gfx.c) */
    if (!g_db) kstrlcpy(cwhy, "no doorbell BAR", sizeof(cwhy));
    else
#endif
    if (cp_start(&mec, cwhy, sizeof(cwhy)) == 0 && test_cp(cwhy, sizeof(cwhy)) == 0) cp_ok = 1;
    if (!cp_ok) { g_cp.up = 0; W(mmCP_MEC_CNTL, CP_MEC_CNTL__MEC_ME1_HALT_MASK | CP_MEC_CNTL__MEC_ME2_HALT_MASK); }
    if (cp_ok) ksnprintf(g_status, sizeof(g_status), "compute queue running (MEC %u, ring %u us)", mec.version, g_cp.ring_us);
    else ksnprintf(g_status, sizeof(g_status), "compute queue: %s", cwhy);
    int n = (int)strlen(g_status);
    if (dma_ok) ksnprintf(g_status + n, sizeof(g_status) - (size_t)n, "; SDMA 0 and 1 running (firmware %u, rings %u / %u us)",
                          dma[0].version, g_dma[0].ring_us, g_dma[1].ring_us);
    else ksnprintf(g_status + n, sizeof(g_status) - (size_t)n, "; SDMA: %s", dwhy);
    kstrlcpy(why, g_status, (size_t)cap);
    klog("radeon: Polaris %s\n", g_status);
    return cp_ok && dma_ok ? 0 : -1;
}

const char* pol_rings_status(void) { return g_status; }

/* ── jobs ──────────────────────────────────────────────────────────── */
static int ib_ok(const pol_ib_t* ib, uint32_t n, uint32_t align) {
    if (!n || n > POL_MAX_IBS) return 0;
    for (uint32_t i = 0; i < n; i++) if (!ib[i].ndw || ib[i].ndw > 0xFFFFF || (ib[i].va & (align - 1))) return 0;
    return 1;
}

/* amdgpu_ib_schedule on the compute queue */
static uint32_t run_cp(uint32_t vmid, const pol_ib_t* ib, uint32_t n, uint64_t uf, uint64_t ufv) {
    if (!g_cp.up || vmid > 15 || !ib_ok(ib, n, 4) || room(&g_cp, 64 + 4 * n + 256, 0) != 0) return 0;
    if (vmid) {                                                  /* (gfx_v8_0_ring_emit_vm_flush: no PFP sync) */
        uint64_t f = g_wb_gpu + WB_CP_FENCE * 4;                 /* (gfx_v8_0_ring_emit_pipeline_sync: the last job done) */
        cp_wait_reg(1u << 4 | WAIT_REG_MEM_FUNCTION(3) | WAIT_REG_MEM_ENGINE(0),
                    (uint32_t)f & 0xFFFFFFFCu, (uint32_t)(f >> 32), g_cp.seq, 0xFFFFFFFFu, 4);
        cp_wreg(mmVM_INVALIDATE_REQUEST_, 1u << vmid);
        cp_wait_reg(WAIT_REG_MEM_OPERATION(0) | WAIT_REG_MEM_FUNCTION(0) | WAIT_REG_MEM_ENGINE(0),
                    mmVM_INVALIDATE_REQUEST_, 0, 0, 0, 0x20);
    }
    /* gfx_v8_0_ring_emit_hdp_flush: ME 1, pipe 0's bit, the ME (compute has no PFP) waits */
    uint32_t mask = GPU_HDP_FLUSH_DONE__CP2_MASK << 0;
    cp_wait_reg(WAIT_REG_MEM_OPERATION(1) | WAIT_REG_MEM_FUNCTION(3) | WAIT_REG_MEM_ENGINE(0),
                mmGPU_HDP_FLUSH_REQ, mmGPU_HDP_FLUSH_DONE, mask, mask, 0x20);
    for (uint32_t i = 0; i < n; i++) {                           /* (gfx_v8_0_ring_emit_ib_compute) */
        put(&g_cp, PKT3(PACKET3_INDIRECT_BUFFER, 2));
        put(&g_cp, (uint32_t)ib[i].va & 0xFFFFFFFCu);
        put(&g_cp, (uint32_t)(ib[i].va >> 32) & 0xFFFF);
        put(&g_cp, INDIRECT_BUFFER_VALID | ib[i].ndw | (vmid << 24));
    }
    cp_wreg(mmHDP_DEBUG0, 1);                                     /* (vi_invalidate_hdp) */
    if (uf) cp_release_mem(uf, ufv, 1);
    cp_release_mem(g_wb_gpu + WB_CP_FENCE * 4, ++g_cp.seq, 0);
    cp_commit();
    return g_cp.seq;
}

/* amdgpu_ib_schedule on an SDMA engine */
static uint32_t run_dma(int i, uint32_t vmid, const pol_ib_t* ib, uint32_t n, uint64_t uf, uint64_t ufv) {
    ring_t* r = &g_dma[i];
    if (!r->up || vmid > 15 || !ib_ok(ib, n, 32) || room(r, 64 + 16 * n + 32, 1) != 0) return 0;
    if (vmid) {                                                  /* (sdma_v3_0_ring_emit_vm_flush) */
        uint64_t f = g_wb_gpu + r->fence_wb * 4;                 /* (sdma_v3_0_ring_emit_pipeline_sync: the last job done) */
        put(r, SDMA_HDR(SDMA_OP_POLL_REGMEM, 0) | SDMA_POLL_HDP_FLUSH(0) | SDMA_POLL_FUNC(3) | 1u << 31);
        put(r, (uint32_t)f & 0xFFFFFFFCu);
        put(r, (uint32_t)(f >> 32));
        put(r, r->seq);
        put(r, 0xFFFFFFFFu);
        put(r, SDMA_POLL_DW5(0xfff, 4));
        dma_wreg(r, mmVM_INVALIDATE_REQUEST_, 1u << vmid);
        put(r, SDMA_HDR(SDMA_OP_POLL_REGMEM, 0) | SDMA_POLL_HDP_FLUSH(0) | SDMA_POLL_FUNC(0));
        put(r, mmVM_INVALIDATE_REQUEST_ << 2);
        put(r, 0);
        put(r, 0);
        put(r, 0);
        put(r, SDMA_POLL_DW5(0xfff, 10));
    }
    /* sdma_v3_0_ring_emit_hdp_flush */
    uint32_t mask = i ? GPU_HDP_FLUSH_DONE__SDMA1_MASK : GPU_HDP_FLUSH_DONE__SDMA0_MASK;
    put(r, SDMA_HDR(SDMA_OP_POLL_REGMEM, 0) | SDMA_POLL_HDP_FLUSH(1) | SDMA_POLL_FUNC(3));
    put(r, mmGPU_HDP_FLUSH_DONE << 2);
    put(r, mmGPU_HDP_FLUSH_REQ << 2);
    put(r, mask);
    put(r, mask);
    put(r, SDMA_POLL_DW5(0xfff, 10));
    for (uint32_t k = 0; k < n; k++) {                           /* (sdma_v3_0_ring_emit_ib: it ends on an 8-dword boundary) */
        uint32_t pad = (10 - (r->wptr & 7)) % 8;
        for (uint32_t p = 0; p < pad; p++) put(r, p == 0 ? SDMA_HDR(SDMA_OP_NOP, 0) | SDMA_NOP_COUNT(pad - 1) : SDMA_HDR(SDMA_OP_NOP, 0));
        put(r, SDMA_HDR(SDMA_OP_INDIRECT, 0) | SDMA_INDIRECT_VMID(vmid));
        put(r, (uint32_t)ib[k].va & 0xffffffe0);
        put(r, (uint32_t)(ib[k].va >> 32));
        put(r, ib[k].ndw);
        put(r, 0);
        put(r, 0);
    }
    dma_wreg(r, mmHDP_DEBUG0, 1);                                 /* (vi_invalidate_hdp) */
    if (uf) dma_fence(r, uf, ufv, 1);
    dma_fence(r, g_wb_gpu + r->fence_wb * 4, ++r->seq, 0);
    dma_commit(i);
    return r->seq;
}

/* ── the rings, by number (POL_RING_*: the graphics ring is polaris_gfx.c's) ── */
static ring_t* other(int ring) {
    if (ring == POL_RING_COMPUTE) return &g_cp;
    if (ring == POL_RING_SDMA0 || ring == POL_RING_SDMA1) return &g_dma[ring - POL_RING_SDMA0];
    return NULL;
}
int pol_ring_ready(int ring) {
    if (ring == POL_RING_GFX) return pol_gfx_ready();
    ring_t* r = other(ring);
    return r && r->up;
}
uint32_t pol_ring_run(int ring, uint32_t vmid, uint64_t ctx, const pol_ib_t* ib, uint32_t n, uint64_t uf, uint64_t ufv) {
    if (ring == POL_RING_GFX) return pol_gfx_run(vmid, ctx, ib, n, uf, ufv);
    if (ring == POL_RING_COMPUTE) return run_cp(vmid, ib, n, uf, ufv);
    if (ring == POL_RING_SDMA0 || ring == POL_RING_SDMA1) return run_dma(ring - POL_RING_SDMA0, vmid, ib, n, uf, ufv);
    return 0;
}
int pol_ring_done(int ring, uint32_t seq) {
    if (ring == POL_RING_GFX) return pol_gfx_done(seq);
    ring_t* r = other(ring);
    return !seq || (r && r->up && done_seq(r, seq));
}
uint32_t pol_ring_last(int ring) {
    if (ring == POL_RING_GFX) return pol_gfx_last();
    ring_t* r = other(ring);
    return r ? r->seq : 0;
}
int pol_ring_wait(int ring, uint32_t seq, uint32_t ms) {
    if (ring == POL_RING_GFX) return pol_gfx_wait(seq, ms);
    ring_t* r = other(ring);
    if (!r || !seq) return -1;
    uint32_t t0 = timer_ms();
    while (!done_seq(r, seq)) {
        if (timer_ms() - t0 > ms) return -1;
        timer_sleep_ms(1);
    }
    return 0;
}
uint32_t pol_ring_full(int ring) {
    if (ring == POL_RING_GFX) return pol_gfx_ring_full();
    ring_t* r = other(ring);
    return r ? r->full : 0;
}
/* the other engines' firmware (0 MEC, 1 SDMA 0, 2 SDMA 1): 0, or -1 */
int pol_ring_fw(int which, pol_fw_t* f) {
    if (which == 0 && g_cp.up) { *f = g_fw_mec; return 0; }
    if ((which == 1 || which == 2) && g_dma[which - 1].up) { *f = g_fw_dma[which - 1]; return 0; }
    return -1;
}
