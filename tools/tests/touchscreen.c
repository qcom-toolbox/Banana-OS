/* SPDX-License-Identifier: GPL-3.0-or-later */
/* tools/test_touchscreen.py: drivers/i2chid.c and touchscreen.c with a bus
 * that has a touchscreen and a touchpad on it, and what the pointer is told. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "../../drivers/i2chid.c"
#include "touchdesc.h"

static unsigned checks;
#define CHECK(x) do { checks++; if (!(x)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); show(); exit(1); } } while (0)

/* ── what the driver uses of the kernel ── */
static uint32_t g_now = 1000;
static int g_waits = 1;                 /* (the driver waits while it looks for devices) */
uint32_t timer_ms(void) { return g_now += (uint32_t)g_waits; }
int ksnprintf(char* o, size_t n, const char* f, ...) { va_list a; va_start(a, f); int r = vsnprintf(o, n, f, a); va_end(a); return r; }
static char g_log[8192];
void klog(const char* f, ...) { va_list a; va_start(a, f); size_t n = strlen(g_log); vsnprintf(g_log + n, sizeof(g_log) - n, f, a); va_end(a); }
void* kmalloc(size_t n) { return malloc(n); }
void kfree(void* p) { free(p); }
static _Alignas(8) uint8_t g_regs[4096];
volatile uint8_t* i2chid_test_regs(uint32_t base) { return base == 0xFEDC4000u ? g_regs : NULL; }
int mmio_map(uint64_t p, uint64_t n) { (void)n; return p == 0xFEDC4000u; }
int pci_scan(int (*f)(const pci_dev_t*, void*), void* c) { (void)f; (void)c; return 0; }
void pci_enable_from(const pci_dev_t* d, const char* who) { (void)d; (void)who; }
uintptr_t pci_bar(const pci_dev_t* d, int i, int* io) { (void)d; (void)i; *io = 0; return 0; }
uint16_t pci_read16(uint8_t b, uint8_t d, uint8_t f, uint8_t o) { (void)b; (void)d; (void)f; (void)o; return 0; }
uint32_t pci_read32(uint8_t b, uint8_t d, uint8_t f, uint8_t o) { (void)b; (void)d; (void)f; (void)o; return 0; }
void pci_write16(uint8_t b, uint8_t d, uint8_t f, uint8_t o, uint16_t v) { (void)b; (void)d; (void)f; (void)o; (void)v; }

/* the pointer: every event in a line of text */
static char g_ev[4096];
static void show(void) { fprintf(stderr, "events: %s\nlog:\n%s", g_ev, g_log); }
static void ev(const char* f, ...) { va_list a; va_start(a, f); size_t n = strlen(g_ev); vsnprintf(g_ev + n, sizeof(g_ev) - n, f, a); va_end(a); }
int mouse_source(void) { static int n; return ++n; }
void mouse_inject_abs_src(int s, int x, int y, int b) { (void)s; ev("%d,%d:%d ", (x * 100 + 32767) / 65535, (y * 100 + 32767) / 65535, b); }
/* the on-screen keyboard: shown or not, in the lower half */
static int g_keys, g_finger;
int osk_touch(int x, int y) { if (!g_keys || y < 30000) return 0; ev("key%d ", (x * 100 + 32767) / 65535); return ++g_finger; }
void osk_lift(int f) { ev("lift%d ", f); }
void mouse_inject_wheel(int z) { ev("w%d ", z); }
void mouse_inject_src(int s, int x, int y, int b) { (void)s; ev("rel%d,%d:%d ", x, y, b); }
static int g_frames, g_fingers;
void tp_frame(touchpad_t* t, int f, int x, int y, int b, int fl) { (void)t; (void)x; (void)y; (void)b; (void)fl; g_frames++; g_fingers = f; }
void tp_tick(touchpad_t* t) { (void)t; }

/* ── the ACPI tables: two devices and AMD's controller ── */
static uint8_t g_dsdt[512], g_fadt[148];
static uint32_t put(uint32_t n, const void* p, uint32_t len) { memcpy(g_dsdt + n, p, len); return n + len; }
static uint32_t bus_res(uint32_t n, uint8_t addr) {
    uint8_t r[] = { 0x8E, 0x19, 0, 1, 0, 1, 2, 0, 0, 1, 6, 0, 0x80, 0x1A, 6, 0, addr, 0, '\\', '_', 'S', 'B', '.', 'I', '2', 'C', 'A', 0 };
    return put(n, r, sizeof(r));
}
static void tables(void) {
    uint32_t n = 36;
    n = put(n, "\x08_HID\x0D" "AMDI0010", 15);
    uint8_t crs[] = { 0x22, 0x40, 0, 0x86, 9, 0, 1, 0x00, 0x40, 0xDC, 0xFE, 0x00, 0x10, 0, 0, 0x79, 0 };
    n = put(n, crs, sizeof(crs));
    n = put(n, "\x08_HID\x0D" "AMDI0010", 15);                  /* (a second one, which the memory below is not) */
    crs[8] = 0x50;
    n = put(n, crs, sizeof(crs));
    n = put(n, "_CID\x0D" "PNP0C50", 13);
    n = bus_res(n, 0x10);
    n = bus_res(n, 0x2C);
    n += 40;
    g_dsdt[4] = (uint8_t)n; g_dsdt[5] = (uint8_t)(n >> 8);
    g_fadt[4] = 116;
    g_fadt[40] = 1;
}
const void* acpi_find_table(const char* s) { return memcmp(s, "FACP", 4) ? NULL : g_fadt; }
const void* acpi_find_table_n(const char* s, int k) { (void)s; (void)k; return NULL; }
const void* acpi_table_at(uint64_t a, const char* s) { (void)s; return a == 1 ? g_dsdt : NULL; }

/* ── the devices ── */
typedef struct { const uint8_t* desc; int len; int mode, asked, silent; uint8_t q[16][512]; int qn, qi; } dev_t_;
static dev_t_ g_ts = { TOUCH, sizeof(TOUCH), -1, 0, 1, { { 0 } }, 0, 0 }, g_pad = { PAD, sizeof(PAD), -1, 0, 0, { { 0 } }, 0, 0 };
int i2chid_test_xfer(uint8_t addr, const uint8_t* w, int wl, uint8_t* r, int rl) {
    dev_t_* d = addr == 0x10 ? &g_ts : addr == 0x2C ? &g_pad : NULL;
    if (!d) return -1;
    if (rl) memset(r, 0, (size_t)rl);
    int reg = wl >= 2 ? w[0] | w[1] << 8 : 3;
    if (wl == 2 && reg == (d == &g_ts ? 1 : 0x20)) {
        uint8_t h[30] = { 30, 0, 0, 1, (uint8_t)d->len, (uint8_t)(d->len >> 8), 2, 0, 3, 0, 0, 2, 4, 0, 0, 0, 5, 0, 6, 0,
                          (uint8_t)(d == &g_ts ? 0x6A : 0xCB), (uint8_t)(d == &g_ts ? 5 : 6), 0x34, 0x12, 0, 1, 0, 0, 0, 0 };
        memcpy(r, h, 30);
    } else if (wl == 2 && reg == 2) memcpy(r, d->desc, (size_t)rl);
    else if (wl >= 4 && reg == 5 && w[3] == 2) {                    /* GET_REPORT, feature */
        CHECK((w[2] & 0x30) == 0x30);
        int id = (w[2] & 15) == 15 ? w[4] : w[2] & 15, k = (w[2] & 15) == 15 ? 5 : 4;
        CHECK(w[k] == 6 && w[k + 1] == 0 && wl == k + 2);
        r[0] = (uint8_t)rl; r[1] = (uint8_t)(rl >> 8); r[2] = (uint8_t)id;
        CHECK(rl == (id == 2 ? 4 : 259));
        d->asked |= id == 2 ? 1 : 2;
        if (d->asked == 3) d->silent = 0;
    } else if (wl >= 4 && reg == 5 && w[3] == 3) {                  /* SET_REPORT, feature: Input Mode */
        CHECK(w[2] == 0x33 && w[4] == 6 && w[6] == 4 && w[8] == 3);
        d->mode = w[9];
    } else if (wl == 0 && d->qi < d->qn && !d->silent) memcpy(r, d->q[d->qi++], (size_t)(rl < 512 ? rl : 512));
    return 0;
}

static void run(uint32_t ms) { for (uint32_t i = 0; i < ms; i += 8) { g_now += 8; i2chid_poll(); } }
/* sends report i of REPORTS (touchdesc.h), then lets a frame go by */
static void sends(dev_t_* d, int i) {
    d->qi = 0; d->qn = 1;
    int n = R_LEN[i];
    d->q[0][0] = (uint8_t)(n + 2); d->q[0][1] = 0;
    memcpy(d->q[0] + 2, REPORTS[i], (size_t)n);
    run(8);
}
static int said(const char* s) { int r = !strcmp(g_ev, s); if (!r) fprintf(stderr, "wanted: %s\n", s); else g_ev[0] = 0; return r; }

int main(void) {
    *(uint32_t*)(g_regs + IC_COMP_TYPE) = DW_COMP_TYPE;
    tables();
    i2chid_init();
    g_waits = 0;
    CHECK(g_namd == 2 && g_amd[0] == 0xFEDC4000u && g_amd[1] == 0xFEDC5000u && g_ndw == 1);
    CHECK(g_ndev == 2);                                             /* (the touchscreen does not hide the touchpad) */
    CHECK(g_ts.asked == 3 && g_ts.mode == 2 && g_pad.mode == 3);
    CHECK(strstr(g_log, "in touchscreen mode") && strstr(g_log, "in touchpad mode"));
    char d[80];
    CHECK(i2chid_describe(1, d, sizeof(d)) == 1 && !i2chid_describe(2, d, sizeof(d)) && i2chid_describe(0, d, sizeof(d)) == 2 && strstr(d, "Wacom touchscreen (I2C HID 056a:1234)"));
    g_ev[0] = 0;

    /* a tap: the pointer goes there, then a click, let go of after a moment */
    sends(&g_ts, R_DOWN);  CHECK(said("25,50:0 "));
    sends(&g_ts, R_UP);    CHECK(said("25,50:1 "));
    run(80);               CHECK(said("25,50:0 "));
    /* two quick taps: two clicks */
    sends(&g_ts, R_DOWN); sends(&g_ts, R_UP); sends(&g_ts, R_DOWN); sends(&g_ts, R_DOWN); sends(&g_ts, R_UP); run(80);
    CHECK(said("25,50:0 25,50:1 25,50:0 25,50:0 25,50:1 25,50:0 "));
    /* a finger that moves drags from where it began; one that trembles does not */
    sends(&g_ts, R_DOWN); sends(&g_ts, R_NEAR); CHECK(said("25,50:0 "));
    sends(&g_ts, R_FAR);   CHECK(said("25,50:1 "));
    run(8);                CHECK(said("50,25:1 "));
    sends(&g_ts, R_FAR_UP); CHECK(said("50,25:0 "));
    /* resting: right click, and nothing more when it lifts */
    sends(&g_ts, R_DOWN); run(560); CHECK(said("25,50:0 "));
    run(48);  CHECK(said("25,50:2 "));
    run(80);  CHECK(said("25,50:0 "));
    sends(&g_ts, R_FAR); sends(&g_ts, R_FAR_UP); CHECK(said(""));
    /* two fingers down the screen: the page comes along (wheel up), no click */
    sends(&g_ts, R_DOWN); sends(&g_ts, R_TWO); sends(&g_ts, R_TWO_DOWN); sends(&g_ts, R_NONE); run(80);
    CHECK(said("25,50:0 w-2 "));
    /* two fingers, a tap: right click */
    sends(&g_ts, R_DOWN); sends(&g_ts, R_TWO); sends(&g_ts, R_NONE); run(80);
    CHECK(said("25,50:0 25,50:2 25,50:0 "));
    /* one of two lifts (that was the right click), the other goes on: nothing until it is gone too */
    sends(&g_ts, R_TWO); sends(&g_ts, R_ONE_LEFT); run(80); CHECK(said("25,50:0 25,50:2 25,50:0 "));
    sends(&g_ts, R_FAR); sends(&g_ts, R_NONE); run(80); CHECK(said(""));
    /* a palm is nobody */
    sends(&g_ts, R_PALM); sends(&g_ts, R_NONE); run(80); CHECK(said(""));
    /* more fingers than a report has room for: two reports of one moment (hybrid mode) */
    sends(&g_ts, R_SEVEN_A);
    sends(&g_ts, R_SEVEN_B);
    int down = 0;
    for (int i = 0; i < g_ndev; i++) for (int k = 0; k < TSC_SLOTS; k++) down += g_dev[i]->is_ts && g_dev[i]->ts.slot[k].down;
    CHECK(down == 7);
    sends(&g_ts, R_NONE); run(80);
    /* a finger in the corners stays on the screen */
    g_ev[0] = 0;
    sends(&g_ts, R_CORNER); CHECK(said("100,100:0 ")); sends(&g_ts, R_NONE); run(80);
    /* a report cut short, or another one: ignored, no reading past it */
    g_ev[0] = 0;
    sends(&g_ts, R_CUT); sends(&g_ts, R_OTHER); CHECK(said(""));
    /* the touchpad beside it still has its fingers */
    g_frames = 0;
    sends(&g_pad, R_PAD); CHECK(g_frames == 1 && g_fingers == 1);
    /* fingers on the on-screen keyboard: its keys, at once, several, and nothing for the pointer */
    g_ev[0] = 0;
    g_keys = 1;
    sends(&g_ts, R_DOWN);  CHECK(said("key25 "));
    run(700);              CHECK(said(""));
    sends(&g_ts, R_UP);    CHECK(said("lift1 ")); run(80);
    sends(&g_ts, R_DOWN); sends(&g_ts, R_TWO); sends(&g_ts, R_ONE_LEFT); sends(&g_ts, R_NONE); run(80);
    CHECK(said("key25 key50 lift3 lift2 "));
    /* one that came from elsewhere stays what it was; one on a key does not hinder another's drag */
    sends(&g_ts, R_FAR); sends(&g_ts, R_DOWN); run(8); sends(&g_ts, R_UP); CHECK(said("50,25:0 50,25:1 25,50:1 25,50:0 "));
    sends(&g_ts, R_DOWN); tsc_gone(&g_dev[0]->ts); tsc_gone(&g_dev[1]->ts); CHECK(said("key25 lift4 ")); sends(&g_ts, R_NONE); run(80);
    /* any bytes at all: no crash, and buttons are not left down */
    srand(1);
    for (int i = 0; i < 20000; i++) {
        int n = rand() % 70;
        g_ts.qi = 0; g_ts.qn = 1;
        g_ts.q[0][0] = (uint8_t)(n + 2); g_ts.q[0][2] = 1;
        for (int k = 1; k < n; k++) g_ts.q[0][2 + k] = (uint8_t)rand();
        g_ev[0] = 0;
        run(8);
    }
    sends(&g_ts, R_NONE); run(16); g_keys = 0; g_ev[0] = 0; run(80); sends(&g_ts, R_NONE); CHECK(said(""));
    sends(&g_ts, R_DOWN); sends(&g_ts, R_UP); run(80); CHECK(said("25,50:0 25,50:1 25,50:0 "));
    printf("touchscreen: %u checks passed\n", checks);
    return 0;
}
