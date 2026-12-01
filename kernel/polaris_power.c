/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Polaris (RX 400 / 500) power management, stage 2b (GPU.md section 9,
 * item 8): DPM started - the engine, memory and PCIe link moved between the
 * levels stage 2a's table holds by the SMC, its fan control and its thermal
 * limits with it. Only on `gpu radeon power on` (off by default: once the
 * SMC's firmware is loaded, the fan and the temperature limits are what
 * this hands it). After Linux 4.19's powerplay (MIT): polaris10_smumgr.c's
 * polaris10_start_smu (polaris_smc.c), _init_smc_table's parts that need the
 * card, smu7_hwmgr.c's smu7_enable_dpm_tasks, smu7_powertune.c's DIDT and
 * power containment, smu7_thermal.c's thermal controller and fan, then its
 * first power state:
 *   - the SMC's firmware loaded and started; AVFS's placeholder levels;
 *   - voltage control, the static screen and display gap settings, the
 *     frequency change voting clients, the memory arbiter moved to its F1
 *     timing set (the BIOS writes the levels' timings into F0);
 *   - the table: the memory's timings for each engine / memory level pair
 *     (the BIOS's DynamicMemorySettings, read back from the arbiter), the
 *     clock stretcher (the chip's ring oscillator from its fuses), AVFS's
 *     parameters (ASIC_ProfilingInfo), uploaded with stage 2a's; the PM
 *     fuses (load line, TDC, the fuzzy fan's step, the leakage);
 *   - the messages: VRHot, no display yet, the SMC's voltage controller,
 *     ULV, deep sleep, DIDT (the shader, depth, texture blocks' current ramp
 *     limits, Linux's register tables), DPM for the engine, memory and PCIe,
 *     CAC, the TDC and package power limits, the TDP target, thermal
 *     throttling;
 *   - the thermal controller: its alert range up to the shutdown
 *     temperature, AVFS on, the fan table and the SMC's fan control (fuzzy,
 *     with the PowerPlay table's fan curve);
 *   - the display gap from the screen's timing, the SMC told a display is
 *     on, and the levels it may use: every engine level, the memory's top
 *     one only until stage 3 says more (pol_power_display).
 * Stage 3 (smu7_hwmgr.c's display configuration and state adjustment, the
 * hwmon controls): the memory clock switched in the screen's vblank when
 * Linux would - one screen, a mode set here (its watermarks then made for
 * the lowest clocks too: polaris_kms.c), a vblank of at least 190 us (GDDR5;
 * 150 otherwise) - else kept at its top level; the package power limit
 * (up to the board's, as Linux), the fan's target temperature (down from
 * the table's only), the levels forced low or high (Linux's
 * power_dpm_force_performance_level), and the SMC's sensors in lsgpu: the
 * clocks, the load, the power drawn, VDDC.
 * If the SMC stops answering after its firmware was loaded, the fan is set
 * to its full speed (the BIOS's control is gone by then). Not done (Linux's
 * defaults leave them off or this driver has no use for them): the UVD /
 * VCE / ACP / SAMU levels, the ACPI PCIe performance request, RLC safe mode
 * around DIDT (Linux enters it only with clock gating, which this driver
 * does not turn on). */
#include "polaris_power.h"
#include "polaris_pm.h"
#include "polaris_dpm.h"
#include "polaris_smc.h"
#include "kstring.h"
#include "timer.h"
#include "../third_party/radeon/atom-types.h"
#include "../third_party/amdgpu/atombios.h"
#include "../third_party/amdgpu/smu74_discrete.h"
#include "../third_party/amdgpu/smu7_ppsmc.h"
#include "../third_party/amdgpu/gfx_8_0_d.h"
#include "../third_party/amdgpu/gfx_8_0_sh_mask.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"   /* (the tables end with { 0xFFFFFFFF }) */
#include "../third_party/amdgpu/polaris10_didt.h"
#pragma GCC diagnostic pop
#ifndef offsetof
#define offsetof(t, m) __builtin_offsetof(t, m)
#endif

/* registers (smu_7_1_3_d.h / _sh_mask.h, gmc_8_1, bif_5_0) */
#define ixSMU_EFUSE_0              0xc0100000u
#define ixGENERAL_PWRMGT           0xc0200000u
#define   GLOBAL_PWRMGT_EN         0x1u
#define   THERMAL_PROTECTION_DIS   0x4u
#define   VOLT_PWRMGT_EN           0x400u
#define ixSCLK_PWRMGT_CNTL         0xc0200008u
#define   SCLK_PWRMGT_OFF          0x1u
#define   RESET_BUSY_CNT           0x10u
#define   RESET_SCLK_CNT           0x20u
#define   DYNAMIC_PM_EN            0x200000u
#define ixTARGET_AND_CURRENT_PROFILE_INDEX 0xc0200014u
#define ixCG_STATIC_SCREEN_PARAMETER 0xc0200044u
#define ixCG_DISPLAY_GAP_CNTL      0xc0200060u
#define ixCG_ULV_PARAMETER         0xc020015cu
#define ixCG_FREQ_TRAN_VOTING_0    0xc02001a8u
#define ixCG_DISPLAY_GAP_CNTL2     0xc0200230u
#define ixPWR_CKS_CNTL             0xc0200350u
#define ixCG_THERMAL_CTRL          0xc0300004u
#define ixCG_THERMAL_STATUS        0xc0300008u
#define ixCG_THERMAL_INT           0xc030000cu
#define ixCG_MULT_THERMAL_CTRL     0xc0300010u
#define ixCG_MULT_THERMAL_STATUS   0xc0300014u
#define ixCG_FDO_CTRL0             0xc0300064u
#define ixSMU_PM_STATUS_94         0x3ff78u
#define ixPWR_SVI2_STATUS          0xC0200294u
#define ixCG_FDO_CTRL1             0xc0300068u
#define ixCG_FDO_CTRL2             0xc030006cu
#define ixCG_TACH_CTRL             0xc0300070u
#define ixLCAC_MC0_CNTL            0xc0400130u
#define ixLCAC_MC1_CNTL            0xc040013cu
#define ixLCAC_CPL_CNTL            0xc0400160u
#define mmMC_CG_CONFIG             (0x96fu * 4)
#define mmMC_ARB_CG                (0x9fau * 4)
#define mmMC_ARB_DRAM_TIMING       (0x9ddu * 4)
#define mmMC_ARB_DRAM_TIMING2      (0x9deu * 4)
#define mmMC_ARB_DRAM_TIMING_1     (0x9fcu * 4)
#define mmMC_ARB_DRAM_TIMING2_1    (0x9ffu * 4)
#define mmMC_ARB_BURST_TIME        (0xa02u * 4)
#define mmMC_SEQ_CNTL_3            (0xd80u * 4)
#define mmPCIE_INDEX               (0xeu * 4)
#define mmPCIE_DATA                (0xfu * 4)
#define ixSWRST_COMMAND_1          0x1400103u
#define mmDIDT_IND_INDEX_B         (mmDIDT_IND_INDEX * 4)
#define mmDIDT_IND_DATA_B          (mmDIDT_IND_DATA * 4)
#define mmGC_CAC_IND_INDEX_B       (0x129au * 4)
#define mmGC_CAC_IND_DATA_B        (0x129bu * 4)
#define mmGRBM_GFX_INDEX_B         (mmGRBM_GFX_INDEX * 4)
#define MC_CG_ARB_FREQ_F0          0x0a
#define MC_CG_ARB_FREQ_F1          0x0b
/* Linux's defaults (smu7_dyn_defaults.h, hwmgr.h, smu7_thermal.h) */
#define STATIC_SCREEN_THRESHOLD    0x00C8u
#define STATIC_SCREEN_UNIT         0u
#define CG_ULV_PARAMETER_DFLT      0x00040035u
#define DISPLAY_GAP_VBLANK_OR_WM   0u
#define DISPLAY_GAP_VBLANK         1u
#define DISPLAY_GAP_IGNORE         3u
#define DPM_EVENT_SRC_DIGITAL      2u
#define FDO_PWM_MODE_STATIC        1u
#define THERMAL_HIGH_ALERT         0x1u
#define THERMAL_LOW_ALERT          0x2u
#define DEFAULT_FAN_SENSITIVITY    4836u
#define FAN_CYCLE_DELAY            100000u
static const uint32_t VOTING[8] = { 0x3FFFC102, 0x000400, 0xC00080, 0xC00200, 0xC01680, 0xC00033, 0xC00033, 0x3FFFC000 };

/* polaris10_setup_graphics_level_structure's placeholder levels (AVFS: overwritten by the real table) */
static const SMU74_Discrete_GraphicsLevel AVFS_LEVELS[8] = {
	{ 0x100ea446, 0x00, 0x03, 0x3200, 0, 0, 0, 0, 0, 0, 0x01, 0x01, 0x0a, 0x00, 0x00, 0x00, { 0x30750000, 0x3000, 0, 0x2600, 0, 0, 0x0004, 0x8f02, 0xffff, 0x2f00, 0x300e, 0x2700 } },
	{ 0x400ea446, 0x01, 0x04, 0x3200, 0, 0, 0, 0, 0, 0, 0x01, 0x01, 0x0a, 0x00, 0x00, 0x00, { 0x409c0000, 0x2000, 0, 0x1e00, 1, 1, 0x0004, 0x8300, 0xffff, 0x1f00, 0xcb5e, 0x1a00 } },
	{ 0x740ea446, 0x01, 0x00, 0x3200, 0, 0, 0, 0, 0, 0, 0x01, 0x01, 0x0a, 0x00, 0x00, 0x00, { 0x50c30000, 0x2800, 0, 0x2000, 1, 1, 0x0004, 0x0c02, 0xffff, 0x2700, 0x6433, 0x2100 } },
	{ 0xa40ea446, 0x01, 0x00, 0x3200, 0, 0, 0, 0, 0, 0, 0x01, 0x01, 0x0a, 0x00, 0x00, 0x00, { 0x60ea0000, 0x3000, 0, 0x2600, 1, 1, 0x0004, 0x8f02, 0xffff, 0x2f00, 0x300e, 0x2700 } },
	{ 0xd80ea446, 0x01, 0x00, 0x3200, 0, 0, 0, 0, 0, 0, 0x01, 0x01, 0x0a, 0x00, 0x00, 0x00, { 0x70110100, 0x3800, 0, 0x2c00, 1, 1, 0x0004, 0x1203, 0xffff, 0x3600, 0xc9e2, 0x2e00 } },
	{ 0x3c0fa446, 0x01, 0x00, 0x3200, 0, 0, 0, 0, 0, 0, 0x01, 0x01, 0x0a, 0x00, 0x00, 0x00, { 0x80380100, 0x2000, 0, 0x1e00, 2, 1, 0x0004, 0x8300, 0xffff, 0x1f00, 0xcb5e, 0x1a00 } },
	{ 0x6c0fa446, 0x01, 0x00, 0x3200, 0, 0, 0, 0, 0, 0, 0x01, 0x01, 0x0a, 0x00, 0x00, 0x00, { 0x905f0100, 0x2400, 0, 0x1e00, 2, 1, 0x0004, 0x8901, 0xffff, 0x2300, 0x314c, 0x1d00 } },
	{ 0xa00fa446, 0x01, 0x00, 0x3200, 0, 0, 0, 0, 0, 0, 0x01, 0x01, 0x0a, 0x00, 0x00, 0x00, { 0xa0860100, 0x2800, 0, 0x2000, 2, 1, 0x0004, 0x0c02, 0xffff, 0x2700, 0x6433, 0x2100 } }
};
static const SMU74_Discrete_MemoryLevel AVFS_MEMORY = {
	0x100ea446, 0, 0x30750000, 0x01, 0x01, 0x01, 0x00, 0x00, 0x64, 0x00, 0x00, 0x1f00, 0x00, 0x00 };

static radeon_t* g_r;
static pol_power_t g_s;
static pol_smc_t g_smc;
static SMU74_Discrete_DpmTable g_t;
static uint32_t g_vdroop;
static uint32_t g_hz, g_vblank, g_limit, g_fan_target;   /* (the screen; the limits set: 0 the table's) */
static int g_switch, g_level;                             /* (the memory clock switched in vblank; POL_LEVEL_*) */
static char g_why[160] = "off (gpu radeon power on)";

static uint16_t be16(uint32_t v) { return (uint16_t)((v & 0xff) << 8 | (v >> 8 & 0xff)); }
static uint32_t be32(uint32_t v) { return (v & 0xff) << 24 | (v & 0xff00) << 8 | (v >> 8 & 0xff00) | v >> 24; }
static uint32_t R(uint32_t reg) { return rad_rd(g_r, reg); }
static void W(uint32_t reg, uint32_t v) { rad_wr(g_r, reg, v); }
static void udelay(uint32_t us) {
    uint64_t end = timer_counter() + (uint64_t)us * 1000u;
    while (timer_counter() < end) __asm__ volatile("pause");
}

/* a message: its answer counted; -1 only if the SMC did not answer at all */
static int msg(uint16_t m) {
    g_s.msgs++;
    int r = pol_smc_msg(m);
    if (r > 0) { g_s.failed_msgs++; g_s.last_failed = m; }
    return r < 0 ? -1 : 0;
}
static int msg_arg(uint16_t m, uint32_t a) {
    g_s.msgs++;
    int r = pol_smc_msg_arg(m, a);
    if (r > 0) { g_s.failed_msgs++; g_s.last_failed = m; }
    return r < 0 ? -1 : 0;
}

/* the fan at full speed, static (smu7_fan_ctrl_set_fan_speed_percent(100)): for when the SMC is lost */
static void fan_safe(const pol_pp_t* p) {
    if (!p || p->no_fan) return;
    uint32_t duty100 = pol_smc_rd(ixCG_FDO_CTRL1) & 0xff;
    if (!duty100) return;
    pol_smc_field(ixCG_FDO_CTRL0, 0xff, duty100);
    pol_smc_field(ixCG_FDO_CTRL2, 0xff, 0);                          /* (TMIN) */
    pol_smc_field(ixCG_FDO_CTRL2, 0x3800, FDO_PWM_MODE_STATIC << 11);
}

static int fail(const pol_pp_t* p, int smc_up, char* why, int cap, const char* m) {
    if (smc_up) fan_safe(p);
    ksnprintf(g_why, sizeof(g_why), "failed: %s%s", m, smc_up ? " (the fan set to full speed; restart to give it back to the BIOS)" : "");
    kstrlcpy(why, g_why, (size_t)cap);
    return -1;
}

/* smu7_copy_and_switch_arb_sets(F0, F1) */
static void arb_f0_to_f1(void) {
    uint32_t t = R(mmMC_ARB_DRAM_TIMING), t2 = R(mmMC_ARB_DRAM_TIMING2);
    uint32_t burst = R(mmMC_ARB_BURST_TIME);
    W(mmMC_ARB_DRAM_TIMING_1, t);
    W(mmMC_ARB_DRAM_TIMING2_1, t2);
    W(mmMC_ARB_BURST_TIME, (burst & ~0x3e0u) | (burst & 0x1fu) << 5);
    W(mmMC_CG_CONFIG, R(mmMC_CG_CONFIG) | 0xF);
    W(mmMC_ARB_CG, (R(mmMC_ARB_CG) & ~0xffu) | MC_CG_ARB_FREQ_F1);
}

/* polaris10_program_memory_timing_parameters: the BIOS sets the arbiter's F0 timings for each pair, read back */
static int mem_timings(const pol_dpm_t* d) {
    static SMU74_Discrete_MCArbDramTimingTable arb;
    memset(&arb, 0, sizeof(arb));
    for (uint32_t i = 0; i < d->nsclk && i < SMU__NUM_SCLK_DPM_STATE; i++)
        for (uint32_t j = 0; j < d->nmclk && j < SMU__NUM_MCLK_DPM_LEVELS; j++) {
            uint32_t p[8] = { 0 };   /* (SET_ENGINE_CLOCK_PS_ALLOCATION: the engine clock with COMPUTE_ENGINE_PLL_PARAM, the memory clock) */
            p[0] = (d->sclk[i] & SET_CLOCK_FREQ_MASK) | (uint32_t)COMPUTE_ENGINE_PLL_PARAM << 24;
            p[1] = d->mclk[j] & SET_CLOCK_FREQ_MASK;
            if (rad_atom_exec(g_r, GetIndexIntoMasterTable(COMMAND, DynamicMemorySettings), p, sizeof(p)) != 0) return -1;
            arb.entries[i][j].McArbDramTiming = be32(R(mmMC_ARB_DRAM_TIMING));
            arb.entries[i][j].McArbDramTiming2 = be32(R(mmMC_ARB_DRAM_TIMING2));
            arb.entries[i][j].McArbBurstTime = (uint8_t)(R(mmMC_ARB_BURST_TIME) & 0x1f);
            /* atomctrl_set_ac_timing_ai (DYNAMICE_MC_DPM_SETTINGS_PARAMETER: ADJUST_MC_SETTING_PARAM, the level) */
            uint32_t q[8] = { 0 };
            q[0] = (d->mclk[j] & SET_CLOCK_FREQ_MASK) | (uint32_t)ADJUST_MC_SETTING_PARAM << 24;
            q[1] = j;
            if (rad_atom_exec(g_r, GetIndexIntoMasterTable(COMMAND, DynamicMemorySettings), q, sizeof(q)) != 0) return -1;
        }
    return pol_smc_copy(g_smc.arb_table, &arb, sizeof(arb));
}

/* polaris10_populate_clock_stretcher_data_table (Polaris 10's sums) */
static int clock_stretcher(const pol_pp_t* p) {
    uint32_t efuse = (pol_smc_rd(ixSMU_EFUSE_0 + 67 * 4) & 0xFF000000u) >> 24;
    uint32_t ro = efuse * (2300 - 1000) / 255 + 1000;            /* (the ring oscillator: 1660 MHz on, a fast part) */
    uint8_t off = 0;
    for (uint32_t i = 0; i < p->nsclk && i < 8; i++) {
        uint32_t mhz = p->sclk[i].clk / 100;
        g_t.Sclk_CKS_masterEn0_7 |= (uint8_t)(p->sclk[i].enabled << i);
        uint32_t without = (2753594000U + mhz * 136418 - (ro - 70) * 1000000) / (2424180 - mhz * 1132925 / 1000);
        uint32_t with = (2797202000U + mhz * 3232 - (ro - 65) * 1000000) / (2522480 - mhz * 115764 / 100);
        if (without >= with) off = (uint8_t)(((without - with + p->sclk[i].cks_voffset) * 100 + 624) / 625);
        g_t.Sclk_voltageOffset[i] = off;                          /* (kept from the level before when not, as Linux) */
    }
    g_t.LdoRefSel = 6;
    if (p->cks_amount == 0 || p->cks_amount > 5) return -1;
    pol_smc_wr(ixPWR_CKS_CNTL, pol_smc_rd(ixPWR_CKS_CNTL) & 0xFFFFFFFEu);
    return 0;
}

/* polaris10_populate_avfs_parameters (ASIC_ProfilingInfo 3.6) */
static int avfs_params(const pol_pp_t* p) {
    uint16_t size;
    uint8_t frev, crev;
    const uint8_t* b = rad_atom_data(g_r, GetIndexIntoMasterTable(DATA, ASIC_ProfilingInfo), &size, &frev, &crev);
    if (!b || frev != 3 || crev < 6 || size < sizeof(ATOM_ASIC_PROFILING_INFO_V3_6)) return -1;
    const ATOM_ASIC_PROFILING_INFO_V3_6* a = (const ATOM_ASIC_PROFILING_INFO_V3_6*)b;
    g_t.BTCGB_VDROOP_TABLE[0].a0 = be32(a->ulGB_VDROOP_TABLE_CKSON_a0);
    g_t.BTCGB_VDROOP_TABLE[0].a1 = be32(a->ulGB_VDROOP_TABLE_CKSON_a1);
    g_t.BTCGB_VDROOP_TABLE[0].a2 = be32(a->ulGB_VDROOP_TABLE_CKSON_a2);
    g_t.BTCGB_VDROOP_TABLE[1].a0 = be32(a->ulGB_VDROOP_TABLE_CKSOFF_a0);
    g_t.BTCGB_VDROOP_TABLE[1].a1 = be32(a->ulGB_VDROOP_TABLE_CKSOFF_a1);
    g_t.BTCGB_VDROOP_TABLE[1].a2 = be32(a->ulGB_VDROOP_TABLE_CKSOFF_a2);
    g_t.AVFSGB_VDROOP_TABLE[0].m1 = (int32_t)be32(a->ulAVFSGB_FUSE_TABLE_CKSON_m1);
    g_t.AVFSGB_VDROOP_TABLE[0].m2 = (int16_t)be16(a->usAVFSGB_FUSE_TABLE_CKSON_m2);
    g_t.AVFSGB_VDROOP_TABLE[0].b = be32(a->ulAVFSGB_FUSE_TABLE_CKSON_b);
    g_t.AVFSGB_VDROOP_TABLE[0].m1_shift = 24;
    g_t.AVFSGB_VDROOP_TABLE[0].m2_shift = 12;
    g_t.AVFSGB_VDROOP_TABLE[1].m1 = (int32_t)be32(a->ulAVFSGB_FUSE_TABLE_CKSOFF_m1);
    g_t.AVFSGB_VDROOP_TABLE[1].m2 = (int16_t)be16(a->usAVFSGB_FUSE_TABLE_CKSOFF_m2);
    g_t.AVFSGB_VDROOP_TABLE[1].b = be32(a->ulAVFSGB_FUSE_TABLE_CKSOFF_b);
    g_t.AVFSGB_VDROOP_TABLE[1].m1_shift = 24;
    g_t.AVFSGB_VDROOP_TABLE[1].m2_shift = 12;
    g_t.MaxVoltage = be16(a->usMaxVoltage_0_25mv);
    AVFS_meanNsigma_t mn;
    AVFS_Sclk_Offset_t so;
    memset(&mn, 0, sizeof(mn));
    memset(&so, 0, sizeof(so));
    mn.Aconstant[0] = be32(a->ulAVFS_meanNsigma_Acontant0);
    mn.Aconstant[1] = be32(a->ulAVFS_meanNsigma_Acontant1);
    mn.Aconstant[2] = be32(a->ulAVFS_meanNsigma_Acontant2);
    mn.DC_tol_sigma = be16(a->usAVFS_meanNsigma_DC_tol_sigma);
    mn.Platform_mean = be16(a->usAVFS_meanNsigma_Platform_mean);
    mn.PSM_Age_CompFactor = be16(a->usPSM_Age_ComFactor);
    mn.Platform_sigma = be16(a->usAVFS_meanNsigma_Platform_sigma);
    for (uint32_t i = 0; i < NUM_VFT_COLUMNS; i++) {               /* (past the table's levels: 0) */
        uint32_t vo = i < p->nsclk ? p->sclk[i].cks_voffset : 0, sc = i < p->nsclk ? p->sclk[i].offset : 0;
        mn.Static_Voltage_Offset[i] = (uint8_t)(vo * 100 / 625);
        so.Sclk_Offset[i] = be16((uint16_t)sc / 100);
    }
    if (pol_smc_copy(g_smc.avfs_mean_n_sigma, &mn, sizeof(mn)) != 0 || pol_smc_copy(g_smc.avfs_sclk_offset, &so, sizeof(so)) != 0) return -1;
    g_vdroop = (uint32_t)a->ucEnableGB_VDROOP_TABLE_CKSON << BTCGB0_Vdroop_Enable_SHIFT |
               (uint32_t)a->ucEnableGB_VDROOP_TABLE_CKSOFF << BTCGB1_Vdroop_Enable_SHIFT |
               (uint32_t)a->ucEnableGB_FUSE_TABLE_CKSON << AVFSGB0_Vdroop_Enable_SHIFT |
               (uint32_t)a->ucEnableGB_FUSE_TABLE_CKSOFF << AVFSGB1_Vdroop_Enable_SHIFT;
    return 0;
}

/* polaris10_populate_pm_fuses (the one power tune defaults set) */
static int pm_fuses(const pol_pp_t* p) {
    SMU74_Discrete_PmFuses f;
    memset(&f, 0, sizeof(f));
    f.SviLoadLineEn = 1;
    f.SviLoadLineVddC = 0xF;
    f.SviLoadLineTrimVddC = 3;
    f.SviLoadLineOffsetVddC = 0;
    f.TDC_VDDC_PkgLimit = be16(p->tdc * 128u);
    f.TDC_VDDC_ThrottleReleaseLimitPerc = 0xFD;
    f.TDC_MAWt = 0x19;
    uint32_t dw;
    if (pol_smc_ram_rd(g_smc.pm_fuses + offsetof(SMU74_Discrete_PmFuses, TdcWaterfallCtl), &dw) != 0) return -1;
    f.TdcWaterfallCtl = 5;
    f.LPMLTemperatureMin = (uint8_t)(dw >> 16);
    f.LPMLTemperatureMax = (uint8_t)(dw >> 8);
    f.Reserved = (uint8_t)dw;
    uint16_t sens = p->fan.sensitivity;
    if ((sens & 0x8000) || sens == 0) sens = DEFAULT_FAN_SENSITIVITY;
    f.FuzzyFan_PwmSetDelta = (int16_t)be16(sens);
    f.BapmVddCBaseLeakageHiSidd = be16(p->high_leakage / 100 * 256u);
    f.BapmVddCBaseLeakageLoSidd = be16(p->low_leakage / 100 * 256u);
    return pol_smc_copy(g_smc.pm_fuses, &f, sizeof(f) - 92);
}

/* smu7_program_pt_config_registers */
static uint32_t ind_rd(uint32_t ix, uint32_t idx, uint32_t data) { W(ix, idx); return R(data); }
static void ind_wr(uint32_t ix, uint32_t idx, uint32_t data, uint32_t v) { W(ix, idx); W(data, v); }
static void pt_config(const struct gpu_pt_config_reg* c) {
    uint32_t cache = 0;
    for (; c->offset != 0xFFFFFFFFu; c++) {
        if (c->type == GPU_CONFIGREG_CACHE) { cache |= (c->value << c->shift) & c->mask; continue; }
        uint32_t v;
        switch (c->type) {
        case GPU_CONFIGREG_SMC_IND: v = pol_smc_rd(c->offset); break;
        case GPU_CONFIGREG_DIDT_IND: v = ind_rd(mmDIDT_IND_INDEX_B, c->offset, mmDIDT_IND_DATA_B); break;
        case GPU_CONFIGREG_GC_CAC_IND: v = ind_rd(mmGC_CAC_IND_INDEX_B, c->offset, mmGC_CAC_IND_DATA_B); break;
        default: v = R(c->offset * 4); break;
        }
        v = (v & ~c->mask) | ((c->value << c->shift) & c->mask) | cache;
        switch (c->type) {
        case GPU_CONFIGREG_SMC_IND: pol_smc_wr(c->offset, v); break;
        case GPU_CONFIGREG_DIDT_IND: ind_wr(mmDIDT_IND_INDEX_B, c->offset, mmDIDT_IND_DATA_B, v); break;
        case GPU_CONFIGREG_GC_CAC_IND: ind_wr(mmGC_CAC_IND_INDEX_B, c->offset, mmGC_CAC_IND_DATA_B, v); break;
        default: W(c->offset * 4, v); break;
        }
        cache = 0;
    }
}
/* smu7_enable_didt_config + smu7_enable_didt (Polaris 10: the SQ, DB, TD and TCP blocks; 4 shader engines) */
static int didt(void) {
    uint32_t saved = R(mmGRBM_GFX_INDEX_B);
    for (uint32_t se = 0; se < 4; se++) {
        W(mmGRBM_GFX_INDEX_B, GRBM_GFX_INDEX__INSTANCE_BROADCAST_WRITES_MASK | GRBM_GFX_INDEX__SH_BROADCAST_WRITES_MASK |
                              se << GRBM_GFX_INDEX__SE_INDEX__SHIFT);
        pt_config(GCCACConfig_Polaris10);
        pt_config(DIDTConfig_Polaris10);
    }
    W(mmGRBM_GFX_INDEX_B, saved);
    static const uint32_t CTRL0[4] = { ixDIDT_SQ_CTRL0, ixDIDT_DB_CTRL0, ixDIDT_TD_CTRL0, ixDIDT_TCP_CTRL0 };
    for (int i = 0; i < 4; i++)
        ind_wr(mmDIDT_IND_INDEX_B, CTRL0[i], mmDIDT_IND_DATA_B, ind_rd(mmDIDT_IND_INDEX_B, CTRL0[i], mmDIDT_IND_DATA_B) | DIDT_SQ_CTRL0__DIDT_CTRL_EN_MASK);
    uint32_t blocks = SQ_IR_MASK | TCP_IR_MASK | TD_PCC_MASK;         /* (DIDTBlock_Info) */
    blocks |= SQ_Enable_MASK | DB_Enable_MASK | TD_Enable_MASK | TCP_Enable_MASK;
    g_s.didt = 1;
    return msg_arg(PPSMC_MSG_Didt_Block_Function, blocks);
}

/* polaris10_thermal_setup_fan_table: 0 (the table given), 1 (no SMC fan control: no fan, no table, the SMC refused) */
static int fan_table(const pol_pp_t* p, const pol_dpm_t* d) {
    if (p->no_fan || !p->have_fan || !g_smc.fan_table) return 1;
    uint32_t duty100 = pol_smc_rd(ixCG_FDO_CTRL1) & 0xff;
    if (!duty100) return 1;
    uint32_t t1 = p->fan.t_med - p->fan.t_min, t2 = p->fan.t_high - p->fan.t_med;
    if (p->fan.t_med <= p->fan.t_min || p->fan.t_high <= p->fan.t_med) return 1;   /* (Linux would divide by 0) */
    uint32_t pw1 = (uint32_t)(p->fan.pwm_med - p->fan.pwm_min), pw2 = (uint32_t)(p->fan.pwm_high - p->fan.pwm_med);
    SMU74_Discrete_FanTable f;
    memset(&f, 0, sizeof(f));
    f.FdoMode = FDO_MODE_HARDWARE;
    f.TempMin = (int16_t)be16((50u + p->fan.t_min) / 100);
    f.TempMed = (int16_t)be16((50u + p->fan.t_med) / 100);
    f.TempMax = (int16_t)be16((50u + p->fan.t_max) / 100);
    f.Slope1 = (int16_t)be16((50 + (16 * duty100 * pw1) / t1) / 100);
    f.Slope2 = (int16_t)be16((50 + (16 * duty100 * pw2) / t2) / 100);
    f.FdoMin = (int16_t)be16(p->fan.pwm_min * duty100 / 10000);
    f.HystDown = (int16_t)be16(p->fan.t_hyst);
    f.HystUp = (int16_t)be16(1);
    f.HystSlope = (int16_t)be16(1);
    f.TempRespLim = (int16_t)be16(5);
    f.RefreshPeriod = be32(FAN_CYCLE_DELAY * d->xclk / 1600);
    f.FdoMax = (int16_t)be16(duty100);
    f.TempSrc = (uint8_t)(pol_smc_rd(ixCG_MULT_THERMAL_CTRL) >> 20);
    if (pol_smc_copy(g_smc.fan_table, &f, sizeof(f)) != 0) return 1;
    uint32_t before = g_s.failed_msgs;
    if (p->fan.min_pwm && msg_arg(PPSMC_MSG_SetFanMinPwm, p->fan.min_pwm) != 0) return -1;
    if (p->fan.acoustic_mhz && msg_arg(PPSMC_MSG_SetFanSclkTarget, p->fan.acoustic_mhz) != 0) return -1;
    return g_s.failed_msgs != before ? 1 : 0;
}

/* smu7_start_thermal_controller: 0, -1 (the SMC lost) */
static int thermal(const pol_pp_t* p, const pol_dpm_t* d) {
    if (p->tach_pulses) pol_smc_field(ixCG_TACH_CTRL, 0x7, p->tach_pulses - 1u);
    pol_smc_field(ixCG_FDO_CTRL2, 0xfe000000u, 0x28u << 25);         /* (TACH_PWM_RESP_RATE) */
    uint32_t high = p->shutdown_temp < 255 ? p->shutdown_temp : 255;  /* (alerts: 0 - 255 C, at most the shutdown temperature) */
    pol_smc_field(ixCG_THERMAL_INT, 0xff00, high << 8);
    pol_smc_field(ixCG_THERMAL_INT, 0xff0000, 0);
    pol_smc_field(ixCG_THERMAL_CTRL, 0x3fc000, high << 14);
    pol_smc_field(ixCG_THERMAL_INT, (THERMAL_HIGH_ALERT | THERMAL_LOW_ALERT) << 24, 0);
    if (msg(PPSMC_MSG_Thermal_Cntl_Enable) != 0) return -1;
    if (g_s.avfs) {
        if (msg_arg(PPSMC_MSG_SetGBDroopSettings, g_vdroop) != 0 || msg(PPSMC_MSG_EnableAvfs) != 0) return -1;
    }
    int ft = fan_table(p, d);
    if (ft < 0) return -1;
    if (ft == 0) {
        /* smu7_fan_ctrl_start_smc_fan_control: fuzzy when the table asks for it (Linux's default feature mask) */
        g_s.fuzzy_fan = p->fan.mode != 0;
        if (msg_arg(PPSMC_StartFanControl, g_s.fuzzy_fan ? FAN_CONTROL_FUZZY : FAN_CONTROL_TABLE) != 0) return -1;
        if (g_s.fuzzy_fan && msg_arg(PPSMC_MSG_SetFanRpmMax, p->fan.rpm_max) != 0) return -1;
        if (p->fan.target_temp && msg_arg(PPSMC_MSG_SetFanTemperatureTarget, p->fan.target_temp) != 0) return -1;
        pol_smc_field(ixCG_FDO_CTRL2, 0xff, 0);                      /* (smu7_fan_ctrl_set_static_mode) */
        pol_smc_field(ixCG_FDO_CTRL2, 0x3800, FDO_PWM_MODE_STATIC << 11);
        g_s.fan_smc = 1;
    }
    return 0;
}

/* smu7_program_display_gap + smu7_notify_smc_display: the screen's timing (0 Hz: 60 taken) */
static int display_gap(const pol_dpm_t* d) {
    uint32_t hz = g_hz ? g_hz : 60, frame = 1000000 / hz;
    uint32_t pre = frame > 200 + g_vblank ? frame - 200 - g_vblank : 0;
    pol_smc_field(ixCG_DISPLAY_GAP_CNTL, 0x3, DISPLAY_GAP_VBLANK_OR_WM);
    pol_smc_wr(ixCG_DISPLAY_GAP_CNTL2, pre * (d->xclk / 100));
    pol_smc_wr(g_smc.soft_regs + offsetof(SMU74_SoftRegisters, PreVBlankGap), 0x64);
    pol_smc_wr(g_smc.soft_regs + offsetof(SMU74_SoftRegisters, VBlankTimeout), frame - pre);
    int lost = msg_arg(PPSMC_MSG_SetVBITimeout, frame * 2 / 100);
    lost |= msg(PPSMC_HasDisplay);
    return lost;
}
/* the levels the SMC may use (smu7_upload_dpm_level_enable_mask; forced: smu7_force_dpm_highest / _lowest) */
static int masks(const pol_dpm_t* d) {
    uint32_t all_s = (1u << d->nsclk) - 1, top_s = 1u << (d->nsclk - 1);
    uint32_t all_m = (1u << d->nmclk) - 1, top_m = 1u << (d->nmclk - 1);
    g_s.sclk_mask = g_level == POL_LEVEL_LOW ? 1u : g_level == POL_LEVEL_HIGH ? top_s : all_s;
    g_s.mclk_mask = !g_switch ? top_m : g_level == POL_LEVEL_LOW ? 1u : g_level == POL_LEVEL_HIGH ? top_m : all_m;
    int lost = msg_arg(PPSMC_MSG_SCLKDPM_SetEnabledMask, g_s.sclk_mask);
    lost |= msg_arg(PPSMC_MSG_MCLKDPM_SetEnabledMask, g_s.mclk_mask);
    g_s.mclk_switching = g_switch;
    return lost;
}

int pol_power_mclk_switch_ok(uint32_t vblank_us) {          /* (smu7_vblank_too_short, Polaris) */
    const pol_dpm_t* d = pol_dpm_state();
    return d && vblank_us >= (d->gddr5 ? 190u : 150u);
}

int pol_power_display(uint32_t refresh, uint32_t vblank_us, int mclk_switch) {
    const pol_dpm_t* d = pol_dpm_state();
    if (!g_s.on || !d) return -1;
    g_hz = refresh; g_vblank = vblank_us;
    g_switch = mclk_switch && pol_power_mclk_switch_ok(vblank_us);
    if (display_gap(d) != 0 || masks(d) != 0) return -1;
    return g_switch;
}

static int need_on(char* why, int cap) {
    if (g_s.on) return 0;
    kstrlcpy(why, "power management is off (gpu radeon power on)", (size_t)cap);
    return -1;
}
int pol_power_set_limit(uint32_t watts, char* why, int cap) {
    const pol_pp_t* p = pol_pm_table();
    if (need_on(why, cap) != 0) return -1;
    if (watts > p->max_power) { ksnprintf(why, (size_t)cap, "%u W is more than the board's %u W", watts, p->max_power); return -1; }
    uint32_t w = watts ? watts : p->max_power;                 /* (pp_set_power_limit: 0 the default) */
    if (msg_arg(PPSMC_MSG_PkgPwrSetLimit, w << 8) != 0) { kstrlcpy(why, "the SMC did not answer", (size_t)cap); return -1; }
    g_limit = watts ? watts : 0;
    ksnprintf(why, (size_t)cap, "power limit %u W%s", w, watts ? "" : " (the board's)");
    return 0;
}
int pol_power_set_fan_target(uint32_t c, char* why, int cap) {
    const pol_pp_t* p = pol_pm_table();
    if (need_on(why, cap) != 0) return -1;
    if (!g_s.fan_smc) { kstrlcpy(why, "the SMC does not run the fan", (size_t)cap); return -1; }
    uint32_t t = c ? c : p->fan.target_temp;
    if (c && (c < 40 || c > p->fan.target_temp)) {
        ksnprintf(why, (size_t)cap, "the fan's target goes from 40 C up to the video BIOS's %u C", p->fan.target_temp);
        return -1;
    }
    if (msg_arg(PPSMC_MSG_SetFanTemperatureTarget, t) != 0) { kstrlcpy(why, "the SMC did not answer", (size_t)cap); return -1; }
    g_fan_target = c;
    ksnprintf(why, (size_t)cap, "the fan's target %u C%s", t, c ? "" : " (the video BIOS's)");
    return 0;
}
int pol_power_set_level(int level, char* why, int cap) {
    const pol_dpm_t* d = pol_dpm_state();
    if (need_on(why, cap) != 0 || !d) return -1;
    if (level < POL_LEVEL_AUTO || level > POL_LEVEL_HIGH) { kstrlcpy(why, "auto, low or high", (size_t)cap); return -1; }
    g_level = level;
    if (masks(d) != 0) { kstrlcpy(why, "the SMC did not answer", (size_t)cap); return -1; }
    static const char* N[3] = { "auto", "low", "high" };
    ksnprintf(why, (size_t)cap, "levels %s: engine mask %x, memory mask %x%s", N[level], g_s.sclk_mask, g_s.mclk_mask,
              g_switch ? "" : " (the memory kept at its top level: the screen)");
    return 0;
}

int pol_power_start(radeon_t* r, uint32_t refresh, uint32_t vblank_us, char* why, int cap) {
    const pol_pp_t* p = pol_pm_table();
    const pol_dpm_t* d = pol_dpm_state();
    const SMU74_Discrete_DpmTable* t2a = pol_dpm_table();
    if (g_s.on) { kstrlcpy(why, g_why, (size_t)cap); return 0; }
    if (!p || !d || !t2a) return fail(p, 0, why, cap, "no DPM table built (stage 2a: lsgpu)");
    if (r->family != CHIP_POLARIS10) return fail(p, 0, why, cap, "only Polaris 10 (RX 470 / 480 / 570 / 580) has its SMC firmware here");
    g_r = r;
    pol_smc_bind(r);
    memset(&g_s, 0, sizeof(g_s));
    memcpy(&g_t, t2a, sizeof(g_t));
    g_s.avfs = (pol_smc_rd(ixSMU_EFUSE_0 + 49 * 4) & 1) != 0;        /* (polaris10_is_hw_avfs_present) */
    int was_running = pol_smc_running();
    char m[120];
    if (pol_smc_start(d->kicker, &g_smc, m, sizeof(m)) != 0) return fail(p, !was_running, why, cap, m);
    if (d->kicker && !g_smc.kicker && d->ulv)                         /* (the SK image: not run as a kicker part) */
        g_t.Ulv.VddcPhase = d->phase_shed ? 0 : 1;
    if (g_smc.loaded && g_s.avfs) {                                   /* (polaris10_avfs_event_mgr: no BTC, as Linux) */
        uint32_t vr = 0x01000500;
        uint16_t mvdd = be16(1300 * 4);
        if (pol_smc_copy(g_smc.dpm_table + offsetof(SMU74_Discrete_DpmTable, VRConfig), &vr, 4) != 0 ||
            pol_smc_copy(g_smc.dpm_table + offsetof(SMU74_Discrete_DpmTable, GraphicsLevel), AVFS_LEVELS, sizeof(AVFS_LEVELS)) != 0 ||
            pol_smc_copy(g_smc.dpm_table + offsetof(SMU74_Discrete_DpmTable, MemoryLevel), &AVFS_MEMORY, sizeof(AVFS_MEMORY)) != 0 ||
            pol_smc_copy(g_smc.dpm_table + offsetof(SMU74_Discrete_DpmTable, BootMVdd), &mvdd, 2) != 0)
            return fail(p, 1, why, cap, "AVFS's placeholder levels not written");
    }
    /* smu7_enable_dpm_tasks */
    int thermal_ctl = p->have_thermal && p->thermal_type != 0;
    if (d->vddc_ctl != POL_VC_NONE) pol_smc_field(ixGENERAL_PWRMGT, VOLT_PWRMGT_EN, VOLT_PWRMGT_EN);
    if (thermal_ctl) pol_smc_field(ixGENERAL_PWRMGT, THERMAL_PROTECTION_DIS, 0);
    pol_smc_field(ixCG_STATIC_SCREEN_PARAMETER, 0xf0000, STATIC_SCREEN_UNIT << 16);
    pol_smc_field(ixCG_STATIC_SCREEN_PARAMETER, 0xffff, STATIC_SCREEN_THRESHOLD);
    pol_smc_field(ixCG_DISPLAY_GAP_CNTL, 0x3, DISPLAY_GAP_IGNORE);
    pol_smc_field(ixCG_DISPLAY_GAP_CNTL, 0x3000000, DISPLAY_GAP_VBLANK << 24);
    pol_smc_field(ixSCLK_PWRMGT_CNTL, RESET_SCLK_CNT | RESET_BUSY_CNT, 0);
    for (int i = 0; i < 8; i++) pol_smc_wr(ixCG_FREQ_TRAN_VOTING_0 + 4u * (uint32_t)i, VOTING[i]);
    arb_f0_to_f1();
    /* polaris10_init_smc_table's parts that need the card */
    if (d->ulv) pol_smc_wr(ixCG_ULV_PARAMETER, CG_ULV_PARAMETER_DFLT);
    if (mem_timings(d) != 0) return fail(p, 1, why, cap, "the BIOS's DynamicMemorySettings failed (the memory's timings)");
    if (p->cks_amount && clock_stretcher(p) != 0) return fail(p, 1, why, cap, "the PowerPlay table's clock stretch amount is not 1 - 5");
    if (g_s.avfs && avfs_params(p) != 0) return fail(p, 1, why, cap, "AVFS is fused on but the BIOS has no ASIC_ProfilingInfo 3.6");
    if (pol_smc_copy(g_smc.dpm_table + offsetof(SMU74_Discrete_DpmTable, SystemFlags), &g_t.SystemFlags,
                     sizeof(g_t) - 3 * sizeof(SMU74_PIDController)) != 0)
        return fail(p, 1, why, cap, "the DPM table did not fit the SMC's RAM");
    uint32_t a0;
    if (pol_smc_ram_rd(g_smc.arb_table, &a0) != 0 || pol_smc_ram_wr(g_smc.arb_table, (a0 & 0x00FFFFFFu) | (uint32_t)MC_CG_ARB_FREQ_F1 << 24) != 0)
        return fail(p, 1, why, cap, "the arbiter table's index not written");
    if (pm_fuses(p) != 0) return fail(p, 1, why, cap, "the PM fuses not written");
    /* the messages */
    int lost = 0;
    if (g_t.VRHotGpio != 0x7F) lost |= msg(PPSMC_MSG_EnableVRHotGPIOInterrupt);
    lost |= msg(PPSMC_NoDisplay);
    pol_smc_field(ixSCLK_PWRMGT_CNTL, SCLK_PWRMGT_OFF, 0);
    lost |= msg(PPSMC_MSG_Voltage_Cntl_Enable);
    lost |= msg(PPSMC_MSG_EnableULV);                                  /* (ulv_supported: Linux's default) */
    lost |= msg(PPSMC_MSG_MASTER_DeepSleep_ON);
    if (lost) return fail(p, 1, why, cap, "the SMC stopped answering");
    if (didt() != 0) return fail(p, 1, why, cap, "the SMC stopped answering (DIDT)");
    /* smu7_start_dpm */
    pol_smc_field(ixGENERAL_PWRMGT, GLOBAL_PWRMGT_EN, GLOBAL_PWRMGT_EN);
    pol_smc_field(ixSCLK_PWRMGT_CNTL, DYNAMIC_PM_EN, DYNAMIC_PM_EN);
    pol_smc_wr(g_smc.soft_regs + offsetof(SMU74_SoftRegisters, VoltageChangeTimeout), 0x1000);
    W(mmPCIE_INDEX, ixSWRST_COMMAND_1);
    (void)R(mmPCIE_INDEX);
    W(mmPCIE_DATA, R(mmPCIE_DATA) & ~0x40u);                          /* (RESETLC) */
    if (msg(PPSMC_MSG_DPM_Enable) != 0 || msg(PPSMC_MSG_MCLKDPM_Enable) != 0) return fail(p, 1, why, cap, "the SMC stopped answering (DPM)");
    W(mmMC_SEQ_CNTL_3, R(mmMC_SEQ_CNTL_3) | 0x80000000u);              /* (CAC_EN) */
    pol_smc_wr(ixLCAC_MC0_CNTL, 0x5);
    pol_smc_wr(ixLCAC_MC1_CNTL, 0x5);
    pol_smc_wr(ixLCAC_CPL_CNTL, 0x100005);
    udelay(10);
    pol_smc_wr(ixLCAC_MC0_CNTL, 0x400005);
    pol_smc_wr(ixLCAC_MC1_CNTL, 0x400005);
    pol_smc_wr(ixLCAC_CPL_CNTL, 0x500005);
    lost |= msg(PPSMC_MSG_PCIeDPM_Enable);
    /* CAC, power containment, the TDP target (smu7_powertune.c) */
    lost |= msg(PPSMC_MSG_EnableCac);
    lost |= msg(PPSMC_MSG_TDCLimitEnable);
    lost |= msg(PPSMC_MSG_PkgPwrLimitEnable);
    lost |= msg_arg(PPSMC_MSG_PkgPwrSetLimit, (uint32_t)p->max_power << 8);
    lost |= msg_arg(PPSMC_MSG_OverDriveSetTargetTdp, (uint32_t)p->tdp * 256u);
    if (lost) return fail(p, 1, why, cap, "the SMC stopped answering (power limits)");
    /* thermal throttling (smu7_set_dpm_event_sources) */
    pol_smc_field(ixCG_THERMAL_CTRL, 0x7, DPM_EVENT_SRC_DIGITAL);
    pol_smc_field(ixGENERAL_PWRMGT, THERMAL_PROTECTION_DIS, thermal_ctl ? 0 : THERMAL_PROTECTION_DIS);
    if (thermal_ctl && thermal(p, d) != 0) return fail(p, 1, why, cap, "the SMC stopped answering (thermal control)");
    /* the first power state: the display gap, a display on, every engine level, the memory's top one */
    g_hz = refresh; g_vblank = vblank_us; g_switch = 0; g_level = POL_LEVEL_AUTO; g_limit = g_fan_target = 0;
    if (display_gap(d) != 0 || masks(d) != 0) return fail(p, 1, why, cap, "the SMC stopped answering (the first power state)");
    g_s.on = 1;
    ksnprintf(g_why, sizeof(g_why), "DPM on: SMC firmware %x (%s, %s mode), %u engine levels, memory at its top level%s%s%s",
              g_smc.version, g_smc.file ? g_smc.file : "already running", g_smc.protected_mode ? "protected" : "non-protected", d->nsclk,
              g_s.avfs ? ", AVFS" : "", g_s.fan_smc ? ", the fan under the SMC" : "", g_s.failed_msgs ? "; some messages refused" : "");
    kstrlcpy(why, g_why, (size_t)cap);
    return 0;
}

const pol_power_t* pol_power_state(void) { return g_s.on ? &g_s : NULL; }
#ifdef POL_POWER_MODEL
void pol_power_model_reset(void) { memset(&g_s, 0, sizeof(g_s)); kstrlcpy(g_why, "off (gpu radeon power on)", sizeof(g_why)); }   /* (tools/tests/polaris_pm.c) */
#endif

void pol_power_info(char* buf, int cap) {
    if (cap <= 0) return;
    if (!g_s.on) { ksnprintf(buf, (size_t)cap, "  power management: %s\n", g_why); return; }
    const pol_dpm_t* d = pol_dpm_state();
    const pol_pp_t* p = pol_pm_table();
    uint32_t temp = (pol_smc_rd(ixCG_MULT_THERMAL_STATUS) & 0x3fe00) >> 9;
    uint32_t idx = pol_smc_rd(ixTARGET_AND_CURRENT_PROFILE_INDEX);
    uint32_t si = (idx & 0x1f0000) >> 16, mi = (idx & 0xf00) >> 8;
    uint32_t duty = (pol_smc_rd(ixCG_THERMAL_STATUS) & 0x1fe00) >> 9, duty100 = pol_smc_rd(ixCG_FDO_CTRL1) & 0xff;
    /* the SMC's sensors (smu7_read_sensor): the clocks, the load, the power, VDDC */
    uint32_t sclk = 0, mclk = 0, pwr = 0;
    pol_smc_query(PPSMC_MSG_API_GetSclkFrequency, 0, 0, &sclk);
    pol_smc_query(PPSMC_MSG_API_GetMclkFrequency, 0, 0, &mclk);
    uint32_t act = pol_smc_rd(g_smc.soft_regs + offsetof(SMU74_SoftRegisters, AverageGraphicsActivity));
    act = (act + 0x80) >> 8;
    if (act > 100) act = 100;
    pol_smc_query(PPSMC_MSG_GetCurrPkgPwr, 1, 0, &pwr);
    if (!pwr) {                                                  /* (smu7_get_gpu_power: the PM status log) */
        pol_smc_msg(PPSMC_MSG_PmStatusLogStart);
        pol_smc_wr(ixSMU_PM_STATUS_94, 0);
        for (int i = 0; i < 10 && !pwr; i++) {
            udelay(1000);
            pol_smc_msg(PPSMC_MSG_PmStatusLogSample);
            pwr = pol_smc_rd(ixSMU_PM_STATUS_94);
        }
    }
    uint32_t vid = pol_smc_rd(ixPWR_SVI2_STATUS) & 0xff;
    int n = ksnprintf(buf, (size_t)cap, "  power management: %s\n", g_why);
    if (n < cap)
        n += ksnprintf(buf + n, (size_t)(cap - n), "    now: engine %u MHz (level %u), memory %u MHz (level %u), load %u %%, %u.%02u W, VDDC %u mV, %s%u C, fan %u %%\n",
                       sclk / 100, si, mclk / 100, mi, act, pwr >> 8, (pwr & 0xff) * 100 / 256, vid <= 248 ? (6200 - vid * 25) / 4 : 0,
                       (temp & 0x200) ? "below " : "", temp & 0x1ff, duty100 ? duty * 100 / duty100 : 0);
    static const char* N[3] = { "auto", "forced low", "forced high" };
    if (n < cap && p)
        n += ksnprintf(buf + n, (size_t)(cap - n), "    limits: power %u W (the board's %u W), the fan's target %u C; levels %s; the memory clock %s\n",
                       g_limit ? g_limit : p->max_power, p->max_power, g_fan_target ? g_fan_target : p->fan.target_temp, N[g_level],
                       g_switch ? "switched in vblank" : "kept at its top level");
    (void)d;
    if (n < cap && g_s.failed_msgs)
        ksnprintf(buf + n, (size_t)(cap - n), "    %u of %u messages refused by the SMC (the last %x)\n", g_s.failed_msgs, g_s.msgs, g_s.last_failed);
}
