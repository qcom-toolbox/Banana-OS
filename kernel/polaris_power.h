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
    int mclk_switching;           /* the memory clock switched in vblank (stage 3) */
} pol_power_t;

#define POL_LEVEL_AUTO 0
#define POL_LEVEL_LOW  1
#define POL_LEVEL_HIGH 2

/* stage 2b: 0, or -1 (why); refresh / vblank_us: the screen's (0: not known) */
int  pol_power_start(radeon_t* r, uint32_t refresh, uint32_t vblank_us, char* why, int cap);
const pol_power_t* pol_power_state(void);
/* stage 3: the screen (its refresh, its vblank in us; mclk_switch: its watermarks made for the
 * lowest clocks too) - the memory clock switched in vblank when Linux would (1), else kept at
 * its top level (0); -1: power management not on */
int  pol_power_display(uint32_t refresh, uint32_t vblank_us, int mclk_switch);
int  pol_power_mclk_switch_ok(uint32_t vblank_us);
int  pol_power_set_limit(uint32_t watts, char* why, int cap);     /* 0: the board's */
int  pol_power_set_fan_target(uint32_t c, char* why, int cap);    /* 0: the video BIOS's */
int  pol_power_set_level(int level, char* why, int cap);          /* POL_LEVEL_* */
void pol_power_info(char* buf, int cap);      /* (lsgpu: what runs, the temperature, the clocks' levels now) */
#endif
