/* SPDX-License-Identifier: GPL-3.0-or-later */
/* AMD Radeon display engines, EXPERIMENTAL and off unless asked for
 * (`gpu experimental on`, kept in the settings):
 *   DCE 4 / 5   Radeon HD 5000 / 6000 / 7000 TeraScale 2 (Evergreen and
 *               Northern Islands: Cedar, Redwood, Juniper, Cypress, Caicos -
 *               the HD 7450 -, Turks, Barts, Cayman)
 *   DCE 11.2    Radeon RX 400 / 500 (Polaris 10 / 11 / 12: the RX 580...)
 * After Linux's radeon (evergreen) and amdgpu (dce_v11_0) drivers. Written
 * without the hardware to try it on: hence opt-in.
 *
 * The firmware (VBIOS / GOP) has set the mode and keeps scanning its
 * framebuffer out; this driver adds, on the CRTC that shows it:
 *  - the mouse pointer in hardware: the cursor (64x64 ARGB), its image in
 *    the card's memory just past the framebuffer;
 *  - the vertical blank (the CRTC's frame counter).
 * Before writing anything it checks that one CRTC is on and scans out
 * exactly the framebuffer the firmware handed over (its memory-controller
 * address against the video memory BAR); if not, it leaves the card alone
 * and the screen stays the firmware's (write-combining, kernel/gpu_fw.c).
 *
 * On TeraScale 2 (DCE 4 / 5) it also sets modes: the video BIOS is read and
 * run (kernel/radeon_atom.c), the monitor's modes come from its EDID over
 * the BIOS's DDC, and a new mode is set on that CRTC (kernel/radeon_kms.c)
 * with a framebuffer of its own 64 MiB into the video memory. `gpu radeon
 * dump` saves the BIOS and the display registers (a report to send). */
#include "gpu.h"
#include "timer.h"
#include "fb.h"
#include "kstring.h"
#include "serial.h"
#include "paging.h"
#include "amd_drm.h"
#include "settings.h"
#include "radeon.h"
#include "polaris_gmc.h"
#include "polaris_gfx.h"
#include "polaris_vm.h"
#include "polaris_pm.h"
#include "polaris_dpm.h"
#include "polaris_power.h"
#include "../third_party/radeon/evergreen_wm.h"
#include "edid.h"
#include "fs.h"
#include "kheap.h"

/* byte offsets in the register BAR; the same for CRTC 0 on DCE 4, 5 and 11 */
#define MC_VM_FB_LOCATION          0x2024   /* 15:0 the video memory's start in the MC's space, in 16 MiB */
#define GRPH_ENABLE                0x6800
#define GRPH_PRIMARY_SURFACE_ADDR  0x6810
#define GRPH_PRIMARY_SURFACE_HIGH  0x681C
#define CUR_CONTROL                0x6998
#define CUR_SURFACE_ADDRESS        0x699C
#define CUR_SIZE                   0x69A0
#define CUR_SURF_HIGH              0x69A4
#define CUR_POSITION               0x69A8
#define CUR_HOT_SPOT               0x69AC
#define CUR_UPDATE                 0x69B8
#define CRTC_CONTROL               0x6E70
#define CRTC_STATUS_FRAME_COUNT    0x6E98
#define CRTC_H_TOTAL               0x6E00   /* (total - 1) */
#define CRTC_V_TOTAL               0x6E1C
#define VIEWPORT_SIZE              0x6D74   /* 29:16 width */
#define DC_LB_MEMORY_SPLIT         0x6B0C
#define PRIORITY_A_CNT             0x6B18
#define PRIORITY_B_CNT             0x6B1C
#define PRIORITY_MARK_MASK         0x7FFFu
#define PRIORITY_ALWAYS_ON         (1u << 20)
#define PIPE0_ARBITRATION_CONTROL3 0x0BF0   /* (+ 16 per pipe) */
#define LATENCY_WATERMARK_MASK(x)  ((uint32_t)(x) << 16)
#define PIPE0_LATENCY_CONTROL      0x0BF4
#define MC_SHARED_CHMAP            0x2004

#define CUR_EN            (1u << 0)
#define CUR_MODE_ARGB     (3u << 8)         /* 24.8, not premultiplied */
#define CUR_URGENT_1_2    (4u << 24)
#define CUR_UPDATE_LOCK   (1u << 16)

/* the CRTCs' register blocks (bytes from CRTC 0's) */
static const uint32_t DCE4_CRTC[6]  = { 0, 0xC00, 0x9800, 0xA400, 0xB000, 0xBC00 };
static const uint32_t DCE11_CRTC[6] = { 0, 0x800, 0x1000, 0x9800, 0xA000, 0xA800 };

typedef struct { uint16_t lo, hi; int dce; const char* name; } rad_family_t;
static const rad_family_t FAM[] = {
    { 0x6880, 0x68FF, 4,  "AMD Radeon HD 5000 / 6000 series (Evergreen)" },
    { 0x6700, 0x671F, 5,  "AMD Radeon HD 6900 series (Cayman)" },
    { 0x6720, 0x673F, 5,  "AMD Radeon HD 6800 series (Barts)" },
    { 0x6740, 0x675F, 5,  "AMD Radeon HD 6500 / 6600 / 7500 / 7600 series (Turks)" },
    { 0x6760, 0x677F, 5,  "AMD Radeon HD 6400 / 7400 series (Caicos)" },
    { 0x67C0, 0x67DF, 11, "AMD Radeon RX 470 / 480 / 570 / 580 (Polaris 10)" },
    { 0x67E0, 0x67FF, 11, "AMD Radeon RX 460 / 560 (Polaris 11)" },
    { 0x6980, 0x699F, 11, "AMD Radeon RX 540 / 550 (Polaris 12)" },
    { 0x6FDF, 0x6FDF, 11, "AMD Radeon RX 580 2048SP (Polaris 20)" },
};

static gpu_t g_gpu;
static volatile uint8_t* g_reg;
static uint32_t g_reg_size;
static volatile uint32_t* g_cur;           /* the cursor image, in video memory (through the BAR) */
static uint64_t g_cur_mc;                  /* ... as the display engine sees it */
static uint32_t g_crtc;                    /* the CRTC's register offset */
static int g_crtc_n, g_dce, g_on, g_hot_x, g_hot_y, g_active;
/* the cursor surface's rows: 64 pixels on DCE 4/5; DCE 8 and later (Polaris) read
 * 128-pixel rows whatever the size shown (as amdgpu's 128x128 cursors) */
static int g_pitch = 64;
#define CUR_BYTES ((uint32_t)g_pitch * 64u * 4u)
static char g_why[96] = "not tried (gpu experimental on)";

/* mode setting (DCE 4 / 5: radeon_kms.c; DCE 11.2: polaris_kms.c) */
static radeon_t g_rad;
static int g_kms;                          /* 1: the BIOS runs and an output has a monitor */
static char g_kms_why[96] = "";
static int g_path = -1, g_digital;         /* the output the monitor is on; its EDID says digital */
static edid_mode_t g_modes[32];
static int g_nmodes;
static char g_monitor[24];
static uintptr_t g_vb;                     /* the video memory BAR */
static uint64_t g_vbar;                    /* ... its size: what of video memory the CPU reaches */
static uint64_t g_cur_off;                 /* the cursor image's offset in video memory */
static uint64_t g_vram_mc;                 /* ... where the memory controller puts it */
static int g_cur_w, g_cur_h;
#define NEW_FB_OFF (64ull << 20)
static edid_mode_t g_cur_mode;                 /* the mode set here (its clock 0: the firmware's) */
static uint32_t g_mode_khz;                   /* the pixel clock of a mode set here; 0: the firmware's */
static void rad_display_watermarks(void);
static int mode_timing(uint32_t* hz, uint32_t* vblank_us);
static void power_display(void);

static uint32_t rd(uint32_t r) { return r + 4 <= g_reg_size ? *(volatile uint32_t*)(g_reg + r) : 0; }
static void wr(uint32_t r, uint32_t v) { if (r + 4 <= g_reg_size) *(volatile uint32_t*)(g_reg + r) = v; }

/* the sizes the monitor takes (one entry a size: the refresh nearest 60 Hz is the one set) */
static int rad_modes(gpu_t* g, display_mode_t* out, int max) {
    (void)g;
    int n = 0;
    if (max > 0 && g_cur_w) out[n++] = (display_mode_t){ g_cur_w, g_cur_h };
    for (int i = 0; g_kms && i < g_nmodes && n < max; i++) {     /* (only sizes this driver can set) */
        int dup = 0;
        for (int k = 0; k < n; k++) if (out[k].w == g_modes[i].hdisplay && out[k].h == g_modes[i].vdisplay) dup = 1;
        if (!dup) out[n++] = (display_mode_t){ g_modes[i].hdisplay, g_modes[i].vdisplay };
    }
    return n;
}

static int rad_set_mode(gpu_t* g, int w, int h) {
    (void)g;
    if (w == g_cur_w && h == g_cur_h) return 0;
    if (!g_kms) return -1;
    const edid_mode_t* best = NULL;
    for (int i = 0; i < g_nmodes; i++) {
        const edid_mode_t* m = &g_modes[i];
        if (m->hdisplay != w || m->vdisplay != h) continue;
        int d = m->refresh > 60 ? m->refresh - 60 : 60 - m->refresh;
        int bd = best ? (best->refresh > 60 ? best->refresh - 60 : 60 - best->refresh) : 1000;
        if (d < bd) best = m;
    }
    if (!best) return -1;
    /* its framebuffer: rows of a multiple of 64 pixels, 64 MiB into the video memory */
    int pitch = (w + 63) & ~63;
    uint64_t bytes = (uint64_t)pitch * (uint64_t)h * 4u;
    uint32_t vram_mb = rd(0x5428);                    /* (CONFIG_MEMSIZE: MiB on Evergreen) */
    if (bytes > (64ull << 20) || (vram_mb && NEW_FB_OFF + bytes > (uint64_t)vram_mb << 20)) return -1;
    if (g_vbar && NEW_FB_OFF + bytes > g_vbar - (1ull << 20)) return -1;   /* (inside the window; its last MiB: the 3D engine's) */
    uintptr_t va = g_vb + (uintptr_t)NEW_FB_OFF;
    if (!mmio_map(va, bytes)) return -1;
    paging_set_wc(va, bytes);
    for (uint64_t i = 0; i < bytes / 4; i++) ((volatile uint32_t*)va)[i] = 0;
    char why[96];
    if (pol_power_state()) {                          /* (power management on: the memory at its top level while the mode changes) */
        uint32_t hz, vb;
        mode_timing(&hz, &vb);
        pol_power_display(hz, vb, 0);
    }
    int rc = RAD_IS_POLARIS(g_rad.family)
           ? pol_kms_set(&g_rad, g_crtc_n, g_path, g_digital, best, g_vram_mc + NEW_FB_OFF, w, h, pitch, why, sizeof(why))
           : rad_kms_set(&g_rad, g_crtc_n, g_path, g_digital, best, g_vram_mc + NEW_FB_OFF, w, h, pitch, why, sizeof(why));
    if (rc != 0) {
        klog("radeon: %dx%d not set: %s\n", w, h, why);
        kstrlcpy(g_kms_why, why, sizeof(g_kms_why));
        return -1;
    }
    g_cur_w = w;
    g_cur_h = h;
    g_mode_khz = best->clock;
    g_cur_mode = *best;
    rad_display_watermarks();
    power_display();
    gpu_set_framebuffer(va, w, h, pitch * 4);
    return 0;
}

/* the video BIOS, the outputs, the monitor's modes: mode setting possible (DCE 4 / 5, 11.2) */
static void kms_init(const pci_dev_t* d) {
    memset(&g_rad, 0, sizeof(g_rad));
    g_rad.pci = *d;
    g_rad.family = rad_family(d->device);
    g_rad.mmio = g_reg;
    g_rad.mmio_size = g_reg_size;
    for (int b = 0; b < 6; b++) {
        int io = 0;
        uintptr_t a = pci_bar(d, b, &io);
        if (io && a) { g_rad.io_base = (uint16_t)a; break; }
    }
    if (g_rad.family < 0) { kstrlcpy(g_kms_why, "not a TeraScale 2 or Polaris part", sizeof(g_kms_why)); return; }
    if (rad_atom_init(&g_rad, g_kms_why, sizeof(g_kms_why)) != 0) return;
    if (RAD_IS_POLARIS(g_rad.family)) {             /* (power: the BIOS's PowerPlay table read, the SMC's DPM table built - not sent) */
        char pw[120];
        int ok = pol_pm_init(&g_rad, pw, sizeof(pw)) == 0;
        klog("radeon: Polaris power: %s\n", pw);
        if (ok) {
            pol_dpm_build(&g_rad, pw, sizeof(pw));
            klog("radeon: Polaris power: %s\n", pw);
        }
    }
    /* the monitor: the first output whose DDC answers (a digital one first;
     * Polaris: DisplayPort's through I2C over AUX, its link's DPCD read too) */
    uint8_t edid[128];
    if (RAD_IS_POLARIS(g_rad.family)) {
        for (int i = 0; i < g_rad.npaths && g_path < 0; i++)
            if (pol_kms_probe(&g_rad, i, edid) == 0) { g_path = i; g_digital = (edid[20] & 0x80) != 0; }
        if (g_path < 0) { kstrlcpy(g_kms_why, "no monitor answers on the outputs' DDC or AUX lines", sizeof(g_kms_why)); return; }
        edid_name(edid, g_monitor, sizeof(g_monitor));
        int pk = pol_kms_path_kind(&g_rad, g_path, g_digital);
        uint32_t pmax = pol_kms_max_clock(&g_rad, g_path, pk);
        edid_mode_t pall[32];
        int pn = edid_modes(edid, pall, 32);
        g_nmodes = 0;
        for (int i = 0; i < pn; i++) if (pall[i].clock <= pmax && pall[i].hdisplay <= 4096 && pall[i].vdisplay <= 4096) g_modes[g_nmodes++] = pall[i];
        g_kms = g_nmodes > 0;
        ksnprintf(g_kms_why, sizeof(g_kms_why), "%s on %s, %d modes (up to %u MHz)", g_monitor,
                  pk == RAD_OUT_DP ? "DisplayPort" : "DVI/HDMI", g_nmodes, (unsigned)(pmax / 1000));
        return;
    }
    for (int pass = 0; pass < 2 && g_path < 0; pass++)
        for (int i = 0; i < g_rad.npaths && g_path < 0; i++) {
            const rad_path_t* p = &g_rad.paths[i];
            if (!p->i2c_id || rad_atom_read_edid(&g_rad, p->i2c_id, edid) != 0) continue;
            int digital = (edid[20] & 0x80) != 0;
            if (pass == 0 && !digital) continue;
            g_path = i;
            g_digital = digital;
        }
    if (g_path < 0) { kstrlcpy(g_kms_why, "no monitor answers on the outputs' DDC lines", sizeof(g_kms_why)); return; }
    edid_name(edid, g_monitor, sizeof(g_monitor));
    int kind = rad_kms_path_kind(&g_rad.paths[g_path], g_digital);
    if (kind == RAD_OUT_DP) { kstrlcpy(g_kms_why, "the monitor is on DisplayPort: the firmware's mode is kept", sizeof(g_kms_why)); return; }
    uint32_t max = rad_kms_max_clock(&g_rad, &g_rad.paths[g_path], kind);
    edid_mode_t all[32];
    int n = edid_modes(edid, all, 32);
    g_nmodes = 0;
    for (int i = 0; i < n; i++) if (all[i].clock <= max && all[i].hdisplay <= 4096 && all[i].vdisplay <= 4096) g_modes[g_nmodes++] = all[i];
    g_kms = g_nmodes > 0;
    ksnprintf(g_kms_why, sizeof(g_kms_why), "%s, %d modes", g_monitor, g_nmodes);
}

/* vsync: asleep for most of the frame, not spinning through it (a window
 * dragged kept a core at 100 % waiting) */
static gpu_vblank_clock_t g_vclock;
static uint32_t rad_frame(void) { return rd(CRTC_STATUS_FRAME_COUNT + g_crtc); }
static void rad_wait_vblank(gpu_t* g) {
    (void)g;
    gpu_vblank_wait(&g_vclock, rad_frame);
}

static int rad_cursor_image(gpu_t* g, const uint32_t* argb, int w, int h, int hx, int hy) {
    (void)g;
    if (w > 64 || h > 64) return -1;
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < g_pitch; x++) g_cur[y * g_pitch + x] = x < w && y < h ? argb[y * w + x] : 0;
    g_hot_x = hx;
    g_hot_y = hy;
    return 0;
}

static void rad_cursor_move(gpu_t* g, int x, int y, int visible) {
    (void)g;
    x -= g_hot_x;
    y -= g_hot_y;
    int xo = 0, yo = 0;                          /* off the top / left edge: the hot spot takes it */
    if (x < 0) { xo = -x > 63 ? 63 : -x; x = 0; }
    if (y < 0) { yo = -y > 63 ? 63 : -y; y = 0; }
    wr(CUR_UPDATE + g_crtc, rd(CUR_UPDATE + g_crtc) | CUR_UPDATE_LOCK);
    if (visible != g_on) {
        wr(CUR_CONTROL + g_crtc, visible ? CUR_EN | CUR_MODE_ARGB | CUR_URGENT_1_2 : 0);
        g_on = visible;
    }
    wr(CUR_POSITION + g_crtc, (uint32_t)x << 16 | (uint32_t)y);
    wr(CUR_HOT_SPOT + g_crtc, (uint32_t)xo << 16 | (uint32_t)yo);
    wr(CUR_UPDATE + g_crtc, rd(CUR_UPDATE + g_crtc) & ~CUR_UPDATE_LOCK);
}

/* Polaris: its memory and whether its engines are busy - read from the
 * registers (gmc_v8_0_mc_init, gmc_v8_0_get_vram_type), nothing set */
#define P_CONFIG_MEMSIZE 0x5428          /* (mmCONFIG_MEMSIZE 0x150a: MiB of video memory) */
#define P_MC_SEQ_MISC0   0x2A00          /* (0xa80: the memory type, bits 31:28) */
#define P_GB_ADDR_CONFIG 0x98F8          /* (0x263e) */
#define P_GRBM_STATUS    0x8010          /* (0x2004: bit 31 the graphics engine busy) */
static const char* polaris_mem_type(uint32_t misc0) {
    switch (misc0 >> 28) {
    case 0x1: return "GDDR1"; case 0x2: return "DDR2"; case 0x3: return "GDDR3"; case 0x4: return "GDDR4";
    case 0x5: return "GDDR5"; case 0x6: return "HBM"; case 0xB: return "DDR3"; default: return "unknown";
    }
}
static int polaris_info(char* buf, int cap) {
    uint32_t loc = rd(MC_VM_FB_LOCATION);
    return ksnprintf(buf, (size_t)cap, "video memory: %u MiB %s at MC 0x%llx; the CPU reaches %u MiB of it\n"
                     "GB_ADDR_CONFIG %08x, GRBM_STATUS %08x (graphics engine %s)\n",
                     rd(P_CONFIG_MEMSIZE), polaris_mem_type(rd(P_MC_SEQ_MISC0)), (unsigned long long)((uint64_t)(loc & 0xFFFF) << 24),
                     (unsigned)(g_vbar >> 20), rd(P_GB_ADDR_CONFIG), rd(P_GRBM_STATUS), rd(P_GRBM_STATUS) >> 31 ? "busy" : "idle");
}

static void rad_info(gpu_t* g, char* buf, int cap) {
    (void)g;
    const fb_info_t* fi = fb_info();
    int n = ksnprintf(buf, (size_t)cap, "EXPERIMENTAL: DCE %d, CRTC %d, frame %u\n"
                      "framebuffer %ux%u, write-combining; cursor at 0x%llx\n",
                      g_dce, g_crtc_n, rd(CRTC_STATUS_FRAME_COUNT + g_crtc), fi ? fi->width : 0, fi ? fi->height : 0,
                      (unsigned long long)g_cur_mc);
    if (n < cap) {
        n += ksnprintf(buf + n, (size_t)(cap - n), "mode setting: %s; video memory the CPU reaches: %u MiB\n",
                       g_kms ? "yes" : "no", (unsigned)(g_vbar >> 20));
        if (n < cap) n += ksnprintf(buf + n, (size_t)(cap - n), "  %s\n", g_kms_why);
        if (g_dce >= 11 && n < cap) {
            char k[160];
            pol_kms_info(&g_rad, k, sizeof(k));
            n += ksnprintf(buf + n, (size_t)(cap - n), "  %s\n", k);
        }
        if (g_dce >= 11 && n < cap) n += polaris_info(buf + n, cap - n);
        if (g_dce >= 11 && n < cap) { pol_pm_info(buf + n, cap - n); n += (int)strlen(buf + n); }
        if (g_dce >= 11 && n < cap && pol_pm_table()) { pol_dpm_info(buf + n, cap - n); n += (int)strlen(buf + n); }
        if (g_dce >= 11 && n < cap && pol_pm_table()) { pol_power_info(buf + n, cap - n); n += (int)strlen(buf + n); }
        if (n < cap) n += ksnprintf(buf + n, (size_t)(cap - n), "3D engine: %s\n",
                                    g_dce >= 11 ? (pol_gfx_ready() || pol_gmc_ready() ? pol_gfx_status() : pol_gmc_status()) : rad_gfx_status());
        if (g_dce >= 11 && pol_vm_ready() && n < cap) n += ksnprintf(buf + n, (size_t)(cap - n), "apps' address spaces: %s\n", pol_vm_status());
        if (g_dce >= 11 && pol_gfx_ready() && n < cap) n += ksnprintf(buf + n, (size_t)(cap - n), "other engines: %s\n", pol_rings_status());
        if (g_dce >= 11 && pol_vm_ready() && n < cap) {
            char st[200];
            amd_drm_stats(st, sizeof(st));
            n += ksnprintf(buf + n, (size_t)(cap - n), "apps (amdgpu interface): %s\n", st);
        }
        if (g_rad.atom && n < cap) { rad_atom_info(&g_rad, buf + n, cap - n); n += (int)strlen(buf + n); }
    }
    if (n < cap) ksnprintf(buf + n, (size_t)(cap - n), "a report: gpu radeon dump; turn off: gpu experimental off (and restart)");
}

/* the card the DRM interface drives (kernel/radeon_drm.c), NULL if none */
struct radeon* gpu_radeon_card(void) { return g_reg && g_dce <= 5 ? &g_rad : NULL; }
/* where the display's video memory ends: the firmware's screen, the cursor,
 * a mode's framebuffer (64 MiB in, up to 64 MiB) - apps' buffers above */
uint64_t gpu_radeon_display_end(void) {
    uint64_t end = NEW_FB_OFF + (64ull << 20);
    if (g_cur_off + CUR_BYTES > end) end = (g_cur_off + CUR_BYTES + 0xFFFFF) & ~0xFFFFFull;
    return end;
}

/* the display's claim on video memory (Linux's evergreen_program_watermarks):
 * the latency watermarks and priority marks of the pipe showing the screen,
 * from its mode, the memory's and engine's clocks and the line buffer. The
 * firmware leaves them for its own mode, not for a 3D engine taking the
 * memory's bandwidth: then the display's fetches come too late, the picture
 * slides sideways and breaks up into lines (seen on an HD 7450 running
 * Minecraft). Priority is kept high, as Linux's radeon.disp_priority=2:
 * one screen on a small card, the display first. */
static void rad_display_watermarks(void) {
    if (!g_reg || g_dce < 4 || g_dce > 5) return;
    uint32_t o = g_crtc;
    uint32_t htotal = (rd(CRTC_H_TOTAL + o) & 0x3FFF) + 1, vtotal = (rd(CRTC_V_TOTAL + o) & 0x3FFF) + 1;
    uint32_t hdisp = (rd(VIEWPORT_SIZE + o) >> 16) & 0x3FFF;
    if (!hdisp) hdisp = (uint32_t)g_cur_w;
    uint32_t khz = g_mode_khz;
    if (!khz) {
        /* the firmware's mode: its refresh measured on the frame counter (or the vsync wait's) */
        uint64_t period = g_vclock.known ? g_vclock.period_ns : 0;
        if (!period) {
            uint64_t per_ms = timer_counter_per_ms(), t0 = 0;
            uint32_t f = rad_frame(), n = 0;
            uint64_t start = timer_counter();
            while (timer_counter() - start < 200 * per_ms && n < 6) {
                uint32_t g = rad_frame();
                if (g != f) { f = g; if (!n) t0 = timer_counter(); n++; }
            }
            if (n >= 6) period = (timer_counter() - t0) * 1000000ull / per_ms / 5;
        }
        if (!period) period = 16666667;                       /* (60 Hz) */
        khz = (uint32_t)((uint64_t)htotal * vtotal * 1000000ull / period);
    }
    if (!khz || htotal <= hdisp) { klog("radeon: display watermarks: no mode to go by (%u kHz, %u/%u)\n", khz, hdisp, htotal); return; }
    uint32_t split = rd(DC_LB_MEMORY_SPLIT + o) & 7;
    static const uint32_t LB4[4] = { 3840, 5760, 7680, 1920 }, LB5[4] = { 4096, 6144, 8192, 2048 };
    uint32_t lb = 2 * (g_dce == 5 ? LB5[split & 3] : LB4[split & 3]);
    int heads = 0;
    for (int c = 0; c < 6; c++) if (rd(CRTC_CONTROL + DCE4_CRTC[c]) & 1) heads++;
    uint32_t chan = (rd(MC_SHARED_CHMAP) & 0x3000) >> 12;
    struct evergreen_wm_in in = { khz, htotal, hdisp,
                                  (g_rad.clk.default_mclk ? g_rad.clk.default_mclk : 40000) * 10,
                                  (g_rad.clk.default_sclk ? g_rad.clk.default_sclk : 40000) * 10,
                                  1u << chan, lb, (uint32_t)(heads ? heads : 1) };
    struct evergreen_wm_out w;
    evergreen_wm_compute(&in, &w);
    uint32_t pipe = (uint32_t)g_crtc_n * 16;
    uint32_t arb = rd(PIPE0_ARBITRATION_CONTROL3 + pipe);
    for (uint32_t set = 1; set <= 2; set++) {                 /* (watermark sets A and B: the same, no clock changes here) */
        wr(PIPE0_ARBITRATION_CONTROL3 + pipe, (arb & ~LATENCY_WATERMARK_MASK(3)) | LATENCY_WATERMARK_MASK(set));
        wr(PIPE0_LATENCY_CONTROL + pipe, w.latency | w.line_time << 16);
    }
    wr(PIPE0_ARBITRATION_CONTROL3 + pipe, arb);
    uint32_t before = rd(PRIORITY_A_CNT + o);
    uint32_t cnt = PRIORITY_ALWAYS_ON | (w.priority_mark & PRIORITY_MARK_MASK);
    wr(PRIORITY_A_CNT + o, cnt);
    wr(PRIORITY_B_CNT + o, cnt);
    klog("radeon: display watermarks (CRTC %d): %u kHz %ux%u total %u, memory %u MHz x %u channels, engine %u MHz, line buffer %u: "
         "latency %u ns, line %u ns, priority mark %u, always on (was %08x)%s\n",
         g_crtc_n, khz, hdisp, vtotal, htotal, in.mclk_khz / 1000, in.dram_channels, in.sclk_khz / 1000, lb,
         w.latency, w.line_time, w.priority_mark, before, w.linux_forces_high ? "; Linux would force it high too" : "");
}

/* the mode set here: its refresh and vblank (amdgpu_dpm_get_vblank_time); 0 if the firmware's */
static int mode_timing(uint32_t* hz, uint32_t* vblank_us) {
    *hz = *vblank_us = 0;
    if (!g_cur_mode.clock || g_cur_mode.vtotal <= g_cur_mode.vdisplay) return 0;
    *hz = g_cur_mode.refresh;
    *vblank_us = (uint32_t)(g_cur_mode.vtotal - g_cur_mode.vdisplay) * g_cur_mode.htotal * 1000u / g_cur_mode.clock;
    return 1;
}
/* Polaris power management, stage 3: the screen told to the SMC - the memory clock switched in
 * vblank when Linux would (one screen, a mode set here, a vblank long enough), its watermarks
 * first made for the lowest clocks; else the memory kept at its top level */
static void power_display(void) {
    const pol_dpm_t* d = pol_dpm_state();
    if (!pol_power_state() || !d) return;
    uint32_t hz, vb;
    int known = mode_timing(&hz, &vb);
    uint32_t top_m = d->mclk[d->nmclk - 1], top_s = d->sclk[d->nsclk - 1];
    if (known && pol_power_mclk_switch_ok(vb) && pol_kms_dpm_clocks(&g_rad, d->mclk[0], d->sclk[0], top_m, top_s) == 1) {
        pol_power_display(hz, vb, 1);
    } else {
        pol_power_display(hz, vb, 0);
        pol_kms_dpm_clocks(&g_rad, top_m, d->sclk[0], top_m, top_s);
    }
}

/* `gpu radeon power on | limit W | fan-target C | level auto|low|high`: Polaris power management
 * (stage 2b: the SMC's firmware and DPM, kernel/polaris_power.c; stage 3: the screen, the limits) */
int gpu_radeon_power(const char* what, const char* arg, char* msg, int cap) {
    if (!g_reg || g_dce < 11) { kstrlcpy(msg, "no Radeon RX 400 / 500 driven (gpu experimental on, lsgpu)", (size_t)cap); return -1; }
    int rc;
    uint32_t v = 0;                                   /* (limit / fan-target: a number, or default) */
    if ((!strcmp(what, "limit") || !strcmp(what, "fan-target")) && arg && strcmp(arg, "default") &&
        (k_parse_u32(arg, &v) != (int)strlen(arg) || !v)) {
        kstrlcpy(msg, !strcmp(what, "limit") ? "limit takes watts, or default" : "fan-target takes degrees C, or default", (size_t)cap);
        return -1;
    }
    if (!strcmp(what, "on")) {
        uint32_t hz, vb;
        mode_timing(&hz, &vb);
        rc = pol_power_start(&g_rad, hz, vb, msg, cap);
        if (rc == 0) {
            power_display();
            const pol_power_t* s = pol_power_state();
            int n = (int)strlen(msg);
            if (s && n < cap) ksnprintf(msg + n, (size_t)(cap - n), "; the memory clock %s", s->mclk_switching ? "switched in vblank" : "kept at its top level");
        }
    } else if (!strcmp(what, "limit")) {
        rc = pol_power_set_limit(v, msg, cap);
    } else if (!strcmp(what, "fan-target")) {
        rc = pol_power_set_fan_target(v, msg, cap);
    } else if (!strcmp(what, "level")) {
        int l = !arg ? -1 : !strcmp(arg, "auto") ? POL_LEVEL_AUTO : !strcmp(arg, "low") ? POL_LEVEL_LOW : !strcmp(arg, "high") ? POL_LEVEL_HIGH : -1;
        rc = pol_power_set_level(l, msg, cap);
    } else {
        kstrlcpy(msg, "on, limit, fan-target or level", (size_t)cap);
        return -1;
    }
    klog("radeon: Polaris power: %s\n", msg);
    return rc;
}

/* `gpu radeon 3d`: the 3D engine started (and tested) */
int gpu_radeon_3d(char* msg, int cap) {
    if (g_reg && g_dce >= 11) {
        /* Polaris: so far its memory controller and GART (GPU.md, section 9, step 2) - the
         * page table past the display's video memory; the graphics engine is step 3 */
        /* (the GART's table and the page tables: reachable by the CPU wherever the firmware put the BAR) */
        if (!mmio_map(g_vb + (uintptr_t)gpu_radeon_display_end(), (512u << 10) + (16u << 20))) {
            kstrlcpy(msg, "the video memory past the display could not be mapped", (size_t)cap);
            return -1;
        }
        if (pol_gmc_init(&g_rad, g_vb, g_vbar, gpu_radeon_display_end(), msg, cap) != 0) return -1;
        if (pol_gfx_init(&g_rad, msg, cap) != 0) return -1;      /* (step 3: the graphics engine runs commands) */
        /* step 4: the apps' address spaces - their page tables in 16 MiB past the GART's */
        char v[200];
        if (pol_vm_init(gpu_radeon_display_end() + (512u << 10), 16u << 20, v, sizeof(v)) != 0 ||
            pol_vm_selftest(v, sizeof(v)) != 0) {
            int n = (int)strlen(msg);
            if (n < cap) ksnprintf(msg + n, (size_t)(cap - n), "; the apps' address spaces: %s", v);
            return -1;
        }
        int n = (int)strlen(msg);
        if (n < cap) ksnprintf(msg + n, (size_t)(cap - n), "; %s", v);
        /* the compute queue and the SDMA engines (kernel/polaris_rings.c): the
         * compute queue's write pointer goes through a doorbell, in BAR 2.
         * (If they do not come up, the graphics ring still runs.) */
        int dio = 0;
        uintptr_t db = pci_bar(&g_rad.pci, 2, &dio);
        volatile uint32_t* dbp = (db && !dio && mmio_map(db, 4096)) ? (volatile uint32_t*)db : NULL;
        char rw[240];
        pol_rings_init(&g_rad, dbp, dbp ? 4096u : 0u, rw, sizeof(rw));
        n = (int)strlen(msg);
        if (n < cap) ksnprintf(msg + n, (size_t)(cap - n), "; %s", rw);
        return 0;
    }
    if (!g_reg || g_dce > 5) { kstrlcpy(msg, "no Radeon HD 5000-7000 or RX 400 / 500 driven (gpu experimental on, lsgpu)", (size_t)cap); return -1; }
    rad_display_watermarks();                 /* (before the engine competes for the memory) */
    return rad_gfx_init(&g_rad, g_vb, g_vram_mc, g_vbar, msg, cap);
}

/* `gpu radeon dump`: the video BIOS and the display registers, saved (a report) */
int gpu_radeon_dump(const char* dir_in, char* msg, int cap) {
    /* the folder copied first: fs_home_join() gives one of 8 shared buffers,
     * which other tasks reuse meanwhile (the desktop's Recycle Bin, ~/.Trash)
     * - the report went there */
    char dir[FS_PATH_LEN];
    kstrlcpy(dir, dir_in ? dir_in : "", sizeof(dir));
    if (!g_reg) { kstrlcpy(msg, "no Radeon driven (gpu experimental on, lsgpu)", (size_t)cap); return -1; }
    char path[FS_PATH_LEN];
    fs_mkdir_p(dir);
    int saved = 0;
    if (g_rad.bios) {
        ksnprintf(path, sizeof(path), "%s/radeon-vbios.rom", dir);
        if (fs_write_path(path, g_rad.bios, g_rad.bios_size) >= 0) saved++;
    }
    /* the display engine's registers (0x6000 - 0x10000) and a few of the memory controller's;
     * Polaris: its memory controller (0x2000 - 0x2C00), the bus interface's configuration
     * (0x5400 - 0x5500), the display engine (CRTCs 0-2: 0x6000 - 0x8000, 3-5: 0xF800 - 0x13000),
     * the graphics engine's status (0x8000 - 0x8040) and GB_ADDR_CONFIG - not its other
     * blocks, whose data ports reading would move */
    uint32_t n = (g_dce >= 11 ? 0x13000u : 0x10000u) / 4;
    uint32_t* regs = kmalloc(n * 4);
    if (regs) {
        for (uint32_t i = 0; i < n; i++) {
            uint32_t b = i * 4;
            int want = g_dce >= 11 ? (b >= 0x2000 && b < 0x2C00) || (b >= 0x5400 && b < 0x5500) || (b >= 0x6000 && b < 0x8040) ||
                                     b == P_GB_ADDR_CONFIG || b >= 0xF800
                                   : b >= 0x6000 || b < 0x3000;
            regs[i] = want ? rd(b) : 0;
        }
        ksnprintf(path, sizeof(path), "%s/radeon-regs.bin", dir);
        if (fs_write_path(path, regs, n * 4) >= 0) saved++;
        kfree(regs);
    }
    char* info = kmalloc(4096);
    if (info) {
        int k = ksnprintf(info, 4096, "device %04x:%04x family %s, DCE %d, CRTC %d\nmode setting: %s (%s)\n3D engine: %s\n",
                          g_gpu.pci.vendor, g_gpu.pci.device, rad_family_name(g_rad.family), g_dce, g_crtc_n,
                          g_kms ? "yes" : "no", g_kms_why, g_dce >= 11 ? (pol_gfx_ready() || pol_gmc_ready() ? pol_gfx_status() : pol_gmc_status()) : rad_gfx_status());
        if (g_dce >= 11) k += polaris_info(info + k, 4096 - k);
        if (g_rad.atom) { rad_atom_info(&g_rad, info + k, 4096 - k); k += (int)strlen(info + k); }
        for (int i = 0; i < g_nmodes && k < 4000; i++)
            k += ksnprintf(info + k, (size_t)(4096 - k), "mode %dx%d@%u %u kHz\n", g_modes[i].hdisplay, g_modes[i].vdisplay,
                           g_modes[i].refresh, g_modes[i].clock);
        ksnprintf(path, sizeof(path), "%s/radeon-info.txt", dir);
        if (fs_write_path(path, info, (uint32_t)strlen(info)) >= 0) saved++;
        kfree(info);
    }
    /* the kernel log: what happened, when the screen could not show it */
    char* log = kmalloc(64u << 10);
    if (log) {
        uint32_t len = klog_read(log, 64u << 10);
        ksnprintf(path, sizeof(path), "%s/radeon-dmesg.txt", dir);
        if (fs_write_path(path, log, len) >= 0) saved++;
        kfree(log);
    }
    /* run as root (doas) in someone's folder: the report is theirs, as the
     * folder above it - else a later run as that user could not write it */
    static const char* const names[] = { "radeon-vbios.rom", "radeon-regs.bin", "radeon-info.txt", "radeon-dmesg.txt" };
    const fs_cred_t* c = fs_cred_current();
    char parent[FS_PATH_LEN];
    kstrlcpy(parent, dir, sizeof(parent));
    char* slash = strrchr(parent, '/');
    if (slash && slash != parent) *slash = 0; else kstrlcpy(parent, "/", sizeof(parent));
    fs_stat_t ps;
    if ((!c || c->uid == 0) && fs_stat(parent, 1, &ps) == 0 && ps.uid != 0) {
        fs_chown(dir, (int)ps.uid, (int)ps.gid);
        for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
            ksnprintf(path, sizeof(path), "%s/%s", dir, names[i]);
            if (fs_find_file(path) >= 0) fs_chown(path, (int)ps.uid, (int)ps.gid);
        }
    }
    if (!saved) {
        /* why: most often a folder left by a run as root (before the above) */
        fs_stat_t ds;
        if (fs_stat(dir, 1, &ds) == 0 && c && c->uid != ds.uid)
            ksnprintf(msg, (size_t)cap, "cannot write in %s: it belongs to %s (uid %u) - doas rm -r %s, or another folder: gpu radeon dump <folder>",
                      dir, ds.uid == 0 ? "root" : "another user", ds.uid, dir);
        else
            ksnprintf(msg, (size_t)cap, "cannot write in %s (permission denied or disk full) - another folder: gpu radeon dump <folder>", dir);
        return -1;
    }
    ksnprintf(msg, (size_t)cap, "%d files in %s (radeon-vbios.rom, radeon-regs.bin, radeon-info.txt, radeon-dmesg.txt)", saved, dir);
    return 0;
}

/* the memory BAR the framebuffer is in: its base, or 0 */
static uintptr_t fb_bar(const pci_dev_t* d, uintptr_t fb) {
    uintptr_t best = 0;
    for (int b = 0; b < 6; b++) {
        int io = 0;
        uintptr_t base = pci_bar(d, b, &io);
        if (io || !base || base > fb) continue;
        if (!best || base > best) best = base;
    }
    return best;
}

static int try_card(const pci_dev_t* d) {
    const rad_family_t* f = NULL;
    for (unsigned i = 0; i < sizeof(FAM) / sizeof(FAM[0]); i++) if (d->device >= FAM[i].lo && d->device <= FAM[i].hi) f = &FAM[i];
    if (!f) { ksnprintf(g_why, sizeof(g_why), "%04x: not a Radeon HD 5000-7000 (TeraScale 2) or RX 400/500", d->device); return -1; }
    const fb_info_t* fi = fb_info();
    if (!fb_available() || !fi->addr) { kstrlcpy(g_why, "no firmware framebuffer", sizeof(g_why)); return -1; }
    /* the registers: BAR 2 (DCE 4/5), BAR 5 (DCE 11) */
    int io = 0;
    uintptr_t rb = pci_bar(d, f->dce == 11 ? 5 : 2, &io);
    if (!rb || io) { kstrlcpy(g_why, "no register BAR", sizeof(g_why)); return -1; }
    /* (what every CRTC's registers need; Polaris: its whole 256 KiB BAR - the
     *  graphics engine's registers reach 0x3E000) */
    g_reg_size = f->dce >= 11 ? 256u << 10 : 128u << 10;
    if (f->dce >= 11 && pci_bar_size(d, 5) < g_reg_size) { kstrlcpy(g_why, "the register BAR is smaller than 256 KiB", sizeof(g_why)); return -1; }
    if (!mmio_map(rb, g_reg_size)) { kstrlcpy(g_why, "the registers could not be mapped", sizeof(g_why)); return -1; }
    g_reg = (volatile uint8_t*)rb;
    g_dce = f->dce;
    /* the framebuffer as the display engine addresses it */
    uintptr_t vb = fb_bar(d, fi->addr);
    if (!vb) { kstrlcpy(g_why, "the framebuffer is in none of the card's BARs", sizeof(g_why)); return -1; }
    uint32_t loc = rd(MC_VM_FB_LOCATION);
    uint64_t vram_mc = (uint64_t)(loc & 0xFFFF) << 24;
    uint64_t want = vram_mc + (fi->addr - vb);
    const uint32_t* offs = f->dce == 11 ? DCE11_CRTC : DCE4_CRTC;
    int found = -1;
    for (int c = 0; c < 6 && found < 0; c++) {
        uint32_t o = offs[c];
        if (!(rd(CRTC_CONTROL + o) & 1) || !(rd(GRPH_ENABLE + o) & 1)) continue;
        uint64_t a = (uint64_t)rd(GRPH_PRIMARY_SURFACE_HIGH + o) << 32 | (rd(GRPH_PRIMARY_SURFACE_ADDR + o) & ~0xFFu);
        if (a == want) found = c;
    }
    if (found < 0) {
        ksnprintf(g_why, sizeof(g_why), "no CRTC scans out the framebuffer (MC 0x%llx) - left alone", (unsigned long long)want);
        return -1;
    }
    g_crtc_n = found;
    g_crtc = offs[found];
    /* the cursor's 16 KiB (64 KiB on DCE 8+), 64 KiB past the end of the framebuffer, in the same BAR */
    uint64_t off = ((uint64_t)(fi->addr - vb) + (uint64_t)fi->pitch * fi->height + 0x10000 + 0xFFF) & ~0xFFFull;
    g_pitch = f->dce >= 8 ? 128 : 64;
    if (off + CUR_BYTES > (256ull << 20)) { kstrlcpy(g_why, "no room for the cursor in the visible video memory", sizeof(g_why)); return -1; }
    if (!mmio_map(vb + (uintptr_t)off, CUR_BYTES)) { kstrlcpy(g_why, "the cursor's memory could not be mapped", sizeof(g_why)); return -1; }
    g_cur = (volatile uint32_t*)(vb + (uintptr_t)off);
    g_cur_mc = vram_mc + off;
    g_cur_off = off;
    for (uint32_t i = 0; i < CUR_BYTES / 4; i++) g_cur[i] = 0;
    /* set it up, hidden */
    wr(CUR_UPDATE + g_crtc, rd(CUR_UPDATE + g_crtc) | CUR_UPDATE_LOCK);
    wr(CUR_CONTROL + g_crtc, 0);
    wr(CUR_SURF_HIGH + g_crtc, (uint32_t)(g_cur_mc >> 32));
    wr(CUR_SURFACE_ADDRESS + g_crtc, (uint32_t)g_cur_mc);
    wr(CUR_SIZE + g_crtc, 63u << 16 | 63u);
    wr(CUR_UPDATE + g_crtc, rd(CUR_UPDATE + g_crtc) & ~CUR_UPDATE_LOCK);
    pci_claim(d, "radeon");
    g_vb = vb;
    g_vbar = 0;
    for (int b = 0; b < 6; b++) {
        int bio = 0;
        if (pci_bar(d, b, &bio) == vb && !bio) { g_vbar = pci_bar_size(d, b); break; }
    }
    g_vram_mc = vram_mc;
    g_cur_w = (int)fi->width;
    g_cur_h = (int)fi->height;
    kms_init(d);

    memset(&g_gpu, 0, sizeof(g_gpu));
    kstrlcpy(g_gpu.name, f->name, sizeof(g_gpu.name));
    g_gpu.driver = "radeon (experimental)";
    g_gpu.pci = *d;
    g_gpu.set_mode = rad_set_mode;
    g_gpu.modes = rad_modes;
    g_gpu.wait_vblank = rad_wait_vblank;
    g_gpu.cursor_image = rad_cursor_image;
    g_gpu.cursor_move = rad_cursor_move;
    g_gpu.cursor_irq_safe = 1;
    g_gpu.info = rad_info;
    if (gpu_register(&g_gpu) < 0) { kstrlcpy(g_why, "no room for another display driver", sizeof(g_why)); return -1; }
    /* the PCI command register: memory space and bus master on (bits 1, 2) -
     * the graphics engine reads its ring, and writes its fences, in system
     * memory through the GART; without bus mastering those reads are never
     * sent (a real RX 580's CP stopped, waiting for its ring's data, with the
     * firmware's command register kept). Its interrupt never used (it polls):
     * INTx off at the card (bit 10) - after that failed start it raised it
     * with no one to answer, and the line (shared with the network card) was
     * masked as a storm */
    pci_write16(d->bus, d->dev, d->fn, 0x04, (uint16_t)(pci_read16(d->bus, d->dev, d->fn, 0x04) | 0x0406));
    ksnprintf(g_why, sizeof(g_why), "on: CRTC %d, DCE %d", found, f->dce);
    klog("radeon: %s - EXPERIMENTAL hardware cursor and vsync on CRTC %d; mode setting: %s\n", f->name, found,
         g_kms_why);
    return 0;
}

static int find_cb(const pci_dev_t* d, void* ctx) {
    if (d->vendor == 0x1002 && d->class_code == 0x03 && !g_active) {
        *(int*)ctx = 1;
        if (try_card(d) == 0) g_active = 1;
    }
    return 0;
}

int gpu_radeon_try(void) {
    if (g_active) return 0;
    int any = 0;
    pci_scan(find_cb, &any);
    if (!any) kstrlcpy(g_why, "no AMD Radeon card", sizeof(g_why));
    else if (!g_active) klog("radeon: %s\n", g_why);
    return g_active ? 0 : -1;
}

const char* gpu_radeon_status(void) { return g_why; }

int gpu_experimental(void) {
    char v[8];
    return settings_get("gpu_experimental", v, sizeof(v)) && !strcmp(v, "on");
}

void gpu_set_experimental(int on) { settings_set("gpu_experimental", on ? "on" : "off"); }

/* settings_boot: when it was asked for */
void gpu_radeon_boot(void) {
    if (gpu_experimental()) gpu_radeon_try();
}
