/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POLARIS_SMC_H
#define POLARIS_SMC_H
/* Polaris (RX 400 / 500): the SMC - kernel/polaris_smc.c. Its RAM and
 * registers, its messages, its firmware loaded and started (power
 * management stage 2b; kernel/polaris_power.c drives it). */
#include "radeon.h"

#define POL_SMC_RAM_END 0x40000u

typedef struct {
    int loaded;                              /* firmware loaded here (0: it was running already) */
    int protected_mode, hard_key, kicker;    /* SMU_FIRMWARE's mode, its key; the kicker image */
    const char* file;                        /* the image loaded (firmware/amd/...) */
    uint32_t version;                        /* the firmware header's */
    uint32_t soft_regs, dpm_table, fan_table, arb_table, pm_fuses, avfs_mean_n_sigma, avfs_sclk_offset;
} pol_smc_t;

void     pol_smc_bind(radeon_t* r);
uint32_t pol_smc_rd(uint32_t ix);                         /* an indirect SMC register */
void     pol_smc_wr(uint32_t ix, uint32_t v);
void     pol_smc_field(uint32_t ix, uint32_t mask, uint32_t v);   /* (v already shifted into place) */
int      pol_smc_ram_rd(uint32_t addr, uint32_t* v);      /* 0, or -1: not aligned / past the RAM */
int      pol_smc_ram_wr(uint32_t addr, uint32_t v);
int      pol_smc_copy(uint32_t addr, const void* src, uint32_t n);   /* bytes, the first the dword's most significant */
int      pol_smc_running(void);                           /* smu7_is_smc_ram_running */
/* a message (and its argument): 0, or what SMC_RESP_0 said (0xFE: not supported), -1: no answer */
int      pol_smc_msg(uint16_t msg);
int      pol_smc_msg_arg(uint16_t msg, uint32_t arg);
int      pol_smc_query(uint16_t msg, int with_arg, uint32_t arg, uint32_t* out);   /* the same; *out: SMC_MSG_ARG_0 after (its answer) */
uint32_t pol_smc_msgs(void);                              /* sent so far */
/* the firmware: loaded and started if the SMC is not running from its RAM
 * (polaris10_start_smu), its header read (_process_firmware_header) */
int      pol_smc_start(int kicker, pol_smc_t* s, char* why, int cap);
int      pol_smc_wait(uint32_t ix, uint32_t mask, uint32_t want, int unequal);   /* 0 once (ix & mask) == want (or !=), -1 after 200 ms */
#endif
