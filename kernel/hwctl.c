/* SPDX-License-Identifier: GPL-3.0-or-later */
/* /proc/hw (hwctl.h) */
#ifdef __x86_64__
#include "hwctl.h"
#include "app.h"
#include "ctl.h"
#include "kheap.h"
#include "kstring.h"
#include "latency.h"
#include "prof.h"
#include "smp.h"
#include "timer.h"
#include "usb.h"
#include "users.h"
#include "../drivers/driver.h"
#include "../drivers/gamepad.h"
#include "../drivers/laptop.h"
#include "../drivers/msi.h"
#include "../drivers/serial.h"
#include "../drivers/vmtools.h"
#include "../gpu/gpu.h"
#include "../gpu/gpu_i915.h"
#include "../usb/adbdev.h"

#define ANSWER 65536                            /* (prof's report) */

const char* const hwctl_files[] = { "ctl", "laptop", "usbc", "gamepads", "irqs", "drivers", "gpu", "gpu3d", "gpuload", "vmtools",
                                    "latency", "usb", "phones", NULL };

static ctl_t g_ctl;

static void linef(textbuf_t* tb, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
static void linef(textbuf_t* tb, const char* fmt, ...) {
    char b[400];
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    kvsnprintf(b, sizeof(b), fmt, ap);
    __builtin_va_end(ap);
    tb_line(tb, b);
}

/* ── what there is to see ── */

static void gamepads(textbuf_t* tb) {
    static const char* NAMES[17] = { "A", "B", "X", "Y", "LB", "RB", "Back", "Start", "LS", "RS",
                                     "Up", "Down", "Left", "Right", "Guide", "LT", "RT" };
    int any = 0;
    for (int i = 0; i < GP_MAX; i++) {
        gamepad_t g;
        if (!gamepad_get(i, &g)) continue;
        any = 1;
        linef(tb, "%d: %s", i, g.name);
        linef(tb, "   left %d,%d  right %d,%d  triggers %d %d", g.lx, g.ly, g.rx, g.ry, g.lt, g.rt);
        char b[120] = "";
        for (int k = 0; k < 17; k++) if (g.buttons & (1u << k)) { kstrlcat(b, " ", sizeof(b)); kstrlcat(b, NAMES[k], sizeof(b)); }
        linef(tb, "   buttons:%s", b[0] ? b : " none");
    }
    if (!any) tb_line(tb, "No game controller plugged in.");
}

static void irqs(textbuf_t* tb) {
    int n = msi_count();
    if (!n) tb_line(tb, "no MSI interrupts (the 8259's lines 0-15 go to core 0)");
    for (int s = 0; s < n; s++) {
        uint8_t bu, de, fu;
        int irq = MSI_IRQ_BASE + s;
        const char* nm = msi_info(irq, &bu, &de, &fu);
        linef(tb, "irq %d: %s (%02x:%02x.%x), %s, core %d", irq, nm ? nm : "?", bu, de, fu, msi_is_msix(irq) ? "MSI-X" : "MSI",
              irq_get_affinity(irq));
    }
}

static void gpu(textbuf_t* tb) {
    linef(tb, "experimental drivers %s - %s", gpu_experimental() ? "on" : "off", gpu_radeon_status());
}

static void gpu3d(textbuf_t* tb) {
    char b[400];
    tb_line(tb, gem_enabled() ? "on (GPU acceleration allowed; glinfo reports the actual renderer)"
                              : "off (OpenGL apps draw on the processor; gpu3d on to use the GPU again)");
    if (!i915_present()) { tb_line(tb, i915_why()); return; }
    i915_info(b, sizeof(b));
    tb_line(tb, b);
    gem_stats(b, sizeof(b));
    tb_line(tb, b);
}

void hwctl_text(const char* name, textbuf_t* tb) {
    if (!strcmp(name, "ctl")) ctl_answer(&g_ctl, tb);
    else if (!strcmp(name, "laptop")) laptop_print(tb);
    else if (!strcmp(name, "usbc")) usbc_print(tb);
    else if (!strcmp(name, "gamepads")) gamepads(tb);
    else if (!strcmp(name, "irqs")) irqs(tb);
    else if (!strcmp(name, "drivers")) drivers_print(tb);
    else if (!strcmp(name, "gpu")) gpu(tb);
    else if (!strcmp(name, "gpu3d")) gpu3d(tb);
    else if (!strcmp(name, "gpuload")) linef(tb, "%d %u", gpu_load(), (unsigned)(gpu_vram_used() >> 20));  /* (% since the last look, MB) */
    else if (!strcmp(name, "vmtools")) vmtools_print(tb);
    else if (!strcmp(name, "latency")) latency_print(tb);
    else if (!strcmp(name, "usb")) tb_line(tb, usb_status());
    else if (!strcmp(name, "phones")) adbdev_print(tb);
}

/* ── orders ── */

static int number(const char* s, int* v) {
    uint32_t u;
    int k = k_parse_u32(s, &u);
    if (k <= 0 || s[k] || u > 100000) return 0;
    *v = (int)u;
    return 1;
}
static int on_off(const char* s) { return !strcmp(s, "on") ? 1 : !strcmp(s, "off") ? 0 : -1; }

static textbuf_t* g_say;                        /* (one test or profile at a time) */
static int g_ok, g_n;

static void test_said(const char* name, int ok, const char* detail) {
    g_n++;
    g_ok += ok != 0;
    linef(g_say, "  %s  %s%s%s", ok ? "ok  " : "FAIL", name, detail && detail[0] ? ": " : "", detail ? detail : "");
    klog("gpu3d: %s %s\n", ok ? "ok" : "FAIL", name);       /* (the GPU may hang: the log has the last one) */
}
static void prof_said(void* ctx, const char* line) { tb_line((textbuf_t*)ctx, line); }

static int irq(textbuf_t* tb, const char* which, const char* core) {
    int cpu, n = -1, all = !strcmp(which, "all"), done = 0;
    if ((!all && !number(which, &n)) || !number(core, &cpu)) return -22;
    if (cpu >= cpu_count()) { linef(tb, "no core %d (0-%d)", cpu, cpu_count() - 1); return -22; }
    if (!all && n < MSI_IRQ_BASE) { tb_line(tb, "lines 0-15 come through the 8259: core 0 only"); return cpu ? -22 : 0; }
    for (int s = 0; s < msi_count(); s++)
        if ((all || MSI_IRQ_BASE + s == n) && irq_set_affinity(MSI_IRQ_BASE + s, cpu) == 0) done++;
    if (!done) tb_line(tb, all ? "no MSI interrupts" : "no such interrupt");
    return done ? 0 : -19;
}

static int gpu_order(textbuf_t* tb, int n, char** a) {
    char m[240] = "";
    int r = -22;
    if (n == 3 && !strcmp(a[1], "experimental") && on_off(a[2]) >= 0) {
        int on = on_off(a[2]);
        gpu_set_experimental(on);
        if (!on) return 0;
        r = gpu_radeon_try();
        tb_line(tb, r == 0 ? "the Radeon driver runs now" : gpu_radeon_status());
        return 0;
    }
    if (n < 3 || strcmp(a[1], "radeon")) return -22;
    if (!strcmp(a[2], "dump") && n == 4) r = gpu_radeon_dump(a[3], m, sizeof(m));
    else if (!strcmp(a[2], "3d") && n == 3) r = gpu_radeon_3d(m, sizeof(m));
    else if (!strcmp(a[2], "power") && (n == 4 || n == 5)) r = gpu_radeon_power(a[3], n == 5 ? a[4] : NULL, m, sizeof(m));
    if (m[0]) tb_line(tb, m);
    return r == -22 ? r : r ? -5 : 0;
}

static int give(textbuf_t* tb, int n, char** a) {
    const char* w = a[0];
    int v;
    if (!strcmp(w, "usbc-role") && n == 3 && number(a[1], &v) && (!strcmp(a[2], "source") || !strcmp(a[2], "sink")))
        return laptop_usbc_role((unsigned)v, !strcmp(a[2], "source")) < 0 ? -11 : 0;
    if (!strcmp(w, "irq") && n == 3) return irq(tb, a[1], a[2]);
    if (!strcmp(w, "irq-bh") && n == 2 && on_off(a[1]) >= 0) { msi_bh_enable(on_off(a[1])); return 0; }
    if (!strcmp(w, "driver-load") && (n == 2 || n == 3)) {                /* (its name: the file's, if not given) */
        const char* b = strrchr(a[1], '/');
        char name[32], err[96] = "";
        kstrlcpy(name, n == 3 ? a[2] : b ? b + 1 : a[1], sizeof(name));
        if (driver_load(a[1], name, err, sizeof(err)) == 0) return 0;
        tb_line(tb, err);
        return -5;
    }
    if (!strcmp(w, "gpu3d") && n == 2) {
        if (on_off(a[1]) >= 0) { gem_set_enabled(on_off(a[1])); return 0; }
        if (strcmp(a[1], "test")) return -22;
        if (g_say) return -16;
        g_say = tb;
        g_ok = g_n = 0;
        i915_tests(test_said);
        linef(tb, "%d of %d passed", g_ok, g_n);
        g_say = NULL;
        return 0;
    }
    if (!strcmp(w, "gpu")) return gpu_order(tb, n, a);
    if (!strcmp(w, "vmtools") && n == 2 && on_off(a[1]) >= 0) { vmtools_enable(on_off(a[1])); return 0; }
    if (!strcmp(w, "latency") && n == 2) {
        if (on_off(a[1]) >= 0) latency_set(on_off(a[1]));
        else if (!strcmp(a[1], "sample")) latency_report();
        else return -22;
        return 0;
    }
    if (!strcmp(w, "gpubench") && n == 1) { gpu_bench(tb); return 0; }
    if (!strcmp(w, "prof") && n == 2 && number(a[1], &v) && v >= 1 && v <= 60) return prof_run((uint32_t)v, prof_said, tb) ? -16 : 0;
    return -22;
}

int hwctl_write(const char* order) {
    static const char* const DESK[] = { "gpubench", "prof", "latency", "gpu3d test" };    /* (who sits here may) */
    char line[256], *a[6];
    int n = 0, may = 0;
    uint32_t uid = app_caller_uid();
    kstrlcpy(line, order, sizeof(line));
    for (char* p = line; *p;) {
        while (*p == ' ') *p++ = 0;
        if (!*p) break;
        if (n == 6) return -22;
        a[n++] = p;
        while (*p && *p != ' ') p++;
    }
    if (!n) return -22;
    for (unsigned i = 0; i < sizeof(DESK) / sizeof(DESK[0]); i++) may |= !strncmp(order, DESK[i], strlen(DESK[i]));
    if (uid != UID_ROOT && !(may && uid == session_uid())) return -13;
    char* t = (char*)kmalloc(ANSWER);
    if (!t) return -12;
    textbuf_t tb = { t, 0, ANSWER };
    t[0] = 0;
    int r = give(&tb, n, a);
    ctl_keep(&g_ctl, t);
    return r;
}
#endif
