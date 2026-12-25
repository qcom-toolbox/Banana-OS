/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Polaris (RX 400 / 500) power management, stage 2a of GPU.md section 9's
 * plan (item 8): the SMC's DPM table - SMU74_Discrete_DpmTable, the levels
 * the SMC moves the engine, the memory and the PCIe link between, with the
 * voltages each needs - built in memory, in the SMC's byte order, the way
 * Linux 4.19's powerplay builds it (smu7_hwmgr.c, polaris10_smumgr.c,
 * smu_helper.c, ppatomctrl.c; MIT; the layouts third_party/amdgpu/smu74*.h
 * and smu7_ppsmc.h, vendored):
 *   - the leakage IDs in the PowerPlay table's voltages worked out for this
 *     chip (EVV: the BIOS's GetVoltageInfo), the dependency tables patched
 *     with them and the voltage lookup table sorted;
 *   - how VDDC, VDDCI and MVDD are set (SVI2, a GPIO table), their tables;
 *   - the engine, memory and PCIe DPM levels, the engine PLL's settings for
 *     each (the BIOS's ComputeMemoryEnginePLL, else Linux's own sums over
 *     the SMU_Info table's ranges), the ACPI and boot levels, ULV, the BAPM
 *     limits, the regulator's configuration, the GPIO pins the SMC watches.
 * Nothing is sent to the SMC: stage 2b loads its firmware, uploads this with
 * the memory's timings, the fuses, the clock stretcher's and AVFS's tables
 * and the fan's, and starts DPM - behind a command of its own, off by
 * default. Here the card only runs those two BIOS tables (as Linux does when
 * it loads) and has a few registers read. Linux's choices with its default
 * feature mask are taken: deep sleep, ULV and the clock stretcher on,
 * overdrive off. Two of its slips are not copied: reading one past a
 * dependency table's end for a clock past its last level, and MVDD's GPIO
 * patterns all taken from one past the table's end. */
#include "radeon.h"
#include "polaris_pm.h"
#include "polaris_dpm.h"
#include "pci.h"
#include "kstring.h"
#include "../third_party/radeon/atom-types.h"
#include "../third_party/amdgpu/atombios.h"
#include "../third_party/amdgpu/pptable_v1_0.h"
#include "../third_party/amdgpu/smu74_discrete.h"
#include "../third_party/amdgpu/smu7_ppsmc.h"

#define VOLTAGE_SCALE      4
#define VDDC_SHIFT         0
#define VDDCI_SHIFT        15
#define PHASES_SHIFT       30
#define VDDC_VDDCI_DELTA   200
#define SCLK_ACTIVITY      30                    /* SMU7_SCLK_TARGETACTIVITY_DFLT */
#define MCLK_ACTIVITY      10                    /* SMU7_MCLK_TARGETACTIVITY_DFLT */
#define MIN_ENGINE_CLOCK   2500                  /* SMU7_MINIMUM_ENGINE_CLOCK, 10 kHz */
#define MAX_DEEPSLEEP_DIV  5
#define PCIE_SPC           20                    /* (a gen 3 platform) */
#define UNUSED_GPIO_PIN    0x7F                  /* SMU7_UNUSED_GPIO_PIN */
#define Q88                256                   /* SMU7_Q88_FORMAT_CONVERSION_UNIT */
#define MSTUTTER_THRESHOLD 40000                 /* mclk_stutter_mode_threshold, 10 kHz */
#define mmMC_SEQ_MISC0              (0xa80 * 4)  /* (gmc_8_1_d.h) */
#define mmGPIOPAD_A                 (0x183 * 4)  /* (smu_7_1_3_d.h) */
#define mmDPG_PIPE_STUTTER_CONTROL  (0x1b35 * 4) /* (dce_11_2_d.h: pipe 0) */
#define ixCG_CLKPIN_CNTL            0xc05001a0u
#define ixCG_CLKPIN_CNTL_2          0xc05001a4u
#define XTALIN_DIVIDE               0x2u
#define MUX_TCLK_TO_XCLK            0x100u

/* polaris10_power_tune_data_set_array: the one set */
static const uint16_t BAPMTI_R[15]  = { 0x79, 0x253, 0x25D, 0xAE, 0x72, 0x80, 0x83, 0x86, 0x6F, 0xC8, 0xC9, 0xC9, 0x2F, 0x4D, 0x61 };
static const uint16_t BAPMTI_RC[15] = { 0x17C, 0x172, 0x180, 0x1BC, 0x1B3, 0x1BD, 0x206, 0x200, 0x203, 0x25D, 0x25A, 0x255, 0x2C3, 0x2C5, 0x2B4 };
/* Range_Table: the engine PLL's ranges when the BIOS has no SMU_Info */
static const struct { uint8_t vco, postdiv; uint16_t pcc, upper, lower; } RANGE[NUM_SCLK_RANGE] = {
    { VCO_2_4, POSTDIV_DIV_BY_16,  75, 160, 112 }, { VCO_3_6, POSTDIV_DIV_BY_16, 112, 224, 160 },
    { VCO_2_4, POSTDIV_DIV_BY_8,   75, 160, 112 }, { VCO_3_6, POSTDIV_DIV_BY_8,  112, 224, 160 },
    { VCO_2_4, POSTDIV_DIV_BY_4,   75, 160, 112 }, { VCO_3_6, POSTDIV_DIV_BY_4,  112, 216, 160 },
    { VCO_2_4, POSTDIV_DIV_BY_2,   75, 160, 108 }, { VCO_3_6, POSTDIV_DIV_BY_2,  112, 216, 160 } };

typedef struct { uint32_t clk; uint16_t vddc, vddci, mvdd; uint8_t ind, cks; } dep_t;
typedef struct { uint32_t n, mask; uint16_t v[16]; uint32_t smio[16]; } vtab_t;

static struct {
    pol_dpm_t s;
    SMU74_Discrete_DpmTable t;
    uint32_t nvdd;
    struct { uint16_t vdd, cac[3]; } lk[POL_PP_MAX_VDD];
    uint32_t nsd, nmd;
    dep_t sd[POL_PP_MAX_LEVELS], md[POL_PP_MAX_LEVELS];
    vtab_t vddc, vddci, mvdd;
    uint32_t bif[POL_PP_MAX_LEVELS + 1];
    uint8_t rpost[NUM_SCLK_RANGE];
    uint32_t rlo[NUM_SCLK_RANGE], rhi[NUM_SCLK_RANGE];
    int spll_shutdown, cks;
} g;
static char g_why[120] = "not built";

static uint16_t be16(uint32_t v) { return (uint16_t)((v & 0xff) << 8 | (v >> 8 & 0xff)); }
static uint32_t be32(uint32_t v) { return (v & 0xff) << 24 | (v & 0xff00) << 8 | (v >> 8 & 0xff00) | v >> 24; }
static uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static int fail(char* why, int cap, const char* msg) { kstrlcpy(g_why, msg, sizeof(g_why)); kstrlcpy(why, msg, (size_t)cap); return -1; }

/* ── the BIOS ─────────────────────────────────────────────────────────── */

/* VoltageObjectInfo 3.1's object for a rail controlled that way (atomctrl_lookup_voltage_type_v3), its size */
static const uint8_t* vobj(radeon_t* r, uint8_t type, uint8_t mode, uint16_t* osize) {
    uint16_t size;
    uint8_t frev, crev;
    const uint8_t* t = rad_atom_data(r, GetIndexIntoMasterTable(DATA, VoltageObjectInfo), &size, &frev, &crev);
    if (!t || frev != 3) return NULL;
    uint32_t off = sizeof(ATOM_COMMON_TABLE_HEADER);
    for (int guard = 0; guard < 32 && off + sizeof(ATOM_VOLTAGE_OBJECT_HEADER_V3) <= size; guard++) {
        const ATOM_VOLTAGE_OBJECT_HEADER_V3* o = (const ATOM_VOLTAGE_OBJECT_HEADER_V3*)(t + off);
        if (o->usSize < sizeof(*o) || off + o->usSize > size) break;
        if (o->ucVoltageType == type && o->ucVoltageMode == mode) { *osize = o->usSize; return t + off; }
        off += o->usSize;
    }
    return NULL;
}
static uint8_t control(radeon_t* r, uint8_t type) {
    uint16_t n;
    if (vobj(r, type, VOLTAGE_OBJ_SVID2, &n)) return POL_VC_SVID2;
    if (vobj(r, type, VOLTAGE_OBJ_GPIO_LUT, &n)) return POL_VC_GPIO;
    return POL_VC_NONE;
}
/* a GPIO object's table (atomctrl_get_voltage_table_v3): 0, or -1 */
static int gpio_table(radeon_t* r, uint8_t type, vtab_t* v) {
    uint16_t n;
    const uint8_t* o = vobj(r, type, VOLTAGE_OBJ_GPIO_LUT, &n);
    memset(v, 0, sizeof(*v));
    if (!o || n < 12) return -1;
    uint32_t cnt = o[5];
    if (cnt > 16 || 12 + cnt * 6 > n) return -1;
    v->mask = le32(o + 8);
    v->n = cnt;
    for (uint32_t i = 0; i < cnt; i++) { v->smio[i] = le32(o + 12 + 6 * i); v->v[i] = le16(o + 16 + 6 * i); }
    return 0;
}
/* phm_trim_voltage_table_to_fit_state_table: the highest max */
static void trim_fit(vtab_t* v, uint32_t max) {
    if (v->n <= max) return;
    uint32_t d = v->n - max;
    for (uint32_t i = 0; i < max && i + d < 16; i++) { v->v[i] = v->v[i + d]; v->smio[i] = v->smio[i + d]; }
    v->n = max;
}
/* an SVI2 rail's table from the memory levels (phm_get_svi2_*_voltage_table: duplicates out) */
static void svi2_table(vtab_t* v, int mvdd) {
    memset(v, 0, sizeof(*v));
    for (uint32_t i = 0; i < g.nmd; i++) {
        uint16_t x = mvdd ? g.md[i].mvdd : g.md[i].vddci;
        uint32_t j = 0;
        while (j < v->n && v->v[j] != x) j++;
        if (j == v->n) v->v[v->n++] = x;
    }
}

/* a pin of the GPIO_Pin_LUT (atomctrl_get_pp_assign_pin): its bit, or -1 */
static int gpio_pin(radeon_t* r, uint8_t id) {
    uint16_t size;
    uint8_t frev, crev;
    const uint8_t* t = rad_atom_data(r, GetIndexIntoMasterTable(DATA, GPIO_Pin_LUT), &size, &frev, &crev);
    if (!t) return -1;
    for (uint32_t off = sizeof(ATOM_COMMON_TABLE_HEADER); off + sizeof(ATOM_GPIO_PIN_ASSIGNMENT) <= size; off += sizeof(ATOM_GPIO_PIN_ASSIGNMENT)) {
        const ATOM_GPIO_PIN_ASSIGNMENT* a = (const ATOM_GPIO_PIN_ASSIGNMENT*)(t + off);
        if (a->ucGPIO_ID == id) return a->ucGpioPinBitShift;
    }
    return -1;
}

/* GetVoltageInfo's EVV voltage for a leakage ID at an engine clock
 * (atomctrl_get_voltage_evv_on_sclk_ai): mV - the BIOS gives 0.01 mV, as
 * Linux's phm_get_voltage_evv_on_sclk takes it on Polaris - or 0 if it
 * failed; *ok 2: the table ran but left its parameters as they were (no
 * result. A real RX 580's did: the input read back, "42783234 mV" - its table
 * multiplies and divides in 64 bits, opcodes the interpreter did not know
 * then and ended the table at; they are in third_party/radeon/atom.c now) */
static uint32_t evv(radeon_t* r, uint16_t id, uint32_t sclk, int* ok) {
    union { GET_VOLTAGE_INFO_INPUT_PARAMETER_V1_3 in; GET_EVV_VOLTAGE_INFO_OUTPUT_PARAMETER_V1_3 out; } p;
    memset(&p, 0, sizeof(p));
    p.in.ucVoltageType = VOLTAGE_TYPE_VDDC;
    p.in.ucVoltageMode = ATOM_GET_VOLTAGE_EVV_VOLTAGE;
    p.in.usVoltageLevel = id;
    p.in.ulSCLKFreq = sclk;
    uint32_t in0;
    memcpy(&in0, &p, 4);
    *ok = rad_atom_exec(r, GetIndexIntoMasterTable(COMMAND, GetVoltageInfo), &p, sizeof(p)) == 0;
    if (*ok && p.out.ulVoltageLevel == in0) { *ok = 2; return 0; }
    return *ok ? p.out.ulVoltageLevel / 100 : 0;
}

/* the engine PLL's settings for a clock (polaris10_calculate_sclk_params), in host order */
static void sclk_params(radeon_t* r, uint32_t clock, SMU_SclkSetting* s) {
    memset(s, 0, sizeof(*s));
    s->SclkFrequency = clock;
    union { COMPUTE_GPU_CLOCK_INPUT_PARAMETERS_V1_7 in; COMPUTE_GPU_CLOCK_OUTPUT_PARAMETERS_V1_7 out; } p;   /* (the clock in: the output's ulClock, as Linux) */
    memset(&p, 0, sizeof(p));
    p.out.ulClock.ulClock = clock;
    p.out.ulClock.ucPostDiv = COMPUTE_GPUCLK_INPUT_FLAG_SCLK;
    if (rad_atom_exec(r, GetIndexIntoMasterTable(COMMAND, ComputeMemoryEnginePLL), &p, sizeof(p)) == 0) {
        s->Fcw_int = p.out.usSclk_fcw_int;
        s->Fcw_frac = p.out.usSclk_fcw_frac;
        s->Pcc_fcw_int = p.out.usPcc_fcw_int;
        s->PllRange = p.out.ucSclkPllRange;
        s->Sclk_slew_rate = 0x400;
        s->Pcc_up_slew_rate = p.out.usPcc_fcw_slew_frac;
        s->Pcc_down_slew_rate = 0xffff;
        s->SSc_En = p.out.ucSscEnable;
        s->Fcw1_int = p.out.usSsc_fcw1_int;
        s->Fcw1_frac = p.out.usSsc_fcw1_frac;
        s->Sclk_ss_slew_rate = p.out.usSsc_fcw_slew_frac;
        g.s.pll_bios++;
        return;
    }
    /* Linux's own: the range the clock is in, 10 % PCC, 2 % spread */
    uint32_t ref = g.s.xclk ? g.s.xclk : 1;
    for (uint32_t i = 0; i < NUM_SCLK_RANGE; i++)
        if (clock > g.rlo[i] && clock <= g.rhi[i]) { s->PllRange = (uint8_t)i; break; }
    uint32_t pd = g.rpost[s->PllRange], x = clock << pd;
    s->Fcw_int = (uint16_t)(x / ref);
    s->Fcw_frac = (uint16_t)(((x % ref) << 16) / ref);     /* ((x << 16) / ref) & 0xffff, in 32 bits */
    uint32_t pcc = clock - clock * 10 / 100;
    s->Pcc_fcw_int = (uint16_t)((pcc << pd) / ref);
    uint32_t ss = clock - clock * 2 / 100;
    s->SSc_En = 1;
    s->Fcw1_int = (uint16_t)((ss << pd) / ref);
    s->Fcw1_frac = (uint16_t)((((ss << pd) % ref) << 16) / ref);
}
static void sclk_be(SMU_SclkSetting* s) {
    s->SclkFrequency = be32(s->SclkFrequency);
    s->Fcw_int = be16(s->Fcw_int); s->Fcw_frac = be16(s->Fcw_frac); s->Pcc_fcw_int = be16(s->Pcc_fcw_int);
    s->Sclk_slew_rate = be16(s->Sclk_slew_rate); s->Pcc_up_slew_rate = be16(s->Pcc_up_slew_rate);
    s->Pcc_down_slew_rate = be16(s->Pcc_down_slew_rate); s->Fcw1_int = be16(s->Fcw1_int);
    s->Fcw1_frac = be16(s->Fcw1_frac); s->Sclk_ss_slew_rate = be16(s->Sclk_ss_slew_rate);
}
/* the DFS divider for a clock (atomctrl_get_dfs_pll_dividers_vi): 0, or -1 */
static int dfs(radeon_t* r, uint32_t clock, uint8_t* post) {
    union { COMPUTE_GPU_CLOCK_INPUT_PARAMETERS_V1_6 in; COMPUTE_GPU_CLOCK_OUTPUT_PARAMETERS_V1_6 out; } p;
    memset(&p, 0, sizeof(p));
    p.out.ulClock.ulClock = clock;
    p.out.ulClock.ucPostDiv = COMPUTE_GPUCLK_INPUT_FLAG_DEFAULT_GPUCLK;
    if (rad_atom_exec(r, GetIndexIntoMasterTable(COMMAND, ComputeMemoryEnginePLL), &p, sizeof(p)) != 0) return -1;
    *post = (uint8_t)p.out.ulClock.ucPostDiv;
    return 0;
}

/* ── the levels' voltages ─────────────────────────────────────────────── */

static uint16_t closest_vddci(int v) {
    if (!g.vddci.n) return 0;
    for (uint32_t i = 0; i < g.vddci.n; i++) if (g.vddci.v[i] >= v) return g.vddci.v[i];
    return g.vddci.v[g.vddci.n - 1];
}
/* polaris10_get_dependency_volt_by_clk: the first level at or above the clock (past the last: the last) */
static int volt_by_clk(const dep_t* d, uint32_t n, uint32_t clock, uint32_t* volt, uint32_t* mvdd, uint16_t* vddc) {
    *volt = *mvdd = 0;
    if (!n) return -1;
    uint32_t i = 0;
    while (i < n - 1 && d[i].clk < clock) i++;
    const dep_t* e = &d[i];
    *volt = (uint32_t)e->vddc * VOLTAGE_SCALE << VDDC_SHIFT;
    if (g.s.vddci_ctl == POL_VC_NONE) *volt |= (uint32_t)g.s.boot_vddci * VOLTAGE_SCALE << VDDCI_SHIFT;
    else if (e->vddci) *volt |= (uint32_t)e->vddci * VOLTAGE_SCALE << VDDCI_SHIFT;
    else *volt |= (uint32_t)closest_vddci(e->vddc - VDDC_VDDCI_DELTA) * VOLTAGE_SCALE << VDDCI_SHIFT;
    if (g.s.mvdd_ctl == POL_VC_NONE) *mvdd = (uint32_t)g.s.boot_mvdd * VOLTAGE_SCALE;
    else if (e->mvdd) *mvdd = (uint32_t)e->mvdd * VOLTAGE_SCALE;
    *volt |= 1u << PHASES_SHIFT;
    if (vddc) *vddc = e->vddc;
    return 0;
}

/* smu7_get_sleep_divider_id_from_clock (no display asking a floor) */
static uint8_t sleep_div(uint32_t clock) {
    if (clock < MIN_ENGINE_CLOCK) return 0;
    uint8_t i;
    for (i = MAX_DEEPSLEEP_DIV; ; i--) if ((clock >> i) >= MIN_ENGINE_CLOCK || i == 0) break;
    return i;
}
static uint8_t lanes_code(uint8_t lanes) {           /* encode_pcie_lane_width */
    static const uint8_t L[17] = { 0, 1, 2, 0, 3, 0, 0, 0, 4, 0, 0, 0, 5, 0, 0, 0, 6 };
    return lanes <= 16 ? L[lanes] : 0;
}
static uint8_t vid(uint16_t mv) { return (uint8_t)((6200 - mv * VOLTAGE_SCALE) / 25); }   /* convert_to_vid */

/* ── the stages ───────────────────────────────────────────────────────── */

/* the chip, its rails, the boot state (smu7_init_dpm_defaults, smu7_dpm_patch_boot_state) */
static int setup(radeon_t* r, const pol_pp_t* p, char* why, int cap) {
    pol_dpm_t* s = &g.s;
    uint32_t rv = pci_read32(r->pci.bus, r->pci.dev, r->pci.fn, 0x08);
    uint32_t sub = pci_read32(r->pci.bus, r->pci.dev, r->pci.fn, 0x2c);
    s->rev = (uint8_t)rv;
    uint16_t dev = r->pci.device;
    if (r->family == CHIP_POLARIS10)
        s->kicker = (dev == 0x67df && (s->rev == 0xe0 || s->rev == 0xe3 || s->rev == 0xe4 || s->rev == 0xe5 || s->rev == 0xe7 || s->rev == 0xef))
                    || (dev == 0x6fdf && s->rev == 0xef);
    else if (r->family == CHIP_POLARIS11)
        s->kicker = (dev == 0x67ef && (s->rev == 0xe0 || s->rev == 0xe2 || s->rev == 0xe5))
                    || (dev == 0x67ff && (s->rev == 0xcf || s->rev == 0xef || s->rev == 0xff));
    /* the working copies */
    g.nvdd = p->nvdd;
    for (uint32_t i = 0; i < p->nvdd; i++) {
        g.lk[i].vdd = p->vdd[i];
        for (int k = 0; k < 3; k++) g.lk[i].cac[k] = p->vdd_cac[i][k];
    }
    g.nsd = p->nsclk;
    for (uint32_t i = 0; i < p->nsclk; i++) {
        g.sd[i].clk = p->sclk[i].clk; g.sd[i].ind = p->sclk[i].vdd_ind; g.sd[i].cks = p->sclk[i].enabled;
        if (g.sd[i].ind >= g.nvdd) return fail(why, cap, "an engine level's voltage is past the lookup table");
    }
    g.nmd = p->nmclk;
    for (uint32_t i = 0; i < p->nmclk; i++) {
        g.md[i].clk = p->mclk[i].clk; g.md[i].ind = p->mclk[i].vdd_ind;
        g.md[i].vddci = p->mclk[i].vddci; g.md[i].mvdd = p->mclk[i].mvdd;
        if (g.md[i].ind >= g.nvdd) return fail(why, cap, "a memory level's voltage is past the lookup table");
    }
    /* smu7_patch_voltage_workaround: three RX 480 boards' (revision C7) top memory level */
    uint16_t sv = (uint16_t)sub, sd = (uint16_t)(sub >> 16);
    if (r->family == CHIP_POLARIS10 && s->rev == 0xc7 && g.nmd &&
        ((sd == 0xb37 && sv == 0x1002) || (sd == 0x4a8 && sv == 0x1043) || (sd == 0x9480 && sv == 0x1682)) &&
        g.lk[g.md[g.nmd - 1].ind].vdd < 1000) {
        for (uint32_t i = 0; i < g.nvdd; i++)
            if (g.lk[i].vdd < 0xff01 && g.lk[i].vdd >= 1000) { g.md[g.nmd - 1].ind = (uint8_t)i; break; }
    }
    /* the rails */
    s->vddc_ctl = control(r, VOLTAGE_TYPE_VDDC);
    if (p->caps & ATOM_TONGA_PP_PLATFORM_CAP_MVDD_CONTROL) s->mvdd_ctl = control(r, VOLTAGE_TYPE_MVDDC);
    if (p->caps & ATOM_TONGA_PP_PLATFORM_CAP_VDDCI_CONTROL) s->vddci_ctl = control(r, VOLTAGE_TYPE_VDDCI);
    if (r->family == CHIP_POLARIS12 || s->kicker) {
        uint16_t n;
        const uint8_t* o = vobj(r, VOLTAGE_TYPE_VDDC, VOLTAGE_OBJ_SVID2, &n);
        uint16_t t3 = o && n >= 6 ? (uint16_t)(le16(o + 4) >> 5 & 3) : 0;   /* (usLoadLine_PSI's PSI1, PSI0_EN) */
        s->phase_shed = (uint8_t)(((t3 << 1) | (t3 >> 1)) & 3);
    }
    g.cks = p->cks_amount != 0;
    g.spll_shutdown = r->family != CHIP_POLARIS10;
    /* the boot state: FirmwareInfo (2.2's fields) */
    uint16_t size;
    uint8_t frev, crev;
    const uint8_t* fi = rad_atom_data(r, GetIndexIntoMasterTable(DATA, FirmwareInfo), &size, &frev, &crev);
    if (!fi || size < sizeof(ATOM_FIRMWARE_INFO_V2_2)) return fail(why, cap, "the video BIOS's FirmwareInfo is missing or short");
    const ATOM_FIRMWARE_INFO_V2_2* f = (const ATOM_FIRMWARE_INFO_V2_2*)fi;
    s->boot_sclk = f->ulDefaultEngineClock;
    s->boot_mclk = f->ulDefaultMemoryClock;
    s->boot_vddc = f->usBootUpVDDCVoltage;
    s->boot_vddci = f->usBootUpVDDCIVoltage;
    s->boot_mvdd = f->usBootUpMVDDCVoltage;
    /* the reference clock (vi_get_xclk) */
    s->xclk = f->usCoreReferenceClock;
    if (rad_smc_rd(r, ixCG_CLKPIN_CNTL_2) & MUX_TCLK_TO_XCLK) s->xclk = 1000;
    else if (rad_smc_rd(r, ixCG_CLKPIN_CNTL) & XTALIN_DIVIDE) s->xclk /= 4;
    s->gddr5 = (rad_rd(r, mmMC_SEQ_MISC0) >> 28) == 5;
    return 0;
}

/* EVV (smu7_get_evv_voltages) and the tables patched (smu7_complete_dependency_tables) */
static int leakage(radeon_t* r, char* why, int cap) {
    pol_dpm_t* s = &g.s;
    for (uint16_t i = 0; i < 8; i++) {
        uint16_t id = (uint16_t)(ATOM_VIRTUAL_VOLTAGE_ID0 + i);
        uint32_t e = 0;
        while (e < g.nsd && g.lk[g.sd[e].ind].vdd != id) e++;
        if (e == g.nsd) continue;                        /* (no level uses it) */
        uint32_t sclk = g.sd[e].clk;
        if (g.cks)
            for (uint32_t j = 1; j < g.nsd; j++)
                if (g.sd[j].clk == sclk && !g.sd[j].cks) { sclk += 5000; break; }
        int ok;
        uint32_t mv = evv(r, id, sclk, &ok);
        if (!ok) continue;
        if (ok == 2) {
            ksnprintf(g_why, sizeof(g_why), "EVV: the video BIOS gave no voltage for leakage ID %x (GetVoltageInfo wrote nothing)", id);
            kstrlcpy(why, g_why, (size_t)cap);
            return -1;
        }
        if (mv >= 2000 || mv < 500) {                    /* (Linux refuses 0; nothing below 0.5 V is one either) */
            ksnprintf(g_why, sizeof(g_why), "EVV gave %u mV for leakage ID %x", mv, id);
            kstrlcpy(why, g_why, (size_t)cap);
            return -1;
        }
        if (mv != id) { s->leak_id[s->nleak] = id; s->leak_mv[s->nleak] = (uint16_t)mv; s->nleak++; }
    }
    for (uint32_t i = 0; i < g.nvdd; i++) {
        for (uint32_t k = 0; k < s->nleak; k++)
            if (g.lk[i].vdd == s->leak_id[k]) { g.lk[i].vdd = s->leak_mv[k]; break; }
        /* (Linux goes on with a leakage ID it could not work out as a voltage; that is refused here) */
        if (g.lk[i].vdd >= ATOM_VIRTUAL_VOLTAGE_ID0) {
            ksnprintf(g_why, sizeof(g_why), "leakage ID %x not worked out (EVV)", g.lk[i].vdd);
            kstrlcpy(why, g_why, (size_t)cap);
            return -1;
        }
    }
    for (uint32_t i = 0; i < g.nsd; i++) g.sd[i].vddc = g.lk[g.sd[i].ind].vdd;
    for (uint32_t i = 0; i < g.nmd; i++) g.md[i].vddc = g.lk[g.md[i].ind].vdd;
    /* smu7_sort_lookup_table */
    for (uint32_t i = 0; i + 1 < g.nvdd; i++)
        for (uint32_t j = i + 1; j > 0; j--)
            if (g.lk[j].vdd < g.lk[j - 1].vdd) { __typeof__(g.lk[0]) x = g.lk[j - 1]; g.lk[j - 1] = g.lk[j]; g.lk[j] = x; }
    return 0;
}

/* smu7_construct_voltage_tables */
static int voltage_tables(radeon_t* r, char* why, int cap) {
    pol_dpm_t* s = &g.s;
    memset(&g.mvdd, 0, sizeof(g.mvdd));
    if (s->mvdd_ctl == POL_VC_GPIO && gpio_table(r, VOLTAGE_TYPE_MVDDC, &g.mvdd) != 0) return fail(why, cap, "the MVDD GPIO table is broken");
    if (s->mvdd_ctl == POL_VC_SVID2) svi2_table(&g.mvdd, 1);
    memset(&g.vddci, 0, sizeof(g.vddci));
    if (s->vddci_ctl == POL_VC_GPIO && gpio_table(r, VOLTAGE_TYPE_VDDCI, &g.vddci) != 0) return fail(why, cap, "the VDDCI GPIO table is broken");
    if (s->vddci_ctl == POL_VC_SVID2) svi2_table(&g.vddci, 0);
    memset(&g.vddc, 0, sizeof(g.vddc));
    if (s->vddc_ctl == POL_VC_GPIO && gpio_table(r, VOLTAGE_TYPE_VDDC, &g.vddc) != 0) return fail(why, cap, "the VDDC GPIO table is broken");
    if (s->vddc_ctl == POL_VC_SVID2) {
        g.vddc.n = g.nvdd;
        for (uint32_t i = 0; i < g.nvdd; i++) g.vddc.v[i] = g.lk[i].vdd;
    }
    trim_fit(&g.vddc, SMU74_MAX_LEVELS_VDDC);
    trim_fit(&g.vddci, SMU74_MAX_LEVELS_VDDCI);
    trim_fit(&g.mvdd, SMU74_MAX_LEVELS_MVDD);
    return 0;
}

/* smu7_setup_dpm_tables_v1, smu7_setup_default_pcie_table */
static int dpm_levels(const pol_pp_t* p, char* why, int cap) {
    pol_dpm_t* s = &g.s;
    s->nsclk = s->nmclk = 0;
    for (uint32_t i = 0; i < g.nsd; i++)
        if (!s->nsclk || s->sclk[s->nsclk - 1] != g.sd[i].clk) s->sclk[s->nsclk++] = g.sd[i].clk;
    for (uint32_t i = 0; i < g.nmd; i++)
        if (!s->nmclk || s->mclk[s->nmclk - 1] != g.md[i].clk) s->mclk[s->nmclk++] = g.md[i].clk;
    if (s->nmclk > SMU74_MAX_LEVELS_MEMORY) return fail(why, cap, "more memory levels than the SMC takes");
    /* PCIe: the table's past its first (ULV's), at most 8, then a boot level (gen 1 x16); a gen 3 x16 platform */
    if (p->npcie < 2) return fail(why, cap, "the PowerPlay table has no PCIe levels");
    uint32_t max = p->npcie < SMU74_MAX_LEVELS_LINK ? p->npcie : SMU74_MAX_LEVELS_LINK;
    for (uint32_t i = 1; i < max; i++) {
        s->link[i - 1].gen = p->pcie[i].gen > 2 ? 2 : p->pcie[i].gen;
        s->link[i - 1].lanes = p->pcie[i].lanes;
    }
    s->nlink = max - 1;
    s->link[s->nlink].gen = 0;
    s->link[s->nlink].lanes = 16;
    for (uint32_t i = 0; i < max; i++) g.bif[i] = p->pcie[i].sclk;   /* (polaris10_update_bif_smc_table) */
    return 0;
}

/* polaris10_get_sclk_range_table */
static void range_table(radeon_t* r) {
    SMU74_Discrete_DpmTable* t = &g.t;
    uint16_t size;
    uint8_t frev, crev;
    const uint8_t* b = rad_atom_data(r, GetIndexIntoMasterTable(DATA, SMU_Info), &size, &frev, &crev);
    if (b && size >= sizeof(ATOM_SMU_INFO_V2_1)) {
        const ATOM_SMU_INFO_V2_1* u = (const ATOM_SMU_INFO_V2_1*)b;
        uint32_t n = u->ucSclkEntryNum < NUM_SCLK_RANGE ? u->ucSclkEntryNum : NUM_SCLK_RANGE;
        for (uint32_t i = 0; i < n; i++) {
            const ATOM_SCLK_FCW_RANGE_ENTRY_V1* e = &u->asSclkFcwRangeEntry[i];
            t->SclkFcwRangeTable[i].vco_setting = e->ucVco_setting;
            t->SclkFcwRangeTable[i].postdiv = e->ucPostdiv;
            t->SclkFcwRangeTable[i].fcw_pcc = be16(e->ucFcw_pcc);
            t->SclkFcwRangeTable[i].fcw_trans_upper = be16(e->ucFcw_trans_upper);
            t->SclkFcwRangeTable[i].fcw_trans_lower = be16(e->ucRcw_trans_lower);
            g.rpost[i] = e->ucPostdiv;
        }
        g.s.range_bios = 1;             /* (Linux leaves the ranges' frequencies unset then: range 0 for its own sums) */
        return;
    }
    for (uint32_t i = 0; i < NUM_SCLK_RANGE; i++) {
        g.rlo[i] = (g.s.xclk * RANGE[i].lower) >> RANGE[i].postdiv;
        g.rhi[i] = (g.s.xclk * RANGE[i].upper) >> RANGE[i].postdiv;
        g.rpost[i] = RANGE[i].postdiv;
        t->SclkFcwRangeTable[i].vco_setting = RANGE[i].vco;
        t->SclkFcwRangeTable[i].postdiv = RANGE[i].postdiv;
        t->SclkFcwRangeTable[i].fcw_pcc = be16(RANGE[i].pcc);
        t->SclkFcwRangeTable[i].fcw_trans_upper = be16(RANGE[i].upper);
        t->SclkFcwRangeTable[i].fcw_trans_lower = be16(RANGE[i].lower);
    }
}

/* polaris10_init_smc_table's parts that need nothing of the SMC */
static int build(radeon_t* r, const pol_pp_t* p, char* why, int cap) {
    pol_dpm_t* s = &g.s;
    SMU74_Discrete_DpmTable* t = &g.t;
    memset(t, 0, sizeof(*t));
    /* the voltage tables: VDDCI's and MVDD's GPIO patterns, the CAC voltages (polaris10_populate_smc_voltage_tables) */
    if (s->vddc_ctl != POL_VC_NONE) {
        if (s->vddci_ctl == POL_VC_GPIO) {
            uint32_t n = g.vddci.n < SMU_MAX_SMIO_LEVELS ? g.vddci.n : SMU_MAX_SMIO_LEVELS;
            for (uint32_t l = 0; l < n; l++) {
                t->SmioTable1.Pattern[l].Voltage = be16(g.vddci.v[l] * VOLTAGE_SCALE);
                t->SmioTable1.Pattern[l].Smio = (uint8_t)l;
                t->Smio[l] |= g.vddci.smio[l];
            }
        }
        t->SmioMask1 = g.vddci.mask;
        if (s->mvdd_ctl == POL_VC_GPIO) {
            uint32_t n = g.mvdd.n < SMU_MAX_SMIO_LEVELS ? g.mvdd.n : SMU_MAX_SMIO_LEVELS;
            for (uint32_t l = 0; l < n; l++) {
                t->SmioTable2.Pattern[l].Voltage = be16(g.mvdd.v[l] * VOLTAGE_SCALE);
                t->SmioTable2.Pattern[l].Smio = (uint8_t)l;
                t->Smio[l] |= g.mvdd.smio[l];
            }
            t->SmioMask2 = g.mvdd.mask;
            t->MvddLevelCount = be32(n);
        }
        for (uint32_t c = 0; c < g.nvdd && c < SMU74_MAX_LEVELS_VDDC; c++) {
            uint16_t v = c < g.vddc.n ? g.vddc.v[c] : 0;
            uint32_t k = 0;
            while (k + 1 < g.nvdd && g.lk[k].vdd < v) k++;   /* (phm_get_voltage_index) */
            t->BapmVddcVidLoSidd[c] = vid(g.lk[k].cac[0]);
            t->BapmVddcVidHiSidd[c] = vid(g.lk[k].cac[1]);
            t->BapmVddcVidHiSidd2[c] = vid(g.lk[k].cac[2]);
        }
    }
    if (p->caps & ATOM_TONGA_PP_PLATFORM_CAP_HARDWAREDC) t->SystemFlags |= PPSMC_SYSTEMFLAG_GPIO_DC;
    if (s->gddr5) t->SystemFlags |= PPSMC_SYSTEMFLAG_GDDR5;
    /* ULV */
    if (p->ulv_offset) {
        s->ulv = 1;
        t->Ulv.VddcOffset = be16(p->ulv_offset);
        t->Ulv.VddcOffsetVid = (uint8_t)(p->ulv_offset * 100 / 625);
        t->Ulv.VddcPhase = (r->family == CHIP_POLARIS12 || s->kicker) ? (uint8_t)(s->phase_shed ^ 3) : (uint8_t)(s->phase_shed ? 0 : 1);
    }
    /* the PCIe levels */
    for (uint32_t i = 0; i <= s->nlink; i++) {
        SMU74_Discrete_LinkLevel* l = &t->LinkLevel[i];
        l->PcieGenSpeed = s->link[i].gen;
        l->PcieLaneCount = lanes_code(s->link[i].lanes);
        l->EnabledForActivity = 1;
        l->SPC = PCIE_SPC;
        l->DownThreshold = be32(5);
        l->UpThreshold = be32(30);
    }
    t->LinkLevelCount = (uint8_t)s->nlink;
    /* the engine's levels */
    range_table(r);
    for (uint32_t i = 0; i < s->nsclk; i++) {
        SMU74_Discrete_GraphicsLevel* l = &t->GraphicsLevel[i];
        sclk_params(r, s->sclk[i], &l->SclkSetting);
        uint32_t mv;
        if (volt_by_clk(g.sd, g.nsd, s->sclk[i], &l->MinVoltage, &mv, &s->sclk_mv[i]) != 0) return fail(why, cap, "no engine clock levels");
        l->ActivityLevel = SCLK_ACTIVITY;
        l->EnabledForThrottle = 1;
        l->UpHyst = 0;
        l->DownHyst = 100;
        l->DeepSleepDivId = i <= 1 ? sleep_div(s->sclk[i]) : 0;   /* (deep sleep: levels 0 and 1 only) */
        l->pcieDpmLevel = (uint8_t)(i < s->nlink - 1 ? i : s->nlink - 1);
    }
    if (g.spll_shutdown) t->GraphicsLevel[0].SclkSetting.SSc_En = 0;
    t->GraphicsLevel[0].EnabledForActivity = 1;
    for (uint32_t i = 0; i < s->nsclk; i++) {
        SMU74_Discrete_GraphicsLevel* l = &t->GraphicsLevel[i];
        l->MinVoltage = be32(l->MinVoltage);
        l->ActivityLevel = be16(l->ActivityLevel);
        sclk_be(&l->SclkSetting);
    }
    t->GraphicsDpmLevelCount = (uint8_t)s->nsclk;
    /* the memory's levels */
    int stutter = (rad_rd(r, mmDPG_PIPE_STUTTER_CONTROL) & 1) != 0;
    for (uint32_t i = 0; i < s->nmclk; i++) {
        SMU74_Discrete_MemoryLevel* l = &t->MemoryLevel[i];
        if (!s->mclk[i]) return fail(why, cap, "a memory level of 0 MHz");
        if (volt_by_clk(g.md, g.nmd, s->mclk[i], &l->MinVoltage, &l->MinMvdd, &s->mclk_mv[i]) != 0) return fail(why, cap, "no memory clock levels");
        l->MclkFrequency = be32(s->mclk[i]);
        l->EnabledForThrottle = 1;
        l->UpHyst = 0;
        l->DownHyst = 100;
        l->ActivityLevel = be16(MCLK_ACTIVITY);
        l->StutterEnable = s->mclk[i] <= MSTUTTER_THRESHOLD && stutter;
        l->DisplayWatermark = PPSMC_DISPLAY_WATERMARK_LOW;
        if (i == s->nmclk - 1) { l->DisplayWatermark = PPSMC_DISPLAY_WATERMARK_HIGH; l->EnabledForActivity = 1; }
        l->MinMvdd = be32(l->MinMvdd);
        l->MinVoltage = be32(l->MinVoltage);
    }
    t->MemoryLevel[0].ActivityLevel = be16(0x1f);
    t->MemoryDpmLevelCount = (uint8_t)s->nmclk;
    /* ACPI: the boot clocks */
    uint32_t mv;
    volt_by_clk(g.sd, g.nsd, s->boot_sclk, &t->ACPILevel.MinVoltage, &mv, NULL);
    sclk_params(r, s->boot_sclk, &t->ACPILevel.SclkSetting);
    t->ACPILevel.MinVoltage = be32(t->ACPILevel.MinVoltage);
    sclk_be(&t->ACPILevel.SclkSetting);
    t->MemoryACPILevel.MclkFrequency = be32(s->boot_mclk);
    volt_by_clk(g.md, g.nmd, s->boot_mclk, &t->MemoryACPILevel.MinVoltage, &mv, NULL);
    t->MemoryACPILevel.MinVoltage = be32(t->MemoryACPILevel.MinVoltage);
    /* (polaris10_populate_mvdd_value for clock 0: the MVDD table's first, unscaled - as Linux) */
    t->MemoryACPILevel.MinMvdd = s->mvdd_ctl != POL_VC_NONE && g.mvdd.n ? be32(g.mvdd.v[0]) : 0;
    t->MemoryACPILevel.DownHyst = 100;
    t->MemoryACPILevel.ActivityLevel = be16(MCLK_ACTIVITY);
    /* the boot level (polaris10_populate_smc_boot_level, then _initailial_state's over it) */
    for (uint32_t i = 0; i < s->nsclk; i++) if (s->sclk[i] == s->boot_sclk) t->GraphicsBootLevel = (uint8_t)i;
    for (uint32_t i = 0; i < s->nmclk; i++) if (s->mclk[i] == s->boot_mclk) t->MemoryBootLevel = (uint8_t)i;
    t->BootVddc = be16(s->boot_vddc * VOLTAGE_SCALE);
    t->BootVddci = be16(s->boot_vddci * VOLTAGE_SCALE);
    t->BootMVdd = be16(s->boot_mvdd * VOLTAGE_SCALE);
    for (uint32_t i = 0; i < g.nsd; i++) if (g.sd[i].clk >= s->boot_sclk) { t->GraphicsBootLevel = (uint8_t)i; break; }
    for (uint32_t i = 0; i < g.nmd; i++) if (g.md[i].clk >= s->boot_mclk) { t->MemoryBootLevel = (uint8_t)i; break; }
    s->graphics_boot = t->GraphicsBootLevel;
    s->memory_boot = t->MemoryBootLevel;
    /* BAPM (polaris10_populate_bapm_parameters_in_dpm_table: the one defaults set) */
    t->DefaultTdp = be16(p->tdp * 128u);
    t->TargetTdp = be16(p->tdp * 128u);
    t->TemperatureLimitEdge = be16(p->tjmax * Q88);
    t->TemperatureLimitHotspot = be16(p->hotspot_limit * Q88);
    t->FanGainEdge = be16(p->fan.gain_edge * 4096u / 100);
    t->FanGainHotspot = be16(p->fan.gain_hotspot * 4096u / 100);
    for (int i = 0; i < SMU74_DTE_ITERATIONS; i++)
        for (int j = 0; j < SMU74_DTE_SOURCES; j++) {
            t->BAPMTI_R[i][j][0] = be16(BAPMTI_R[i * SMU74_DTE_SOURCES + j]);
            t->BAPMTI_RC[i][j][0] = be16(BAPMTI_RC[i * SMU74_DTE_SOURCES + j]);
        }
    /* the rest */
    t->CurrSclkPllRange = be32(0xff);
    t->GraphicsVoltageChangeEnable = 1;
    t->GraphicsThermThrottleEnable = 1;
    t->GraphicsInterval = 1;
    t->VoltageInterval = 1;
    t->ThermalInterval = 1;
    t->TemperatureLimitHigh = be16(p->tjmax * Q88);
    t->TemperatureLimitLow = be16((p->tjmax - 1u) * Q88);
    t->MemoryVoltageChangeEnable = 1;
    t->MemoryInterval = 1;
    t->MemoryThermThrottleEnable = 1;
    t->PCIeBootLinkLevel = 0;
    t->PCIeGenInterval = 1;
    /* the regulator (polaris10_populate_vr_config) */
    uint32_t vr = VR_MERGED_WITH_VDDC << VRCONF_VDDGFX_SHIFT;
    if (s->vddc_ctl == POL_VC_SVID2) vr |= VR_SVI2_PLANE_1;
    else return fail(why, cap, "VDDC is not set over SVI2");   /* (merged mode needs it) */
    vr |= (uint32_t)(s->vddci_ctl == POL_VC_SVID2 ? VR_SVI2_PLANE_2 : s->vddci_ctl == POL_VC_GPIO ? VR_SMIO_PATTERN_1 : VR_STATIC_VOLTAGE) << VRCONF_VDDCI_SHIFT;
    vr |= (uint32_t)(s->mvdd_ctl == POL_VC_SVID2 ? VR_SVI2_PLANE_2 : VR_STATIC_VOLTAGE) << VRCONF_MVDD_SHIFT;
    t->VRConfig = vr;
    t->ThermGpio = 17;
    t->SclkStepSize = be32(0x4000);
    /* the GPIO pins the SMC watches */
    int pin = gpio_pin(r, VDDC_VRHOT_GPIO_PINID);
    int vrhot = pin >= 0;
    t->VRHotGpio = vrhot ? (uint8_t)pin : UNUSED_GPIO_PIN;
    pin = gpio_pin(r, PP_AC_DC_SWITCH_GPIO_PINID);
    t->AcDcGpio = pin >= 0 ? (uint8_t)pin : UNUSED_GPIO_PIN;
    pin = gpio_pin(r, THERMAL_INT_OUTPUT_GPIO_PINID);
    if (pin >= 0) {
        t->ThermOutGpio = (uint8_t)pin;
        t->ThermOutPolarity = (rad_rd(r, mmGPIOPAD_A) & (1u << pin)) == 0;   /* (the BIOS left it inactive) */
        t->ThermOutMode = vrhot && (p->caps & ATOM_TONGA_PP_PLATFORM_COMBINE_PCC_WITH_THERMAL_SIGNAL) ? SMU7_THERM_OUT_MODE_THERM_VRHOT : SMU7_THERM_OUT_MODE_THERM_ONLY;
    } else {
        t->ThermOutGpio = 17;
        t->ThermOutPolarity = 1;
        t->ThermOutMode = SMU7_THERM_OUT_MODE_DISABLE;
    }
    /* the PCIe levels' BIF clock dividers (ULV's first) */
    for (uint32_t i = 0; i <= s->nlink; i++) {
        uint8_t post;
        if (dfs(r, g.bif[i], &post) != 0) return fail(why, cap, "the BIOS's ComputeMemoryEnginePLL failed for a PCIe level");
        if (i == 0) t->Ulv.BifSclkDfs = be16(post);
        else t->LinkLevel[i - 1].BifSclkDfs = be16(post);
    }
    for (int i = 0; i < SMU74_MAX_ENTRIES_SMIO; i++) t->Smio[i] = be32(t->Smio[i]);
    t->SystemFlags = be32(t->SystemFlags);
    t->VRConfig = be32(t->VRConfig);
    t->SmioMask1 = be32(t->SmioMask1);
    t->SmioMask2 = be32(t->SmioMask2);
    return 0;
}

int pol_dpm_build(radeon_t* r, char* why, int cap) {
    memset(&g, 0, sizeof(g));
    const pol_pp_t* p = pol_pm_table();
    if (!p) return fail(why, cap, "no PowerPlay table read");
    if (!p->have_power_tune) return fail(why, cap, "the PowerPlay table has no power tune limits");
    if (setup(r, p, why, cap) != 0 || leakage(r, why, cap) != 0 || voltage_tables(r, why, cap) != 0 ||
        dpm_levels(p, why, cap) != 0 || build(r, p, why, cap) != 0) {
        memset(&g, 0, sizeof(g));
        return -1;
    }
    g.s.ok = 1;
    ksnprintf(g_why, sizeof(g_why), "DPM table built: %u engine, %u memory, %u PCIe levels (not sent - stage 2b)", g.s.nsclk, g.s.nmclk, g.s.nlink);
    kstrlcpy(why, g_why, (size_t)cap);
    return 0;
}

const pol_dpm_t* pol_dpm_state(void) { return g.s.ok ? &g.s : NULL; }
const struct SMU74_Discrete_DpmTable* pol_dpm_table(void) { return g.s.ok ? &g.t : NULL; }

void pol_dpm_info(char* buf, int cap) {
    int n = 0;
    if (cap <= 0) return;
    buf[0] = 0;
    if (!g.s.ok) { ksnprintf(buf, (size_t)cap, "  DPM table: %s\n", g_why); return; }
    const pol_dpm_t* s = &g.s;
    static const char* VC[3] = { "fixed", "GPIO table", "SVI2" };
    n += ksnprintf(buf + n, (size_t)(cap - n), "  DPM table (built, not sent to the SMC - stage 2b; %s%s, revision %x):\n",
                   s->kicker ? "a kicker part" : "not a kicker part", s->gddr5 ? ", GDDR5" : "", s->rev);
    n += ksnprintf(buf + n, (size_t)(cap - n), "    engine:");
    for (uint32_t i = 0; i < s->nsclk && n < cap; i++)
        n += ksnprintf(buf + n, (size_t)(cap - n), "%s %u MHz %u mV", i ? "," : "", s->sclk[i] / 100, s->sclk_mv[i]);
    if (n < cap) n += ksnprintf(buf + n, (size_t)(cap - n), "\n    memory:");
    for (uint32_t i = 0; i < s->nmclk && n < cap; i++)
        n += ksnprintf(buf + n, (size_t)(cap - n), "%s %u MHz %u mV", i ? "," : "", s->mclk[i] / 100, s->mclk_mv[i]);
    if (n < cap) n += ksnprintf(buf + n, (size_t)(cap - n), "\n    PCIe:");
    for (uint32_t i = 0; i <= s->nlink && n < cap; i++)
        n += ksnprintf(buf + n, (size_t)(cap - n), "%s gen %u x%u%s", i ? "," : "", s->link[i].gen + 1, s->link[i].lanes, i == s->nlink ? " (boot)" : "");
    if (n < cap) n += ksnprintf(buf + n, (size_t)(cap - n), "\n    boot: %u / %u MHz (levels %u / %u), VDDC %u mV; ULV %s",
                                s->boot_sclk / 100, s->boot_mclk / 100, s->graphics_boot, s->memory_boot, s->boot_vddc, s->ulv ? "on" : "off");
    for (uint32_t i = 0; i < s->nleak && n < cap; i++)
        n += ksnprintf(buf + n, (size_t)(cap - n), "%s leakage %x = %u mV", i ? "," : ";", s->leak_id[i], s->leak_mv[i]);
    if (n < cap)
        ksnprintf(buf + n, (size_t)(cap - n), "\n    VDDC by %s, VDDCI %s, MVDD %s; engine PLL: %u settings from the BIOS, ranges from %s\n",
                  VC[s->vddc_ctl], VC[s->vddci_ctl], VC[s->mvdd_ctl], s->pll_bios, s->range_bios ? "its SMU_Info" : "Linux's table");
}
