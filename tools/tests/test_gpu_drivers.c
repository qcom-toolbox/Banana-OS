/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Hosted run of the Intel (gen 5 - 9) and the experimental Radeon (DCE 4/5,
 * DCE 11) display drivers against fake register files laid out as the
 * hardware's: the pipe / CRTC they pick, the cursor registers and image,
 * the graphics translation table entries, the backlight. Each case runs in
 * a process of its own (the drivers keep their state in statics).
 *   cc -O1 -I kernel -I drivers -I gpu -I fs -I gui -I web tools/tests/test_gpu_drivers.c gpu/gpu_intel.c gpu/gpu_radeon.c -o /tmp/gpudrv && /tmp/gpudrv */
#include "../../gpu/gpu.h"
#include "../../gpu/gpu_i915.h"
#include "../../kernel/fb.h"
#include "../../kernel/kstring.h"

extern int printf(const char*, ...);
extern int vsnprintf(char*, size_t, const char*, __builtin_va_list);
extern void* mmap(void*, size_t, int, int, int, long);
extern int fork(void);
extern int waitpid(int, int*, int);
extern void exit(int);
extern int fflush(void*);

/* ── the kernel's side, stubbed ── */
static uint8_t* g_arena; static size_t g_arena_used;
void* kmalloc(size_t n) { void* p = g_arena + g_arena_used; g_arena_used += (n + 4095) & ~(size_t)4095; return p; }
void* kzalloc(size_t n) { void* p = kmalloc(n); memset(p, 0, n); return p; }
void  kfree(void* p) { (void)p; }
int ksnprintf(char* b, size_t n, const char* f, ...) { __builtin_va_list a; __builtin_va_start(a, f); int r = vsnprintf(b, n, f, a); __builtin_va_end(a); return r; }
int k_parse_u32(const char* s, uint32_t* out) { int n = 0; uint32_t v = 0; while (s[n] >= '0' && s[n] <= '9') v = v * 10 + (uint32_t)(s[n++] - '0'); *out = v; return n; }
size_t kstrlcpy(char* d, const char* s, size_t n) { size_t l = strlen(s); if (n) { size_t k = l < n - 1 ? l : n - 1; memcpy(d, s, k); d[k] = 0; } return l; }
void klog(const char* f, ...) { char b[256]; __builtin_va_list a; __builtin_va_start(a, f); vsnprintf(b, sizeof(b), f, a); __builtin_va_end(a); printf("    klog: %s", b); }
static uint64_t g_ns;
uint64_t timer_counter(void) { return g_ns += 100000; }
uint64_t timer_counter_near(void) { return timer_counter(); }
uint64_t timer_counter_per_ms(void) { return 1000000; }
uint32_t klog_read(char* out, uint32_t cap) { (void)out; (void)cap; return 0; }
int mmio_map(uint64_t phys, uint64_t size) { (void)phys; (void)size; return 1; }
int paging_set_wc(uint64_t phys, uint64_t size) { (void)phys; (void)size; return 0; }
static fb_info_t g_fb;
const fb_info_t* fb_info(void) { return &g_fb; }
int fb_available(void) { return 1; }
static uintptr_t g_bar[6];
uintptr_t pci_bar(const pci_dev_t* d, int bar, int* is_io) { (void)d; if (is_io) *is_io = 0; return bar >= 0 && bar < 6 ? g_bar[bar] : 0; }
static uint16_t g_ggc, g_pch, g_gpu_cmd = 0x0007;     /* (the card's command register: I/O, memory, bus master) */
void pci_write16(uint8_t b, uint8_t dv, uint8_t fn, uint8_t off, uint16_t v) { (void)dv; (void)fn; if (b == 1 && off == 4) g_gpu_cmd = v; }
uint16_t pci_read16(uint8_t b, uint8_t dv, uint8_t fn, uint8_t off) {
    (void)fn;
    if (b == 0 && dv == 0 && (off == 0x50 || off == 0x52)) return g_ggc;
    if (b == 0 && dv == 0x1F && off == 2) return g_pch;
    if (b == 1 && off == 4) return g_gpu_cmd;
    return 0;
}
/* Record the display-to-render handoff without starting a render engine. */
static i915_hw_t render_hw;
static int render_attached;
void i915_attach(const i915_hw_t* hw) { render_hw = *hw; render_attached++; }
uint32_t pci_read32(uint8_t b, uint8_t dv, uint8_t fn, uint8_t off) {
    (void)b; (void)dv; (void)fn;
    return off == 8 ? 9 : 0;
}
void pci_enable_from(const pci_dev_t* d, const char* f) { (void)d; (void)f; }
void pci_claim(const pci_dev_t* d, const char* drv) { (void)d; (void)drv; }
static pci_dev_t g_dev;
int pci_scan(int (*cb)(const pci_dev_t*, void*), void* ctx) { return cb(&g_dev, ctx); }
static gpu_t* g_reg_gpu;
int gpu_register(gpu_t* g) { g_reg_gpu = g; return 0; }
void gpu_note_vblank(int t) { (void)t; }
int gpu_vblank_wait(gpu_vblank_clock_t* c, uint32_t (*f)(void)) { (void)c; (void)f(); return 0; }
/* TeraScale 2 mode setting (gpu/radeon_atom.c, radeon_kms.c, edid.c): out of this test's
 * reach - tools/tests/radeon_kms.sh runs it on a model BIOS; here the BIOS is never found */
#include "radeon.h"
#include "polaris_pm.h"
#include "polaris_dpm.h"
#include "polaris_power.h"
#include "fs.h"
int rad_family(uint16_t d) { (void)d; return -1; }
const char* rad_family_name(int f) { (void)f; return "?"; }
int rad_atom_init(radeon_t* r, char* why, int cap) { (void)r; kstrlcpy(why, "model: no video BIOS", (size_t)cap); return -1; }
/* Polaris's GART (gpu/polaris_gmc.c: tools/tests/polaris_gmc.sh) */
int pol_gmc_init(radeon_t* r, uintptr_t vc, uint64_t vis, uint64_t off, char* why, int cap) { (void)r; (void)vc; (void)vis; (void)off; kstrlcpy(why, "model", (size_t)cap); return -1; }
const char* pol_gmc_status(void) { return "model"; }
int pol_gmc_ready(void) { return 0; }
int pol_gfx_init(radeon_t* r, char* why, int cap) { (void)r; kstrlcpy(why, "model", (size_t)cap); return -1; }
int pol_gfx_ready(void) { return 0; }
const char* pol_gfx_status(void) { return "model"; }
int pol_vm_init(uint64_t o, uint64_t b, char* why, int cap) { (void)o; (void)b; kstrlcpy(why, "model", (size_t)cap); return -1; }
int pol_vm_selftest(char* why, int cap) { kstrlcpy(why, "model", (size_t)cap); return -1; }
int pol_vm_ready(void) { return 0; }
const char* pol_vm_status(void) { return "model"; }
void amd_drm_stats(char* buf, int cap) { if (cap > 0) buf[0] = 0; }
int pol_rings_init(radeon_t* r, volatile uint32_t* d, uint32_t n, char* why, int cap) { (void)r; (void)d; (void)n; kstrlcpy(why, "model", (size_t)cap); return -1; }
const char* pol_rings_status(void) { return "model"; }
int pol_pm_init(radeon_t* r, char* why, int cap) { (void)r; kstrlcpy(why, "model", (size_t)cap); return -1; }
void pol_pm_info(char* b, int cap) { if (cap) b[0] = 0; }
const pol_pp_t* pol_pm_table(void) { return NULL; }
int pol_dpm_build(radeon_t* r, char* why, int cap) { (void)r; kstrlcpy(why, "model", (size_t)cap); return -1; }
void pol_dpm_info(char* b, int cap) { if (cap) b[0] = 0; }
int pol_power_start(radeon_t* r, uint32_t hz, uint32_t vb, char* why, int cap) { (void)r; (void)hz; (void)vb; kstrlcpy(why, "model", (size_t)cap); return -1; }
void pol_power_info(char* b, int cap) { if (cap) b[0] = 0; }
const pol_power_t* pol_power_state(void) { return NULL; }
const pol_dpm_t* pol_dpm_state(void) { return NULL; }
int pol_power_display(uint32_t hz, uint32_t vb, int sw) { (void)hz; (void)vb; (void)sw; return -1; }
int pol_power_mclk_switch_ok(uint32_t vb) { (void)vb; return 0; }
int pol_power_set_limit(uint32_t w, char* why, int cap) { (void)w; kstrlcpy(why, "model", (size_t)cap); return -1; }
int pol_power_set_fan_target(uint32_t c, char* why, int cap) { (void)c; kstrlcpy(why, "model", (size_t)cap); return -1; }
int pol_power_set_level(int l, char* why, int cap) { (void)l; kstrlcpy(why, "model", (size_t)cap); return -1; }
int pol_kms_dpm_clocks(radeon_t* r, uint32_t a, uint32_t b, uint32_t c, uint32_t d) { (void)r; (void)a; (void)b; (void)c; (void)d; return 0; }
int pol_kms_probe(radeon_t* r, int path, uint8_t* e) { (void)r; (void)path; (void)e; return -1; }
int pol_kms_path_kind(radeon_t* r, int path, int d) { (void)r; (void)path; (void)d; return RAD_OUT_NONE; }
uint32_t pol_kms_max_clock(radeon_t* r, int path, int k) { (void)r; (void)path; (void)k; return 0; }
int pol_kms_set(radeon_t* r, int c, int p, int d, const edid_mode_t* m, uint64_t fb, int w, int h, int pp, char* why, int cap) { (void)r; (void)c; (void)p; (void)d; (void)m; (void)fb; (void)w; (void)h; (void)pp; kstrlcpy(why, "model", (size_t)cap); return -1; }
void pol_kms_info(radeon_t* r, char* b, int cap) { (void)r; if (cap) b[0] = 0; }
int rad_atom_read_edid(radeon_t* r, uint8_t id, uint8_t* e) { (void)r; (void)id; (void)e; return -1; }
void rad_atom_info(radeon_t* r, char* b, int cap) { (void)r; if (cap) b[0] = 0; }
int rad_kms_path_kind(const rad_path_t* p, int d) { (void)p; (void)d; return 0; }
uint32_t rad_kms_max_clock(radeon_t* r, const rad_path_t* p, int k) { (void)r; (void)p; (void)k; return 0; }
int rad_kms_set(radeon_t* r, int c, int p, int d, const edid_mode_t* m, uint64_t fb, int w, int h, int pp, char* why, int cap) {
    (void)r; (void)c; (void)p; (void)d; (void)m; (void)fb; (void)w; (void)h; (void)pp; kstrlcpy(why, "model", (size_t)cap); return -1;
}
uint64_t pci_bar_size(const pci_dev_t* d, int b) { (void)d; (void)b; return 256ull << 20; }
int rad_gfx_init(radeon_t* r, uintptr_t vc, uint64_t vm, uint64_t vis, char* why, int cap) { (void)r; (void)vc; (void)vm; (void)vis; kstrlcpy(why, "model", (size_t)cap); return -1; }
const char* rad_gfx_status(void) { return "model"; }
int edid_modes(const uint8_t* e, edid_mode_t* o, int max) { (void)e; (void)o; (void)max; return 0; }
void edid_name(const uint8_t* e, char* o, int cap) { (void)e; if (cap) o[0] = 0; }
/* the report's folder: /home/banana (uid 1000) above it, the folder's owner,
 * the current user (-1: the kernel's credential, NULL) */
static int g_fs_uid = -1, g_dir_uid = -1, g_files_uid[8], g_nfiles;
static fs_cred_t g_cred;
const fs_cred_t* fs_cred_current(void) { if (g_fs_uid < 0) return NULL; g_cred.uid = g_cred.gid = (uint32_t)g_fs_uid; return &g_cred; }
static int fs_uid(void) { return g_fs_uid < 0 ? 0 : g_fs_uid; }
int fs_mkdir_p(const char* p) { (void)p; if (g_dir_uid < 0) g_dir_uid = fs_uid(); return 0; }
int fs_write_path(const char* p, const void* d, uint32_t n) {
    (void)p; (void)d; (void)n;
    if (fs_uid() != 0 && fs_uid() != g_dir_uid) return -1;          /* the folder is not theirs */
    if (g_nfiles < 8) g_files_uid[g_nfiles++] = fs_uid();
    return 0;
}
int fs_find_file(const char* p) { (void)p; return 0; }
int fs_stat(const char* p, int follow, fs_stat_t* st) {
    (void)follow; memset(st, 0, sizeof(*st));
    st->uid = st->gid = strstr(p, "radeon-report") ? (uint32_t)g_dir_uid : 1000u;
    return 0;
}
static int g_chowned;
int fs_chown(const char* p, int uid, int gid) {
    (void)gid;
    if (strstr(p, "/radeon-report/")) { for (int i = 0; i < g_nfiles; i++) g_files_uid[i] = uid; g_chowned++; }
    else if (strstr(p, "radeon-report")) g_dir_uid = uid;
    return 0;
}
void gpu_set_framebuffer(uintptr_t a, int w, int h, int pitch) { (void)a; (void)w; (void)h; (void)pitch; }
int settings_get(const char* k, char* v, int cap) { (void)k; kstrlcpy(v, "on", (size_t)cap); return 1; }
void settings_set(const char* k, const char* v) { (void)k; (void)v; }

/* ── checks ── */
static int g_fail;
static void check(const char* what, int ok, uint64_t got, uint64_t want) {
    if (ok) return;
    printf("    FAIL %s: 0x%llx, wanted 0x%llx\n", what, (unsigned long long)got, (unsigned long long)want);
    g_fail = 1;
}
#define EQ(what, got, want) do { \
    uint64_t actual_ = (uint64_t)(got), expected_ = (uint64_t)(want); \
    check(what, actual_ == expected_, actual_, expected_); \
} while (0)

static uint8_t* g_mm;                    /* the fake register BAR */
static uint32_t R(uint32_t r) { return *(volatile uint32_t*)(g_mm + r); }
static void W(uint32_t r, uint32_t v) { *(volatile uint32_t*)(g_mm + r) = v; }

static uint32_t g_img[32 * 32];
static void make_img(void) { for (int i = 0; i < 32 * 32; i++) g_img[i] = 0xFF000000u | (uint32_t)i * 7919u; }

/* ── Intel ── */
typedef struct {
    const char* name; uint16_t id; int gen, hsw, pipe; uint16_t ggc, pch;
    uint32_t gtt_entries; int ddb; int blc; uint32_t blc_max;   /* blc: 1 CPU, 2 LPT, 3 CNP */
} icase_t;

static void intel_case(const icase_t* c) {
    memset(g_mm, 0, 16u << 20);
    g_ggc = c->ggc; g_pch = c->pch;
    g_dev = (pci_dev_t){ 0, 2, 0, 0x8086, c->id, 3, 0, 0, 16 };
    g_bar[0] = (uintptr_t)g_mm;
    uint32_t po = (uint32_t)c->pipe * 0x1000;
    W(0x70180 + po, 0x80000000u);                         /* the plane on that pipe is on */
    W(0x6001C + po, 1919u << 16 | 1079u);
    W(0x70040 + po, 1234);
    if (c->ddb) { W(0x7017C + po, 900u << 16 | 892u); W(0x70140 + po, 0x80000000u | 8); }
    if (c->blc) W(0xC8250, 0x80000000u);
    if (c->blc == 1) { W(0x48250, 0x80000000u); W(0xC8254, c->blc_max << 16); W(0x48254, c->blc_max / 4); }
    if (c->blc == 2) W(0xC8254, c->blc_max << 16 | c->blc_max / 4);
    if (c->blc == 3) { W(0xC8254, c->blc_max); W(0x48254, c->blc_max / 4); }
    g_fb = (fb_info_t){ 0 };
    g_fb.addr = 0xE0000000u; g_fb.width = 1920; g_fb.height = 1080; g_fb.pitch = 7680; g_fb.bpp = 32;
    g_reg_gpu = NULL;
    EQ("probe", gpu_intel_probe(&g_dev), 0);
    if (!g_reg_gpu) { g_fail = 1; return; }
    gpu_t* g = g_reg_gpu;
    if (c->gen >= 5) {
        EQ("render handoff", render_attached, 1);
        EQ("render generation", render_hw.gen, c->gen);
        EQ("render device ID", render_hw.devid, c->id);
        EQ("render PCI revision", render_hw.revision, 9);
        EQ("render GTT size", render_hw.gtt_entries, c->gtt_entries);
        EQ("cursor pages reserved", render_hw.reserved_hi >= 4, 1);
    }
    char info[512];
    g->info(g, info, sizeof(info));
    printf("    %s\n", info);
    if (!c->ddb && c->gen == 9) {                       /* the firmware gave the cursor nothing: none */
        EQ("no cursor without a DDB share", g->cursor_image == NULL, 1);
    } else {
        EQ("cursor", g->cursor_image != NULL, 1);
        if (!g->cursor_image) return;
        EQ("cursor image", g->cursor_image(g, g_img, 32, 32, 3, 2), 0);
        g->cursor_move(g, 103, 52, 1);
        uint32_t cb = 0x70080 + po;
        EQ("CURCNTR", R(cb), 0x27);
        EQ("CURPOS", R(cb + 8), 50u << 16 | 100u);
        uint32_t first = c->gtt_entries - 4;
        EQ("CURBASE", R(cb + 4), first * 4096u);
        /* the translation table entry for the cursor's first page: back to an address */
        uint64_t pa;
        if (c->gen >= 8) {
            uint32_t lo = R((8u << 20) + first * 8), hi = R((8u << 20) + first * 8 + 4);
            EQ("PTE present", lo & 1, 1);
            pa = (uint64_t)hi << 32 | (lo & 0xFFFFF000u);
        } else {
            uint32_t e = R((2u << 20) + first * 4);
            EQ("PTE valid", e & 1, 1);
            if (c->gen == 5) pa = (e & 0xFFFFF000u) | (uint64_t)(e & 0xF0) << 28;
            else if (c->hsw) { pa = (e & 0xFFFFF000u) | (uint64_t)(e & 0x7F0) << 28; EQ("HSW uncached", e & 0x80E, 0); }
            else { pa = (e & 0xFFFFF000u) | (uint64_t)(e & 0xFF0) << 28; EQ("SNB uncached", e & 0x6, 2); }
        }
        EQ("the image behind the PTE", *(uint32_t*)(uintptr_t)pa, g_img[0]);
        EQ("its second row", ((uint32_t*)(uintptr_t)pa)[64], g_img[32]);
        g->cursor_move(g, 1, 2, 1);
        EQ("CURPOS off the left edge", R(cb + 8), 0x8000u | 2u);
        g->cursor_move(g, 0, 0, 0);
        EQ("CURCNTR hidden", R(cb), 0);
    }
    if (c->blc) {
        EQ("backlight", g->backlight != NULL, 1);
        if (!g->backlight) return;
        EQ("backlight read", g->backlight(g, -1), 25);
        EQ("backlight set", g->backlight(g, 50), 50);
        uint32_t duty = c->blc == 1 ? R(0x48254) & 0xFFFF : c->blc == 2 ? R(0xC8254) & 0xFFFF : R(0x48254);
        EQ("duty", duty, c->blc_max / 2);
        if (c->blc == 2) EQ("period kept", R(0xC8254) >> 16, c->blc_max);
    } else EQ("no backlight", g->backlight == NULL, 1);
    g->wait_vblank(g);                                   /* (a frozen counter: must come back) */
}

static const icase_t ICASES[] = {
    { "Ironlake (1st gen), pipe B", 0x0046, 5, 0, 1, 0x0350 /* GMS 5 = 32 MB, 2 MiB GTT */, 0x3B00, 2048u * 1024 / 4, 0, 1, 0x1000 },
    { "Sandy Bridge (2nd gen)", 0x0116, 6, 0, 0, 0x0208 /* 32 MB, 2 MiB */, 0x1C00, 2u * 1024 * 1024 / 4, 0, 1, 0x2000 },
    { "Ivy Bridge (3rd gen), pipe C", 0x0166, 7, 0, 2, 0x0208, 0x1E00, 2u * 1024 * 1024 / 4, 0, 0, 0 },
    { "Haswell (4th gen)", 0x0416, 7, 1, 0, 0x0208, 0x8C00, 2u * 1024 * 1024 / 4, 0, 2, 0x4000 },
    { "Broadwell (5th gen), pipe B", 0x1616, 8, 0, 1, 0x01C0 /* GMS 1, GGMS 3 = 8 MiB */, 0x9C00, 8u * 1024 * 1024 / 8, 0, 2, 0x8000 },
    { "Skylake (6th gen)", 0x1916, 9, 0, 0, 0x0280 /* GGMS 2 = 4 MiB */, 0x9D40, 4u * 1024 * 1024 / 8, 1, 2, 0x5000 },
    { "Kaby Lake R (8th gen)", 0x5917, 9, 0, 0, 0x01C0, 0x9D4E, 8u * 1024 * 1024 / 8, 1, 2, 0x6000 },
    { "Coffee Lake (8th gen), Cannon Point PCH", 0x3E92, 9, 0, 0, 0x01C0, 0xA305, 8u * 1024 * 1024 / 8, 1, 3, 0x30000 },
    { "Coffee Lake, cursor without a DDB share", 0x3E92, 9, 0, 0, 0x01C0, 0xA305, 8u * 1024 * 1024 / 8, 0, 0, 0 },
};

/* ── Radeon ── */
typedef struct { const char* name; uint16_t id; int reg_bar; uint32_t crtc_off; int crtc; int match; } rcase_t;
static uint8_t* g_vram;

static void radeon_case(const rcase_t* c) {
    memset(g_mm, 0, 1u << 20);
    memset(g_vram, 0xA5, 32u << 20);                 /* (old pixels: the cursor must cover them all) */
    g_dev = (pci_dev_t){ 1, 0, 0, 0x1002, c->id, 3, 0, 0, 11 };
    for (int i = 0; i < 6; i++) g_bar[i] = 0;
    g_bar[0] = (uintptr_t)g_vram;
    g_bar[c->reg_bar] = (uintptr_t)g_mm;
    uint32_t fboff = 0x100000;
    g_fb = (fb_info_t){ 0 };
    g_fb.addr = (uintptr_t)g_vram + fboff; g_fb.width = 1280; g_fb.height = 1024; g_fb.pitch = 5120; g_fb.bpp = 32;
    W(0x2024, 0x00F4u << 16 | 0x00F4);                   /* the video memory at MC 0xF4000000 */
    uint64_t mc = 0xF4000000ull;
    /* CRTC 0 on, but showing something else; the chosen one shows the framebuffer */
    W(0x6E70, 1); W(0x6800, 1); W(0x6810, (uint32_t)(mc + 0x2000000));
    W(0x6E70 + c->crtc_off, 1); W(0x6800 + c->crtc_off, 1);
    W(0x6810 + c->crtc_off, c->match ? (uint32_t)(mc + fboff) : (uint32_t)(mc + 0x1000));
    g_reg_gpu = NULL;
    g_gpu_cmd = 0x0003;                         /* (the firmware left bus mastering off) */
    int r = gpu_radeon_try();
    printf("    %s\n", gpu_radeon_status());
    if (!c->match) {
        EQ("left alone", r, -1);
        EQ("no cursor written", R(0x699C + c->crtc_off) | R(0x6998 + c->crtc_off), 0);
        return;
    }
    EQ("probe", r, 0);
    if (!g_reg_gpu) { g_fail = 1; return; }
    EQ("bus master on (the CP reads its ring in system memory), INTx off, the rest kept", g_gpu_cmd, 0x0407);
    gpu_t* g = g_reg_gpu;
    uint32_t o = c->crtc_off;
    uint64_t off = ((uint64_t)fboff + 5120u * 1024u + 0x10000 + 0xFFF) & ~0xFFFull;
    EQ("CUR_SURFACE_ADDRESS", R(0x699C + o), (uint32_t)(mc + off));
    EQ("CUR_SURFACE_ADDRESS_HIGH", R(0x69A4 + o), 0);
    EQ("CUR_SIZE", R(0x69A0 + o), 63u << 16 | 63u);
    EQ("cursor image", g->cursor_image(g, g_img, 32, 32, 1, 1), 0);
    EQ("the image in video memory", *(uint32_t*)(g_vram + off), g_img[0]);
    uint32_t row = c->crtc_off == 0x9800 && c->reg_bar == 5 ? 512 : 256;    /* (Polaris: 128-pixel rows) */
    EQ("its second row", *(uint32_t*)(g_vram + off + row), g_img[32]);
    EQ("transparent right of the image", *(uint32_t*)(g_vram + off + 32 * 4), 0);
    EQ("transparent under the image", *(uint32_t*)(g_vram + off + 40 * row), 0);
    g->cursor_move(g, 11, 21, 1);
    EQ("CUR_CONTROL", R(0x6998 + o), 1u | 3u << 8 | 4u << 24);
    EQ("CUR_POSITION", R(0x69A8 + o), 10u << 16 | 20u);
    EQ("CUR_HOT_SPOT", R(0x69AC + o), 0);
    EQ("unlocked", R(0x69B8 + o) & (1u << 16), 0);
    g->cursor_move(g, -4, -2, 1);
    EQ("CUR_POSITION at the edge", R(0x69A8 + o), 0);
    EQ("CUR_HOT_SPOT at the edge", R(0x69AC + o), 5u << 16 | 3u);
    EQ("CRTC 0 untouched", R(0x6998), 0);
    g->wait_vblank(g);
    /* `gpu radeon dump`: run as root (doas) in the user's home, the report
     * is the user's; a folder an older build left as root's, run as the
     * user: refused, and the message says why */
    char msg[256];
    g_fs_uid = 0; g_dir_uid = -1; g_nfiles = 0; g_chowned = 0;
    EQ("dump as root", gpu_radeon_dump("/home/banana/radeon-report", msg, sizeof(msg)), 0);
    EQ("the folder given to the user", g_dir_uid, 1000);
    EQ("its files given to the user", g_nfiles >= 3 && g_chowned >= g_nfiles && g_files_uid[0] == 1000 && g_files_uid[g_nfiles - 1] == 1000, 1);
    g_fs_uid = 1000; g_nfiles = 0;
    EQ("dump as the user, again", gpu_radeon_dump("/home/banana/radeon-report", msg, sizeof(msg)), 0);
    g_fs_uid = 1000; g_dir_uid = 0; g_nfiles = 0;                   /* (left as root's by an older build) */
    EQ("dump as the user in root's folder", gpu_radeon_dump("/home/banana/radeon-report", msg, sizeof(msg)), -1);
    EQ("the message says whose it is", strstr(msg, "belongs to root") != NULL && strstr(msg, "doas rm -r") != NULL, 1);
    printf("    dump: %s\n", msg);
    g_fs_uid = -1; g_dir_uid = -1;
}

static const rcase_t RCASES[] = {
    { "Radeon HD 7450 (Caicos, DCE 5), CRTC 1", 0x677B, 2, 0xC00, 1, 1 },
    { "Radeon HD 7450, the framebuffer on no CRTC", 0x677B, 2, 0xC00, 1, 0 },
    { "Radeon RX 580 (Polaris 10, DCE 11.2), CRTC 3", 0x67DF, 5, 0x9800, 3, 1 },
};

static void run(const char* name, void (*fn)(const void*), const void* c, int* failed) {
    printf("%s\n", name);
    fflush(0);
    int pid = fork();
    if (pid == 0) { fn(c); exit(g_fail); }
    int st = 0;
    waitpid(pid, &st, 0);
    int ok = st == 0;
    printf("  %s\n", ok ? "ok" : "FAIL");
    if (!ok) (*failed)++;
}

int main(void) {
    make_img();
    /* (below 4 GiB, as the kernel's heap: the drivers hand its addresses to the hardware) */
    g_arena = mmap((void*)0x10000000, 64u << 20, 3, 0x22 | 0x100000, -1, 0);
    g_mm = mmap((void*)0x20000000, 16u << 20, 3, 0x22 | 0x100000, -1, 0);
    g_vram = mmap((void*)0x30000000, 32u << 20, 3, 0x22 | 0x100000, -1, 0);
    if ((long)g_arena == -1 || (long)g_mm == -1 || (long)g_vram == -1) { printf("mmap failed\n"); return 2; }
    int failed = 0;
    for (unsigned i = 0; i < sizeof(ICASES) / sizeof(ICASES[0]); i++) run(ICASES[i].name, (void (*)(const void*))intel_case, &ICASES[i], &failed);
    for (unsigned i = 0; i < sizeof(RCASES) / sizeof(RCASES[0]); i++) run(RCASES[i].name, (void (*)(const void*))radeon_case, &RCASES[i], &failed);
    printf("%s: %d failed\n", failed ? "FAIL" : "ok", failed);
    return failed ? 1 : 0;
}
