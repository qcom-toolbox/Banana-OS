/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POLARIS_PM_H
#define POLARIS_PM_H
/* Polaris (RX 400 / 500) power management - kernel/polaris_pm.c. Stage 1:
 * the video BIOS's PowerPlay table, the rails' voltage control and the
 * SMC's state, read and shown; nothing on the card changed. */
#include "radeon.h"

#define POL_PP_MAX_LEVELS 8                 /* (SMU74_MAX_LEVELS_GRAPHICS; memory: 4 on Polaris) */
#define POL_PP_MAX_VDD    16
typedef struct {
    int ok;
    uint8_t format, content, sclk_rev;
    uint32_t caps;                          /* ulPlatformCaps (ATOM_Tonga_PP_PLATFORM_CAP_*) */
    uint32_t nvdd;
    uint16_t vdd[POL_PP_MAX_VDD];           /* the VDDC lookup table: mV, or a leakage ID (0xff01 ...) */
    uint16_t vdd_cac[POL_PP_MAX_VDD][3];    /* its CAC low / mid / high voltages (mV) */
    uint16_t ulv_offset;                    /* ULV: mV below the lowest level (0: none) */
    uint32_t nsclk, nmclk, npcie;
    struct { uint32_t clk, offset; uint16_t vddc; uint8_t vdd_ind, enabled, cks_voffset; } sclk[POL_PP_MAX_LEVELS];   /* clk, offset (Polaris's records): 10 kHz; enabled, cks_voffset: the clock stretcher */
    struct { uint32_t clk; uint16_t vddc, vddci, mvdd; uint8_t vdd_ind; } mclk[POL_PP_MAX_LEVELS];
    struct { uint8_t gen, lanes; uint32_t sclk; } pcie[POL_PP_MAX_LEVELS + 1];   /* gen: 0 = gen 1 */
    uint32_t limit_sclk, limit_mclk, od_sclk, od_mclk;     /* 10 kHz */
    uint16_t limit_vddc, limit_vddci, power_control_limit;
    int have_power_tune;
    uint16_t tdp, tdc, max_power, tjmax, shutdown_temp, hotspot_limit;   /* W, A, W, C, C, C */
    uint16_t tune_set, cks_amount;          /* the power tune defaults' set (1 ...), the clock stretch amount */
    uint16_t low_leakage, high_leakage;     /* usLowCACLeakage, usHighCACLeakage */
    int have_thermal, no_fan;
    uint8_t thermal_type, tach_pulses;      /* (tach_pulses: per revolution) */
    uint32_t fan_min_rpm, fan_max_rpm;
    int have_fan;
    struct { uint16_t t_min, t_med, t_high, t_max, pwm_min, pwm_med, pwm_high, pwm_max, rpm_max, gain_edge, gain_hotspot, sensitivity;
             uint32_t acoustic_mhz; uint8_t target_temp, mode, rev, t_hyst, min_pwm; } fan;   /* 0.01 C, 0.01 %; gains: Fiji's table */
    uint8_t vmode[4];                       /* VDDC, VDDCI, MVDDC, MVDDQ: VOLTAGE_OBJ_* (0xFF: none) */
    int smc_ram_running, smc_protected, smc_hard_key;
} pol_pp_t;

/* the PowerPlay table read (0: why says what), or -1 (why) */
int  pol_pm_init(radeon_t* r, char* why, int cap);
const pol_pp_t* pol_pm_table(void);         /* NULL until read */
void pol_pm_info(char* buf, int cap);       /* (lsgpu) */
#endif
