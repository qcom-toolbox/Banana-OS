/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Polaris (RX 400 / 500) power management, stage 1 of GPU.md section 9's
 * plan: what the card's video BIOS says about its power states, read and
 * shown - nothing on the card is changed. After Linux 4.19's
 * process_pptables_v1_0.c (the PowerPlay table: pptable_v1_0.h, vendored),
 * ppatomctrl.c's look at VoltageObjectInfo and smu7_smumgr.c's
 * smu7_is_smc_ram_running (MIT):
 *   - the engine's (SCLK) and the memory's (MCLK) clock levels with their
 *     voltages (the VDDC lookup table: millivolts, or a leakage ID the BIOS
 *     works out per chip - EVV, stage 2), the PCIe levels, the hard limits
 *     and the overdrive ones, the power tune limits (TDP, TDC, the most the
 *     board delivers, the temperature limits), the thermal controller and
 *     the fan's curve;
 *   - how VDDC, VDDCI and MVDD are controlled (SVI2, a GPIO table...);
 *   - whether the SMC runs firmware loaded into its RAM, and in which mode.
 * Stage 2 loads the SMC's firmware and starts DPM with these tables - the
 * fan's and the thermal ones with them, as one piece. */
#include "radeon.h"
#include "polaris_pm.h"
#include "kstring.h"
#include "serial.h"
#include "../third_party/radeon/atom-types.h"
#include "../third_party/amdgpu/atombios.h"
#include "../third_party/amdgpu/pptable_v1_0.h"

#define ixSMC_SYSCON_CLOCK_CNTL_0 0x80000004u    /* (smu_7_1_3_d.h) */
#define ixSMC_PC_C                0x80000370u
#define ixSMU_FIRMWARE            0xe00030a4u
#define SMC_CK_DISABLE            0x1u           /* (smu_7_1_3_sh_mask.h) */
#define SMU_FIRMWARE_SMU_MODE     0x10000u
#define SMU_FIRMWARE_SMU_SEL      0x20000u

static pol_pp_t g_pp;
static char g_why[120] = "not read";

static uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* a sub-table at off from the table's start, n bytes of it there: its bytes, or NULL */
static const uint8_t* sub(const uint8_t* t, uint16_t size, uint16_t off, uint32_t n) {
    if (!off || (uint32_t)off + n > size) return NULL;
    return t + off;
}

static int parse(const uint8_t* t, uint16_t size, char* why, int cap) {
    pol_pp_t* p = &g_pp;
    if (size < sizeof(ATOM_Tonga_POWERPLAYTABLE)) { kstrlcpy(why, "the PowerPlay table is too short", (size_t)cap); return -1; }
    const ATOM_Tonga_POWERPLAYTABLE* h = (const ATOM_Tonga_POWERPLAYTABLE*)t;
    p->format = h->sHeader.ucTableFormatRevision;
    p->content = h->sHeader.ucTableContentRevision;
    /* check_powerplay_tables */
    if (p->format < ATOM_Tonga_TABLE_REVISION_TONGA) { ksnprintf(why, (size_t)cap, "PowerPlay table format %u (not Tonga's 7 or later)", p->format); return -1; }
    const uint8_t* states = sub(t, size, h->usStateArrayOffset, 2);
    if (!states || !states[1]) { kstrlcpy(why, "the PowerPlay table has no states", (size_t)cap); return -1; }
    p->caps = h->ulPlatformCaps;
    p->od_sclk = h->ulMaxODEngineClock;
    p->od_mclk = h->ulMaxODMemoryClock;
    p->power_control_limit = h->usPowerControlLimit;
    /* the VDDC lookup table (get_vddc_lookup_table) */
    uint32_t nvdd = 0;
    uint16_t vdd[POL_PP_MAX_VDD];
    const uint8_t* vl = sub(t, size, h->usVddcLookupTableOffset, 2);
    if (vl) {
        nvdd = vl[1];
        if (nvdd > POL_PP_MAX_VDD || !sub(t, size, h->usVddcLookupTableOffset, 2 + nvdd * (uint32_t)sizeof(ATOM_Tonga_Voltage_Lookup_Record))) {
            kstrlcpy(why, "the VDDC lookup table runs past the PowerPlay table", (size_t)cap); return -1;
        }
        for (uint32_t i = 0; i < nvdd; i++) {
            const uint8_t* e = vl + 2 + i * sizeof(ATOM_Tonga_Voltage_Lookup_Record);
            vdd[i] = le16(e);
            for (int k = 0; k < 3; k++) p->vdd_cac[i][k] = le16(e + 2 + 2 * k);   /* (usCACLow / Mid / High) */
        }
    }
    p->ulv_offset = h->usUlvVoltageOffset;
    p->nvdd = nvdd;
    for (uint32_t i = 0; i < nvdd; i++) p->vdd[i] = vdd[i];
    /* SCLK levels (get_sclk_voltage_dependency_table: Tonga's records, or Polaris's from revision 1) */
    const uint8_t* sc = sub(t, size, h->usSclkDependencyTableOffset, 2);
    if (!sc || !sc[1]) { kstrlcpy(why, "the PowerPlay table has no engine clock levels", (size_t)cap); return -1; }
    uint32_t rs = sc[0] < 1 ? (uint32_t)sizeof(ATOM_Tonga_SCLK_Dependency_Record) : (uint32_t)sizeof(ATOM_Polaris_SCLK_Dependency_Record);
    if (sc[1] > POL_PP_MAX_LEVELS || !sub(t, size, h->usSclkDependencyTableOffset, 2 + sc[1] * rs)) {
        kstrlcpy(why, "the engine clock table runs past the PowerPlay table", (size_t)cap); return -1;
    }
    p->sclk_rev = sc[0];
    p->nsclk = sc[1];
    for (uint32_t i = 0; i < p->nsclk; i++) {
        const uint8_t* e = sc + 2 + i * rs;
        p->sclk[i].clk = le32(e + 3);
        p->sclk[i].vdd_ind = e[0];
        p->sclk[i].vddc = e[0] < nvdd ? vdd[e[0]] : 0;
        p->sclk[i].enabled = (e[10] & 0x80) == 0;              /* (ucCKSVOffsetandDisable's bit 7: CKS off) */
        p->sclk[i].cks_voffset = e[10] & 0x7f;
        p->sclk[i].offset = sc[0] < 1 ? 0 : le32(e + 11);     /* (ulSclkOffset) */
    }
    /* MCLK levels (get_mclk_voltage_dependency_table) */
    const uint8_t* mc = sub(t, size, h->usMclkDependencyTableOffset, 2);
    if (!mc || !mc[1]) { kstrlcpy(why, "the PowerPlay table has no memory clock levels", (size_t)cap); return -1; }
    uint32_t rm = sizeof(ATOM_Tonga_MCLK_Dependency_Record);
    if (mc[1] > POL_PP_MAX_LEVELS || !sub(t, size, h->usMclkDependencyTableOffset, 2 + mc[1] * rm)) {
        kstrlcpy(why, "the memory clock table runs past the PowerPlay table", (size_t)cap); return -1;
    }
    p->nmclk = mc[1];
    for (uint32_t i = 0; i < p->nmclk; i++) {
        const uint8_t* e = mc + 2 + i * rm;
        p->mclk[i].vdd_ind = e[0];
        p->mclk[i].vddc = e[0] < nvdd ? vdd[e[0]] : 0;
        p->mclk[i].vddci = le16(e + 1);
        p->mclk[i].mvdd = le16(e + 5);
        p->mclk[i].clk = le32(e + 7);
    }
    /* PCIe levels (get_pcie_table: at most one more than the SCLK levels - the first is ULV's) */
    const uint8_t* pc = sub(t, size, h->usPCIETableOffset, 2);
    if (pc && pc[1]) {
        uint32_t rp = pc[0] < 1 ? (uint32_t)sizeof(ATOM_Tonga_PCIE_Record) : (uint32_t)sizeof(ATOM_Polaris10_PCIE_Record);
        uint32_t n = pc[1];
        if (n > p->nsclk + 1) n = p->nsclk + 1;
        if (n <= POL_PP_MAX_LEVELS + 1 && sub(t, size, h->usPCIETableOffset, 2 + n * rp)) {
            p->npcie = n;
            for (uint32_t i = 0; i < n; i++) {
                const uint8_t* e = pc + 2 + i * rp;
                p->pcie[i].gen = e[0];
                p->pcie[i].lanes = e[1];
                p->pcie[i].sclk = pc[0] < 1 ? 0 : le32(e + 4);
            }
        }
    }
    /* the hard limits (get_hard_limits: entry 0) */
    const uint8_t* hl = sub(t, size, h->usHardLimitTableOffset, 2 + sizeof(ATOM_Tonga_Hard_Limit_Record));
    if (hl && hl[1]) {
        const ATOM_Tonga_Hard_Limit_Record* e = (const ATOM_Tonga_Hard_Limit_Record*)(hl + 2);
        p->limit_sclk = e->ulSCLKLimit;
        p->limit_mclk = e->ulMCLKLimit;
        p->limit_vddc = e->usVddcLimit;
        p->limit_vddci = e->usVddciLimit;
    }
    /* power tune (get_cac_tdp_table: Tonga's before revision 3, Fiji's - Polaris's - from it) */
    const uint8_t* pt = sub(t, size, h->usPowerTuneTableOffset, 2);
    if (pt) {
        if (pt[0] < 3 && sub(t, size, h->usPowerTuneTableOffset, sizeof(ATOM_Tonga_PowerTune_Table))) {
            const ATOM_Tonga_PowerTune_Table* q = (const ATOM_Tonga_PowerTune_Table*)pt;
            p->tdp = q->usTDP; p->tdc = q->usTDC; p->max_power = q->usMaximumPowerDeliveryLimit;
            p->tjmax = q->usTjMax; p->shutdown_temp = q->usSoftwareShutdownTemp;
            p->tune_set = q->usPowerTuneDataSetID; p->cks_amount = q->usClockStretchAmount;
            p->low_leakage = q->usLowCACLeakage; p->high_leakage = q->usHighCACLeakage;
            p->have_power_tune = 1;
        } else if (pt[0] >= 3 && sub(t, size, h->usPowerTuneTableOffset, sizeof(ATOM_Fiji_PowerTune_Table))) {
            const ATOM_Fiji_PowerTune_Table* q = (const ATOM_Fiji_PowerTune_Table*)pt;
            p->tdp = q->usTDP; p->tdc = q->usTDC; p->max_power = q->usMaximumPowerDeliveryLimit;
            p->tjmax = q->usTjMax; p->shutdown_temp = q->usSoftwareShutdownTemp;
            p->hotspot_limit = q->usTemperatureLimitHotspot;
            p->tune_set = q->usPowerTuneDataSetID; p->cks_amount = q->usClockStretchAmount;
            p->low_leakage = q->usLowCACLeakage; p->high_leakage = q->usHighCACLeakage;
            p->have_power_tune = 1;
        }
    }
    /* the thermal controller and the fan (init_thermal_controller) */
    const uint8_t* tc = sub(t, size, h->usThermalControllerOffset, sizeof(ATOM_Tonga_Thermal_Controller));
    if (tc) {
        const ATOM_Tonga_Thermal_Controller* q = (const ATOM_Tonga_Thermal_Controller*)tc;
        p->thermal_type = q->ucType;
        p->no_fan = (q->ucFanParameters & ATOM_TONGA_PP_FANPARAMETERS_NOFAN) != 0;
        p->tach_pulses = q->ucFanParameters & ATOM_TONGA_PP_FANPARAMETERS_TACHOMETER_PULSES_PER_REVOLUTION_MASK;
        p->fan_min_rpm = q->ucFanMinRPM * 100u;
        p->fan_max_rpm = q->ucFanMaxRPM * 100u;
        p->have_thermal = 1;
    }
    const uint8_t* ft = sub(t, size, h->usFanTableOffset, 2);
    if (ft && ft[0] > 0 && sub(t, size, h->usFanTableOffset, sizeof(ATOM_Tonga_Fan_Table))) {
        /* (the fields read are where Tonga's and Fiji's - revision 8 on - tables both have them) */
        const ATOM_Tonga_Fan_Table* q = (const ATOM_Tonga_Fan_Table*)ft;
        p->fan.t_min = q->usTMin; p->fan.t_med = q->usTMed; p->fan.t_high = q->usTHigh; p->fan.t_max = q->usTMax;
        p->fan.pwm_min = q->usPWMMin; p->fan.pwm_med = q->usPWMMed; p->fan.pwm_high = q->usPWMHigh;
        p->fan.pwm_max = q->usFanPWMMax; p->fan.rpm_max = q->usFanRPMMax;
        p->fan.target_temp = q->ucTargetTemperature; p->fan.mode = q->ucFanControlMode;
        p->fan.t_hyst = q->ucTHyst; p->fan.sensitivity = q->usFanOutputSensitivity;
        p->fan.acoustic_mhz = q->ulMinFanSCLKAcousticLimit / 100; p->fan.min_pwm = q->ucMinimumPWMLimit;
        p->fan.rev = ft[0];
        if (ft[0] >= 8 && sub(t, size, h->usFanTableOffset, sizeof(ATOM_Fiji_Fan_Table))) {   /* (Fiji's, revision 8 on) */
            const ATOM_Fiji_Fan_Table* f = (const ATOM_Fiji_Fan_Table*)ft;
            p->fan.gain_edge = f->usFanGainEdge; p->fan.gain_hotspot = f->usFanGainHotspot;
        }
        p->have_fan = 1;
    }
    return 0;
}

/* VoltageObjectInfo 3.1: how each rail is controlled (atomctrl_is_voltage_controlled_by_gpio_v3's walk) */
static void voltage_objects(radeon_t* r) {
    uint16_t size;
    uint8_t frev, crev;
    const uint8_t* t = rad_atom_data(r, GetIndexIntoMasterTable(DATA, VoltageObjectInfo), &size, &frev, &crev);
    for (int i = 0; i < 4; i++) g_pp.vmode[i] = 0xFF;
    if (!t || frev != 3) return;
    uint32_t off = sizeof(ATOM_COMMON_TABLE_HEADER);
    for (int guard = 0; guard < 32 && off + sizeof(ATOM_VOLTAGE_OBJECT_HEADER_V3) <= size; guard++) {
        const ATOM_VOLTAGE_OBJECT_HEADER_V3* o = (const ATOM_VOLTAGE_OBJECT_HEADER_V3*)(t + off);
        if (o->usSize < sizeof(*o)) break;
        uint8_t type = o->ucVoltageType, mode = o->ucVoltageMode;
        int k = type == VOLTAGE_TYPE_VDDC ? 0 : type == VOLTAGE_TYPE_VDDCI ? 1 : type == VOLTAGE_TYPE_MVDDC ? 2 : type == VOLTAGE_TYPE_MVDDQ ? 3 : -1;
        /* (a rail's control: SVID2 or a GPIO table over the leakage / EVV objects that only describe it) */
        if (k >= 0 && (g_pp.vmode[k] == 0xFF || mode == VOLTAGE_OBJ_SVID2 || mode == VOLTAGE_OBJ_GPIO_LUT)) g_pp.vmode[k] = mode;
        off += o->usSize;
    }
}

/* smu7_is_smc_ram_running, and the mode SMU_FIRMWARE says (read only) */
static void smc_state(radeon_t* r) {
    g_pp.smc_ram_running = !(rad_smc_rd(r, ixSMC_SYSCON_CLOCK_CNTL_0) & SMC_CK_DISABLE) && rad_smc_rd(r, ixSMC_PC_C) >= 0x20100;
    uint32_t fw = rad_smc_rd(r, ixSMU_FIRMWARE);
    g_pp.smc_protected = (fw & SMU_FIRMWARE_SMU_MODE) != 0;
    g_pp.smc_hard_key = (fw & SMU_FIRMWARE_SMU_SEL) != 0;
}

int pol_pm_init(radeon_t* r, char* why, int cap) {
    memset(&g_pp, 0, sizeof(g_pp));
    uint16_t size;
    uint8_t frev, crev;
    const uint8_t* t = rad_atom_data(r, GetIndexIntoMasterTable(DATA, PowerPlayInfo), &size, &frev, &crev);
    if (!t) { kstrlcpy(g_why, "the video BIOS has no PowerPlay table", sizeof(g_why)); kstrlcpy(why, g_why, (size_t)cap); return -1; }
    if (parse(t, size, g_why, sizeof(g_why)) != 0) { memset(&g_pp, 0, sizeof(g_pp)); kstrlcpy(why, g_why, (size_t)cap); return -1; }
    voltage_objects(r);
    smc_state(r);
    g_pp.ok = 1;
    ksnprintf(g_why, sizeof(g_why), "PowerPlay table %u.%u: %u engine and %u memory clock levels", g_pp.format, g_pp.content, g_pp.nsclk, g_pp.nmclk);
    kstrlcpy(why, g_why, (size_t)cap);
    return 0;
}

const pol_pp_t* pol_pm_table(void) { return g_pp.ok ? &g_pp : NULL; }

/* ── lsgpu ── */
static int put_mv(char* b, int cap, uint16_t mv) {
    if (mv >= 0xff01) return ksnprintf(b, (size_t)cap, "leakage %x", mv);   /* (a virtual voltage: EVV, per chip) */
    return ksnprintf(b, (size_t)cap, "%u mV", mv);
}
static const char* vmode_name(uint8_t m) {
    switch (m) {
    case VOLTAGE_OBJ_GPIO_LUT: return "GPIO table";
    case VOLTAGE_OBJ_VR_I2C_INIT_SEQ: return "regulator over I2C";
    case VOLTAGE_OBJ_PHASE_LUT: return "phase table";
    case VOLTAGE_OBJ_SVID2: return "SVI2";
    case VOLTAGE_OBJ_EVV: return "EVV";
    case VOLTAGE_OBJ_PWRBOOST_LEAKAGE_LUT: return "power boost table";
    case VOLTAGE_OBJ_HIGH_STATE_LEAKAGE_LUT: case VOLTAGE_OBJ_HIGH1_STATE_LEAKAGE_LUT: return "leakage table";
    case 0xFF: return "none listed";
    }
    return "other";
}

void pol_pm_info(char* buf, int cap) {
    int n = 0;
    if (!g_pp.ok) { ksnprintf(buf, (size_t)cap, "power: %s\n", g_why); return; }
    const pol_pp_t* p = &g_pp;
    n += ksnprintf(buf + n, (size_t)(cap - n), "power (the video BIOS's PowerPlay table %u.%u; read only - DPM off, the BIOS's clocks):\n", p->format, p->content);
    n += ksnprintf(buf + n, (size_t)(cap - n), "  engine clock levels:");
    for (uint32_t i = 0; i < p->nsclk && n < cap; i++) {
        n += ksnprintf(buf + n, (size_t)(cap - n), "%s %u MHz (", i ? "," : "", p->sclk[i].clk / 100);
        n += put_mv(buf + n, cap - n, p->sclk[i].vddc);
        n += ksnprintf(buf + n, (size_t)(cap - n), ")");
    }
    n += ksnprintf(buf + n, (size_t)(cap - n), "\n  memory clock levels:");
    for (uint32_t i = 0; i < p->nmclk && n < cap; i++) {
        n += ksnprintf(buf + n, (size_t)(cap - n), "%s %u MHz (", i ? "," : "", p->mclk[i].clk / 100);
        n += put_mv(buf + n, cap - n, p->mclk[i].vddc);
        n += ksnprintf(buf + n, (size_t)(cap - n), ", VDDCI %u mV)", p->mclk[i].vddci);
    }
    if (p->npcie && n < cap) {
        n += ksnprintf(buf + n, (size_t)(cap - n), "\n  PCIe levels:");
        for (uint32_t i = 0; i < p->npcie && n < cap; i++)
            n += ksnprintf(buf + n, (size_t)(cap - n), "%s gen %u x%u", i ? "," : "", p->pcie[i].gen + 1, p->pcie[i].lanes);
    }
    if (n < cap) n += ksnprintf(buf + n, (size_t)(cap - n), "\n  limits: engine %u MHz, memory %u MHz, VDDC %u mV; overdrive to %u / %u MHz\n",
                                p->limit_sclk / 100, p->limit_mclk / 100, p->limit_vddc, p->od_sclk / 100, p->od_mclk / 100);
    if (p->have_power_tune && n < cap)
        n += ksnprintf(buf + n, (size_t)(cap - n), "  power tune: TDP %u W, TDC %u A, the board's most %u W; temperature limit %u C (hotspot %u C), shutdown %u C\n",
                       p->tdp, p->tdc, p->max_power, p->tjmax, p->hotspot_limit, p->shutdown_temp);
    if (p->have_thermal && n < cap)
        n += ksnprintf(buf + n, (size_t)(cap - n), "  thermal controller %u, %s (%u - %u RPM)\n", p->thermal_type, p->no_fan ? "no fan" : "a fan",
                       p->fan_min_rpm, p->fan_max_rpm);
    if (p->have_fan && n < cap)
        n += ksnprintf(buf + n, (size_t)(cap - n), "  fan curve: %u C %u %%, %u C %u %%, %u C %u %%; at most %u %% / %u RPM; target %u C\n",
                       p->fan.t_min / 100, p->fan.pwm_min / 100, p->fan.t_med / 100, p->fan.pwm_med / 100, p->fan.t_high / 100,
                       p->fan.pwm_high / 100, p->fan.pwm_max, p->fan.rpm_max, p->fan.target_temp);
    if (n < cap)
        n += ksnprintf(buf + n, (size_t)(cap - n), "  voltages: VDDC by %s, VDDCI by %s, MVDD by %s\n", vmode_name(p->vmode[0]), vmode_name(p->vmode[1]),
                       vmode_name(p->vmode[2] != 0xFF ? p->vmode[2] : p->vmode[3]));
    if (n < cap)
        ksnprintf(buf + n, (size_t)(cap - n), "  the SMC: %s, %s mode\n", p->smc_ram_running ? "runs firmware loaded into its RAM" : "its boot firmware (none loaded)",
                  p->smc_protected ? "protected" : "non-protected");
}
