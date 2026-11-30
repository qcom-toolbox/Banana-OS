/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POLARIS_GFX_H
#define POLARIS_GFX_H
/* Polaris (RX 400 / 500): the graphics engine (GFX 8) brought up and proved
 * to run commands - kernel/polaris_gfx.c, after Linux 4.19's gfx_v8_0.c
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
int      pol_gfx_wait(uint32_t seq, uint32_t ms);
/* the microcode's licence (firmware/amd/LICENSE.amdgpu) */
const char* pol_fw_notice(uint32_t* len);

/* the firmware images (firmware/amd/polaris10_*.bin, linux-firmware's amdgpu/) */
extern const uint8_t pol_fw_pfp[], pol_fw_pfp_end[], pol_fw_me[], pol_fw_me_end[];
extern const uint8_t pol_fw_ce[], pol_fw_ce_end[], pol_fw_rlc[], pol_fw_rlc_end[];

#endif
