/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POLARIS_GFX_H
#define POLARIS_GFX_H
/* Polaris (RX 400 / 500): the graphics engine (GFX 8) brought up and proved
 * to run commands - gpu/polaris_gfx.c, after Linux 4.19's gfx_v8_0.c
 * (the direct firmware loading amdgpu offered then: fw_load_type=0).
 * GPU.md, section 9, step 3. Needs the GART (polaris_gmc.h) first. */
#include "radeon.h"

/* the RLC and the command processor's microcode loaded, the gfx ring started
 * (system memory, through the GART), then three proofs: a scratch register set
 * from the ring, a fence written back, an indirect buffer fetched and run.
 * 0 (why: what ran), or -1 (why: the step that failed - the engine halted again) */
int  pol_gfx_init(radeon_t* r, char* why, int cap);
int  pol_gfx_ready(void);
const char* pol_gfx_status(void);
/* a job: ndw dwords at ib_va run in VM context vmid (0 the GART, 1-15 an app's);
 * its fence (0: not up) - and the wait for one (0, or -1 after ms) */
uint32_t pol_gfx_submit(uint32_t vmid, uint64_t ib_va, uint32_t ndw);
/* an app's job (step 5): up to POL_MAX_IBS IBs in context vmid; ctx tells
 * apps' contexts apart (a switch flushes and reloads the state, preambles run
 * only then); user_fence, a GPU address in context 0 (0: none), gets uf_value
 * (64-bit) when it is done. Its fence, 0 (not up, a bad IB, the ring stuck) */
#define POL_MAX_IBS 4
typedef struct { uint64_t va; uint32_t ndw; uint32_t preamble; } pol_ib_t;   /* (preamble 1, or 2: its context's first) */
uint32_t pol_gfx_run(uint32_t vmid, uint64_t ctx, const pol_ib_t* ib, uint32_t n, uint64_t user_fence, uint64_t uf_value);
/* bytes of video memory from MC address mc set to value by the GPU: its fence, 0 */
uint32_t pol_gfx_fill(uint64_t mc, uint64_t bytes, uint32_t value);
uint32_t pol_gfx_ring_full(void);              /* (times the ring had no room for 2 s) */
int      pol_gfx_wait(uint32_t seq, uint32_t ms);
int      pol_gfx_done(uint32_t seq);           /* 1 once fence seq is written back */
uint32_t pol_gfx_last(void);                   /* the last fence handed out */

/* what gpu_setup set up for drawing (Linux's adev->gfx.config and cu_info):
 * NULL until the engine is up */
typedef struct {
    uint32_t num_se, sh_per_se, cu_per_sh, rb_per_se, tile_pipes, tcc;
    uint32_t gb_addr_config, mc_arb_ramcfg;
    uint32_t tile_mode[32], macrotile_mode[16];
    uint32_t rb_mask, num_rbs;                           /* the render backends working */
    uint32_t rb_disable[4][2], user_rb_disable[4][2], raster[4][2], raster_1[4][2];
    uint32_t cu_bitmap[4][4], ao_bitmap[4][4], cu_active, ao_mask;
} pol_gfx_cfg_t;
const pol_gfx_cfg_t* pol_gfx_config(void);
/* the microcode's versions (0 ME, 1 PFP, 2 CE, 3 RLC): 0, or -1 */
typedef struct { uint32_t version, feature; } pol_fw_t;
int pol_gfx_fw(int which, pol_fw_t* f);
uint64_t pol_gfx_clock(void);                  /* the GPU's clock counter (timestamps) */
/* a register an app may read (Linux's vi_read_register; se / sh 0xFFFFFFFF:
 * any): 0, or -1 (not one of them) */
int pol_gfx_read_reg(uint32_t reg, uint32_t se, uint32_t sh, uint32_t* v);

/* the other engines (gpu/polaris_rings.c, GPU.md section 9): a compute
 * queue on the MEC and the two SDMA engines, started after the graphics
 * ring (doorbells: BAR 2, the compute queue's write pointer). 0 (why: what
 * runs), or -1 (why: what failed - what does run stays up) */
enum { POL_RING_GFX, POL_RING_COMPUTE, POL_RING_SDMA0, POL_RING_SDMA1, POL_RINGS };
int  pol_rings_init(radeon_t* r, volatile uint32_t* doorbells, uint32_t doorbell_bytes, char* why, int cap);
const char* pol_rings_status(void);
/* any ring by number (POL_RING_GFX: pol_gfx_run's, ctx only there): a job's
 * fence, 0 (not up, a bad IB - SDMA's 32-byte aligned -, the ring stuck) */
int      pol_ring_ready(int ring);
uint32_t pol_ring_run(int ring, uint32_t vmid, uint64_t ctx, const pol_ib_t* ib, uint32_t n, uint64_t user_fence, uint64_t uf_value);
int      pol_ring_done(int ring, uint32_t seq);
uint32_t pol_ring_last(int ring);
int      pol_ring_wait(int ring, uint32_t seq, uint32_t ms);
uint32_t pol_ring_full(int ring);
int      pol_ring_fw(int which, pol_fw_t* f);  /* (0 MEC, 1 SDMA 0, 2 SDMA 1) */

/* the microcode's licence (firmware/amd/LICENSE.amdgpu) */
const char* pol_fw_notice(uint32_t* len);

/* the firmware images (firmware/amd/polaris10_*.bin, linux-firmware's amdgpu/) */
extern const uint8_t pol_fw_pfp[], pol_fw_pfp_end[], pol_fw_me[], pol_fw_me_end[];
extern const uint8_t pol_fw_ce[], pol_fw_ce_end[], pol_fw_rlc[], pol_fw_rlc_end[];
extern const uint8_t pol_fw_mec[], pol_fw_mec_end[], pol_fw_sdma0[], pol_fw_sdma0_end[], pol_fw_sdma1[], pol_fw_sdma1_end[];

#endif
