/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POLARIS_DPM_H
#define POLARIS_DPM_H
/* Polaris (RX 400 / 500) power management, stage 2a - kernel/polaris_dpm.c:
 * the SMC's DPM table (SMU74_Discrete_DpmTable) built in memory from the
 * PowerPlay table (kernel/polaris_pm.c) and the video BIOS, the way Linux
 * 4.19's powerplay builds it. Nothing is sent to the SMC yet (stage 2b). */
#include "radeon.h"

#define POL_VC_NONE  0                      /* how a rail's voltage is set (SMU7_VOLTAGE_CONTROL_*) */
#define POL_VC_GPIO  1
#define POL_VC_SVID2 2

typedef struct {
    int ok;
    uint8_t rev;                            /* the PCI revision */
    int kicker;                             /* a "kicker" part (another SMC firmware, its own VDDC phases) */
    uint8_t vddc_ctl, vddci_ctl, mvdd_ctl;  /* POL_VC_* */
    uint8_t phase_shed;
    uint32_t nleak;                         /* leakage IDs worked out by EVV */
    uint16_t leak_id[8], leak_mv[8];
    uint32_t boot_sclk, boot_mclk;          /* 10 kHz */
    uint16_t boot_vddc, boot_vddci, boot_mvdd;
    uint32_t nsclk, nmclk, nlink;           /* the DPM levels (nlink: the PCIe ones, the boot one past them) */
    uint32_t sclk[8], mclk[8];              /* 10 kHz */
    uint16_t sclk_mv[8], mclk_mv[8];        /* their VDDC */
    struct { uint8_t gen, lanes; } link[9]; /* gen: 0 = gen 1 */
    uint32_t pll_bios;                      /* engine PLL settings the BIOS worked out (the rest: Linux's own sums) */
    int range_bios;                         /* the PLL ranges: the BIOS's SMU_Info (else Linux's table) */
    uint32_t xclk;                          /* the reference clock, 10 kHz */
    int gddr5, ulv;
    uint8_t graphics_boot, memory_boot;
} pol_dpm_t;

struct SMU74_Discrete_DpmTable;

/* the table built (0), or -1 (why); stage 1's table must have been read */
int  pol_dpm_build(radeon_t* r, char* why, int cap);
const pol_dpm_t* pol_dpm_state(void);                          /* NULL until built */
const struct SMU74_Discrete_DpmTable* pol_dpm_table(void);     /* the SMC's byte order (big-endian); NULL until built */
void pol_dpm_info(char* buf, int cap);                         /* (lsgpu) */
#endif
