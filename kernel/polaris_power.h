/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POLARIS_POWER_H
#define POLARIS_POWER_H
/* Polaris (RX 400 / 500) power management, stage 2b - kernel/polaris_power.c:
 * the SMC's firmware loaded, stage 2a's DPM table uploaded with what needs
 * the card, DPM and the fan's control started. Only on `gpu radeon power on`. */
#include "radeon.h"

typedef struct {
    int on;                       /* DPM running */
    int avfs, didt, fan_smc;      /* AVFS on, DIDT on, the fan under the SMC (0: the BIOS's, or none) */
    int fuzzy_fan;
    uint32_t sclk_mask, mclk_mask;
    uint32_t msgs, failed_msgs;   /* messages sent, and the ones the SMC refused (not stopping) */
    uint16_t last_failed;
} pol_power_t;

/* stage 2b: 0, or -1 (why); refresh / vblank_us: the screen's (0: not known) */
int  pol_power_start(radeon_t* r, uint32_t refresh, uint32_t vblank_us, char* why, int cap);
const pol_power_t* pol_power_state(void);
void pol_power_info(char* buf, int cap);      /* (lsgpu: what runs, the temperature, the clocks' levels now) */
#endif
