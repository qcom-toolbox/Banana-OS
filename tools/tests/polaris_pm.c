/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Polaris power management, stages 1 and 2a (kernel/polaris_pm.c and
 * kernel/polaris_dpm.c with radeon_atom.c)
 * against a model RX 580's video BIOS: a synthetic AtomBIOS image whose
 * PowerPlay table is laid out with Linux's own structures (pptable_v1_0.h,
 * vendored) - 8 engine clock levels (Polaris's records, one voltage a
 * leakage ID), 3 memory levels, Polaris's PCIe records, Fiji's power tune
 * and fan tables, a thermal controller, hard limits - and a VoltageObjectInfo
 * 3.1 (VDDC by SVI2 with an EVV object beside it, VDDCI by a GPIO table).
 * What is read is checked, and what lsgpu shows; then tables that are
 * broken (too short, an old format, a level table running past the end),
 * Tonga's records, more PCIe levels than engine ones, and the SMC's two
 * states. Stage 2a: the SMC's DPM table built from it - the BIOS's
 * GetVoltageInfo (EVV) and ComputeMemoryEnginePLL answered by a model
 * (polaris_dpm.c is built with rad_atom_exec renamed model_exec), SMU_Info,
 * a GPIO pin table, FirmwareInfo's boot voltages - and every field that
 * matters checked in the SMC's byte order; then Linux's own PLL sums over
 * its range table, a kicker part's VDDC phases, EVV going wrong.
 *   sh tools/tests/polaris_pm.sh */
#define RADEON_MODEL
#include "../../third_party/radeon/atom.c"
#include "../../kernel/radeon_atom.c"
#include "../../third_party/amdgpu/pptable_v1_0.h"
#include "../../kernel/polaris_pm.h"
#include "../../kernel/polaris_dpm.h"
#include "../../third_party/amdgpu/smu74_discrete.h"
#include "../../third_party/amdgpu/smu7_ppsmc.h"

extern int printf(const char*, ...);
extern int vprintf(const char*, __builtin_va_list);
extern void* calloc(size_t, size_t);
extern void free(void*);
extern void exit(int);
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

void* kmalloc(size_t n) { return calloc(1, n ? n : 1); }
void* kzalloc(size_t n) { return calloc(1, n ? n : 1); }
void kfree(void* p) { free(p); }
static int g_verbose;
void klog(const char* fmt, ...) {
    if (!g_verbose) return;
    __builtin_va_list a;
    __builtin_va_start(a, fmt);
    vprintf(fmt, a);
    __builtin_va_end(a);
}
static uint64_t g_ns;
uint64_t timer_counter(void) { return g_ns += 1000; }
uint32_t timer_ms(void) { return (uint32_t)(g_ns / 1000000u); }
void timer_sleep_ms(uint32_t ms) { g_ns += (uint64_t)ms * 1000000u; }
static uint8_t g_vfct[0x200 + 65536];
const void* acpi_find_table(const char* sig) { return !strcmp(sig, "VFCT") ? g_vfct : NULL; }
static uint32_t g_pci_rev = 0xc7, g_pci_sub = 0x0b371002;
uint32_t pci_read32(uint8_t b, uint8_t d, uint8_t f, uint8_t o) { (void)b; (void)d; (void)f; return o == 0x08 ? 0x03000000u | g_pci_rev : o == 0x2c ? g_pci_sub : 0; }
void pci_write32(uint8_t b, uint8_t d, uint8_t f, uint8_t o, uint32_t v) { (void)b; (void)d; (void)f; (void)o; (void)v; }
int mmio_map(uint64_t p, uint64_t n) { (void)p; (void)n; return 1; }
volatile int latency_enabled;
void latency_irq_begin(uintptr_t f) { (void)f; }
void latency_irq_end(uintptr_t f) { (void)f; }

/* ── the video BIOS ────────────────────────────────────────────────── */
static uint8_t B[65536];
static void p16(uint32_t o, uint16_t v) { B[o] = (uint8_t)v; B[o + 1] = (uint8_t)(v >> 8); }
static void p32(uint32_t o, uint32_t v) { p16(o, (uint16_t)v); p16(o + 2, (uint16_t)(v >> 16)); }
static uint32_t g_data_master;
static void data_entry(int index, uint32_t table) { p16(g_data_master + 4 + 2u * (uint32_t)index, (uint16_t)table); }

/* what the PowerPlay table holds (10 kHz, mV) */
static const uint32_t SCLK[8] = { 30000, 60000, 90000, 114500, 121500, 125700, 130000, 134000 };
static const uint16_t VDD[8] = { 750, 800, 900, 1000, 1050, 1100, 1150, 0xff07 };
static uint16_t be16(uint32_t v) { return (uint16_t)((v & 0xff) << 8 | (v >> 8 & 0xff)); }   /* (the SMC's byte order) */
static uint32_t be32(uint32_t v) { return (v & 0xff) << 24 | (v & 0xff00) << 8 | (v >> 8 & 0xff00) | v >> 24; }
static int g_smu_info = 1;                   /* (stage 2a: the BIOS has an SMU_Info table) */
static const uint32_t MCLK[3] = { 30000, 100000, 200000 };

typedef struct { int format, sclk_rev, sclk_n, pcie_n, short_by; } pp_shape_t;

/* the PowerPlay table at off; its size */
static uint32_t make_pp(uint32_t off, pp_shape_t s) {
    uint32_t at = off + sizeof(ATOM_Tonga_POWERPLAYTABLE);
    ATOM_Tonga_POWERPLAYTABLE* h = (ATOM_Tonga_POWERPLAYTABLE*)(B + off);
    memset(h, 0, sizeof(*h));
    h->sHeader.ucTableFormatRevision = (uint8_t)s.format;
    h->sHeader.ucTableContentRevision = 1;
    h->ucTableRevision = 1;
    h->ulPlatformCaps = 0x00010000 | ATOM_TONGA_PP_PLATFORM_CAP_VDDCI_CONTROL | ATOM_TONGA_PP_PLATFORM_CAP_HARDWAREDC;
    h->usUlvVoltageOffset = 50;
    h->ulMaxODEngineClock = 145000;
    h->ulMaxODMemoryClock = 225000;
    h->usPowerControlLimit = 50;
    /* states: one */
    h->usStateArrayOffset = (uint16_t)(at - off);
    B[at] = 0; B[at + 1] = 1; at += 2 + sizeof(ATOM_Tonga_State);
    /* the VDDC lookup */
    h->usVddcLookupTableOffset = (uint16_t)(at - off);
    B[at] = 0; B[at + 1] = 8;
    for (int i = 0; i < 8; i++) {
        p16(at + 2 + 8u * (uint32_t)i, VDD[i]);
        for (int k = 0; k < 3; k++) p16(at + 4 + 8u * (uint32_t)i + 2u * (uint32_t)k, (uint16_t)(700 + 10 * i + 20 * k));   /* (CAC low / mid / high) */
    }
    at += 2 + 8 * 8;
    /* the engine levels */
    h->usSclkDependencyTableOffset = (uint16_t)(at - off);
    B[at] = (uint8_t)s.sclk_rev; B[at + 1] = (uint8_t)s.sclk_n;
    uint32_t rs = s.sclk_rev < 1 ? sizeof(ATOM_Tonga_SCLK_Dependency_Record) : sizeof(ATOM_Polaris_SCLK_Dependency_Record);
    for (int i = 0; i < 8; i++) {
        uint32_t e = at + 2 + rs * (uint32_t)i;
        B[e] = (uint8_t)i;
        p32(e + 3, SCLK[i]);
        B[e + 10] = i == 0 || i == 7 ? 0x80 : 0;             /* (levels 0 and 7: CKS off) */
    }
    at += 2 + rs * 8;
    /* the memory levels */
    h->usMclkDependencyTableOffset = (uint16_t)(at - off);
    B[at] = 0; B[at + 1] = 3;
    static const uint8_t MVI[3] = { 0, 2, 5 };
    static const uint16_t VDDCI[3] = { 800, 850, 950 };
    for (int i = 0; i < 3; i++) {
        uint32_t e = at + 2 + sizeof(ATOM_Tonga_MCLK_Dependency_Record) * (uint32_t)i;
        B[e] = MVI[i]; p16(e + 1, VDDCI[i]); p16(e + 5, 1500); p32(e + 7, MCLK[i]);
    }
    at += 2 + sizeof(ATOM_Tonga_MCLK_Dependency_Record) * 3;
    /* PCIe (Polaris's records) */
    h->usPCIETableOffset = (uint16_t)(at - off);
    B[at] = 1; B[at + 1] = (uint8_t)s.pcie_n;
    for (int i = 0; i < s.pcie_n; i++) {
        uint32_t e = at + 2 + sizeof(ATOM_Polaris10_PCIE_Record) * (uint32_t)i;
        B[e] = (uint8_t)(i == 0 ? 0 : 2); B[e + 1] = 16; p32(e + 4, i == 0 ? 30000 : 134000);
    }
    at += 2 + sizeof(ATOM_Polaris10_PCIE_Record) * (uint32_t)s.pcie_n;
    /* hard limits */
    h->usHardLimitTableOffset = (uint16_t)(at - off);
    ATOM_Tonga_Hard_Limit_Table* hl = (ATOM_Tonga_Hard_Limit_Table*)(B + at);
    hl->ucRevId = 0; hl->ucNumEntries = 1;
    hl->entries[0].ulSCLKLimit = 200000; hl->entries[0].ulMCLKLimit = 225000;
    hl->entries[0].usVddcLimit = 1200; hl->entries[0].usVddciLimit = 1000;
    at += sizeof(*hl);
    /* power tune (Fiji's, revision 4: Polaris's) */
    h->usPowerTuneTableOffset = (uint16_t)(at - off);
    ATOM_Fiji_PowerTune_Table* pt = (ATOM_Fiji_PowerTune_Table*)(B + at);
    memset(pt, 0, sizeof(*pt));
    pt->ucRevId = 4; pt->usTDP = 145; pt->usTDC = 132; pt->usMaximumPowerDeliveryLimit = 185;
    pt->usTjMax = 90; pt->usSoftwareShutdownTemp = 104; pt->usTemperatureLimitHotspot = 105;
    pt->usPowerTuneDataSetID = 1; pt->usClockStretchAmount = 1;
    at += sizeof(*pt);
    /* the thermal controller and the fan (Fiji's table, revision 9) */
    h->usThermalControllerOffset = (uint16_t)(at - off);
    ATOM_Tonga_Thermal_Controller* tc = (ATOM_Tonga_Thermal_Controller*)(B + at);
    memset(tc, 0, sizeof(*tc));
    tc->ucType = 0x1c; tc->ucFanParameters = 2; tc->ucFanMinRPM = 0; tc->ucFanMaxRPM = 32;
    at += sizeof(*tc);
    h->usFanTableOffset = (uint16_t)(at - off);
    ATOM_Fiji_Fan_Table* ft = (ATOM_Fiji_Fan_Table*)(B + at);
    memset(ft, 0, sizeof(*ft));
    ft->ucRevId = 9; ft->usTMin = 4500; ft->usTMed = 6500; ft->usTHigh = 8500;
    ft->usPWMMin = 2000; ft->usPWMMed = 3500; ft->usPWMHigh = 10000; ft->usTMax = 10900;
    ft->ucFanControlMode = 1; ft->usFanPWMMax = 100; ft->usFanRPMMax = 3200; ft->ucTargetTemperature = 75;
    ft->usFanGainEdge = 100; ft->usFanGainHotspot = 200;
    at += sizeof(*ft);
    uint32_t size = at - off - (uint32_t)s.short_by;
    h->sHeader.usStructureSize = (uint16_t)size;
    return size;
}

static void make_bios(pp_shape_t s) {
    memset(B, 0, sizeof(B));
    B[0] = 0x55; B[1] = 0xAA; B[2] = 64;
    p16(0x18, 0x80);
    memcpy(B + 0x80, "PCIR", 4);
    p16(0x84, 0x1002); p16(0x86, 0x67DF);
    memcpy(B + 0x30, " 761295520", 10);
    p16(0x48, 0x100);
    memcpy(B + 0x104, "ATOM", 4);
    p16(0x100 + ATOM_ROM_MSG_PTR, 0x1C0);
    memcpy(B + 0x1C0, "BANANA.MODEL.POLARIS10", 23);
    uint32_t cmd = 0x200;
    g_data_master = 0x400;
    p16(0x100 + ATOM_ROM_CMD_PTR, (uint16_t)cmd);
    p16(0x100 + ATOM_ROM_DATA_PTR, (uint16_t)g_data_master);
    p16(cmd, (uint16_t)(4 + sizeof(ATOM_MASTER_LIST_OF_COMMAND_TABLES)));
    p16(g_data_master, (uint16_t)(4 + sizeof(ATOM_MASTER_LIST_OF_DATA_TABLES)));
    data_entry(ATOM_DATA_IIO_PTR / 2 - 2, 0x600);
    p16(0x600, 8); B[0x604] = 0;
    uint32_t fi = 0x700;
    data_entry(GetIndexIntoMasterTable(DATA, FirmwareInfo), fi);
    ATOM_FIRMWARE_INFO_V2_2* f = (ATOM_FIRMWARE_INFO_V2_2*)(B + fi);
    f->sHeader.usStructureSize = sizeof(*f); f->sHeader.ucTableFormatRevision = 2; f->sHeader.ucTableContentRevision = 2;
    f->usCoreReferenceClock = 10000;
    f->ulDefaultEngineClock = 30000; f->ulDefaultMemoryClock = 100000;
    f->usBootUpVDDCVoltage = 800; f->usBootUpVDDCIVoltage = 850; f->usBootUpMVDDCVoltage = 1500;
    /* VoltageObjectInfo 3.1: VDDC by SVI2 (and an EVV object), VDDCI by a GPIO table */
    uint32_t vo = 0x800;
    data_entry(GetIndexIntoMasterTable(DATA, VoltageObjectInfo), vo);
    uint32_t at = vo + sizeof(ATOM_COMMON_TABLE_HEADER);
    struct { uint8_t type, mode; uint16_t size; } O[3] = {
        { VOLTAGE_TYPE_VDDC, VOLTAGE_OBJ_SVID2, sizeof(ATOM_SVID2_VOLTAGE_OBJECT_V3) },
        { VOLTAGE_TYPE_VDDC, VOLTAGE_OBJ_EVV, 8 },
        { VOLTAGE_TYPE_VDDCI, VOLTAGE_OBJ_GPIO_LUT, 12 + 2 * 6 } };
    for (int i = 0; i < 3; i++) {
        B[at] = O[i].type; B[at + 1] = O[i].mode; p16(at + 2, O[i].size);
        if (i == 0) p16(at + 4, 0x40);                  /* (SVID2: usLoadLine_PSI - PSI0_EN) */
        if (i == 2) {                                   /* (the GPIO table: 2 patterns, mask 3) */
            B[at + 5] = 2; p32(at + 8, 3);
            p32(at + 12, 0); p16(at + 16, 800); p32(at + 18, 1); p16(at + 22, 950);
        }
        at += O[i].size;
    }
    p16(vo, (uint16_t)(at - vo)); B[vo + 2] = 3; B[vo + 3] = 1;
    /* SMU_Info 2.1: the engine PLL's ranges */
    if (g_smu_info) {
        uint32_t su = 0x900;
        /* (ATOM_SMU_INFO_V2_1, amdgpu's atombios.h - laid out by hand: the header, ucSclkEntryNum, 8 ranges of 12 bytes) */
        data_entry(GetIndexIntoMasterTable(DATA, AnalogTV_Info), su);   /* (SMU_Info's slot) */
        p16(su, 8 + 8 * 12); B[su + 2] = 2; B[su + 3] = 1;
        B[su + 4] = 8;
        for (uint32_t i = 0; i < 8; i++) {
            uint32_t e = su + 8 + 12 * i;
            p32(e, 0); B[e + 4] = (uint8_t)(i & 1 ? 1 : 3); B[e + 5] = (uint8_t)(4 - i / 2);
            p16(e + 6, (uint16_t)(0x100 + i)); p16(e + 8, (uint16_t)(0x200 + i)); p16(e + 10, (uint16_t)(0x300 + i));
        }
    }
    /* the GPIO pins: VRHot on bit 5, the thermal output on 9 (no AC / DC pin) */
    uint32_t gl = 0xA00;
    data_entry(GetIndexIntoMasterTable(DATA, GPIO_Pin_LUT), gl);
    p16(gl, 4 + 2 * 4); B[gl + 2] = 1; B[gl + 3] = 1;
    p16(gl + 4, 0x1234); B[gl + 6] = 5; B[gl + 7] = VDDC_VRHOT_GPIO_PINID;
    p16(gl + 8, 0x1235); B[gl + 10] = 9; B[gl + 11] = 65;   /* (THERMAL_INT_OUTPUT_GPIO_PINID) */
    /* the PowerPlay table */
    uint32_t pp = 0x1000;
    data_entry(GetIndexIntoMasterTable(DATA, PowerPlayInfo), pp);
    make_pp(pp, s);
    memset(g_vfct, 0, sizeof(g_vfct));
    memcpy(g_vfct, "VFCT", 4);
    uint32_t len = 0x4C + 0x1C + 32768;
    g_vfct[4] = (uint8_t)len; g_vfct[5] = (uint8_t)(len >> 8); g_vfct[6] = (uint8_t)(len >> 16);
    g_vfct[0x34] = 0x4C;
    uint8_t* vh = g_vfct + 0x4C;
    vh[0] = 1;
    vh[12] = 0x02; vh[13] = 0x10; vh[14] = 0xDF; vh[15] = 0x67;
    vh[24] = 0x00; vh[25] = 0x80;
    memcpy(vh + 0x1C, B, 32768);
}

static uint32_t g_regs[(256u << 10) / 4];
static radeon_t* card(radeon_t* r) {
    memset(r, 0, sizeof(*r));
    r->pci.bus = 1; r->pci.vendor = 0x1002; r->pci.device = 0x67DF;
    r->family = rad_family(0x67DF);
    r->mmio = (volatile uint8_t*)g_regs;
    r->mmio_size = sizeof(g_regs);
    return r;
}
/* the BIOS's two command tables stage 2a runs, modelled */
static int g_evv_mv = 1120, g_evv_calls, g_pll_ok = 1;
static uint32_t g_evv_sclk, g_evv_id;
int model_exec(radeon_t* r, int index, void* params, int size) {
    if (index == GetIndexIntoMasterTable(COMMAND, GetVoltageInfo)) {
        /* (GET_VOLTAGE_INFO_INPUT_PARAMETER_V1_3: type, mode, the level, the engine clock; out: ulVoltageLevel) */
        uint8_t* q = (uint8_t*)params;
        CHECK(size >= 20 && q[0] == VOLTAGE_TYPE_VDDC && q[1] == ATOM_GET_VOLTAGE_EVV_VOLTAGE);
        g_evv_calls++; g_evv_id = (uint32_t)(q[2] | q[3] << 8); memcpy(&g_evv_sclk, q + 4, 4);
        if (g_evv_mv < 0) return -1;
        uint32_t v = (uint32_t)g_evv_mv * 100u;   /* (0.01 mV) */
        memcpy(q, &v, 4);
        return 0;
    }
    if (index == GetIndexIntoMasterTable(COMMAND, ComputeMemoryEnginePLL)) {
        /* (COMPUTE_GPU_CLOCK_OUTPUT_PARAMETERS_V1_6 / _V1_7, amdgpu's: the clock in bits 0-23 of the first word, the flag - out: the DFS divider - in 24-31) */
        uint8_t* q = (uint8_t*)params;
        CHECK(size >= 12);
        uint32_t w;
        memcpy(&w, q, 4);
        uint32_t clk = w & 0xffffff, flag = w >> 24;
        if (flag == 0) {                                      /* (COMPUTE_GPUCLK_INPUT_FLAG_DEFAULT_GPUCLK: the DFS divider) */
            q[3] = clk ? (uint8_t)(400000u / clk) : 0;
            return 0;
        }
        CHECK(flag == 1 && size >= 24);                       /* (COMPUTE_GPUCLK_INPUT_FLAG_SCLK, V1_7) */
        if (!g_pll_ok) return -1;
        #define W16(o, v) do { q[o] = (uint8_t)(v); q[(o) + 1] = (uint8_t)((v) >> 8); } while (0)
        W16(4, clk % 625); W16(6, clk / 625);                 /* (usSclk_fcw_frac, _int) */
        q[10] = 5; q[11] = 1;                                 /* (ucSclkPllRange, ucSscEnable) */
        W16(12, 8); W16(14, 7); W16(18, 9); W16(20, 11); W16(22, 13);   /* (fcw1 frac / int, pcc int, the slews) */
        #undef W16
        return 0;
    }
    return rad_atom_exec(r, index, params, size);
}

static int load(radeon_t* r, pp_shape_t s, char* why, int cap) {
    make_bios(s);
    card(r);
    CHECK(rad_atom_init(r, why, cap) == 0);
    return pol_pm_init(r, why, cap);
}

int main(int argc, char** argv) {
    g_verbose = argc > 1;
    (void)argv;
    radeon_t r;
    char why[160], info[2048];
    pp_shape_t rx580 = { 7, 1, 8, 2, 0 };
    /* the SMC: its boot firmware only (the data register reads 0: running no RAM firmware, not protected) */
    g_regs[SMC_IND_DATA_11 / 4] = 0;
    CHECK(load(&r, rx580, why, sizeof(why)) == 0 && strstr(why, "PowerPlay table 7.1: 8 engine and 3 memory clock levels"));
    const pol_pp_t* p = pol_pm_table();
    CHECK(p && p->format == 7 && p->sclk_rev == 1 && p->nsclk == 8 && p->nmclk == 3 && p->npcie == 2 && p->nvdd == 8);
    for (int i = 0; i < 8; i++) CHECK(p->sclk[i].clk == SCLK[i] && p->sclk[i].vddc == VDD[i] && p->sclk[i].vdd_ind == i);
    CHECK(!p->sclk[0].enabled && p->sclk[1].enabled);
    CHECK(p->mclk[0].clk == 30000 && p->mclk[2].clk == 200000 && p->mclk[1].vddc == 900 && p->mclk[2].vddc == 1100);
    CHECK(p->mclk[2].vddci == 950 && p->mclk[0].mvdd == 1500);
    CHECK(p->pcie[0].gen == 0 && p->pcie[1].gen == 2 && p->pcie[1].lanes == 16 && p->pcie[1].sclk == 134000);
    CHECK(p->limit_sclk == 200000 && p->limit_mclk == 225000 && p->limit_vddc == 1200 && p->limit_vddci == 1000);
    CHECK(p->od_sclk == 145000 && p->od_mclk == 225000 && p->caps == 0x00018020);
    CHECK(p->ulv_offset == 50 && p->vdd_cac[7][0] == 770 && p->vdd_cac[7][2] == 810 && p->tune_set == 1 && p->cks_amount == 1);
    CHECK(p->fan.gain_edge == 100 && p->fan.gain_hotspot == 200);
    CHECK(p->have_power_tune && p->tdp == 145 && p->tdc == 132 && p->max_power == 185 && p->tjmax == 90);
    CHECK(p->shutdown_temp == 104 && p->hotspot_limit == 105);
    CHECK(p->have_thermal && p->thermal_type == 0x1c && !p->no_fan && p->fan_max_rpm == 3200);
    CHECK(p->have_fan && p->fan.rev == 9 && p->fan.t_min == 4500 && p->fan.pwm_high == 10000 && p->fan.target_temp == 75 && p->fan.rpm_max == 3200);
    CHECK(p->vmode[0] == VOLTAGE_OBJ_SVID2 && p->vmode[1] == VOLTAGE_OBJ_GPIO_LUT && p->vmode[2] == 0xFF && p->vmode[3] == 0xFF);
    CHECK(!p->smc_ram_running && !p->smc_protected);
    pol_pm_info(info, sizeof(info));
    if (g_verbose) printf("%s", info);
    CHECK(strstr(info, "PowerPlay table 7.1; read only"));
    CHECK(strstr(info, "engine clock levels: 300 MHz (750 mV), 600 MHz (800 mV)") && strstr(info, "1340 MHz (leakage ff07)"));
    CHECK(strstr(info, "memory clock levels: 300 MHz (750 mV, VDDCI 800 mV), 1000 MHz (900 mV, VDDCI 850 mV), 2000 MHz (1100 mV, VDDCI 950 mV)"));
    CHECK(strstr(info, "PCIe levels: gen 1 x16, gen 3 x16"));
    CHECK(strstr(info, "limits: engine 2000 MHz, memory 2250 MHz, VDDC 1200 mV; overdrive to 1450 / 2250 MHz"));
    CHECK(strstr(info, "TDP 145 W, TDC 132 A, the board's most 185 W; temperature limit 90 C (hotspot 105 C), shutdown 104 C"));
    CHECK(strstr(info, "fan curve: 45 C 20 %, 65 C 35 %, 85 C 100 %; at most 100 % / 3200 RPM; target 75 C"));
    CHECK(strstr(info, "voltages: VDDC by SVI2, VDDCI by GPIO table, MVDD by none listed"));
    CHECK(strstr(info, "the SMC: its boot firmware (none loaded), non-protected mode"));

    /* ── stage 2a: the DPM table (registers: GDDR5, stutter on, the thermal pin's pad high) ── */
    g_regs[(0xa80 * 4) / 4] = 0x50000000; g_regs[(0x1b35 * 4) / 4] = 1; g_regs[(0x183 * 4) / 4] = 1u << 9;
    CHECK(pol_dpm_build(&r, why, sizeof(why)) == 0 && strstr(why, "DPM table built: 8 engine, 3 memory, 1 PCIe levels"));
    const pol_dpm_t* d = pol_dpm_state();
    const SMU74_Discrete_DpmTable* t = pol_dpm_table();
    CHECK(d && t && !d->kicker && d->rev == 0xc7 && d->gddr5 && d->ulv && d->range_bios && d->pll_bios == 9);
    CHECK(d->vddc_ctl == POL_VC_SVID2 && d->vddci_ctl == POL_VC_GPIO && d->mvdd_ctl == POL_VC_NONE);
    /* EVV: leakage ff07 asked at level 7's clock + 50 MHz (its clock stretcher off), sorted in */
    CHECK(g_evv_calls == 1 && g_evv_id == 0xff07 && g_evv_sclk == 139000);
    CHECK(d->nleak == 1 && d->leak_id[0] == 0xff07 && d->leak_mv[0] == 1120 && d->sclk_mv[7] == 1120 && d->sclk_mv[6] == 1150);
    CHECK(d->boot_sclk == 30000 && d->boot_mclk == 100000 && d->boot_vddc == 800 && d->boot_vddci == 850 && d->xclk == 10000);
    CHECK(d->nsclk == 8 && d->nmclk == 3 && d->nlink == 1 && d->link[0].gen == 2 && d->link[1].gen == 0 && d->link[1].lanes == 16);
    /* engine levels: VDDC | VDDCI (the GPIO table's closest to VDDC - 200) | one phase */
    CHECK(t->GraphicsDpmLevelCount == 8 && t->GraphicsLevel[0].MinVoltage == be32(750 * 4 | 800u * 4 << 15 | 1u << 30));
    CHECK(t->GraphicsLevel[7].MinVoltage == be32(1120 * 4 | 950u * 4 << 15 | 1u << 30));
    CHECK(t->GraphicsLevel[0].ActivityLevel == be16(30) && t->GraphicsLevel[0].DownHyst == 100 && t->GraphicsLevel[0].EnabledForThrottle == 1);
    CHECK(t->GraphicsLevel[0].EnabledForActivity == 1 && t->GraphicsLevel[1].EnabledForActivity == 0);
    CHECK(t->GraphicsLevel[0].DeepSleepDivId == 3 && t->GraphicsLevel[1].DeepSleepDivId == 4 && t->GraphicsLevel[2].DeepSleepDivId == 0);
    CHECK(t->GraphicsLevel[5].pcieDpmLevel == 0);
    const SMU_SclkSetting* ss = &t->GraphicsLevel[3].SclkSetting;
    CHECK(ss->SclkFrequency == be32(114500) && ss->Fcw_int == be16(183) && ss->Fcw_frac == be16(125) && ss->PllRange == 5 && ss->SSc_En == 1);
    CHECK(ss->Sclk_slew_rate == be16(0x400) && ss->Pcc_down_slew_rate == 0xffff && ss->Pcc_up_slew_rate == be16(13) && ss->Fcw1_int == be16(7));
    CHECK(t->GraphicsLevel[0].SclkSetting.SSc_En == 1);                   /* (Polaris 10: no SPLL shutdown) */
    CHECK(t->SclkFcwRangeTable[2].vco_setting == 3 && t->SclkFcwRangeTable[2].postdiv == 3 && t->SclkFcwRangeTable[2].fcw_pcc == be16(0x102));
    CHECK(t->SclkFcwRangeTable[7].fcw_trans_upper == be16(0x207) && t->SclkFcwRangeTable[7].fcw_trans_lower == be16(0x307));
    /* memory levels: their own VDDCI, MVDD the boot one (not controlled) */
    CHECK(t->MemoryDpmLevelCount == 3 && t->MemoryLevel[1].MinVoltage == be32(900 * 4 | 850u * 4 << 15 | 1u << 30));
    CHECK(t->MemoryLevel[0].MinMvdd == be32(6000) && t->MemoryLevel[2].MclkFrequency == be32(200000));
    CHECK(t->MemoryLevel[0].ActivityLevel == be16(0x1f) && t->MemoryLevel[1].ActivityLevel == be16(10));
    CHECK(t->MemoryLevel[0].StutterEnable == 1 && t->MemoryLevel[1].StutterEnable == 0);
    CHECK(t->MemoryLevel[2].DisplayWatermark == 1 && t->MemoryLevel[2].EnabledForActivity == 1 && t->MemoryLevel[1].DisplayWatermark == 0);
    /* PCIe: gen 3 x16, then the boot level; the BIF clocks' dividers */
    CHECK(t->LinkLevelCount == 1 && t->LinkLevel[0].PcieGenSpeed == 2 && t->LinkLevel[0].PcieLaneCount == 6 && t->LinkLevel[1].PcieGenSpeed == 0);
    CHECK(t->LinkLevel[0].SPC == 20 && t->LinkLevel[0].UpThreshold == be32(30) && t->LinkLevel[0].DownThreshold == be32(5));
    CHECK(t->Ulv.BifSclkDfs == be16(13) && t->LinkLevel[0].BifSclkDfs == be16(2));
    /* ACPI, boot, ULV */
    CHECK(t->ACPILevel.MinVoltage == t->GraphicsLevel[0].MinVoltage && t->ACPILevel.SclkSetting.SclkFrequency == be32(30000));
    CHECK(t->MemoryACPILevel.MclkFrequency == be32(100000) && t->MemoryACPILevel.DownHyst == 100 && t->MemoryACPILevel.MinMvdd == 0);
    CHECK(t->GraphicsBootLevel == 0 && t->MemoryBootLevel == 1 && t->BootVddc == be16(3200) && t->BootVddci == be16(3400) && t->BootMVdd == be16(6000));
    CHECK(t->Ulv.VddcOffset == be16(50) && t->Ulv.VddcOffsetVid == 8 && t->Ulv.VddcPhase == 1);
    /* the rails: SVI2 plane 1, VDDCI by SMIO pattern 1, MVDD static; VDDCI's patterns */
    CHECK(t->VRConfig == be32(0x05030001) && t->SmioMask1 == be32(3) && t->Smio[1] == be32(1) && t->Smio[0] == 0);
    CHECK(t->SmioTable1.Pattern[0].Voltage == be16(3200) && t->SmioTable1.Pattern[1].Voltage == be16(3800) && t->SmioTable1.Pattern[1].Smio == 1);
    CHECK(t->SystemFlags == be32(PPSMC_SYSTEMFLAG_GPIO_DC | PPSMC_SYSTEMFLAG_GDDR5));
    /* the CAC VIDs over the sorted lookup table (1120 mV moved before 1150) */
    CHECK(t->BapmVddcVidLoSidd[0] == (6200 - 700 * 4) / 25 && t->BapmVddcVidLoSidd[6] == (6200 - 770 * 4) / 25 && t->BapmVddcVidLoSidd[7] == (6200 - 760 * 4) / 25);
    CHECK(t->BapmVddcVidHiSidd2[0] == (6200 - 740 * 4) / 25);
    /* BAPM, limits, pins */
    CHECK(t->DefaultTdp == be16(145 * 128) && t->TargetTdp == be16(145 * 128) && t->TemperatureLimitEdge == be16(90 * 256));
    CHECK(t->TemperatureLimitHotspot == be16(105 * 256) && t->FanGainEdge == be16(4096) && t->FanGainHotspot == be16(8192));
    CHECK(t->BAPMTI_R[0][0][0] == be16(0x79) && t->BAPMTI_RC[4][2][0] == be16(0x2B4));
    CHECK(t->TemperatureLimitHigh == be16(90 * 256) && t->TemperatureLimitLow == be16(89 * 256) && t->CurrSclkPllRange == be32(0xff));
    CHECK(t->SclkStepSize == be32(0x4000) && t->ThermGpio == 17 && t->GraphicsVoltageChangeEnable == 1 && t->PCIeGenInterval == 1);
    CHECK(t->VRHotGpio == 5 && t->AcDcGpio == 0x7F && t->ThermOutGpio == 9 && t->ThermOutPolarity == 0 && t->ThermOutMode == 1);
    pol_dpm_info(info, sizeof(info));
    if (g_verbose) printf("%s", info);
    CHECK(strstr(info, "DPM table (built, not sent to the SMC - stage 2b; not a kicker part, GDDR5, revision c7)"));
    CHECK(strstr(info, "engine: 300 MHz 750 mV, 600 MHz 800 mV") && strstr(info, "1300 MHz 1150 mV, 1340 MHz 1120 mV"));
    CHECK(strstr(info, "memory: 300 MHz 750 mV, 1000 MHz 900 mV, 2000 MHz 1100 mV"));
    CHECK(strstr(info, "PCIe: gen 3 x16, gen 1 x16 (boot)"));
    CHECK(strstr(info, "boot: 300 / 1000 MHz (levels 0 / 1), VDDC 800 mV; ULV on; leakage ff07 = 1120 mV"));
    CHECK(strstr(info, "VDDC by SVI2, VDDCI GPIO table, MVDD fixed; engine PLL: 9 settings from the BIOS, ranges from its SMU_Info"));
    /* Linux's own PLL sums over its range table (no SMU_Info, the BIOS not answering): 900 MHz in range 0, /16 */
    g_smu_info = 0; g_pll_ok = 0;
    CHECK(load(&r, rx580, why, sizeof(why)) == 0 && pol_dpm_build(&r, why, sizeof(why)) == 0);
    d = pol_dpm_state(); t = pol_dpm_table();
    CHECK(!d->range_bios && d->pll_bios == 0 && t->SclkFcwRangeTable[0].fcw_pcc == be16(75) && t->SclkFcwRangeTable[5].fcw_trans_upper == be16(216));
    ss = &t->GraphicsLevel[2].SclkSetting;
    CHECK(ss->PllRange == 0 && ss->Fcw_int == be16(144) && ss->Fcw_frac == 0 && ss->Pcc_fcw_int == be16(129));
    CHECK(ss->SSc_En == 1 && ss->Fcw1_int == be16(141) && ss->Fcw1_frac == be16(7864));
    g_smu_info = 1; g_pll_ok = 1;
    /* a kicker part (67DF revision E7): its own SMC firmware later, VDDC phases from the SVI2 object's PSI bits */
    g_pci_rev = 0xe7;
    CHECK(load(&r, rx580, why, sizeof(why)) == 0 && pol_dpm_build(&r, why, sizeof(why)) == 0);
    CHECK(pol_dpm_state()->kicker && pol_dpm_state()->phase_shed == 1 && pol_dpm_table()->Ulv.VddcPhase == 2);
    g_pci_rev = 0xc7;
    /* EVV going wrong: a voltage of 2 V or more refused, and a leakage ID left as one */
    g_evv_mv = 2100;
    CHECK(load(&r, rx580, why, sizeof(why)) == 0 && pol_dpm_build(&r, why, sizeof(why)) == -1 && strstr(why, "EVV gave 2100 mV for leakage ID ff07") && !pol_dpm_table());
    g_evv_mv = -1;
    CHECK(load(&r, rx580, why, sizeof(why)) == 0 && pol_dpm_build(&r, why, sizeof(why)) == -1 && strstr(why, "leakage ID ff07 not worked out"));
    pol_dpm_info(info, sizeof(info));
    CHECK(strstr(info, "DPM table: leakage ID ff07 not worked out"));
    g_evv_mv = 1120;
    /* the SMC running firmware from its RAM, in protected mode (the data register: clocks on, PC >= 0x20100, SMU_MODE) */
    g_regs[SMC_IND_DATA_11 / 4] = 0x30000;
    CHECK(load(&r, rx580, why, sizeof(why)) == 0);
    p = pol_pm_table();
    CHECK(p->smc_ram_running && p->smc_protected && p->smc_hard_key);
    g_regs[SMC_IND_DATA_11 / 4] = 0;
    /* Tonga's engine records (revision 0) read too */
    pp_shape_t tonga = { 7, 0, 8, 2, 0 };
    CHECK(load(&r, tonga, why, sizeof(why)) == 0 && pol_pm_table()->sclk[7].clk == 134000 && pol_pm_table()->sclk_rev == 0);
    /* more PCIe levels than engine ones (+1): the rest left out, as Linux */
    pp_shape_t morepcie = { 7, 1, 1, 4, 0 };
    CHECK(load(&r, morepcie, why, sizeof(why)) == 0 && pol_pm_table()->npcie == 2);
    /* broken tables: refused, nothing kept */
    pp_shape_t old = { 6, 1, 8, 2, 0 };
    CHECK(load(&r, old, why, sizeof(why)) == -1 && strstr(why, "format 6") && !pol_pm_table());
    pp_shape_t many = { 7, 1, 20, 2, 0 };
    CHECK(load(&r, many, why, sizeof(why)) == -1 && strstr(why, "engine clock table runs past") && !pol_pm_table());
    pp_shape_t cut = { 7, 1, 8, 2, 200 };
    CHECK(load(&r, cut, why, sizeof(why)) == -1 && !pol_pm_table());
    pol_pm_info(info, sizeof(info));
    CHECK(strstr(info, "power: ") == info);
    CHECK(pol_dpm_build(&r, why, sizeof(why)) == -1 && strstr(why, "no PowerPlay table read"));
    printf("PASS: Polaris power management model, stages 1 and 2a (PowerPlay table %d engine / %d memory levels, voltages, limits, fan; broken tables refused; the DPM table built - EVV, PLLs, levels, rails)\n", 8, 3);
    return 0;
}
