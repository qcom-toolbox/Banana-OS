/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Mode setting on DCE 11.2 (Polaris: the RX 400 / 500), as Linux 4.19's
 * amdgpu does it (dce_v11_0.c, atombios_crtc.c, atombios_encoders.c,
 * atombios_dp.c - MIT): through the video BIOS's command tables, in the
 * order the DRM CRTC helper calls them.
 *   - the output's encoder prepared: its DIG picked, the CRTC routed to it
 *     (SelectCRTC_Source), the FMT block set for 8 bits a component;
 *   - the CRTC prepared: its power gating off, locked, blanked, off;
 *   - the mode: SetPixelClock 1.7 (the BIOS works the PLL out itself: a
 *     PHY's own "combo" PLL for DVI / HDMI, the DTO for DisplayPort),
 *     SetCRTC_UsingDTDTiming, the scanout surface, the line buffer and the
 *     display's watermarks (dce_v11_0_bandwidth_update), no overscan, no
 *     scaler;
 *   - the encoder off (the DIG, its transmitter, a DP sink to D3);
 *   - the CRTC on and unlocked, its colour pipeline bypassed and the LUT
 *     linear (dce_v11_0_crtc_load_lut);
 *   - the encoder on: the DIG's stream set up (DIGxEncoderControl 1.5),
 *     its transmitter on (UNIPHYTransmitterControl 1.6) and, on
 *     DisplayPort, the link trained (clock recovery, then channel
 *     equalisation, vs / pre-emphasis as the sink asks) and the video on.
 * DisplayPort's AUX channel goes through ProcessAuxChannelTransaction
 * (kernel/radeon_atom.c): the sink's DPCD, its EDID by I2C over AUX. A
 * DisplayPort connector with a passive HDMI / DVI adaptor (the BIOS's
 * DPEncoderService says the sink is not DisplayPort) is driven as DVI.
 *
 * Left out, as in kernel/radeon_kms.c: HDMI's own signalling and audio
 * (HDMI monitors get DVI signalling: up to 165 MHz, 1080p60), deep colour,
 * spread spectrum, MST, eDP panels, a CRTC's PLL shared with another. The
 * display clock is the one the BIOS left (no SMU power management): modes
 * faster than it are refused. */
#include "radeon.h"
#include "kstring.h"
#include "serial.h"
#include "timer.h"
#include "../third_party/radeon/atom-types.h"
#include "../third_party/amdgpu/atombios.h"
#include "../third_party/radeon/ObjectID.h"
#include "../third_party/amdgpu/dce_11_2_kms.h"
#include "../third_party/amdgpu/dce_v11_0_wm.h"

#define IDX(t) GetIndexIntoMasterTable(COMMAND, t)
#define FIELD(reg, f, v) (((uint32_t)(v) << reg##__##f##__SHIFT) & reg##__##f##_MASK)
#define SET(x, reg, f, v) (((x) & ~reg##__##f##_MASK) | FIELD(reg, f, v))

/* the CRTCs' register blocks, dwords from CRTC 0's (vid.h's CRTCn_REGISTER_OFFSET) */
static const uint32_t CRTC[6] = { 0, 0x200, 0x400, 0x2600, 0x2800, 0x2a00 };
static const uint32_t VGA_CONTROL[6] = { mmD1VGA_CONTROL, mmD2VGA_CONTROL, mmD3VGA_CONTROL,
                                         mmD4VGA_CONTROL, mmD5VGA_CONTROL, mmD6VGA_CONTROL };
#define MC_SHARED_CHMAP 0x801            /* (gmc_8_1_d.h; NOOFCHAN bits 15:12) */

static uint32_t rd(radeon_t* r, uint32_t dw) { return rad_rd(r, dw * 4); }
static void wr(radeon_t* r, uint32_t dw, uint32_t v) { rad_wr(r, dw * 4, v); }
static void udelay(uint32_t us) {
    uint64_t end = timer_counter() + (uint64_t)us * 1000u;
    while (timer_counter() < end) __asm__ volatile("pause");
}
static int exec(radeon_t* r, int index, void* ps) { return rad_atom_exec(r, index, ps, 64); }

/* ── DisplayPort: AUX, the DPCD (drm_dp_helper's, as amdgpu uses them) ── */

enum { AUX_I2C_WRITE = 0x0, AUX_I2C_READ = 0x1, AUX_I2C_MOT = 0x4, AUX_NATIVE_WRITE = 0x8, AUX_NATIVE_READ = 0x9 };
#define DPCD_REV            0x000
#define DPCD_MAX_LINK_RATE  0x001
#define DPCD_MAX_LANE_COUNT 0x002
#define DPCD_AUX_RD_INTERVAL 0x00e
#define DPCD_LINK_BW_SET    0x100
#define DPCD_LANE_COUNT_SET 0x101
#define DPCD_TRAINING_PATTERN_SET 0x102
#define DPCD_TRAINING_LANE0_SET 0x103
#define DPCD_DOWNSPREAD_CTRL 0x107
#define DPCD_LANE0_1_STATUS 0x202
#define DPCD_SET_POWER      0x600
#define DPCD_SIZE 15                     /* (DP_RECEIVER_CAP_SIZE) */
#define TRAIN_MAX_SWING     0x04
#define TRAIN_MAX_PREEMPH   0x20

typedef struct {
    int probed, dp;                      /* dp: the sink is DisplayPort (not a DP++ adaptor's HDMI / DVI) */
    uint8_t dpcd[DPCD_SIZE];
    int inited;                          /* its transmitter's INIT done */
} out_t;
static out_t g_out[RAD_PATHS];
static char g_last[160];

static int hpd_of(const rad_path_t* p) {               /* (amdgpu_atombios_get_hpd_info_from_gpio) */
    if (p->hpd_reg != mmDC_GPIO_HPD_A) return -1;
    switch (p->hpd_mask) {
    case 1u << 0: return 0;  case 1u << 8: return 1;  case 1u << 16: return 2;
    case 1u << 24: return 3; case 1u << 26: return 4; case 1u << 28: return 5;
    }
    return -1;
}

/* one AUX message (amdgpu_atombios_dp_aux_transfer): bytes moved, or -1; *reply: native bits 1:0, I2C bits 3:2 */
static int aux_msg(radeon_t* r, const rad_path_t* p, int req, uint32_t addr, uint8_t* buf, int size, uint8_t* reply) {
    uint8_t tx[20], ack = 0;
    int hpd = hpd_of(p);
    tx[0] = (uint8_t)addr;
    tx[1] = (uint8_t)(addr >> 8);
    tx[2] = (uint8_t)(req << 4 | ((addr >> 16) & 0xf));
    tx[3] = (uint8_t)(size ? size - 1 : 0);
    int rc;
    if ((req & ~AUX_I2C_MOT) == AUX_NATIVE_WRITE || (req & ~AUX_I2C_MOT) == AUX_I2C_WRITE) {
        int n = 4 + size;
        tx[3] |= (uint8_t)((size ? n : 3) << 4);
        if (size) memcpy(tx + 4, buf, (size_t)size);
        rc = rad_atom_aux(r, p->i2c_id, (uint8_t)(hpd < 0 ? 0xFF : hpd), tx, n, NULL, 0, &ack);
        if (rc >= 0) rc = size;
    } else {
        tx[3] |= (uint8_t)((size ? 4 : 3) << 4);
        rc = rad_atom_aux(r, p->i2c_id, (uint8_t)(hpd < 0 ? 0xFF : hpd), tx, 4, buf, size, &ack);
    }
    *reply = (uint8_t)(ack >> 4);
    return rc < 0 ? -1 : rc;
}

/* a native DPCD access, retried on DEFER as drm_dp_dpcd_access: the bytes, or -1 */
static int dpcd(radeon_t* r, const rad_path_t* p, int write, uint32_t addr, uint8_t* buf, int size) {
    for (int retry = 0; retry < 32; retry++) {
        uint8_t reply = 0;
        int n = aux_msg(r, p, write ? AUX_NATIVE_WRITE : AUX_NATIVE_READ, addr, buf, size, &reply);
        if (n >= 0 && (reply & 3) == 0) return n;          /* (ACK) */
        if (n >= 0 && (reply & 3) == 1) return -1;         /* (NACK) */
        udelay(500);                                       /* (DEFER, or no answer yet) */
    }
    return -1;
}
static int dpcd_w1(radeon_t* r, const rad_path_t* p, uint32_t addr, uint8_t v) { return dpcd(r, p, 1, addr, &v, 1) == 1 ? 0 : -1; }

/* an I2C-over-AUX message, retried on DEFER (drm_dp_i2c_do_msg): 0, or -1 */
static int i2c_msg(radeon_t* r, const rad_path_t* p, int req, uint8_t* buf, int size) {
    for (int retry = 0; retry < 32; retry++) {
        uint8_t reply = 0;
        int n = aux_msg(r, p, req, 0x50, buf, size, &reply);
        if (n < 0) { udelay(500); continue; }
        if ((reply & 3) == 2) { udelay(500); continue; }   /* (native DEFER) */
        if ((reply & 3) == 1) return -1;
        int i2c = (reply >> 2) & 3;
        if (i2c == 2) { udelay(500); continue; }           /* (I2C DEFER) */
        if (i2c == 1) return -1;
        if ((req & ~AUX_I2C_MOT) == AUX_I2C_READ && n != size) return -1;
        return 0;
    }
    return -1;
}

/* the EDID's first block by I2C over AUX: offset 0 written, then 8 reads of 16 */
static int aux_edid(radeon_t* r, const rad_path_t* p, uint8_t* edid) {
    uint8_t off = 0;
    int ok = i2c_msg(r, p, AUX_I2C_WRITE | AUX_I2C_MOT, &off, 1) == 0;
    for (int i = 0; ok && i < 8; i++) ok = i2c_msg(r, p, AUX_I2C_READ | AUX_I2C_MOT, edid + 16 * i, 16) == 0;
    i2c_msg(r, p, AUX_I2C_READ, NULL, 0);                  /* (the stop: a bare address, MOT off) */
    if (!ok) return -1;
    static const uint8_t HDR[8] = { 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0 };
    uint8_t sum = 0;
    for (int i = 0; i < 128; i++) sum = (uint8_t)(sum + edid[i]);
    return memcmp(edid, HDR, 8) || sum ? -1 : 0;
}

/* lanes and link rate (kHz) for a pixel clock at 24 bits a pixel (amdgpu_atombios_dp_get_dp_link_config) */
static int dp_link_config(const uint8_t* dc, uint32_t clock, int* lanes, int* rate) {
    static const int RATES[3] = { 162000, 270000, 540000 };
    int max_rate = dc[DPCD_MAX_LINK_RATE] * 27000, max_lanes = dc[DPCD_MAX_LANE_COUNT] & 0x1f;
    if (dc[DPCD_REV] < 0x12 && max_rate > 270000) max_rate = 270000;   /* (5.4 GHz: DP 1.2 sinks) */
    for (int i = 0; i < 3 && RATES[i] <= max_rate; i++)
        for (int l = 1; l <= max_lanes; l <<= 1)
            if ((uint32_t)((uint64_t)l * (uint64_t)RATES[i] * 8 / 24) >= clock) { *lanes = l; *rate = RATES[i]; return 0; }
    return -1;
}

/* ── the output and its mode ───────────────────────────────────────── */

typedef struct {
    radeon_t* r;
    int crtc, path, pll, dig, enc_id, linkb, dual, mode, hpd;
    const rad_path_t* p;
    uint16_t enc;
    uint32_t clock;                      /* kHz */
    int lanes, rate;                     /* DisplayPort */
    uint8_t train[4];
} job_t;

static int is_uniphy(int id) {
    return id == ENCODER_OBJECT_ID_INTERNAL_UNIPHY || id == ENCODER_OBJECT_ID_INTERNAL_UNIPHY1 ||
           id == ENCODER_OBJECT_ID_INTERNAL_UNIPHY2;
}
static int is_dp_conn(const rad_path_t* p) {
    return p->conn_type == CONNECTOR_OBJECT_ID_DISPLAYPORT || p->conn_type == CONNECTOR_OBJECT_ID_eDP;
}

int pol_kms_probe(radeon_t* r, int path, uint8_t* edid) {
    if (path < 0 || path >= r->npaths) return -1;
    const rad_path_t* p = &r->paths[path];
    out_t* o = &g_out[path];
    o->probed = 1;
    o->dp = 0;
    if (is_dp_conn(p) && p->i2c_id) {
        /* the sink's type (amdgpu_atombios_dp_get_sinktype): DisplayPort, or an adaptor's TMDS */
        uint32_t ps[16] = { 0 };                           /* (the parameter space the tables may read: 64 bytes) */
        DP_ENCODER_SERVICE_PARAMETERS* a = (void*)ps;
        a->ucAction = ATOM_DP_ACTION_GET_SINK_TYPE;
        a->ucConfig = p->i2c_id;
        int sink = exec(r, IDX(DPEncoderService), ps) == 0 ? a->ucStatus : CONNECTOR_OBJECT_ID_DISPLAYPORT;
        if (sink == CONNECTOR_OBJECT_ID_DISPLAYPORT || sink == CONNECTOR_OBJECT_ID_eDP) {
            if (dpcd(r, p, 0, DPCD_REV, o->dpcd, DPCD_SIZE) != DPCD_SIZE || !o->dpcd[0]) return -1;
            o->dp = 1;
            return aux_edid(r, p, edid);
        }
    }
    return p->i2c_id ? rad_atom_read_edid(r, p->i2c_id, edid) : -1;
}

int pol_kms_path_kind(radeon_t* r, int path, int digital) {
    (void)digital;
    if (path < 0 || path >= r->npaths) return RAD_OUT_NONE;
    const rad_path_t* p = &r->paths[path];
    int uniphy = 0;
    for (int i = 0; i < p->nenc; i++) if (is_uniphy((p->enc_obj[i] & OBJECT_ID_MASK) >> OBJECT_ID_SHIFT)) uniphy = 1;
    if (!uniphy) return RAD_OUT_NONE;                                   /* (no DAC on Polaris) */
    if (is_dp_conn(p)) return g_out[path].probed && !g_out[path].dp ? RAD_OUT_TMDS : RAD_OUT_DP;
    return RAD_OUT_TMDS;
}

uint32_t pol_kms_max_clock(radeon_t* r, int path, int kind) {
    const rad_path_t* p = &r->paths[path];
    uint32_t lim;
    if (kind == RAD_OUT_DP) {
        const uint8_t* dc = g_out[path].dpcd;
        int max_rate = dc[DPCD_MAX_LINK_RATE] * 27000, lanes = dc[DPCD_MAX_LANE_COUNT] & 0x1f;
        if (dc[DPCD_REV] < 0x12 && max_rate > 270000) max_rate = 270000;
        if (max_rate > 540000) max_rate = 540000;
        lim = (uint32_t)((uint64_t)lanes * (uint64_t)max_rate * 8 / 24);
    } else {
        lim = (p->conn_type == CONNECTOR_OBJECT_ID_DUAL_LINK_DVI_I || p->conn_type == CONNECTOR_OBJECT_ID_DUAL_LINK_DVI_D) ? 330000 : 165000;
    }
    uint32_t bios = r->clk.max_pixel_clock * 10, disp = r->clk.default_dispclk * 10;
    if (bios && bios < lim) lim = bios;
    if (disp && disp < lim) lim = disp;                                 /* (the display clock the BIOS left) */
    return lim;
}

/* the CRTC (amdgpu_atombios_crtc_*) */
static void crtc_cmd(job_t* j, int index, int on) {
    uint32_t ps[16] = { 0 };
    ENABLE_CRTC_PS_ALLOCATION* a = (void*)ps;           /* (EnableCRTC, UpdateCRTC_DoubleBufferRegisters) */
    a->ucCRTC = (uint8_t)j->crtc;
    a->ucEnable = (uint8_t)on;
    exec(j->r, index, ps);
}
static void crtc_blank(job_t* j, int blank) {
    uint32_t ps[16] = { 0 };
    BLANK_CRTC_PS_ALLOCATION* a = (void*)ps;
    a->ucCRTC = (uint8_t)j->crtc;
    a->ucBlanking = (uint8_t)blank;
    exec(j->r, IDX(BlankCRTC), ps);
}
static void powergate(job_t* j, int on) {
    uint32_t ps[16] = { 0 };
    ENABLE_DISP_POWER_GATING_PS_ALLOCATION* a = (void*)ps;
    a->ucDispPipeId = (uint8_t)j->crtc;
    a->ucEnable = (uint8_t)on;
    exec(j->r, IDX(EnableDispPowerGating), ps);
}
static void vga_enable(job_t* j, int on) {
    uint32_t v = rd(j->r, VGA_CONTROL[j->crtc]) & ~1u;
    wr(j->r, VGA_CONTROL[j->crtc], on ? v | 1 : v);
}
static void crtc_off(job_t* j) {                          /* (dce_v11_0_crtc_dpms OFF) */
    if (rd(j->r, mmCRTC_CONTROL + CRTC[j->crtc]) & CRTC_CONTROL__CRTC_MASTER_EN_MASK) {
        vga_enable(j, 1);
        crtc_blank(j, ATOM_ENABLE);
        vga_enable(j, 0);
    }
    crtc_cmd(j, IDX(EnableCRTC), ATOM_DISABLE);
}

/* the colour pipeline bypassed, the LUT linear (dce_v11_0_crtc_load_lut, with a linear gamma) */
static void load_lut(job_t* j) {
    radeon_t* r = j->r;
    uint32_t o = CRTC[j->crtc];
    wr(r, mmINPUT_CSC_CONTROL + o, SET(rd(r, mmINPUT_CSC_CONTROL + o), INPUT_CSC_CONTROL, INPUT_CSC_GRPH_MODE, 0));
    wr(r, mmPRESCALE_GRPH_CONTROL + o, SET(rd(r, mmPRESCALE_GRPH_CONTROL + o), PRESCALE_GRPH_CONTROL, GRPH_PRESCALE_BYPASS, 1));
    wr(r, mmINPUT_GAMMA_CONTROL + o, SET(rd(r, mmINPUT_GAMMA_CONTROL + o), INPUT_GAMMA_CONTROL, GRPH_INPUT_GAMMA_MODE, 0));
    wr(r, mmDC_LUT_CONTROL + o, 0);
    wr(r, mmDC_LUT_BLACK_OFFSET_BLUE + o, 0);
    wr(r, mmDC_LUT_BLACK_OFFSET_GREEN + o, 0);
    wr(r, mmDC_LUT_BLACK_OFFSET_RED + o, 0);
    wr(r, mmDC_LUT_WHITE_OFFSET_BLUE + o, 0xffff);
    wr(r, mmDC_LUT_WHITE_OFFSET_GREEN + o, 0xffff);
    wr(r, mmDC_LUT_WHITE_OFFSET_RED + o, 0xffff);
    wr(r, mmDC_LUT_RW_MODE + o, 0);
    wr(r, mmDC_LUT_WRITE_EN_MASK + o, 7);
    wr(r, mmDC_LUT_RW_INDEX + o, 0);
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i << 8 | i;                          /* (DRM's default gamma: 16 bits a level) */
        wr(r, mmDC_LUT_30_COLOR + o, (c & 0xffc0) << 14 | (c & 0xffc0) << 4 | c >> 6);
    }
    uint32_t t = rd(r, mmDEGAMMA_CONTROL + o);
    t = SET(t, DEGAMMA_CONTROL, GRPH_DEGAMMA_MODE, 0);
    t = SET(t, DEGAMMA_CONTROL, CURSOR_DEGAMMA_MODE, 0);
    t = SET(t, DEGAMMA_CONTROL, CURSOR2_DEGAMMA_MODE, 0);
    wr(r, mmDEGAMMA_CONTROL + o, t);
    wr(r, mmGAMUT_REMAP_CONTROL + o, SET(rd(r, mmGAMUT_REMAP_CONTROL + o), GAMUT_REMAP_CONTROL, GRPH_GAMUT_REMAP_MODE, 0));
    wr(r, mmREGAMMA_CONTROL + o, SET(rd(r, mmREGAMMA_CONTROL + o), REGAMMA_CONTROL, GRPH_REGAMMA_MODE, 0));
    wr(r, mmOUTPUT_CSC_CONTROL + o, SET(rd(r, mmOUTPUT_CSC_CONTROL + o), OUTPUT_CSC_CONTROL, OUTPUT_CSC_GRPH_MODE, 0));
    wr(r, mmDENORM_CONTROL + o, 0);
    wr(r, mmALPHA_CONTROL + o, SET(rd(r, mmALPHA_CONTROL + o), ALPHA_CONTROL, CURSOR_ALPHA_BLND_ENA, 1));
}

/* the scanout surface: w x h XRGB8888, linear (dce_v11_0_crtc_do_set_base) */
static void set_base(job_t* j, uint64_t fb, int w, int h, int pitch_px, int hdisp, int vdisp) {
    radeon_t* r = j->r;
    uint32_t o = CRTC[j->crtc];
    uint32_t fmt = FIELD(GRPH_CONTROL, GRPH_DEPTH, 2) | FIELD(GRPH_CONTROL, GRPH_FORMAT, 0);   /* (ARRAY_LINEAR_GENERAL) */
    vga_enable(j, 0);
    wr(r, mmGRPH_FLIP_CONTROL + o, SET(rd(r, mmGRPH_FLIP_CONTROL + o), GRPH_FLIP_CONTROL, GRPH_SURFACE_UPDATE_H_RETRACE_EN, 0));
    wr(r, mmGRPH_PRIMARY_SURFACE_ADDRESS_HIGH + o, (uint32_t)(fb >> 32));
    wr(r, mmGRPH_SECONDARY_SURFACE_ADDRESS_HIGH + o, (uint32_t)(fb >> 32));
    wr(r, mmGRPH_PRIMARY_SURFACE_ADDRESS + o, (uint32_t)fb & ~0xFFu);
    wr(r, mmGRPH_SECONDARY_SURFACE_ADDRESS + o, (uint32_t)fb & ~0xFFu);
    wr(r, mmGRPH_CONTROL + o, fmt);
    wr(r, mmGRPH_SWAP_CNTL + o, 0);
    wr(r, mmGRPH_LUT_10BIT_BYPASS + o, SET(rd(r, mmGRPH_LUT_10BIT_BYPASS + o), GRPH_LUT_10BIT_BYPASS, GRPH_LUT_10BIT_BYPASS_EN, 0));
    wr(r, mmGRPH_SURFACE_OFFSET_X + o, 0);
    wr(r, mmGRPH_SURFACE_OFFSET_Y + o, 0);
    wr(r, mmGRPH_X_START + o, 0);
    wr(r, mmGRPH_Y_START + o, 0);
    wr(r, mmGRPH_X_END + o, (uint32_t)w);
    wr(r, mmGRPH_Y_END + o, (uint32_t)h);
    wr(r, mmGRPH_PITCH + o, (uint32_t)pitch_px);
    wr(r, mmGRPH_ENABLE + o, 1);
    wr(r, mmLB_DESKTOP_HEIGHT + o, (uint32_t)h);
    wr(r, mmVIEWPORT_START + o, 0);
    wr(r, mmVIEWPORT_SIZE + o, (uint32_t)hdisp << 16 | (uint32_t)((vdisp + 1) & ~1));
    wr(r, mmCRTC_MASTER_UPDATE_MODE + o, 0);
}

/* the line buffer and the watermarks (dce_v11_0_bandwidth_update, for this CRTC alone) */
static uint32_t g_wm_line_time, g_wm_latency, g_wm_latency_b;
/* the clocks the marks are for (dce_v11_0_program_watermarks): set A the DPM's highest, set B its lowest -
 * 0 until power management runs (both sets then for the clocks the BIOS left), 10 kHz */
static struct { uint32_t lo_mclk, lo_sclk, hi_mclk, hi_sclk; } g_dpm;
static struct { int valid, crtc; edid_mode_t mode; uint32_t lb, channels; } g_wm_for;   /* (the mode set here) */

static void watermarks(radeon_t* r, int crtc, const edid_mode_t* m, uint32_t lb, uint32_t channels) {
    uint32_t o = CRTC[crtc];
    uint32_t hi_m = g_dpm.hi_mclk ? g_dpm.hi_mclk : r->clk.default_mclk, hi_s = g_dpm.hi_mclk ? g_dpm.hi_sclk : r->clk.default_sclk;
    uint32_t lo_m = g_dpm.hi_mclk ? g_dpm.lo_mclk : hi_m, lo_s = g_dpm.hi_mclk ? g_dpm.lo_sclk : hi_s;
    struct dce11_wm_in a = { m->clock, m->htotal, m->hdisplay, hi_m * 10, hi_s * 10, channels, lb, 1 };
    struct dce11_wm_in b = { m->clock, m->htotal, m->hdisplay, lo_m * 10, lo_s * 10, channels, lb, 1 };
    struct dce11_wm_out oa, ob;
    dce11_wm_compute(&a, &oa);
    dce11_wm_compute(&b, &ob);
    uint32_t mask = rd(r, mmDPG_WATERMARK_MASK_CONTROL + o);
    for (uint32_t set = 1; set <= 2; set++) {
        wr(r, mmDPG_WATERMARK_MASK_CONTROL + o, SET(mask, DPG_WATERMARK_MASK_CONTROL, URGENCY_WATERMARK_MASK, set));
        uint32_t t = rd(r, mmDPG_PIPE_URGENCY_CONTROL + o);
        t = SET(t, DPG_PIPE_URGENCY_CONTROL, URGENCY_LOW_WATERMARK, set == 1 ? oa.latency : ob.latency);
        t = SET(t, DPG_PIPE_URGENCY_CONTROL, URGENCY_HIGH_WATERMARK, oa.line_time);
        wr(r, mmDPG_PIPE_URGENCY_CONTROL + o, t);
    }
    wr(r, mmDPG_WATERMARK_MASK_CONTROL + o, mask);
    g_wm_line_time = oa.line_time;
    g_wm_latency = oa.latency;
    g_wm_latency_b = ob.latency;
}

/* power management's clocks (10 kHz): the marks again for the mode set here; 1 if they were, 0 (none set here) */
int pol_kms_dpm_clocks(radeon_t* r, uint32_t lo_mclk, uint32_t lo_sclk, uint32_t hi_mclk, uint32_t hi_sclk) {
    g_dpm.lo_mclk = lo_mclk; g_dpm.lo_sclk = lo_sclk; g_dpm.hi_mclk = hi_mclk; g_dpm.hi_sclk = hi_sclk;
    if (!g_wm_for.valid) return 0;
    watermarks(r, g_wm_for.crtc, &g_wm_for.mode, g_wm_for.lb, g_wm_for.channels);
    return 1;
}
void pol_kms_watermarks(uint32_t* line_ns, uint32_t* a_ns, uint32_t* b_ns) { *line_ns = g_wm_line_time; *a_ns = g_wm_latency; *b_ns = g_wm_latency_b; }

static void bandwidth(job_t* j, const edid_mode_t* m) {
    radeon_t* r = j->r;
    uint32_t o = CRTC[j->crtc];
    uint32_t mem_cfg, alloc, lb;
    if (m->hdisplay < 1920) { mem_cfg = 1; alloc = 2; lb = 1920 * 2; }
    else if (m->hdisplay < 2560) { mem_cfg = 2; alloc = 2; lb = 2560 * 2; }
    else { mem_cfg = 0; alloc = 4; lb = 4096 * 2; }
    wr(r, mmLB_MEMORY_CTRL + o, SET(rd(r, mmLB_MEMORY_CTRL + o), LB_MEMORY_CTRL, LB_MEMORY_CONFIG, mem_cfg));
    uint32_t p = mmPIPE0_DMIF_BUFFER_CONTROL + (uint32_t)j->crtc;
    wr(r, p, SET(rd(r, p), PIPE0_DMIF_BUFFER_CONTROL, DMIF_BUFFERS_ALLOCATED, alloc));
    for (int i = 0; i < 100000 && !(rd(r, p) & PIPE0_DMIF_BUFFER_CONTROL__DMIF_BUFFERS_ALLOCATION_COMPLETED_MASK); i++) udelay(1);
    static const uint32_t CHANNELS[9] = { 1, 2, 4, 8, 3, 6, 10, 12, 16 };
    uint32_t nc = (rd(r, MC_SHARED_CHMAP) >> 12) & 0xF;
    uint32_t channels = nc < 9 ? CHANNELS[nc] : 1;
    watermarks(r, j->crtc, m, lb, channels);
    g_wm_for.crtc = j->crtc; g_wm_for.mode = *m; g_wm_for.lb = lb; g_wm_for.channels = channels; g_wm_for.valid = 1;
}

static void set_timing(job_t* j, const edid_mode_t* m) {
    uint32_t ps[16] = { 0 };
    SET_CRTC_USING_DTD_TIMING_PARAMETERS* a = (void*)ps;
    uint16_t vss = m->vsync_start == m->vdisplay ? (uint16_t)(m->vsync_start + 1) : m->vsync_start;   /* (vertical FP at least 1) */
    a->usH_Size = m->hdisplay;
    a->usH_Blanking_Time = (uint16_t)(m->htotal - m->hdisplay);
    a->usV_Size = m->vdisplay;
    a->usV_Blanking_Time = (uint16_t)(m->vtotal - m->vdisplay);
    a->usH_SyncOffset = (uint16_t)(m->hsync_start - m->hdisplay);
    a->usH_SyncWidth = (uint16_t)(m->hsync_end - m->hsync_start);
    a->usV_SyncOffset = (uint16_t)(vss - m->vdisplay);
    a->usV_SyncWidth = (uint16_t)(m->vsync_end - vss);
    uint16_t misc = 0;
    if (m->flags & EDID_NVSYNC) misc |= ATOM_VSYNC_POLARITY;
    if (m->flags & EDID_NHSYNC) misc |= ATOM_HSYNC_POLARITY;
    a->susModeMiscInfo.usAccess = misc;
    a->ucCRTC = (uint8_t)j->crtc;
    exec(j->r, IDX(SetCRTC_UsingDTDTiming), ps);
}

/* SetPixelClock 1.7: the clock, the PLL (amdgpu_atombios_crtc_program_pll) */
static int set_pll(job_t* j, int crtc, uint32_t clock) {
    uint8_t frev, crev;
    if (rad_atom_cmd_rev(j->r, IDX(SetPixelClock), &frev, &crev) != 0 || frev != 1 || crev != 7) return -1;
    uint32_t ps[16] = { 0 };
    PIXEL_CLOCK_PARAMETERS_V7* a = (void*)ps;
    a->ulPixelClock = clock * 10;                           /* (100 Hz units) */
    if (j->mode == ATOM_ENCODER_MODE_DVI && clock > 165000) a->ucMiscInfo |= PIXEL_CLOCK_V7_MISC_DVI_DUALLINK_EN;
    a->ucCRTC = (uint8_t)crtc;
    a->ucDeepColorRatio = PIXEL_CLOCK_V7_DEEPCOLOR_RATIO_DIS;
    a->ucTransmitterID = (uint8_t)j->enc_id;
    a->ucEncoderMode = (uint8_t)j->mode;
    a->ucPpll = (uint8_t)j->pll;
    return exec(j->r, IDX(SetPixelClock), ps);
}

/* the encoder: its DIG (DIGxEncoderControl 1.5), its transmitter (UNIPHYTransmitterControl 1.6) */
static void dig_encoder(job_t* j, int action) {
    uint32_t ps[16] = { 0 };
    DIG_ENCODER_CONTROL_PARAMETERS_V5* a = (void*)ps;
    if (action == ATOM_ENCODER_CMD_SETUP_PANEL_MODE) {
        a->asDPPanelModeParam.ucAction = (uint8_t)action;
        a->asDPPanelModeParam.ucPanelMode = DP_PANEL_MODE_EXTERNAL_DP_MODE;
        a->asDPPanelModeParam.ucDigId = (uint8_t)j->dig;
    } else if (action == ATOM_ENCODER_CMD_STREAM_SETUP) {
        a->asStreamParam.ucAction = (uint8_t)action;
        a->asStreamParam.ucDigId = (uint8_t)j->dig;
        a->asStreamParam.ucDigMode = (uint8_t)j->mode;
        a->asStreamParam.ucLaneNum = (uint8_t)(j->mode == ATOM_ENCODER_MODE_DP ? j->lanes : j->dual ? 8 : 4);
        a->asStreamParam.ulPixelClock = j->clock / 10;
        a->asStreamParam.ucBitPerColor = PANEL_8BIT_PER_COLOR;
        a->asStreamParam.ucLinkRateIn270Mhz = (uint8_t)(j->rate / 27000);
    } else {
        a->asCmdParam.ucAction = (uint8_t)action;
        a->asCmdParam.ucDigId = (uint8_t)j->dig;
    }
    exec(j->r, IDX(DIGxEncoderControl), ps);
}
static void transmitter(job_t* j, int action, uint8_t lane_set) {
    uint32_t ps[16] = { 0 };
    DIG_TRANSMITTER_CONTROL_PARAMETERS_V1_6* a = (void*)ps;
    int dp = j->mode == ATOM_ENCODER_MODE_DP;
    a->ucAction = (uint8_t)action;
    a->ulSymClock = (dp ? (uint32_t)j->rate : j->clock) / 10;
    int u = j->enc_id == ENCODER_OBJECT_ID_INTERNAL_UNIPHY ? 0 : j->enc_id == ENCODER_OBJECT_ID_INTERNAL_UNIPHY1 ? 2 : 4;
    a->ucPhyId = (uint8_t)(ATOM_PHY_ID_UNIPHYA + u + j->linkb);
    a->ucLaneNum = (uint8_t)(dp ? j->lanes : j->dual ? 8 : 4);
    a->ucConnObjId = (uint8_t)((j->p->conn_obj & OBJECT_ID_MASK) >> OBJECT_ID_SHIFT);
    if (action == ATOM_TRANSMITTER_ACTION_SETUP_VSEMPH) a->ucDPLaneSet = lane_set;
    else a->ucDigMode = (uint8_t)j->mode;
    a->ucHPDSel = (uint8_t)(j->hpd < 0 ? 0 : j->hpd + 1);
    a->ucDigEncoderSel = (uint8_t)(1u << (action == ATOM_TRANSMITTER_ACTION_INIT ? 0 : j->dig));
    exec(j->r, IDX(UNIPHYTransmitterControl), ps);
}

/* ── DisplayPort link training (amdgpu_atombios_dp_link_train) ─────── */

static int lane_status(const uint8_t* ls, int lane) { return (ls[lane >> 1] >> ((lane & 1) * 4)) & 0xF; }
static int cr_ok(const uint8_t* ls, int lanes) {
    for (int l = 0; l < lanes; l++) if (!(lane_status(ls, l) & 1)) return 0;
    return 1;
}
static int eq_ok(const uint8_t* ls, int lanes) {
    if (!(ls[2] & 1)) return 0;                             /* (INTERLANE_ALIGN_DONE) */
    for (int l = 0; l < lanes; l++) if ((lane_status(ls, l) & 7) != 7) return 0;
    return 1;
}
/* the strongest levels any lane asks for, for all of them */
static void adjust(job_t* j, const uint8_t* ls) {
    uint8_t v = 0, p = 0;
    for (int l = 0; l < j->lanes; l++) {
        uint8_t req = (uint8_t)(ls[4 + (l >> 1)] >> ((l & 1) * 4));
        uint8_t tv = req & 3, tp = (uint8_t)((req & 0xc) << 1);
        if (tv > v) v = tv;
        if (tp > p) p = tp;
    }
    if (v >= 3) v |= TRAIN_MAX_SWING;
    if (p >= 0x18) p |= TRAIN_MAX_PREEMPH;
    for (int l = 0; l < 4; l++) j->train[l] = v | p;
}
static void update_vs_emph(job_t* j) {
    transmitter(j, ATOM_TRANSMITTER_ACTION_SETUP_VSEMPH, j->train[0]);
    dpcd(j->r, j->p, 1, DPCD_TRAINING_LANE0_SET, j->train, j->lanes);
}
static void set_tp(job_t* j, int tp) {
    dig_encoder(j, tp == 1 ? ATOM_ENCODER_CMD_DP_LINK_TRAINING_PATTERN1 :
                   tp == 2 ? ATOM_ENCODER_CMD_DP_LINK_TRAINING_PATTERN2 : ATOM_ENCODER_CMD_DP_LINK_TRAINING_PATTERN3);
    dpcd_w1(j->r, j->p, DPCD_TRAINING_PATTERN_SET, (uint8_t)tp);
}
static void aux_wait(const uint8_t* dc, int cr) {        /* (drm_dp_link_train_*_delay) */
    int iv = dc[DPCD_AUX_RD_INTERVAL];
    if (!iv) udelay(cr ? 100 : 400);
    else timer_sleep_ms((uint32_t)iv * 4);
}

static int link_train(job_t* j, char* why, int cap) {
    radeon_t* r = j->r;
    const uint8_t* dc = g_out[j->path].dpcd;
    uint8_t ls[6];
    /* init: the sink powered up, its downspread, lane count and rate; training started on the source */
    if (dc[0] >= 0x11) { dpcd_w1(r, j->p, DPCD_SET_POWER, 1); timer_sleep_ms(2); }
    dpcd_w1(r, j->p, DPCD_DOWNSPREAD_CTRL, (dc[3] & 1) ? 0x10 : 0);
    uint8_t lc = (uint8_t)j->lanes;
    if (dc[0] >= 0x11 && (dc[DPCD_MAX_LANE_COUNT] & 0x80)) lc |= 0x80;   /* (enhanced framing) */
    dpcd_w1(r, j->p, DPCD_LANE_COUNT_SET, lc);
    dpcd_w1(r, j->p, DPCD_LINK_BW_SET, (uint8_t)(j->rate / 27000));
    dig_encoder(j, ATOM_ENCODER_CMD_DP_LINK_TRAINING_START);
    dpcd_w1(r, j->p, DPCD_TRAINING_PATTERN_SET, 0);
    int ok = 0;
    /* clock recovery */
    set_tp(j, 1);
    memset(j->train, 0, 4);
    update_vs_emph(j);
    udelay(400);
    int tries = 0, voltage = 0xff;
    for (;;) {
        aux_wait(dc, 1);
        if (dpcd(r, j->p, 0, DPCD_LANE0_1_STATUS, ls, 6) != 6) { kstrlcpy(why, "DisplayPort: the link status could not be read", (size_t)cap); break; }
        if (cr_ok(ls, j->lanes)) { ok = 1; break; }
        int l;
        for (l = 0; l < j->lanes && (j->train[l] & TRAIN_MAX_SWING); l++) {}
        if (l == j->lanes) { kstrlcpy(why, "DisplayPort clock recovery: the highest voltage reached", (size_t)cap); break; }
        if ((j->train[0] & 3) == voltage) {
            if (++tries == 5) { kstrlcpy(why, "DisplayPort clock recovery: 5 tries", (size_t)cap); break; }
        } else tries = 0;
        voltage = j->train[0] & 3;
        adjust(j, ls);
        update_vs_emph(j);
    }
    /* channel equalisation */
    if (ok) {
        ok = 0;
        set_tp(j, (dc[DPCD_MAX_LANE_COUNT] & 0x40) ? 3 : 2);
        for (tries = 0;; tries++) {
            aux_wait(dc, 0);
            if (dpcd(r, j->p, 0, DPCD_LANE0_1_STATUS, ls, 6) != 6) { kstrlcpy(why, "DisplayPort: the link status could not be read", (size_t)cap); break; }
            if (eq_ok(ls, j->lanes)) { ok = 1; break; }
            if (tries > 5) { kstrlcpy(why, "DisplayPort channel equalisation: 5 tries", (size_t)cap); break; }
            adjust(j, ls);
            update_vs_emph(j);
        }
    }
    /* finish (also when it failed, as Linux) */
    udelay(400);
    dpcd_w1(r, j->p, DPCD_TRAINING_PATTERN_SET, 0);
    dig_encoder(j, ATOM_ENCODER_CMD_DP_LINK_TRAINING_COMPLETE);
    return ok ? 0 : -1;
}

/* the encoder on or off (amdgpu_atombios_encoder_setup_dig) */
static int encoder_on(job_t* j, char* why, int cap) {
    int rc = 0;
    dig_encoder(j, ATOM_ENCODER_CMD_STREAM_SETUP);
    dig_encoder(j, ATOM_ENCODER_CMD_SETUP_PANEL_MODE);
    transmitter(j, ATOM_TRANSMITTER_ACTION_ENABLE, 0);
    if (j->mode == ATOM_ENCODER_MODE_DP) {
        rc = link_train(j, why, cap);
        dig_encoder(j, ATOM_ENCODER_CMD_DP_VIDEO_ON);
    }
    return rc;
}
static void encoder_off(job_t* j) {
    if (j->mode == ATOM_ENCODER_MODE_DP) {
        dig_encoder(j, ATOM_ENCODER_CMD_DP_VIDEO_OFF);
        if (g_out[j->path].dpcd[0] >= 0x11) { dpcd_w1(j->r, j->p, DPCD_SET_POWER, 2); timer_sleep_ms(2); }   /* (D3) */
    }
    transmitter(j, ATOM_TRANSMITTER_ACTION_DISABLE, 0);
}

int pol_kms_set(radeon_t* r, int crtc, int path, int digital, const edid_mode_t* m,
                uint64_t fb_mc, int w, int h, int pitch_px, char* why, int cap) {
    if (crtc < 0 || crtc > 5 || path < 0 || path >= r->npaths) { kstrlcpy(why, "no such CRTC or output", (size_t)cap); return -1; }
    job_t j;
    memset(&j, 0, sizeof(j));
    j.r = r;
    j.crtc = crtc;
    j.path = path;
    j.p = &r->paths[path];
    j.clock = m->clock;
    j.hpd = hpd_of(j.p);
    int kind = pol_kms_path_kind(r, path, digital);
    if (kind == RAD_OUT_NONE) { kstrlcpy(why, "the output has no encoder this driver drives", (size_t)cap); return -1; }
    if (kind == RAD_OUT_DP && !g_out[path].dp) { kstrlcpy(why, "the DisplayPort sink was not probed", (size_t)cap); return -1; }
    if (m->clock > pol_kms_max_clock(r, path, kind)) { kstrlcpy(why, "the mode's pixel clock is too fast for the output", (size_t)cap); return -1; }
    for (int i = 0; i < j.p->nenc; i++) {
        int id = (j.p->enc_obj[i] & OBJECT_ID_MASK) >> OBJECT_ID_SHIFT;
        if (is_uniphy(id)) { j.enc = j.p->enc_obj[i]; j.enc_id = id; }
    }
    j.linkb = ((j.enc & ENUM_ID_MASK) >> ENUM_ID_SHIFT) == 2;
    int u = j.enc_id == ENCODER_OBJECT_ID_INTERNAL_UNIPHY ? 0 : j.enc_id == ENCODER_OBJECT_ID_INTERNAL_UNIPHY1 ? 2 : 4;
    j.dig = u + j.linkb;                                                    /* (dce_v11_0_pick_dig_encoder) */
    if (kind == RAD_OUT_DP) {
        j.mode = ATOM_ENCODER_MODE_DP;
        j.pll = ATOM_DP_DTO;                                                /* (dce_v11_0_pick_pll, Polaris) */
        if (dp_link_config(g_out[path].dpcd, m->clock, &j.lanes, &j.rate) != 0) {
            kstrlcpy(why, "the DisplayPort link is too slow for the mode", (size_t)cap);
            return -1;
        }
    } else {
        j.mode = ATOM_ENCODER_MODE_DVI;
        j.pll = ATOM_COMBOPHY_PLL0 + u + j.linkb;
        j.dual = m->clock > 165000;
    }
    uint8_t frev, crev;
    if (rad_atom_cmd_rev(r, IDX(SetPixelClock), &frev, &crev) != 0 || frev != 1 || crev != 7) {
        ksnprintf(why, (size_t)cap, "SetPixelClock is not DCE 11.2's 1.7");
        return -1;
    }
    /* the transmitter initialised once (amdgpu_atombios_encoder_init_dig) */
    if (!g_out[path].inited) { transmitter(&j, ATOM_TRANSMITTER_ACTION_INIT, 0); g_out[path].inited = 1; }
    /* the encoder prepared: the CRTC routed to the DIG, the FMT block for 8 bits */
    {
        uint32_t ps[16] = { 0 };
        SELECT_CRTC_SOURCE_PARAMETERS_V3* a = (void*)ps;
        static const uint8_t DIG_IDS[6] = { ASIC_INT_DIG1_ENCODER_ID, ASIC_INT_DIG2_ENCODER_ID, ASIC_INT_DIG3_ENCODER_ID,
                                            ASIC_INT_DIG4_ENCODER_ID, ASIC_INT_DIG5_ENCODER_ID, ASIC_INT_DIG6_ENCODER_ID };
        a->ucCRTC = (uint8_t)crtc;
        a->ucEncoderID = DIG_IDS[j.dig];
        a->ucEncodeMode = (uint8_t)j.mode;
        a->ucDstBpc = PANEL_8BIT_PER_COLOR;
        exec(r, IDX(SelectCRTC_Source), ps);
    }
    wr(r, mmFMT_BIT_DEPTH_CONTROL + CRTC[crtc], FIELD(FMT_BIT_DEPTH_CONTROL, FMT_TRUNCATE_EN, 1) |
                                                FIELD(FMT_BIT_DEPTH_CONTROL, FMT_TRUNCATE_DEPTH, 1));
    /* the CRTC prepared */
    powergate(&j, ATOM_DISABLE);
    crtc_cmd(&j, IDX(UpdateCRTC_DoubleBufferRegisters), ATOM_ENABLE);
    crtc_off(&j);
    /* the mode */
    if (set_pll(&j, crtc, m->clock) != 0) {
        kstrlcpy(why, "SetPixelClock failed", (size_t)cap);
        crtc_cmd(&j, IDX(EnableCRTC), ATOM_ENABLE);
        crtc_blank(&j, ATOM_DISABLE);
        crtc_cmd(&j, IDX(UpdateCRTC_DoubleBufferRegisters), ATOM_DISABLE);
        return -1;
    }
    set_timing(&j, m);
    set_base(&j, fb_mc, w, h, pitch_px, m->hdisplay, m->vdisplay);
    bandwidth(&j, m);
    {
        uint32_t ps[16] = { 0 };                       /* (no overscan, no scaler) */
        SET_CRTC_OVERSCAN_PS_ALLOCATION* a = (void*)ps;
        a->ucCRTC = (uint8_t)crtc;
        exec(r, IDX(SetCRTC_OverScan), ps);
        memset(ps, 0, sizeof(ps));
        ENABLE_SCALER_PS_ALLOCATION* s = (void*)ps;
        s->ucScaler = (uint8_t)crtc;
        s->ucEnable = ATOM_SCALER_DISABLE;
        exec(r, IDX(EnableScaler), ps);
    }
    /* the encoder off, interleave off (dce_v11_0_encoder_mode_set) */
    encoder_off(&j);
    wr(r, mmLB_DATA_FORMAT + CRTC[crtc], SET(rd(r, mmLB_DATA_FORMAT + CRTC[crtc]), LB_DATA_FORMAT, INTERLEAVE_EN, 0));
    /* the CRTC on, its LUT, unlocked */
    crtc_cmd(&j, IDX(EnableCRTC), ATOM_ENABLE);
    vga_enable(&j, 1);
    crtc_blank(&j, ATOM_DISABLE);
    vga_enable(&j, 0);
    load_lut(&j);
    crtc_cmd(&j, IDX(UpdateCRTC_DoubleBufferRegisters), ATOM_DISABLE);
    /* the encoder on (DisplayPort: the link trained) */
    char twhy[96] = "";
    int trained = encoder_on(&j, twhy, sizeof(twhy));
    if (j.mode == ATOM_ENCODER_MODE_DP)
        ksnprintf(g_last, sizeof(g_last), "%dx%d@%u on CRTC %d, DisplayPort %d lane%s at %d.%02d GHz (DIG %d)%s%s",
                  m->hdisplay, m->vdisplay, m->refresh, crtc, j.lanes, j.lanes > 1 ? "s" : "", j.rate / 100000,
                  (j.rate / 1000) % 100, j.dig, trained ? ", training failed: " : ", trained", trained ? twhy : "");
    else
        ksnprintf(g_last, sizeof(g_last), "%dx%d@%u on CRTC %d, DVI/HDMI (DIG %d%s)", m->hdisplay, m->vdisplay, m->refresh,
                  crtc, j.dig, j.dual ? ", dual link" : "");
    klog("polaris: %s; watermarks: line %u ns, latency %u ns\n", g_last, g_wm_line_time, g_wm_latency);
    if (trained) { kstrlcpy(why, twhy, (size_t)cap); return -1; }
    return 0;
}

void pol_kms_info(radeon_t* r, char* buf, int cap) {
    (void)r;
    ksnprintf(buf, (size_t)cap, "%s", g_last[0] ? g_last : "no mode set here (the firmware's)");
}
