/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Mode setting on DCE 11.2 (gpu/polaris_kms.c, with radeon_atom.c and
 * edid.c) against a model RX 580: a synthetic AtomBIOS image with DCE 11.2's
 * table revisions (SetPixelClock 1.7, SelectCRTC_Source 1.3,
 * DIGxEncoderControl 1.5, UNIPHYTransmitterControl 1.6...), run by the real
 * interpreter on a register file in memory; its outputs a DisplayPort, an
 * HDMI and a dual-link DVI-D connector, each with its hot-plug pin (HPD
 * record -> GPIO_Pin_LUT). Behind the DisplayPort's AUX channel a model
 * sink: its DPCD, its EDID by I2C over AUX, and link training - clock
 * recovery only once the voltage swing it asks for is set, equalisation
 * only once the pre-emphasis is. Each table call is recorded and the mode
 * sets are checked: the order Linux's helpers call them in, the PLL picked,
 * the encoders' and transmitters' parameters, the link's lanes and rate,
 * the sink's registers after training, the scanout surface, line buffer,
 * watermarks (both sets, for power management's clocks too) and LUT; a DP++ adaptor driven as DVI, a training that fails,
 * a link too slow, a mode too fast.
 *   sh tools/tests/polaris_kms.sh */
#define RADEON_MODEL
#define POLARIS_KMS_MODEL
#define rad_atom_exec rad_atom_exec_real
#include "../../third_party/radeon/atom.c"
#include "../../gpu/radeon_atom.c"
#undef rad_atom_exec
int rad_atom_exec(radeon_t* r, int index, void* params, int size);
#include "../../gpu/edid.c"
#include "../../third_party/amdgpu/dce_11_2_kms.h"
#include "polaris_kms_layout.h"

extern int printf(const char*, ...);
extern int vprintf(const char*, __builtin_va_list);
extern void* calloc(size_t, size_t);
extern void free(void*);
extern void exit(int);
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

/* ── the kernel's services ─────────────────────────────────────────── */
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

static int A[L_COUNT];                 /* amdgpu's table indices and constants */

/* ── the model DisplayPort sink (on DDC/AUX line 0x91) ─────────────── */
static uint8_t g_dpcd[0x800];
static int g_need_v = 2, g_need_p = 1, g_never_cr, g_sink = CONNECTOR_OBJECT_ID_DISPLAYPORT;
static uint8_t EDID_DP[128], EDID_TV[128];
static int g_i2c_off, g_aux_msgs, g_vsemph, g_d3;
static void link_status(void) {
    int lanes = g_dpcd[0x101] & 0x1f, tp = g_dpcd[0x102] & 3;
    int all_eq = tp >= 2;
    uint8_t st[4] = { 0 }, adj[4] = { 0 };
    for (int l = 0; l < 4; l++) {
        int v = g_dpcd[0x103 + l] & 3, p = (g_dpcd[0x103 + l] >> 3) & 3;
        if (l >= lanes) continue;
        int cr = (tp == 1 && v >= g_need_v && !g_never_cr) || (tp >= 2 && !g_never_cr);
        int eq = tp >= 2 && cr && p >= g_need_p;
        st[l] = (uint8_t)(cr ? (eq ? 7 : 1) : 0);
        if (!eq) all_eq = 0;
        adj[l] = (uint8_t)(g_need_v | (tp >= 2 ? g_need_p : 0) << 2);
    }
    g_dpcd[0x202] = (uint8_t)(st[0] | st[1] << 4);
    g_dpcd[0x203] = (uint8_t)(st[2] | st[3] << 4);
    g_dpcd[0x204] = (uint8_t)(all_eq && lanes ? 1 : 0);
    g_dpcd[0x205] = 0;
    g_dpcd[0x206] = (uint8_t)(adj[0] | adj[1] << 4);
    g_dpcd[0x207] = (uint8_t)(adj[2] | adj[3] << 4);
}
/* ProcessAuxChannelTransaction, answered (gpu/radeon_atom.c's hook) */
int rad_atom_aux_model(radeon_t* r, void* argp, uint8_t* base) {
    (void)r;
    PROCESS_AUX_CHANNEL_TRANSACTION_PARAMETERS_V2* a = argp;
    CHECK(a->lpAuxRequest == 4 && a->lpDataOut == 20);
    if (a->ucChannelID != 0x91) { a->ucReplyStatus = 1; return 0; }   /* (no sink: a timeout) */
    CHECK(a->ucHPD_ID == 1);                                           /* (the DP connector's pin: HPD2) */
    g_aux_msgs++;
    int req = base[2] >> 4;
    uint32_t addr = base[0] | (uint32_t)base[1] << 8 | (uint32_t)(base[2] & 0xf) << 16;
    int bare = (base[3] >> 4) == 3;
    int size = bare ? 0 : (base[3] & 0xf) + 1;
    a->ucDataOutLen = 0;
    a->ucReplyStatus = 0;                                              /* (ACK) */
    if (req == 0x8) {                                                  /* native write */
        CHECK(addr + (uint32_t)size <= sizeof(g_dpcd));
        memcpy(g_dpcd + addr, base + 4, (size_t)size);
        if (addr <= 0x600 && addr + (uint32_t)size > 0x600 && g_dpcd[0x600] == 2) g_d3++;
        if (addr == 0x103) g_vsemph++;
    } else if (req == 0x9) {                                           /* native read */
        CHECK(addr + (uint32_t)size <= sizeof(g_dpcd));
        link_status();
        memcpy(base + 16, g_dpcd + addr, (size_t)size);
        a->ucDataOutLen = (uint8_t)size;
    } else {                                                           /* I2C over AUX, the EDID's 0x50 */
        CHECK(addr == 0x50);
        const uint8_t* e = g_sink == CONNECTOR_OBJECT_ID_DISPLAYPORT ? EDID_DP : EDID_TV;
        if ((req & ~4) == 0x0 && size == 1) g_i2c_off = base[4];
        else if ((req & ~4) == 0x1 && size) {
            CHECK(g_i2c_off + size <= 128);
            memcpy(base + 16, e + g_i2c_off, (size_t)size);
            g_i2c_off += size;
            a->ucDataOutLen = (uint8_t)size;
        }
    }
    return 0;
}

/* ── the calls ─────────────────────────────────────────────────────── */
typedef struct { int index; uint8_t ps[64]; } call_t;
static call_t g_calls[1024];
static int g_ncalls;
int rad_atom_exec(radeon_t* r, int index, void* params, int size) {
    CHECK(size <= 64);
    int rc = rad_atom_exec_real(r, index, params, size);
    if (rc == 0 && index == A[L_DPSVC]) {                              /* (GET_SINK_TYPE: what is on the line) */
        DP_ENCODER_SERVICE_PARAMETERS* s = params;
        CHECK(s->ucAction == ATOM_DP_ACTION_GET_SINK_TYPE);
        s->ucStatus = (uint8_t)(s->ucConfig == 0x91 ? g_sink : 0);
    }
    if (rc == 0 && g_ncalls < 1024) { g_calls[g_ncalls].index = index; memcpy(g_calls[g_ncalls].ps, params, (size_t)size); g_ncalls++; }
    return rc;
}
static const void* nth(int index, int k) {
    for (int i = 0; i < g_ncalls; i++) if (g_calls[i].index == index && k-- == 0) return g_calls[i].ps;
    return NULL;
}
static int pos_of(int index, int k) {
    for (int i = 0; i < g_ncalls; i++) if (g_calls[i].index == index && k-- == 0) return i;
    return -1;
}
static int count_of(int index) { int n = 0; for (int i = 0; i < g_ncalls; i++) n += g_calls[i].index == index; return n; }
/* the k-th DIG call with this action, its position */
static int dig_pos(int action, int k) {
    for (int i = 0; i < g_ncalls; i++)
        if (g_calls[i].index == A[L_DIG] && ((const t_dig5*)g_calls[i].ps)->action == action && k-- == 0) return i;
    return -1;
}
static int tx_pos(int action, int k) {
    for (int i = 0; i < g_ncalls; i++)
        if (g_calls[i].index == A[L_TX] && ((const t_tx6*)g_calls[i].ps)->action == action && k-- == 0) return i;
    return -1;
}

/* ── the video BIOS ────────────────────────────────────────────────── */
static uint8_t B[65536];
static void p16(uint32_t o, uint16_t v) { B[o] = (uint8_t)v; B[o + 1] = (uint8_t)(v >> 8); }

static void dtd(uint8_t* d, uint32_t khz, int ha, int hb, int hso, int hsw, int va, int vb, int vso, int vsw, uint8_t flags) {
    uint32_t c = khz / 10;
    d[0] = (uint8_t)c; d[1] = (uint8_t)(c >> 8);
    d[2] = (uint8_t)ha; d[3] = (uint8_t)hb; d[4] = (uint8_t)((ha >> 8) << 4 | (hb >> 8));
    d[5] = (uint8_t)va; d[6] = (uint8_t)vb; d[7] = (uint8_t)((va >> 8) << 4 | (vb >> 8));
    d[8] = (uint8_t)hso; d[9] = (uint8_t)hsw; d[10] = (uint8_t)((vso & 15) << 4 | (vsw & 15));
    d[11] = (uint8_t)((hso >> 8) << 6 | (hsw >> 8) << 4 | (vso >> 4) << 2 | (vsw >> 4));
    d[17] = flags;
}
static void make_edid(uint8_t* e, const char* name, int big) {
    static const uint8_t hdr[8] = { 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0 };
    memset(e, 0, 128);
    memcpy(e, hdr, 8);
    e[8] = 0x08; e[9] = 0x2E;
    e[18] = 1; e[19] = 4;
    e[20] = 0x80;                                            /* a digital input */
    e[35] = 1 << 5;                                          /* 640x480@60 */
    for (int i = 38; i < 54; i++) e[i] = 1;
    if (big) dtd(e + 54, 241500, 2560, 160, 48, 32, 1440, 41, 3, 5, 0x1A);   /* 2560x1440@60, CVT-RB */
    else dtd(e + 54, 148500, 1920, 280, 88, 44, 1080, 45, 4, 5, 0x1E);       /* 1920x1080@60 */
    uint8_t* n = e + 72;
    n[3] = 0xFC;
    memcpy(n + 5, name, strlen(name));
    n[5 + strlen(name)] = '\n';
    uint8_t s = 0;
    for (int i = 0; i < 127; i++) s = (uint8_t)(s + e[i]);
    e[127] = (uint8_t)(0x100 - s);
}

#define OP_MOVE_REG 1
#define OP_MOVE_PS  2
#define OP_MOVE_FB  4
#define OP_EOT      91
#define OP_CALL     82
static uint32_t at, g_cmd_master, g_data_master;
static void e8(uint8_t v) { B[at++] = v; }
static void e16(uint16_t v) { e8((uint8_t)v); e8((uint8_t)(v >> 8)); }
static void e32(uint32_t v) { e16((uint16_t)v); e16((uint16_t)(v >> 16)); }
static void cmd_entry(int index, uint32_t table) { p16(g_cmd_master + 4 + 2u * (uint32_t)index, (uint16_t)table); }
static void data_entry(int index, uint32_t table) { p16(g_data_master + 4 + 2u * (uint32_t)index, (uint16_t)table); }
static uint32_t table_begin(uint8_t frev, uint8_t crev) {
    uint32_t t = at;
    at += 6;
    B[t + 2] = frev; B[t + 3] = crev; B[t + 4] = 0; B[t + 5] = 64;
    return t;
}
static void table_end(uint32_t t) { e8(OP_EOT); p16(t, (uint16_t)(at - t)); }
static void copy_table(int index, uint8_t frev, uint8_t crev) {
    uint32_t t = table_begin(frev, crev);
    for (int i = 0; i < 8; i++) { e8(OP_MOVE_REG); e8(ATOM_ARG_PS); e16((uint16_t)(0x1000 + index * 8 + i)); e8((uint8_t)i); }
    table_end(t);
    cmd_entry(index, t);
}

static void make_bios(void) {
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
    g_cmd_master = 0x200;
    g_data_master = 0x400;
    p16(0x100 + ATOM_ROM_CMD_PTR, (uint16_t)g_cmd_master);
    p16(0x100 + ATOM_ROM_DATA_PTR, (uint16_t)g_data_master);
    p16(g_cmd_master, (uint16_t)(4 + sizeof(ATOM_MASTER_LIST_OF_COMMAND_TABLES)));
    p16(g_data_master, (uint16_t)(4 + sizeof(ATOM_MASTER_LIST_OF_DATA_TABLES)));
    data_entry(ATOM_DATA_IIO_PTR / 2 - 2, 0x600);
    p16(0x600, 8); B[0x604] = 0;
    /* FirmwareInfo 2.1: an RX 580's clocks */
    uint32_t fi = 0x700;
    data_entry(GetIndexIntoMasterTable(DATA, FirmwareInfo), fi);
    ATOM_FIRMWARE_INFO_V2_1* f = (ATOM_FIRMWARE_INFO_V2_1*)(B + fi);
    f->sHeader.usStructureSize = sizeof(*f); f->sHeader.ucTableFormatRevision = 2; f->sHeader.ucTableContentRevision = 1;
    ((ATOM_FIRMWARE_INFO*)f)->usReferenceClock = 10000;
    f->ulDefaultEngineClock = 113000;                        /* 1130 MHz */
    f->ulDefaultMemoryClock = 200000;                        /* 2000 MHz */
    f->ulMaxPixelClockPLL_Output = 120000;
    f->usMaxPixelClock = 60000;                              /* 600 MHz */
    f->ulDefaultDispEngineClkFreq = 60000;
    /* GPIO_Pin_LUT: three hot-plug pins in DC_GPIO_HPD_A, bits 8, 0, 16 */
    uint32_t gl = 0x780;
    data_entry(GetIndexIntoMasterTable(DATA, GPIO_Pin_LUT), gl);
    p16(gl, 4 + 3 * 4); B[gl + 2] = 2; B[gl + 3] = 1;
    static const struct { uint8_t shift, id; } PINS[3] = { { 8, 0x10 }, { 0, 0x11 }, { 16, 0x12 } };
    for (int i = 0; i < 3; i++) { p16(gl + 4 + 4u * (uint32_t)i, mmDC_GPIO_HPD_A); B[gl + 6 + 4 * i] = PINS[i].shift; B[gl + 7 + 4 * i] = PINS[i].id; }
    /* Object_Header 1.3: DisplayPort (UNIPHY link A), HDMI (UNIPHY1 link B), dual-link DVI-D (UNIPHY2 link A) */
    uint32_t oh = 0x800;
    data_entry(GetIndexIntoMasterTable(DATA, Object_Header), oh);
    ATOM_OBJECT_HEADER* h = (ATOM_OBJECT_HEADER*)(B + oh);
    h->sHeader.usStructureSize = 0x200; h->sHeader.ucTableFormatRevision = 1; h->sHeader.ucTableContentRevision = 3;
    h->usDeviceSupport = ATOM_DEVICE_DFP1_SUPPORT | ATOM_DEVICE_DFP2_SUPPORT | ATOM_DEVICE_DFP3_SUPPORT;
#define OBJ(type, en, id) (uint16_t)((type) << OBJECT_TYPE_SHIFT | (en) << ENUM_ID_SHIFT | (id))
    uint16_t conn[3] = { OBJ(GRAPH_OBJECT_TYPE_CONNECTOR, 1, CONNECTOR_OBJECT_ID_DISPLAYPORT),
                         OBJ(GRAPH_OBJECT_TYPE_CONNECTOR, 1, CONNECTOR_OBJECT_ID_HDMI_TYPE_A),
                         OBJ(GRAPH_OBJECT_TYPE_CONNECTOR, 1, CONNECTOR_OBJECT_ID_DUAL_LINK_DVI_D) };
    uint16_t enc[3] = { OBJ(GRAPH_OBJECT_TYPE_ENCODER, 1, ENCODER_OBJECT_ID_INTERNAL_UNIPHY),
                        OBJ(GRAPH_OBJECT_TYPE_ENCODER, 2, ENCODER_OBJECT_ID_INTERNAL_UNIPHY1),
                        OBJ(GRAPH_OBJECT_TYPE_ENCODER, 1, ENCODER_OBJECT_ID_INTERNAL_UNIPHY2) };
    uint16_t tags[3] = { ATOM_DEVICE_DFP1_SUPPORT, ATOM_DEVICE_DFP2_SUPPORT, ATOM_DEVICE_DFP3_SUPPORT };
    h->usDisplayPathTableOffset = 0x40;
    ((ATOM_DISPLAY_OBJECT_PATH_TABLE*)(B + oh + 0x40))->ucNumOfDispPath = 3;
    uint32_t pp = oh + 0x40 + offsetof(ATOM_DISPLAY_OBJECT_PATH_TABLE, asDispPath);
    for (int i = 0; i < 3; i++) {
        ATOM_DISPLAY_OBJECT_PATH* p = (ATOM_DISPLAY_OBJECT_PATH*)(B + pp);
        p->usDeviceTag = tags[i]; p->usSize = 10; p->usConnObjectId = conn[i]; p->usGPUObjectId = 0x1100;
        p16(pp + offsetof(ATOM_DISPLAY_OBJECT_PATH, usGraphicObjIds), enc[i]);
        pp += 10;
    }
    h->usConnectorObjectTableOffset = 0x100;
    ((ATOM_OBJECT_TABLE*)(B + oh + 0x100))->ucNumberOfObjects = 3;
    static const uint8_t DDC[3] = { 0x91, 0x92, 0x90 };
    for (int i = 0; i < 3; i++) {
        ATOM_OBJECT* o = (ATOM_OBJECT*)(B + oh + 0x100 + offsetof(ATOM_OBJECT_TABLE, asObjects) + sizeof(ATOM_OBJECT) * (unsigned)i);
        o->usObjectID = conn[i];
        o->usRecordOffset = (uint16_t)(0x180 + 0x20 * i);
        uint32_t rec = oh + 0x180 + 0x20u * (uint32_t)i;
        ATOM_I2C_RECORD* ir = (ATOM_I2C_RECORD*)(B + rec);
        ir->sheader.ucRecordType = ATOM_I2C_RECORD_TYPE;
        ir->sheader.ucRecordSize = sizeof(ATOM_I2C_RECORD);
        ((ATOM_I2C_ID_CONFIG_ACCESS*)&ir->sucI2cId)->ucAccess = DDC[i];
        rec += sizeof(ATOM_I2C_RECORD);
        ATOM_HPD_INT_RECORD* hr = (ATOM_HPD_INT_RECORD*)(B + rec);
        hr->sheader.ucRecordType = ATOM_HPD_INT_RECORD_TYPE;
        hr->sheader.ucRecordSize = sizeof(ATOM_HPD_INT_RECORD);
        hr->ucHPDIntGPIOID = PINS[i].id;
        B[rec + sizeof(ATOM_HPD_INT_RECORD)] = 0xFF;
    }
    /* the command tables, DCE 11.2's revisions */
    at = 0x1000;
    copy_table(A[L_PIX], 1, 7);
    copy_table(A[L_SRC], 1, 3);
    copy_table(A[L_DIG], 1, 5);
    copy_table(A[L_TX], 1, 6);
    copy_table(A[L_PG], 2, 1);
    int ones[] = { A[L_SCALER], A[L_OVERSCAN], A[L_DTD], A[L_EN], A[L_BLANK], A[L_LOCK], A[L_DPSVC] };
    for (unsigned i = 0; i < sizeof(ones) / sizeof(ones[0]); i++) copy_table(ones[i], 1, 1);
    copy_table(A[L_AUX], 1, 2);
    /* ProcessI2cChannelTransaction: the HDMI monitor's EDID */
    uint32_t t = table_begin(1, 1);
    for (int i = 0; i < 32; i++) {
        e8(OP_MOVE_FB); e8(ATOM_ARG_IMM); e8((uint8_t)i);
        e32((uint32_t)EDID_TV[4 * i] | (uint32_t)EDID_TV[4 * i + 1] << 8 | (uint32_t)EDID_TV[4 * i + 2] << 16 | (uint32_t)EDID_TV[4 * i + 3] << 24);
    }
    e8(OP_MOVE_PS); e8((uint8_t)(ATOM_ARG_IMM | ATOM_SRC_BYTE0 << 3 | 1 << 6)); e8(0); e8(HW_ASSISTED_I2C_STATUS_SUCCESS);
    table_end(t);
    cmd_entry(A[L_I2C], t);
    CHECK(at < 32768);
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
#define R(dw) g_regs[dw]
static const uint32_t CRTC_DW[6] = { 0, 0x200, 0x400, 0x2600, 0x2800, 0x2a00 };

static void card(radeon_t* r) {
    memset(r, 0, sizeof(*r));
    r->pci.bus = 1; r->pci.vendor = 0x1002; r->pci.device = 0x67DF;
    r->family = rad_family(0x67DF);
    r->mmio = (volatile uint8_t*)g_regs;
    r->mmio_size = sizeof(g_regs);
    R(mmCRTC_CONTROL) = 1;                                    /* (CRTC 0: the firmware's screen) */
    for (int i = 0; i < 6; i++) R(mmPIPE0_DMIF_BUFFER_CONTROL + i) = PIPE0_DMIF_BUFFER_CONTROL__DMIF_BUFFERS_ALLOCATION_COMPLETED_MASK;
    R(0x801) = 3u << 12;                                      /* (MC_SHARED_CHMAP: 8 channels) */
    R(mmD1VGA_CONTROL) = 1;
}

static const edid_mode_t* mode_of(const edid_mode_t* m, int n, int w) {
    for (int i = 0; i < n; i++) if (m[i].hdisplay == w) return &m[i];
    return NULL;
}

/* the interpreter's opcodes only amdgpu's cards' BIOSes use (MUL32, DIV32:
 * 64 bits between them; PROCESSDS and DEBUG: their operands skipped), and one
 * it does not know: the table fails, it does not pass for done */
static void test_vi_opcodes(void) {
    static uint8_t rom[256];
    struct card_info card;
    struct atom_context ctx;
    memset(&card, 0, sizeof(card));
    memset(&ctx, 0, sizeof(ctx));
    ctx.card = &card;
    ctx.bios = rom;
    ctx.bios_size = sizeof(rom);
    ctx.cmd_table = 16;                                    /* (its entries from 20 on) */
    static const uint8_t code[] = {
        0, 0, 0, 0, 0, 16,                                 /* (size, revisions, no workspace, 16 bytes of parameters) */
        122, 3, 0, 91, 91, 91,                             /* PROCESSDS: 3 bytes of data */
        121, 0x5A,                                         /* DEBUG 5A */
        123, 0x05, 0, 0xA0, 0x86, 0x01, 0x00,              /* MUL32 PS[0], 100000 */
        2, 0x02, 1, 0x40,                                  /* MOVE PS[1], quotient (the product's low half) */
        125, 0x05, 1, 0x00, 0x10, 0x00, 0x00,              /* DIV32 PS[1], 4096 */
        2, 0x02, 2, 0x40,                                  /* MOVE PS[2], quotient */
        2, 0x02, 3, 0x41,                                  /* MOVE PS[3], its high half */
        91 };
    memcpy(rom + 32, code, sizeof(code));
    rom[32] = sizeof(code);
    rom[20] = 32;
    uint32_t ps[4] = { 0x92345678u, 0, 0, 0 };
    uint64_t want = (uint64_t)0x92345678u * 100000u / 4096u;
    CHECK(atom_execute_table(&ctx, 0, ps, 4) == 0);
    CHECK(ps[1] == (uint32_t)((uint64_t)0x92345678u * 100000u) && ps[2] == (uint32_t)want && ps[3] == (uint32_t)(want >> 32));
    static const uint8_t bad[] = { 8, 0, 0, 0, 0, 16, 200, 91 };
    memcpy(rom + 128, bad, sizeof(bad));
    rom[22] = 128;
    CHECK(atom_execute_table(&ctx, 1, ps, 4) != 0);
    /* a table calling another: that one's parameters lie past its own - not past the caller's structure */
    static const uint8_t outer[] = { 20, 0, 0, 0, 0, 4, 2, 0x05, 1, 0x44, 0x33, 0x22, 0x11, OP_CALL, 3, 2, 0x01, 0, 1, 91 };
    static const uint8_t inner[] = { 14, 0, 0, 0, 0, 4, 44, 0x05, 0, 1, 0, 0, 0, 91 };   /* (ADD PS[0], 1) */
    memcpy(rom + 160, outer, sizeof(outer));
    memcpy(rom + 200, inner, sizeof(inner));
    rom[24] = 160;
    rom[26] = 200;
    radeon_t r;
    memset(&r, 0, sizeof(r));
    r.atom = &ctx;
    uint32_t in[3] = { 7, 0xA5A5A5A5u, 0xA5A5A5A5u };
    CHECK(rad_atom_exec_real(&r, 2, in, 4) == 0 && in[0] == 0x11223345u && in[1] == 0xA5A5A5A5u && in[2] == 0xA5A5A5A5u);
}

int main(int argc, char** argv) {
    g_verbose = argc > 1;
    (void)argv;
    amdgpu_indices(A);
    test_vi_opcodes();
    /* amdgpu's indices are radeon's (one BIOS format): the model's tables are found either way */
    CHECK(A[L_PIX] == GetIndexIntoMasterTable(COMMAND, SetPixelClock) && A[L_TX] == GetIndexIntoMasterTable(COMMAND, UNIPHYTransmitterControl));
    CHECK(A[L_AUX] == GetIndexIntoMasterTable(COMMAND, ProcessAuxChannelTransaction) && A[L_PG] == GetIndexIntoMasterTable(COMMAND, EnableDispPowerGating));
    make_edid(EDID_DP, "BANANA DP", 1);
    make_edid(EDID_TV, "BANANA TV", 0);
    make_bios();
    radeon_t r;
    card(&r);
    CHECK(RAD_IS_POLARIS(r.family));
    char why[128];
    CHECK(rad_atom_init(&r, why, sizeof(why)) == 0);
    CHECK(r.npaths == 3 && r.clk.max_pixel_clock == 60000 && r.clk.default_dispclk == 60000);
    /* the hot-plug pins: DC_GPIO_HPD_A bits 8, 0, 16 */
    CHECK(r.paths[0].hpd_reg == mmDC_GPIO_HPD_A && r.paths[0].hpd_mask == 1u << 8 && r.paths[1].hpd_mask == 1u && r.paths[2].hpd_mask == 1u << 16);
    CHECK(r.paths[0].conn_type == CONNECTOR_OBJECT_ID_DISPLAYPORT && r.paths[0].i2c_id == 0x91);

    /* the DisplayPort monitor: its type, its DPCD (DP 1.2, 5.4 GHz, 4 lanes, TPS3, enhanced framing, downspread), its EDID by AUX */
    g_dpcd[0] = 0x12; g_dpcd[1] = 0x14; g_dpcd[2] = 0xC4; g_dpcd[3] = 0x01;
    uint8_t edid[128];
    CHECK(pol_kms_path_kind(&r, 0, 1) == RAD_OUT_DP);
    CHECK(pol_kms_probe(&r, 0, edid) == 0 && !memcmp(edid, EDID_DP, 128) && g_aux_msgs > 8);
    CHECK(pol_kms_path_kind(&r, 0, 1) == RAD_OUT_DP);
    CHECK(pol_kms_max_clock(&r, 0, RAD_OUT_DP) == 600000);     /* (4 x 5.4 GHz: 720 MHz - the BIOS's 600) */
    edid_mode_t modes[16];
    int n = edid_modes(edid, modes, 16);
    const edid_mode_t* qhd = mode_of(modes, n, 2560);
    CHECK(qhd && qhd->clock == 241500 && qhd->htotal == 2720 && qhd->vtotal == 1481);

    /* 2560x1440@60 on it, CRTC 0 */
    uint64_t fb = 0xF04000000ull;
    g_ncalls = 0;
    int rc = pol_kms_set(&r, 0, 0, 1, qhd, fb, 2560, 1440, 2560, why, sizeof(why));
    if (rc) printf("why: %s\n", why);
    CHECK(rc == 0);
    /* the order Linux's helpers call them in */
    int init = tx_pos(A[L_TX_INIT], 0), src = pos_of(A[L_SRC], 0), pg = pos_of(A[L_PG], 0), lock = pos_of(A[L_LOCK], 0);
    int blank = pos_of(A[L_BLANK], 0), off = pos_of(A[L_EN], 0), pix = pos_of(A[L_PIX], 0), dtdp = pos_of(A[L_DTD], 0);
    int os = pos_of(A[L_OVERSCAN], 0), sc = pos_of(A[L_SCALER], 0), voff = dig_pos(A[L_VIDEO_OFF], 0);
    int txoff = tx_pos(ATOM_TRANSMITTER_ACTION_DISABLE, 0), on = pos_of(A[L_EN], 1), unblank = pos_of(A[L_BLANK], 1);
    int unlock = pos_of(A[L_LOCK], 1), stream = dig_pos(A[L_STREAM_SETUP], 0), panel = dig_pos(A[L_PANEL_MODE], 0);
    int txon = tx_pos(ATOM_TRANSMITTER_ACTION_ENABLE, 0), start = dig_pos(A[L_TRAIN_START], 0), tp1 = dig_pos(A[L_TP1], 0);
    int tp3 = dig_pos(A[L_TP3], 0), done = dig_pos(A[L_TRAIN_DONE], 0), von = dig_pos(A[L_VIDEO_ON], 0);
    CHECK(init == 0 && src == 1 && pg == 2 && lock == 3 && blank == 4 && off == 5 && pix == 6 && dtdp == 7);
    CHECK(os > dtdp && sc > os && voff > sc && txoff > voff && on > txoff && unblank > on && unlock > unblank);
    CHECK(stream > unlock && panel > stream && txon > panel && start > txon && tp1 > start && tp3 > tp1 && done > tp3 && von > done);
    CHECK(von == g_ncalls - 1 && dig_pos(A[L_TP2], 0) == -1);             /* (the sink does TPS3) */
    /* the CRTC: power gating off, locked, blanked and off, then on */
    CHECK(((const t_pg*)nth(A[L_PG], 0))->pipe == 0 && ((const t_pg*)nth(A[L_PG], 0))->enable == ATOM_DISABLE);
    CHECK(((const ENABLE_CRTC_PS_ALLOCATION*)nth(A[L_LOCK], 0))->ucEnable == 1 && ((const ENABLE_CRTC_PS_ALLOCATION*)nth(A[L_LOCK], 1))->ucEnable == 0);
    CHECK(((const BLANK_CRTC_PS_ALLOCATION*)nth(A[L_BLANK], 0))->ucBlanking == 1 && ((const BLANK_CRTC_PS_ALLOCATION*)nth(A[L_BLANK], 1))->ucBlanking == 0);
    /* routed to DIG 1 in DP mode; the clock from the DTO */
    const t_src3* s3 = nth(A[L_SRC], 0);
    CHECK(s3->crtc == 0 && s3->enc_id == ASIC_INT_DIG1_ENCODER_ID && s3->mode == ATOM_ENCODER_MODE_DP && s3->bpc == PANEL_8BIT_PER_COLOR);
    const t_pix7* px = nth(A[L_PIX], 0);
    CHECK(px->clock == 2415000 && px->ppll == A[L_DP_DTO] && px->tx_id == ENCODER_OBJECT_ID_INTERNAL_UNIPHY);
    CHECK(px->enc_mode == ATOM_ENCODER_MODE_DP && px->crtc == 0 && px->misc == 0);
    const SET_CRTC_USING_DTD_TIMING_PARAMETERS* dt = nth(A[L_DTD], 0);
    CHECK(dt->usH_Size == 2560 && dt->usH_Blanking_Time == 160 && dt->usH_SyncOffset == 48 && dt->usH_SyncWidth == 32);
    CHECK(dt->usV_Size == 1440 && dt->usV_Blanking_Time == 41 && dt->usV_SyncOffset == 3 && dt->usV_SyncWidth == 5);
    CHECK(dt->susModeMiscInfo.usAccess == ATOM_VSYNC_POLARITY);
    /* the link: 4 lanes at 2.7 GHz (241.5 MHz needs more than 4 x 1.62 GHz) */
    const t_dig5* st = (const t_dig5*)g_calls[stream].ps;
    CHECK(st->dig == 0 && st->mode == ATOM_ENCODER_MODE_DP && st->lanes == 4 && st->pixel_clock == 24150);
    CHECK(st->bpc == PANEL_8BIT_PER_COLOR && st->link_rate == 10);
    CHECK(((const t_dig5*)g_calls[panel].ps)->mode == DP_PANEL_MODE_EXTERNAL_DP_MODE);
    const t_tx6* tx = (const t_tx6*)g_calls[txon].ps;
    CHECK(tx->phy == ATOM_PHY_ID_UNIPHYA && tx->mode == ATOM_ENCODER_MODE_DP && tx->lanes == 4 && tx->sym_clock == 27000);
    CHECK(tx->hpd == 2 && tx->dig_sel == 1 && tx->conn == CONNECTOR_OBJECT_ID_DISPLAYPORT);
    /* trained: the sink's registers as set, the levels it asked for on every lane */
    CHECK(g_dpcd[0x100] == 0x0a && g_dpcd[0x101] == 0x84 && g_dpcd[0x102] == 0 && g_dpcd[0x107] == 0x10 && g_dpcd[0x600] == 1);
    for (int l = 0; l < 4; l++) CHECK((g_dpcd[0x103 + l] & 3) == g_need_v && ((g_dpcd[0x103 + l] >> 3) & 3) == g_need_p);
    int vs = tx_pos(A[L_VSEMPH], 0);
    CHECK(vs > tp1 && ((const t_tx6*)g_calls[vs].ps)->mode == 0);                 /* (the first: level 0) */
    CHECK(g_vsemph >= 3 && g_d3 == 1);                                            /* (D3 when it was turned off) */
    /* the scanout surface, line buffer, watermarks, LUT, FMT */
    CHECK(R(mmGRPH_PRIMARY_SURFACE_ADDRESS) == (uint32_t)fb && R(mmGRPH_PRIMARY_SURFACE_ADDRESS_HIGH) == (uint32_t)(fb >> 32));
    CHECK(R(mmGRPH_PITCH) == 2560 && R(mmGRPH_X_END) == 2560 && R(mmGRPH_Y_END) == 1440 && R(mmGRPH_ENABLE) == 1);
    CHECK(R(mmGRPH_CONTROL) == 2u && R(mmLB_DESKTOP_HEIGHT) == 1440 && R(mmVIEWPORT_SIZE) == (2560u << 16 | 1440u));
    CHECK(((R(mmLB_MEMORY_CTRL) & LB_MEMORY_CTRL__LB_MEMORY_CONFIG_MASK) >> LB_MEMORY_CTRL__LB_MEMORY_CONFIG__SHIFT) == 0);
    CHECK((R(mmPIPE0_DMIF_BUFFER_CONTROL) & 7) == 4);
    uint32_t urg = R(mmDPG_PIPE_URGENCY_CONTROL);
    /* (the latency as Linux works it out - its 20.12 fixed point wraps the engine's and the memory's
     *  clocks in kHz above 1 GHz, so the bandwidths come out lower than they are: the same marks
     *  amdgpu programs, on the safe side) */
    CHECK((urg >> 16) == 2720u * 1000000u / 241500u && (urg & 0xFFFF) == 16939);
    /* power management's clocks (stage 3): set A for the highest, set B for the lowest - with this
     * board's 8 channels Linux's sums give both the same mark; both again for the BIOS's clocks after */
    uint32_t lt, la, lb;
    pol_kms_watermarks(&lt, &la, &lb);
    CHECK(lt == 2720u * 1000000u / 241500u && la == 16939 && lb == la);
    CHECK(pol_kms_dpm_clocks(&r, 30000, 30000, 200000, 134000) == 1);
    pol_kms_watermarks(&lt, &la, &lb);
    CHECK(lt == 2720u * 1000000u / 241500u && la == 14170 && lb == 14170 && (R(mmDPG_PIPE_URGENCY_CONTROL) & 0xFFFF) == lb);
    CHECK(pol_kms_dpm_clocks(&r, 0, 0, 0, 0) == 1 && (R(mmDPG_PIPE_URGENCY_CONTROL) & 0xFFFF) == 16939);
    CHECK(R(mmDC_LUT_30_COLOR) == 0x3FFFFFFF && R(mmDC_LUT_WRITE_EN_MASK) == 7 && (R(mmPRESCALE_GRPH_CONTROL) & 0x10));
    CHECK(R(mmFMT_BIT_DEPTH_CONTROL) == 0x11 && R(mmD1VGA_CONTROL) == 0);
    char info[160];
    pol_kms_info(&r, info, sizeof(info));
    CHECK(strstr(info, "2560x1440@60") && strstr(info, "4 lanes at 2.70 GHz") && strstr(info, "trained"));

    /* the HDMI monitor, CRTC 1: DVI signalling through UNIPHY1 link B - DIG 3, PHY D, its combo PLL */
    uint8_t e2[128];
    CHECK(pol_kms_probe(&r, 1, e2) == 0 && !memcmp(e2, EDID_TV, 128) && pol_kms_path_kind(&r, 1, 1) == RAD_OUT_TMDS);
    CHECK(pol_kms_max_clock(&r, 1, RAD_OUT_TMDS) == 165000);
    edid_mode_t tvm[16];
    int tn = edid_modes(e2, tvm, 16);
    const edid_mode_t* fhd = mode_of(tvm, tn, 1920);
    g_ncalls = 0;
    CHECK(pol_kms_set(&r, 1, 1, 1, fhd, fb, 1920, 1080, 1920, why, sizeof(why)) == 0);
    px = nth(A[L_PIX], 0);
    CHECK(px->clock == 1485000 && px->ppll == A[L_COMBOPHY_PLL0] + 3 && px->enc_mode == ATOM_ENCODER_MODE_DVI && px->crtc == 1 && px->misc == 0);
    CHECK(((const t_src3*)nth(A[L_SRC], 0))->enc_id == ASIC_INT_DIG4_ENCODER_ID);
    tx = (const t_tx6*)g_calls[tx_pos(ATOM_TRANSMITTER_ACTION_ENABLE, 0)].ps;
    CHECK(tx->phy == ATOM_PHY_ID_UNIPHYD && tx->lanes == 4 && tx->sym_clock == 14850 && tx->hpd == 1 && tx->dig_sel == 1u << 3);
    CHECK(tx->conn == CONNECTOR_OBJECT_ID_HDMI_TYPE_A && tx->mode == ATOM_ENCODER_MODE_DVI);
    CHECK(dig_pos(A[L_TRAIN_START], 0) == -1 && dig_pos(A[L_VIDEO_ON], 0) == -1);
    CHECK(R(mmGRPH_PITCH + CRTC_DW[1]) == 1920 && ((R(mmLB_MEMORY_CTRL + CRTC_DW[1]) >> 20) & 3) == 2);
    CHECK((R(mmPIPE0_DMIF_BUFFER_CONTROL + 1) & 7) == 2);
    /* ... the DP monitor's mode is too fast for it */
    CHECK(pol_kms_set(&r, 1, 1, 1, qhd, fb, 2560, 1440, 2560, why, sizeof(why)) == -1 && strstr(why, "too fast"));

    /* 2560x1600 (268.5 MHz) on the dual-link DVI-D: both links, the BIOS told so */
    edid_mode_t big = { 268500, 2560, 2608, 2640, 2720, 1600, 1603, 1609, 1646, EDID_NVSYNC, 60 };
    g_ncalls = 0;
    CHECK(pol_kms_max_clock(&r, 2, RAD_OUT_TMDS) == 330000);
    CHECK(pol_kms_set(&r, 2, 2, 1, &big, fb, 2560, 1600, 2560, why, sizeof(why)) == 0);
    px = nth(A[L_PIX], 0);
    CHECK(px->ppll == A[L_COMBOPHY_PLL0] + 4 && px->misc == A[L_DUALLINK] && px->tx_id == ENCODER_OBJECT_ID_INTERNAL_UNIPHY2);
    tx = (const t_tx6*)g_calls[tx_pos(ATOM_TRANSMITTER_ACTION_ENABLE, 0)].ps;
    CHECK(tx->lanes == 8 && tx->phy == ATOM_PHY_ID_UNIPHYE && tx->hpd == 3);
    CHECK(((const t_dig5*)g_calls[dig_pos(A[L_STREAM_SETUP], 0)].ps)->lanes == 8);
    /* ... and on a 2-channel board (an RX 460's 128 bits) the lowest clocks need set B's longer mark */
    R(0x801) = 1u << 12;
    CHECK(pol_kms_set(&r, 2, 2, 1, &big, fb, 2560, 1600, 2560, why, sizeof(why)) == 0);
    CHECK(pol_kms_dpm_clocks(&r, 30000, 30000, 200000, 134000) == 1);
    pol_kms_watermarks(&lt, &la, &lb);
    CHECK(lb > la);                                               /* (CRTC 2's registers: the marks the code worked out) */
    CHECK(pol_kms_dpm_clocks(&r, 0, 0, 0, 0) == 1);
    R(0x801) = 3u << 12;

    /* a DP++ adaptor on the DisplayPort connector: an HDMI sink, driven as DVI (EDID by the DDC line) */
    g_sink = CONNECTOR_OBJECT_ID_HDMI_TYPE_A;
    CHECK(pol_kms_probe(&r, 0, e2) == 0 && !memcmp(e2, EDID_TV, 128) && pol_kms_path_kind(&r, 0, 1) == RAD_OUT_TMDS);
    g_ncalls = 0;
    CHECK(pol_kms_set(&r, 0, 0, 1, fhd, fb, 1920, 1080, 1920, why, sizeof(why)) == 0);
    CHECK(((const t_pix7*)nth(A[L_PIX], 0))->ppll == A[L_COMBOPHY_PLL0] && ((const t_pix7*)nth(A[L_PIX], 0))->enc_mode == ATOM_ENCODER_MODE_DVI);
    CHECK(dig_pos(A[L_TRAIN_START], 0) == -1);
    g_sink = CONNECTOR_OBJECT_ID_DISPLAYPORT;

    /* a sink that never recovers the clock: refused, the reason kept, the training finished */
    CHECK(pol_kms_probe(&r, 0, edid) == 0);
    g_never_cr = 1;
    g_ncalls = 0;
    CHECK(pol_kms_set(&r, 0, 0, 1, qhd, fb, 2560, 1440, 2560, why, sizeof(why)) == -1 && strstr(why, "clock recovery"));
    CHECK(dig_pos(A[L_TRAIN_DONE], 0) > 0 && dig_pos(A[L_TP3], 0) == -1 && g_dpcd[0x102] == 0);
    pol_kms_info(&r, info, sizeof(info));
    CHECK(strstr(info, "training failed"));
    g_never_cr = 0;

    /* a link too slow: one lane at 1.62 GHz carries 54 MHz */
    g_dpcd[1] = 0x06; g_dpcd[2] = 0x81;
    CHECK(pol_kms_probe(&r, 0, edid) == 0 && pol_kms_max_clock(&r, 0, RAD_OUT_DP) == 54000);
    g_ncalls = 0;
    CHECK(pol_kms_set(&r, 0, 0, 1, qhd, fb, 2560, 1440, 2560, why, sizeof(why)) == -1 && strstr(why, "too fast") && g_ncalls == 0);
    /* a DP 1.1 sink: 2.7 GHz at most, whatever it claims */
    g_dpcd[0] = 0x11; g_dpcd[1] = 0x14; g_dpcd[2] = 0x84;
    CHECK(pol_kms_probe(&r, 0, edid) == 0 && pol_kms_max_clock(&r, 0, RAD_OUT_DP) == 360000);
    printf("PASS: Polaris DCE 11.2 mode setting model (DisplayPort trained at 4 x 2.7 GHz, HDMI, dual-link DVI, a DP++ adaptor, refusals)\n");
    return 0;
}
