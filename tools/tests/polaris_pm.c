/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Polaris power management, stage 1 (kernel/polaris_pm.c with radeon_atom.c)
 * against a model RX 580's video BIOS: a synthetic AtomBIOS image whose
 * PowerPlay table is laid out with Linux's own structures (pptable_v1_0.h,
 * vendored) - 8 engine clock levels (Polaris's records, one voltage a
 * leakage ID), 3 memory levels, Polaris's PCIe records, Fiji's power tune
 * and fan tables, a thermal controller, hard limits - and a VoltageObjectInfo
 * 3.1 (VDDC by SVI2 with an EVV object beside it, VDDCI by a GPIO table).
 * What is read is checked, and what lsgpu shows; then tables that are
 * broken (too short, an old format, a level table running past the end),
 * Tonga's records, more PCIe levels than engine ones, and the SMC's two
 * states.
 *   sh tools/tests/polaris_pm.sh */
#define RADEON_MODEL
#include "../../third_party/radeon/atom.c"
#include "../../kernel/radeon_atom.c"
#include "../../third_party/amdgpu/pptable_v1_0.h"
#include "../../kernel/polaris_pm.h"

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
uint32_t pci_read32(uint8_t b, uint8_t d, uint8_t f, uint8_t o) { (void)b; (void)d; (void)f; (void)o; return 0; }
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
    h->ulPlatformCaps = 0x00010000;
    h->ulMaxODEngineClock = 145000;
    h->ulMaxODMemoryClock = 225000;
    h->usPowerControlLimit = 50;
    /* states: one */
    h->usStateArrayOffset = (uint16_t)(at - off);
    B[at] = 0; B[at + 1] = 1; at += 2 + sizeof(ATOM_Tonga_State);
    /* the VDDC lookup */
    h->usVddcLookupTableOffset = (uint16_t)(at - off);
    B[at] = 0; B[at + 1] = 8;
    for (int i = 0; i < 8; i++) p16(at + 2 + 8u * (uint32_t)i, VDD[i]);
    at += 2 + 8 * 8;
    /* the engine levels */
    h->usSclkDependencyTableOffset = (uint16_t)(at - off);
    B[at] = (uint8_t)s.sclk_rev; B[at + 1] = (uint8_t)s.sclk_n;
    uint32_t rs = s.sclk_rev < 1 ? sizeof(ATOM_Tonga_SCLK_Dependency_Record) : sizeof(ATOM_Polaris_SCLK_Dependency_Record);
    for (int i = 0; i < 8; i++) {
        uint32_t e = at + 2 + rs * (uint32_t)i;
        B[e] = (uint8_t)i;
        p32(e + 3, SCLK[i]);
        B[e + 10] = i == 0 ? 0x80 : 0;                       /* (level 0: CKS off) */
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
    ATOM_FIRMWARE_INFO_V2_1* f = (ATOM_FIRMWARE_INFO_V2_1*)(B + fi);
    f->sHeader.usStructureSize = sizeof(*f); f->sHeader.ucTableFormatRevision = 2; f->sHeader.ucTableContentRevision = 1;
    ((ATOM_FIRMWARE_INFO*)f)->usReferenceClock = 10000;
    f->ulDefaultEngineClock = 30000; f->ulDefaultMemoryClock = 30000;
    /* VoltageObjectInfo 3.1: VDDC by SVI2 (and an EVV object), VDDCI by a GPIO table */
    uint32_t vo = 0x800;
    data_entry(GetIndexIntoMasterTable(DATA, VoltageObjectInfo), vo);
    uint32_t at = vo + sizeof(ATOM_COMMON_TABLE_HEADER);
    struct { uint8_t type, mode; uint16_t size; } O[3] = {
        { VOLTAGE_TYPE_VDDC, VOLTAGE_OBJ_SVID2, sizeof(ATOM_SVID2_VOLTAGE_OBJECT_V3) },
        { VOLTAGE_TYPE_VDDC, VOLTAGE_OBJ_EVV, 8 },
        { VOLTAGE_TYPE_VDDCI, VOLTAGE_OBJ_GPIO_LUT, sizeof(ATOM_GPIO_VOLTAGE_OBJECT_V3) } };
    for (int i = 0; i < 3; i++) { B[at] = O[i].type; B[at + 1] = O[i].mode; p16(at + 2, O[i].size); at += O[i].size; }
    p16(vo, (uint16_t)(at - vo)); B[vo + 2] = 3; B[vo + 3] = 1;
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
    CHECK(p->od_sclk == 145000 && p->od_mclk == 225000 && p->caps == 0x00010000);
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
    printf("PASS: Polaris power management model, stage 1 (PowerPlay table %d engine / %d memory levels, voltages, limits, fan; broken tables refused)\n", 8, 3);
    return 0;
}
