/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The Task Manager as an app (ring 3): it was kernel/taskmgr.c. It draws
 * with the desktop's own code (gui/gfx.c, kbnav.c, ctxmenu.c through
 * ../kport), reads what it shows from /proc/sysload, and acts through the
 * system's commands (taskctl, renice) - with the rights of the user who
 * runs it. */
#include <banana.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "kport.h"
#include "taskmgr.h"
#include "i18n.h"
#include "theme.h"
#include "gfx.h"
#include "kstring.h"
#include "winframe.h"
#include "ctxmenu.h"
#include "fb.h"
#include "font.h"
#include "kbnav.h"

uint32_t timer_ms(void);                      /* (../kport: the app's ticks_ms) */

/* ── what the kernel told (/proc/sysload, read once a second) ── */
#define TASK_MAX      512
#define TASK_NAME_MAX 32
#define APP_MAX       64
#define SENSOR_NONE   (-1000)
typedef enum { TASK_UNUSED = 0, TASK_RUNNING, TASK_READY, TASK_SLEEPING, TASK_AWAY } task_state_t;
typedef struct {
    uint32_t     pid;
    char         name[TASK_NAME_MAX];
    task_state_t state;
    char         st[12];                  /* its state as the kernel says it */
    uint32_t     cpu_pct, ticks_total;
    int          cpu, nice;
} task_info_t;
typedef struct { uint32_t total_kb, used_kb, cached_kb, free_kb, avail_kb, kernel_kb, files_kb, largest_kb, installed_kb; } meminfo_t;
typedef struct { uint32_t pages; uint64_t bytes; uint32_t disk_pages; } zswap_stats_t;
typedef struct { int id, pid, threads; uint32_t mem; char name[32]; } app_info_t;
typedef struct { int handle, minimized, focused; char title[48]; } gui_win_info_t;
typedef struct {
    uint32_t rx_bytes, tx_bytes, errors, rx_dropped;
    int      configured;
    char     ip[16], mac[18], ifname[16], model[64];
} netdev_t;
typedef struct { char name[64], driver[48]; uint64_t vram; } gpu_t;

static const char* line_of(const char* kind, int i) { return kport_find(kind, i); }
/* the rest of a line after n space-separated fields */
static const char* after_fields(const char* s, int n) {
    while (n-- > 0 && s) { s = strchr(s, ' '); if (s) s++; }
    return s ? s : "";
}
static int cpu_count(void) { int n = 1; const char* l = line_of("cores", 0); if (l) sscanf(l, "%d", &n); return n < 1 ? 1 : n; }
static int smp_phys_cores(void) { int n = 0, p = 0; const char* l = line_of("cores", 0); if (l) sscanf(l, "%d %d", &n, &p); return p; }
static uint32_t task_core_pct(int c) {
    for (int i = 0; ; i++) {
        const char* l = line_of("core", i);
        if (!l) return 0;
        int k; unsigned pct;
        if (sscanf(l, "%d %u", &k, &pct) == 2 && k == c) return pct;
    }
}
static void meminfo_get(meminfo_t* m) {
    memset(m, 0, sizeof(*m));
    const char* l = line_of("mem", 0);
    if (l) sscanf(l, "%u %u %u %u %u %u %u %u %u", &m->total_kb, &m->used_kb, &m->cached_kb, &m->free_kb, &m->avail_kb,
                  &m->kernel_kb, &m->files_kb, &m->largest_kb, &m->installed_kb);
}
static uint64_t g_swap_bytes;
static void zswap_stats(zswap_stats_t* z) {
    memset(z, 0, sizeof(*z));
    unsigned long long b = 0, sw = 0;
    const char* l = line_of("zswap", 0);
    if (l) sscanf(l, "%u %llu %u %llu", &z->pages, &b, &z->disk_pages, &sw);
    z->bytes = b;
    g_swap_bytes = sw;
}
static uint64_t zswap_disk_bytes(void) { return g_swap_bytes; }
static void disk_io_stats(uint64_t* rd, uint64_t* wr, uint64_t* busy) {
    unsigned long long a = 0, b = 0, c = 0;
    const char* l = line_of("disk", 0);
    if (l) sscanf(l, "%llu %llu %llu", &a, &b, &c);
    if (rd) *rd = a;
    if (wr) *wr = b;
    if (busy) *busy = c;
}
static netdev_t g_nd;
static netdev_t* net_dev(void) {
    const char* l = line_of("net", 0);
    if (!l) return NULL;
    memset(&g_nd, 0, sizeof(g_nd));
    if (sscanf(l, "%u %u %u %u %d %15s %17s %15s", &g_nd.rx_bytes, &g_nd.tx_bytes, &g_nd.errors, &g_nd.rx_dropped,
               &g_nd.configured, g_nd.ip, g_nd.mac, g_nd.ifname) != 8) return NULL;
    kstrlcpy(g_nd.model, after_fields(l, 8), sizeof(g_nd.model));
    return &g_nd;
}
static gpu_t g_gpu;
static int g_gpu_load = -1;
static uint64_t g_vram_used;
static gpu_t* gpu_active(void) {
    const char* l = line_of("gpu", 0);
    if (!l) return NULL;
    unsigned long long vu = 0, v = 0;
    sscanf(l, "%d %llu %llu", &g_gpu_load, &vu, &v);
    g_vram_used = vu;
    g_gpu.vram = v;
    const char* n = after_fields(l, 3);
    const char* bar = strchr(n, '|');
    size_t nl = bar ? (size_t)(bar - n) : strlen(n);
    if (nl >= sizeof(g_gpu.name)) nl = sizeof(g_gpu.name) - 1;
    memcpy(g_gpu.name, n, nl); g_gpu.name[nl] = 0;
    kstrlcpy(g_gpu.driver, bar ? bar + 1 : "", sizeof(g_gpu.driver));
    if (!strcmp(g_gpu.driver, "-")) return NULL;           /* (no driver: the firmware's framebuffer) */
    return &g_gpu;
}
static int gpu_load(void) { gpu_active(); return g_gpu_load; }
static uint64_t gpu_vram_used(void) { gpu_active(); return g_vram_used; }
/* the screen (fb_info() is the window here) */
typedef struct { uint32_t width, height, bpp, pitch; } scr_info_t;
static const scr_info_t* scr_info(void) {
    static scr_info_t s;
    const char* l = line_of("fb", 0);
    return l && sscanf(l, "%u %u %u %u", &s.width, &s.height, &s.bpp, &s.pitch) == 4 ? &s : NULL;
}
static const char* audio_device_name(void) { const char* l = line_of("sound", 0); return l ? l : _("none"); }
static int sensors_cpu_temp(void) { int t; const char* l = line_of("temp", 0); return l && sscanf(l, "%d", &t) == 1 ? t : SENSOR_NONE; }
static const char* cpu_brand(void) { const char* l = line_of("brand", 0); return l && strcmp(l, "-") ? l : "Processor"; }
static uint32_t uptime_ms(void) { unsigned u = 0; const char* l = line_of("up", 0); if (l) sscanf(l, "%u", &u); return u; }
static int app_snapshot(app_info_t* a, int max) {
    int n = 0;
    for (const char* l; n < max && (l = line_of("app", n)); n++) {
        memset(&a[n], 0, sizeof(a[n]));
        sscanf(l, "%d %d %d %u", &a[n].id, &a[n].pid, &a[n].threads, &a[n].mem);
        kstrlcpy(a[n].name, after_fields(l, 4), sizeof(a[n].name));
    }
    return n;
}
static int app_count(void) { int n = 0; while (line_of("app", n)) n++; return n; }
static int gui_windows(gui_win_info_t* w, int max) {
    int n = 0;
    for (const char* l; n < max && (l = line_of("win", n)); n++) {
        memset(&w[n], 0, sizeof(w[n]));
        sscanf(l, "%d %d %d", &w[n].handle, &w[n].minimized, &w[n].focused);
        kstrlcpy(w[n].title, after_fields(l, 3), sizeof(w[n].title));
    }
    return n;
}
static int task_count(void) { int n = 0; while (line_of("task", n)) n++; return n; }
static void task_snapshot(task_info_t* t, int max) {
    for (int i = 0; i < max; i++) {
        const char* l = line_of("task", i);
        memset(&t[i], 0, sizeof(t[i]));
        if (!l) continue;
        sscanf(l, "%u %11s %d %d %u %u", &t[i].pid, t[i].st, &t[i].cpu, &t[i].nice, &t[i].cpu_pct, &t[i].ticks_total);
        kstrlcpy(t[i].name, after_fields(l, 6), sizeof(t[i].name));
        t[i].state = !strcmp(t[i].st, "running") ? TASK_RUNNING : !strcmp(t[i].st, "ready") ? TASK_READY :
                     !strcmp(t[i].st, "core") ? TASK_AWAY : TASK_SLEEPING;
    }
}
static const char* task_state_str(task_state_t s) {
    return s == TASK_RUNNING ? _("running") : s == TASK_READY ? _("ready") : s == TASK_SLEEPING ? _("sleep") : _("running");
}
/* what it does: the system's commands, as the user who runs it */
static int app_kill(int id) { return kport_cmd("taskctl end %d", id); }
static void gui_window_close(int h) { kport_cmd("taskctl close %d", h); }
static void gui_window_activate(int h) { kport_cmd("taskctl activate %d", h); }
static int task_set_nice(int pid, int nice) { return kport_cmd("renice %d %d", nice, pid) == 0 ? 0 : -1; }

/*
 * Task Manager, Banana OS's own: three views behind one switch -
 *   Overview   a live card a device (CPU, memory, disk, network, GPU) and
 *              the chosen one's big graph and details (the CPU: each core);
 *   Processes  the apps (windows, running programs) and the system's tasks,
 *              their CPU and memory; Switch to, End task;
 *   Tasks      every kernel task for power users: PID, state, core, CPU,
 *              CPU time, priority (right-click to change it).
 * The lists sort by a click on a column's name and filter as you type.
 * Sampled once a second while the window is open.
 */

#define TITLE_H  20
#define HIST     60
#define MAX_ROWS 96
#define MAX_CORE 16

enum { P_OVERVIEW = 0, P_PROCS, P_TASKS, P_COUNT };
enum { D_CPU = 0, D_MEM, D_DISK, D_NET, D_GPU, D_COUNT };

/* a row of Processes: a window, a running app, a kernel task, or a group's heading */
enum { R_WINDOW, R_APP, R_TASK, R_GROUP };
typedef struct {
    int kind, handle, pid;
    char text[48];
    char status[20];
    int cpu;                  /* % (-1: not known) */
    uint32_t mem;             /* bytes (0: not known) */
} row_t;

static int        g_open;
static win_geom_t g_win = { .x = 20, .y = 20, .w = 760, .h = 520, .min_w = 600, .min_h = 400 };
static int        g_page, g_dev;
static int        g_sel = -1, g_scroll;
static int        g_cores_view;          /* Overview > CPU: a graph per logical processor */
static uint32_t   g_gen, g_sample_ms;
static char       g_status[200];
static kbnav_t    g_nav;

/* the history, one sample a second */
static uint8_t  g_cpu_hist[HIST], g_mem_hist[HIST], g_disk_hist[HIST], g_gpu_hist[HIST];
static int      g_gpu_measured;                       /* the driver tells its load (gpu_load) */
static uint32_t g_net_hist[HIST];                     /* bytes a second, in + out */
static uint8_t  g_core_hist[MAX_CORE][HIST];
static int      g_hist_n;
static uint32_t g_rd_rate, g_wr_rate, g_rx_rate, g_tx_rate;   /* bytes a second, the last second */
static uint64_t g_last_rd, g_last_wr, g_last_busy;
static uint32_t g_last_rx, g_last_tx, g_last_ms;

static row_t    g_rows[MAX_ROWS];
static int      g_nrows, g_napps, g_nbg;
static int      g_menu_row = -1, g_menu_pid = -1;

static task_info_t g_tasks[TASK_MAX];
static int         g_ntasks;

static int inside(int mx, int my, int x, int y, int w, int h) {
    return mx >= x && mx < x + w && my >= y && my < y + h;
}

/* (KiB: more than 4 GiB fits) */
static void human_kb(uint32_t kb, char* out, int cap) {
    if (kb >= (1u << 20)) ksnprintf(out, (size_t)cap, "%u.%u %s", kb >> 20, ((kb >> 10) & 1023) * 10 / 1024, _("GB"));
    else if (kb >= 1024) ksnprintf(out, (size_t)cap, "%u.%u %s", kb >> 10, (kb & 1023) * 10 / 1024, _("MB"));
    else ksnprintf(out, (size_t)cap, "%u %s", kb, _("KB"));
}

static void human_bytes64(uint64_t b, char* out, int cap) {
    if (b >= (1ull << 30)) ksnprintf(out, (size_t)cap, "%u.%u %s", (uint32_t)(b >> 30), (uint32_t)((b >> 20) & 1023) * 10 / 1024, _("GB"));
    else if (b >= (1ull << 20)) ksnprintf(out, (size_t)cap, "%u.%u %s", (uint32_t)(b >> 20), (uint32_t)((b >> 10) & 1023) * 10 / 1024, _("MB"));
    else ksnprintf(out, (size_t)cap, "%u %s", (uint32_t)(b >> 10), _("KB"));
}

/* a rate: "1.5 MB/s" */
static void rate(uint32_t bps, char* out, int cap) {
    if (bps >= (1u << 20)) ksnprintf(out, (size_t)cap, "%u.%u %s/s", bps >> 20, ((bps >> 10) & 1023) * 10 / 1024, _("MB"));
    else ksnprintf(out, (size_t)cap, "%u %s/s", bps >> 10, _("KB"));
}

/* network: "120 Kbps" (bits, as Windows) */
static void bits(uint32_t bps, char* out, int cap) {
    uint32_t kb = bps / 125;                          /* bytes/s -> kilobits/s */
    if (kb >= 10000) ksnprintf(out, (size_t)cap, "%u Mbps", kb / 1000);
    else if (kb >= 1000) ksnprintf(out, (size_t)cap, "%u.%u Mbps", kb / 1000, kb % 1000 / 100);
    else ksnprintf(out, (size_t)cap, "%u Kbps", kb);
}

/* ── the numbers ── */
static void snap_tasks(void) {
    g_ntasks = task_count();
    if (g_ntasks > TASK_MAX) g_ntasks = TASK_MAX;
    task_snapshot(g_tasks, g_ntasks);
}

static uint32_t cpu_now(void) {
    int cores = cpu_count() < 1 ? 1 : cpu_count();
    uint32_t sum = 0;
    for (int c = 0; c < cores && c < MAX_CORE; c++) sum += task_core_pct(c);
    return sum / (uint32_t)(cores < MAX_CORE ? cores : MAX_CORE);
}

static uint32_t mem_pct(void) {
    meminfo_t m;
    meminfo_get(&m);
    /* (saved file data kept in RAM is a cache, given back when needed: not "in use") */
    return m.total_kb ? (uint32_t)((uint64_t)(m.used_kb - m.cached_kb) * 100 / m.total_kb) : 0;
}


static void push(uint8_t* h, uint32_t v) {
    if (g_hist_n == HIST) memmove(h, h + 1, HIST - 1);
    h[g_hist_n == HIST ? HIST - 1 : g_hist_n] = (uint8_t)(v > 100 ? 100 : v);
}

static void sample(void) {
    uint32_t now = timer_ms(), dt = g_last_ms ? now - g_last_ms : 0;
    uint64_t rd, wr, busy;
    disk_io_stats(&rd, &wr, &busy);
    netdev_t* nd = net_dev();
    uint32_t rx = nd ? nd->rx_bytes : 0, tx = nd ? nd->tx_bytes : 0;
    uint32_t disk = 0;
    if (dt) {
        g_rd_rate = (uint32_t)((rd - g_last_rd) * 1000u / dt);
        g_wr_rate = (uint32_t)((wr - g_last_wr) * 1000u / dt);
        uint64_t b = (busy - g_last_busy) / 10000u;          /* (ns -> hundredths of a ms: % of dt ms) */
        disk = (uint32_t)(b / dt);
        g_rx_rate = (uint32_t)((uint64_t)(rx - g_last_rx) * 1000u / dt);
        g_tx_rate = (uint32_t)((uint64_t)(tx - g_last_tx) * 1000u / dt);
    }
    g_last_rd = rd; g_last_wr = wr; g_last_busy = busy; g_last_rx = rx; g_last_tx = tx; g_last_ms = now;

    push(g_cpu_hist, cpu_now());
    push(g_mem_hist, mem_pct());
    push(g_disk_hist, disk);
    int gl = gpu_load();
    g_gpu_measured = gl >= 0;
    push(g_gpu_hist, gl > 0 ? (uint32_t)gl : 0);
    for (int c = 0; c < MAX_CORE; c++) push(g_core_hist[c], c < cpu_count() ? task_core_pct(c) : 0);
    if (g_hist_n == HIST) memmove(g_net_hist, g_net_hist + 1, (HIST - 1) * sizeof(uint32_t));
    g_net_hist[g_hist_n == HIST ? HIST - 1 : g_hist_n] = g_rx_rate + g_tx_rate;
    if (g_hist_n < HIST) g_hist_n++;
}

static int last(const uint8_t* h) { return g_hist_n ? h[g_hist_n - 1] : 0; }

/* the Processes page's rows: apps (windows, then programs), then the kernel's tasks */
static int task_cpu_of(int pid) {
    for (int i = 0; i < g_ntasks; i++) if (g_tasks[i].state != TASK_UNUSED && (int)g_tasks[i].pid == pid) return (int)g_tasks[i].cpu_pct;
    return -1;
}

static void build_rows(void) {
    snap_tasks();
    static gui_win_info_t w[64];
    int nw = gui_windows(w, 64);
    static app_info_t a[APP_MAX];
    int na = app_snapshot(a, APP_MAX);
    g_nrows = 0;
    g_napps = nw + na;
    row_t* r = &g_rows[g_nrows++];
    memset(r, 0, sizeof(*r));
    r->kind = R_GROUP;
    ksnprintf(r->text, sizeof(r->text), "%s (%d)", _("Apps"), g_napps);
    for (int i = 0; i < nw && g_nrows < MAX_ROWS; i++) {
        r = &g_rows[g_nrows++];
        memset(r, 0, sizeof(*r));
        r->kind = R_WINDOW;
        r->handle = w[i].handle;
        r->cpu = -1;
        kstrlcpy(r->text, w[i].title, sizeof(r->text));
        kstrlcpy(r->status, w[i].minimized ? _("Minimized") : w[i].focused ? _("Active") : "", sizeof(r->status));
    }
    for (int i = 0; i < na && g_nrows < MAX_ROWS; i++) {
        r = &g_rows[g_nrows++];
        memset(r, 0, sizeof(*r));
        r->kind = R_APP;
        r->handle = a[i].id;
        r->pid = a[i].pid;
        r->cpu = task_cpu_of(a[i].pid);
        r->mem = a[i].mem;
        ksnprintf(r->text, sizeof(r->text), "%s", a[i].name);
        ksnprintf(r->status, sizeof(r->status), "%d thread%s", a[i].threads, a[i].threads == 1 ? "" : "s");
    }
    int gi = g_nrows;
    if (g_nrows < MAX_ROWS) { r = &g_rows[g_nrows++]; memset(r, 0, sizeof(*r)); r->kind = R_GROUP; }
    g_nbg = 0;
    for (int i = 0; i < g_ntasks && g_nrows < MAX_ROWS; i++) {
        if (g_tasks[i].state == TASK_UNUSED) continue;
        r = &g_rows[g_nrows++];
        memset(r, 0, sizeof(*r));
        r->kind = R_TASK;
        r->pid = (int)g_tasks[i].pid;
        r->cpu = (int)g_tasks[i].cpu_pct;
        kstrlcpy(r->text, g_tasks[i].name, sizeof(r->text));
        kstrlcpy(r->status, task_state_str(g_tasks[i].state), sizeof(r->status));
        g_nbg++;
    }
    if (gi < g_nrows) ksnprintf(g_rows[gi].text, sizeof(g_rows[gi].text), "%s (%d)", _("Background processes"), g_nbg);
    if (g_sel >= g_nrows) g_sel = -1;
}

static void end_task(int row) {
    if (row < 0 || row >= g_nrows) return;
    row_t* r = &g_rows[row];
    if (r->kind == R_APP) app_kill(r->handle);
    else if (r->kind == R_WINDOW) gui_window_close(r->handle);
    else return;
    ksnprintf(g_status, sizeof(g_status), _("Ended %s"), r->text);
    g_gen++;
}

static void switch_to(int row) {
    if (row < 0 || row >= g_nrows || g_rows[row].kind != R_WINDOW) return;
    gui_window_activate(g_rows[row].handle);
}

/* the processor's caches (cpuid leaf 4, Intel; 0x80000005/6, AMD): KiB, 0 unknown */
static void cpuid(uint32_t leaf, uint32_t sub, uint32_t* a, uint32_t* b, uint32_t* c, uint32_t* d) {
    __asm__ volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d) : "a"(leaf), "c"(sub));
}

static void caches(uint32_t* l1, uint32_t* l2, uint32_t* l3) {
    uint32_t a, b, c, d;
    *l1 = *l2 = *l3 = 0;
    cpuid(0, 0, &a, &b, &c, &d);
    uint32_t maxl = a;
    if (b == 0x756E6547 && maxl >= 4) {                 /* "Genu"ineIntel */
        for (uint32_t i = 0; i < 8; i++) {
            cpuid(4, i, &a, &b, &c, &d);
            uint32_t type = a & 31, level = (a >> 5) & 7;
            if (!type) break;
            uint32_t size = ((b >> 22) + 1) * (((b >> 12) & 1023) + 1) * ((b & 4095) + 1) * (c + 1) / 1024;
            if (level == 1) *l1 += size;
            else if (level == 2) *l2 = size;
            else if (level == 3) *l3 = size;
        }
        return;
    }
    cpuid(0x80000000u, 0, &a, &b, &c, &d);
    if (a >= 0x80000006u) {
        cpuid(0x80000005u, 0, &a, &b, &c, &d);
        *l1 = (c >> 24) + (d >> 24);
        cpuid(0x80000006u, 0, &a, &b, &c, &d);
        *l2 = c >> 16;
        *l3 = (d >> 18) * 512;
    }
}

static int in_vm(void) {
    uint32_t a, b, c, d;
    cpuid(1, 0, &a, &b, &c, &d);
    return (c >> 31) & 1;
}

/* ── public ───────────────────────────────────────────────────────── */

void taskmgr_open(void) {
    g_open = 1;
    g_status[0] = 0;
    if (!g_hist_n) sample();
    build_rows();
    g_gen++;
}

/* the window's client area is w x h: the layout keeps its old origin (the
 * kernel's window drew its own TITLE_H title bar; the desktop does now) */
void taskmgr_resize(int w, int h) {
    g_win.x = 0;
    g_win.y = -TITLE_H;
    g_win.w = w;
    g_win.h = h + TITLE_H;
    g_gen++;
}

/* `taskmgr cores` / `taskmgr gpu`: Performance, at that graph */
void taskmgr_show_perf(int what) {
    g_page = P_OVERVIEW;
    g_dev = what == 2 ? D_GPU : D_CPU;
    g_cores_view = what == 1;
    g_gen++;
}

void taskmgr_close(void) {
    g_open = 0;
    g_win.dragging = g_win.resizing = 0;
    g_gen++;
}

int taskmgr_is_open(void) { return g_open; }
int taskmgr_contains(int mx, int my) { return g_open && inside(mx, my, g_win.x, g_win.y, g_win.w, g_win.h); }

uint32_t taskmgr_signature(void) {
    if (!g_open) return 0;
    if (timer_ms() - g_sample_ms >= 1000) {        /* live: once a second */
        g_sample_ms = timer_ms();
        sample();
        build_rows();
        g_gen++;
    }
    return g_gen * 2654435761u ^ (uint32_t)((uint32_t)g_win.x << 16 | g_win.y) ^ (uint32_t)(g_win.w << 20 | g_win.h << 4);
}


/* ── the window ───────────────────────────────────────────────────────
 * A bar under the title: the three views in a segmented switch, and (in
 * the lists) a filter. Overview: a card a device - its number, a line about
 * it, a sparkline - and under them the chosen one's big graph and details.
 * Processes: apps and system tasks, with a bar for their CPU and their
 * memory; Switch to / End task. Tasks: the kernel's tasks for power users -
 * PID, state, core, CPU, CPU time, priority (right-click to change it).
 * Lists sort by a click on a column's name; typing filters them. */

#define C_BG     TC(0x1D232C)
#define C_CARD   TC(0x232A35)
#define C_CARD2  TC(0x29313E)
#define C_LINE   TC(0x2E3541)
#define C_TEXT   TC(0xE8EEF6)
#define C_DIM    TC(0x9AA6B6)
#define C_FAINT  TC(0x6E7A8C)
#define C_ACCENT TC(0x3A7BD5)
#define C_SELROW TC(0x283142)
#define C_DANGER 0x00D9443Au

#define BAR_Y    (TITLE_H + 8)       /* the view switch, from the window's top */
#define BAR_H    28
#define BODY_Y   (BAR_Y + BAR_H + 12)
#define ACT_H    44                  /* the lists' action bar, at the bottom */
#define ROW_H    26
#define CARD_H   96

static const char* const VIEW_NAMES[P_COUNT] = { N_("Overview"), N_("Processes"), N_("Tasks") };
static const char* const DEV_NAMES[D_COUNT] = { "CPU", N_("Memory"), N_("Disk"), N_("Network"), "GPU" };
static uint32_t dev_color(int d) {
    switch (d) {
    case D_CPU:  return TC(0x4C8DF6);
    case D_MEM:  return 0x00B57BF0u;
    case D_DISK: return 0x0045B87Au;
    case D_NET:  return 0x00E8A23Au;
    default:     return 0x00E0679Bu;
    }
}

/* ── text: the interface font, drawn straight on what is under it ── */
static void clip_rect(int* x0, int* y0, int* x1, int* y1) {
    int stride, w, h;
    fb_target(&stride, &w, &h);
    *x0 = g_win.x + 1; *y0 = g_win.y + 1;
    *x1 = g_win.x + g_win.w - 1; *y1 = g_win.y + g_win.h - 1;
    if (*x1 > w) *x1 = w;
    if (*y1 > h) *y1 = h;
}
static void txt_face(int x, int y, const char* s, uint32_t c, int face, int px) {
    int stride, w, h;
    uint32_t* t = fb_target(&stride, &w, &h);
    if (!t || !s || !*s) return;
    int x0, y0, x1, y1, a, d;
    clip_rect(&x0, &y0, &x1, &y1);
    font_metrics(face, px, &a, &d, NULL);
    font_draw(t, stride, x0, y0, x1, y1, face, px, x, y + a, s, (uint32_t)strlen(s), c, 0);
}
static int txt_w_face(const char* s, int face, int px) { return font_text_width(face, px, s, (uint32_t)strlen(s)); }
#define UI_PX 13
static void txt(int x, int y, const char* s, uint32_t c) { txt_face(x, y, s, c, FONT_SANS, UI_PX); }
static int  txt_w(const char* s) { return txt_w_face(s, FONT_SANS, UI_PX); }
static void txt_bold(int x, int y, const char* s, uint32_t c, int px) { txt_face(x, y, s, c, FONT_SANS_BOLD, px); }
/* cut to w pixels with ".." */
static void txt_clip(int x, int y, const char* s, int w, uint32_t c) {
    if (w <= 0) return;
    if (txt_w(s) <= w) { txt(x, y, s, c); return; }
    char b[96];
    int n = (int)strlen(s);
    if (n > (int)sizeof(b) - 3) n = (int)sizeof(b) - 3;
    memcpy(b, s, (uint32_t)n);
    while (n > 0) { b[n] = '.'; b[n + 1] = '.'; b[n + 2] = 0; if (txt_w(b) <= w) break; n--; }
    txt(x, y, b, c);
}
static void txt_right(int r, int y, const char* s, uint32_t c) { txt(r - txt_w(s), y, s, c); }

static void pill_button(int x, int y, int w, const char* label, int enabled, uint32_t base) {
    kbnav_add(&g_nav, x, y, w, 28);
    uint32_t bg = enabled ? base : C_CARD;
    gfx_round_rect(x, y, w, 28, 7, bg);
    txt(x + (w - txt_w(label)) / 2, y + 7, label, enabled ? 0x00FFFFFFu : C_FAINT);
}

/* ── graphs: a soft area under a smooth line ── */
static uint32_t hist_at(const uint8_t* h8, const uint32_t* h32, int k) { return h8 ? h8[k] : h32[k]; }
static void area_graph(int x, int y, int w, int h, const uint8_t* h8, const uint32_t* h32, uint32_t max, uint32_t color, int grid) {
    if (grid) for (int g = 1; g < 4; g++) gfx_fill_rect(x, y + h * g / 4, w, 1, C_LINE);
    if (!g_hist_n || !max || w < 4) return;
    int start = HIST - g_hist_n, px_prev = -1, py_prev = 0;
    for (int px = 0; px < w; px++) {
        int pos = px * (HIST - 1) * 16 / (w - 1);              /* 1/16ths of a sample; the newest at the right */
        int i = pos / 16, fr = pos % 16;
        if (i < start) continue;
        int k = i - start;
        uint32_t v0 = hist_at(h8, h32, k), v1 = k + 1 < g_hist_n ? hist_at(h8, h32, k + 1) : v0;
        uint32_t v = (v0 * (uint32_t)(16 - fr) + v1 * (uint32_t)fr) / 16;
        if (v > max) v = max;
        int vh16 = (int)((uint64_t)v * (uint32_t)(h - 2) * 16 / max);   /* in 1/16 pixel */
        int top16 = (y + h - 1) * 16 - vh16;
        int top = top16 >> 4;
        /* the area: stronger near the line, fading to the bottom */
        for (int yy = top + 1; yy < y + h; yy++) {
            int a = 70 - (yy - top) * 60 / (h > 1 ? h : 1);
            if (a < 12) a = 12;
            gfx_blend_px(x + px, yy, color, a);
        }
        if (px_prev >= 0) {
            gfx_line_aa16(px_prev * 16 + 8, py_prev, (x + px) * 16 + 8, top16, color);
            gfx_line_aa16(px_prev * 16 + 8, py_prev - 10, (x + px) * 16 + 8, top16 - 10, color);
        }
        px_prev = x + px; py_prev = top16;
    }
}

static uint32_t net_max(void) {
    uint32_t m = 12500;                                    /* at least 100 Kbps across */
    for (int i = 0; i < g_hist_n; i++) if (g_net_hist[i] > m) m = g_net_hist[i];
    return m + m / 5;
}

static void dev_graph(int d, int x, int y, int w, int h, int grid) {
    uint32_t c = dev_color(d);
    if (d == D_NET) area_graph(x, y, w, h, NULL, g_net_hist, net_max(), c, grid);
    else if (d == D_GPU) { if (g_gpu_measured) area_graph(x, y, w, h, g_gpu_hist, NULL, 100, c, grid); }
    else area_graph(x, y, w, h, d == D_CPU ? g_cpu_hist : d == D_MEM ? g_mem_hist : g_disk_hist, NULL, 100, c, grid);
}

/* the card's big number and the line under it */
static void dev_value(int d, char* big, int bcap, char* sub, int scap) {
    meminfo_t m;
    char a[24], b[24];
    sub[0] = 0;
    switch (d) {
    case D_CPU: {
        int cores = cpu_count() < 1 ? 1 : cpu_count();
        ksnprintf(big, (size_t)bcap, "%d%%", last(g_cpu_hist));
        ksnprintf(sub, (size_t)scap, tr_n(cores, "%d core", "%d cores"), cores);
        break; }
    case D_MEM:
        meminfo_get(&m);
        ksnprintf(big, (size_t)bcap, "%d%%", last(g_mem_hist));
        human_kb(m.used_kb - m.cached_kb, a, sizeof(a));
        human_kb(m.total_kb, b, sizeof(b));
        ksnprintf(sub, (size_t)scap, "%s / %s", a, b);
        break;
    case D_DISK:
        ksnprintf(big, (size_t)bcap, "%d%%", last(g_disk_hist));
        rate(g_rd_rate + g_wr_rate, sub, scap);
        break;
    case D_NET:
        if (!net_dev()) { kstrlcpy(big, "-", (size_t)bcap); kstrlcpy(sub, _("No adapter"), (size_t)scap); break; }
        bits(g_tx_rate + g_rx_rate, big, bcap);
        kstrlcpy(sub, net_dev()->ifname, (size_t)scap);
        break;
    default: {
        gpu_t* g = gpu_active();
        if (g_gpu_measured) ksnprintf(big, (size_t)bcap, "%d%%", last(g_gpu_hist));
        else kstrlcpy(big, "-", (size_t)bcap);
        kstrlcpy(sub, g ? g->driver : "framebuffer", (size_t)scap);
    }
    }
}

/* the chosen device's details: label / value pairs */
#define KV_MAX 16
static char g_kk[KV_MAX][40], g_kv[KV_MAX][48];
static int  g_nkv;
static void kv(const char* k, const char* v) {
    if (g_nkv >= KV_MAX) return;
    kstrlcpy(g_kk[g_nkv], k, sizeof(g_kk[0]));
    kstrlcpy(g_kv[g_nkv], v, sizeof(g_kv[0]));
    g_nkv++;
}
static void dev_details(int d, char* title_sub, int cap) {
    char a[32], b[32], line[64];
    meminfo_t m;
    meminfo_get(&m);
    g_nkv = 0;
    title_sub[0] = 0;
    uint32_t up = uptime_ms() / 1000;
    if (d == D_CPU) {
        int cores = cpu_count() < 1 ? 1 : cpu_count(), threads = 0;
        kstrlcpy(title_sub, cpu_brand(), (size_t)cap);
        snap_tasks();
        for (int i = 0; i < g_ntasks; i++) if (g_tasks[i].state != TASK_UNUSED) threads++;
        ksnprintf(a, sizeof(a), "%d%%", last(g_cpu_hist)); kv(_("Utilization"), a);
        ksnprintf(a, sizeof(a), "%d", smp_phys_cores() > 0 ? smp_phys_cores() : cores); kv(_("Cores"), a);
        ksnprintf(a, sizeof(a), "%d", cores); kv(_("Logical processors"), a);
        ksnprintf(a, sizeof(a), "%d", app_count()); kv(_("Apps"), a);
        ksnprintf(a, sizeof(a), "%d", threads); kv(_("Tasks"), a);
        ksnprintf(a, sizeof(a), "%u:%02u:%02u:%02u", up / 86400, up / 3600 % 24, up / 60 % 60, up % 60); kv(_("Up time"), a);
        uint32_t l1, l2, l3;
        caches(&l1, &l2, &l3);
        if (l1) { ksnprintf(a, sizeof(a), "%u %s", l1, _("KB")); kv(_("L1 cache"), a); }
        if (l2) { human_kb(l2, a, sizeof(a)); kv(_("L2 cache"), a); }
        if (l3) { human_kb(l3, a, sizeof(a)); kv(_("L3 cache"), a); }
        kv(_("Virtual machine"), in_vm() ? _("Yes") : _("No"));
        int temp = sensors_cpu_temp();
        if (temp != SENSOR_NONE) { ksnprintf(a, sizeof(a), "%d C", temp); kv(_("Temperature"), a); }
    } else if (d == D_MEM) {
        human_kb(m.installed_kb ? m.installed_kb : m.total_kb, a, sizeof(a));
        ksnprintf(title_sub, (size_t)cap, _("%s installed"), a);
        zswap_stats_t zs;
        zswap_stats(&zs);
        human_kb(m.used_kb - m.cached_kb, a, sizeof(a)); kv(_("In use"), a);
        human_kb(m.avail_kb, a, sizeof(a)); kv(_("Available"), a);
        human_kb(m.cached_kb, a, sizeof(a)); kv(_("Cached files"), a);
        human_kb(m.free_kb, a, sizeof(a)); kv(_("Free"), a);
        human_kb(m.kernel_kb, a, sizeof(a)); kv(_("Kernel"), a);
        human_kb(m.files_kb, a, sizeof(a)); kv(_("File data"), a);
        human_kb(m.largest_kb, a, sizeof(a)); kv(_("Largest block"), a);
        human_kb(zs.pages * 4u, a, sizeof(a));
        human_kb((uint32_t)(zs.bytes / 1024u), b, sizeof(b));
        ksnprintf(line, sizeof(line), _("%s in %s"), a, b); kv(_("Compressed"), line);
        human_kb(zs.disk_pages * 4u, a, sizeof(a)); kv(_("Swapped out"), zswap_disk_bytes() ? a : _("no swap area"));
    } else if (d == D_DISK) {
        kstrlcpy(title_sub, _("All disks"), (size_t)cap);
        ksnprintf(a, sizeof(a), "%d%%", last(g_disk_hist)); kv(_("Active time"), a);
        rate(g_rd_rate, a, sizeof(a)); kv(_("Read speed"), a);
        rate(g_wr_rate, a, sizeof(a)); kv(_("Write speed"), a);
        uint64_t rd, wr;
        disk_io_stats(&rd, &wr, NULL);
        human_bytes64(rd, a, sizeof(a)); kv(_("Read since start"), a);
        human_bytes64(wr, a, sizeof(a)); kv(_("Written"), a);
        for (int i = 0; g_nkv < KV_MAX; i++) {
            const char* l = line_of("blk", i);
            if (!l) break;
            unsigned long long bytes = 0;
            int sys = 0;
            if (sscanf(l, "%llu %d", &bytes, &sys) != 2) continue;
            human_bytes64(bytes, a, sizeof(a));
            ksnprintf(line, sizeof(line), sys ? _("%s, system") : "%s", a);
            kv(after_fields(l, 2), line);
        }
    } else if (d == D_NET) {
        netdev_t* nd = net_dev();
        kstrlcpy(title_sub, nd ? nd->model : _("No adapter"), (size_t)cap);
        bits(g_tx_rate, a, sizeof(a)); kv(_("Send"), a);
        bits(g_rx_rate, a, sizeof(a)); kv(_("Receive"), a);
        kv(_("Adapter"), nd ? nd->ifname : _("none"));
        kv(_("IPv4 address"), nd && nd->configured ? nd->ip : "-");
        if (nd) {
            kv(_("MAC address"), nd->mac);
            human_kb(nd->tx_bytes / 1024, a, sizeof(a)); kv(_("Sent"), a);
            human_kb(nd->rx_bytes / 1024, a, sizeof(a)); kv(_("Received"), a);
            ksnprintf(a, sizeof(a), _("%u errors, %u dropped"), nd->errors, nd->rx_dropped); kv(_("Problems"), a);
        }
    } else {
        gpu_t* g = gpu_active();
        const scr_info_t* fi = scr_info();
        kstrlcpy(title_sub, g ? g->name : _("VBE / UEFI framebuffer"), (size_t)cap);
        if (g_gpu_measured) { ksnprintf(a, sizeof(a), "%d%%", last(g_gpu_hist)); kv(_("Utilization"), a); }
        uint64_t vu = gpu_vram_used();
        if (vu || (g && g->vram)) {
            human_kb((uint32_t)(vu >> 10), a, sizeof(a));
            if (g && g->vram) { human_kb((uint32_t)(g->vram >> 10), b, sizeof(b)); ksnprintf(line, sizeof(line), "%s / %s", a, b); }
            else kstrlcpy(line, a, sizeof(line));
            kv(_("Video memory"), line);
        }
        kv(_("Driver"), g ? g->driver : _("none (firmware's mode)"));
        if (fi) {
            ksnprintf(a, sizeof(a), "%u x %u, %u-bit", fi->width, fi->height, fi->bpp); kv(_("Screen"), a);
            human_kb(fi->pitch * fi->height / 1024, a, sizeof(a)); kv(_("Framebuffer"), a);
        }
        kv(_("Sound"), audio_device_name());
    }
}

/* ── layout ── */
static int in_x(void) { return g_win.x + 16; }
static int in_w(void) { return g_win.w - 32; }
static int body_y(void) { return g_win.y + BODY_Y; }
static int list_bottom(void) { return g_win.y + g_win.h - ACT_H - 2; }
static int rows_y(void) { return body_y() + 30; }              /* (under the column names) */
static int rows_max(void) { int n = (list_bottom() - rows_y()) / ROW_H; return n < 1 ? 1 : n; }

/* the view switch: segment i's x and width */
static void seg_rect(int i, int* x, int* w) {
    int sx = g_win.x + 16 + 3;
    for (int k = 0; k < i; k++) sx += txt_w(_(VIEW_NAMES[k])) + 32;
    *x = sx; *w = txt_w(_(VIEW_NAMES[i])) + 32;
}
/* the filter field, at the right of the bar (the lists) */
static void filter_rect(int* x, int* y, int* w) { *w = 220; *x = g_win.x + g_win.w - 16 - *w; *y = g_win.y + BAR_Y; }

/* Overview: card d */
static void card_rect(int d, int* x, int* y, int* w) {
    int gap = 10, cw = (in_w() - gap * (D_COUNT - 1)) / D_COUNT;
    *x = in_x() + d * (cw + gap); *y = body_y(); *w = cw;
}
/* Overview: the chosen device's graph, and its "overall / per core" switch */
static void detail_graph_rect(int* x, int* y, int* w, int* h) {
    *x = in_x(); *y = body_y() + CARD_H + 52; *w = in_w();
    *h = (g_win.y + g_win.h - *y) * 9 / 20;
    if (*h < 60) *h = 60;
}
static void cores_switch_rect(int* x, int* y, int* w) {
    int gx, gy, gw, gh;
    detail_graph_rect(&gx, &gy, &gw, &gh);
    *w = 150; *x = gx + gw - *w; *y = gy - 32;
}

/* ── the lists: what is shown, in which order ── */
static char g_filter[32];
static int  g_filter_focus;
static int  g_sort;                    /* 0 as they come, 1 CPU, 2 memory, 3 name; Tasks: 4 PID, 5 CPU time */
static int  g_vis[MAX_ROWS], g_nvis;   /* Processes: the rows shown (indexes into g_rows) */
static int  g_tvis[TASK_MAX], g_ntvis; /* Tasks: the tasks shown (indexes into g_tasks) */

static int ci_has(const char* hay, const char* needle) {
    if (!needle[0]) return 1;
    for (; *hay; hay++) {
        const char* a = hay;
        const char* b = needle;
        while (*a && *b) {
            char ca = *a, cb = *b;
            if (ca >= 'A' && ca <= 'Z') ca += 32;
            if (cb >= 'A' && cb <= 'Z') cb += 32;
            if (ca != cb) break;
            a++; b++;
        }
        if (!*b) return 1;
    }
    return 0;
}

static int row_before(const row_t* a, const row_t* b) {
    if (g_sort == 1) return a->cpu > b->cpu;
    if (g_sort == 2) return a->mem > b->mem;
    if (g_sort == 3) {
        for (int i = 0; ; i++) {
            char x = a->text[i], y = b->text[i];
            if (x >= 'A' && x <= 'Z') x += 32;
            if (y >= 'A' && y <= 'Z') y += 32;
            if (x != y || !x) return x < y;
        }
    }
    return 0;
}

/* Processes: the groups stay, each sorted and filtered on its own */
static void build_visible(void) {
    g_nvis = 0;
    int i = 0;
    while (i < g_nrows) {
        int head = i++;
        int start = g_nvis;
        g_vis[g_nvis++] = head;
        while (i < g_nrows && g_rows[i].kind != R_GROUP) {
            if (ci_has(g_rows[i].text, g_filter)) {
                int k = g_nvis++;
                while (k > start + 1 && row_before(&g_rows[i], &g_rows[g_vis[k - 1]])) { g_vis[k] = g_vis[k - 1]; k--; }
                g_vis[k] = i;
            }
            i++;
        }
        if (g_nvis == start + 1 && g_filter[0]) g_nvis--;      /* (a group with nothing left: not shown) */
    }
}

static int task_before(const task_info_t* a, const task_info_t* b) {
    switch (g_sort) {
    case 1: return a->cpu_pct > b->cpu_pct;
    case 3: for (int i = 0; ; i++) { char x = a->name[i], y = b->name[i]; if (x != y || !x) return x < y; }
    case 5: return a->ticks_total > b->ticks_total;
    default: return a->pid < b->pid;
    }
}
static void build_tvisible(void) {
    g_ntvis = 0;
    for (int i = 0; i < g_ntasks; i++) {
        if (g_tasks[i].state == TASK_UNUSED || !ci_has(g_tasks[i].name, g_filter)) continue;
        int k = g_ntvis++;
        while (k > 0 && task_before(&g_tasks[i], &g_tasks[g_tvis[k - 1]])) { g_tvis[k] = g_tvis[k - 1]; k--; }
        g_tvis[k] = i;
    }
}

static int list_total(void) { return g_page == P_TASKS ? g_ntvis : g_nvis; }
static void clamp_scroll(void) {
    int max = list_total() - rows_max();
    if (g_scroll > max) g_scroll = max;
    if (g_scroll < 0) g_scroll = 0;
}

/* the Processes columns, from the right: CPU bar, memory, status */
#define PC_MEM  92
#define PC_CPU  150
#define PC_STAT 120
static int pcol_cpu(void) { return in_x() + in_w() - PC_MEM - PC_CPU; }
static int pcol_mem(void) { return in_x() + in_w() - PC_MEM; }
static int pcol_stat(void) { return pcol_cpu() - PC_STAT; }
/* the Tasks columns: x of each */
static int tcol(int i) {
    static const int X[7] = { 0, 64, 0, 0, 0, 0, 0 };   /* PID, name, then from the right */
    int r = in_x() + in_w();
    switch (i) {
    case 0: return in_x() + 10 + X[0];
    case 1: return in_x() + 10 + X[1];
    case 2: return r - 400;            /* state */
    case 3: return r - 300;            /* core */
    case 4: return r - 240;            /* CPU */
    case 5: return r - 160;            /* CPU time */
    default: return r - 60;            /* priority */
    }
}

/* the list row under (mx, my): its index in what is shown, or -1 */
static int vis_at(int mx, int my) {
    if (mx < in_x() || mx >= in_x() + in_w() || my < rows_y() || my >= list_bottom()) return -1;
    int r = (my - rows_y()) / ROW_H + g_scroll;
    return r < list_total() ? r : -1;
}

/* ── drawing ── */
static void draw_bar(void) {
    int x = g_win.x + 16, y = g_win.y + BAR_Y;
    int tw = 0;
    for (int i = 0; i < P_COUNT; i++) { int sx, sw; seg_rect(i, &sx, &sw); tw = sx + sw - x + 3; }
    gfx_round_rect(x, y, tw, BAR_H, 9, C_CARD);
    for (int i = 0; i < P_COUNT; i++) {
        int sx, sw;
        seg_rect(i, &sx, &sw);
        kbnav_add(&g_nav, sx, y + 3, sw, BAR_H - 6);
        if (i == g_page) gfx_round_rect(sx, y + 3, sw, BAR_H - 6, 7, C_CARD2);
        txt(sx + 16, y + 7, _(VIEW_NAMES[i]), i == g_page ? C_TEXT : C_DIM);
        if (i == g_page) gfx_round_rect(sx + sw / 2 - 8, y + BAR_H - 6, 16, 2, 1, C_ACCENT);
    }
    if (g_page == P_OVERVIEW) {                           /* a live summary at the right */
        char s[64];
        meminfo_t m;
        meminfo_get(&m);
        ksnprintf(s, sizeof(s), _("%d apps   %d tasks"), g_napps, g_nbg);
        txt_right(g_win.x + g_win.w - 18, y + 7, s, C_FAINT);
        return;
    }
    int fx, fy, fw;
    filter_rect(&fx, &fy, &fw);
    gfx_round_frame(fx, fy, fw, BAR_H, 8, TC(0x161A21), g_filter_focus ? C_ACCENT : C_LINE);
    {   /* a magnifying glass */
        int gx = fx + 10, gy = fy + 8;
        gfx_round_frame(gx, gy, 10, 10, 5, TC(0x161A21), C_DIM);
        gfx_round_rect(gx + 2, gy + 2, 6, 6, 3, TC(0x161A21));
        gfx_line_aa16((gx + 8) * 16, (gy + 8) * 16, (gx + 12) * 16, (gy + 12) * 16, C_DIM);
    }
    if (g_filter[0]) txt_clip(fx + 28, fy + 7, g_filter, fw - 36, C_TEXT);
    else txt(fx + 28, fy + 7, g_filter_focus ? "" : _("Type to filter"), C_FAINT);
    if (g_filter_focus && (timer_ms() / 500) % 2 == 0)
        gfx_fill_rect(fx + 29 + (g_filter[0] ? txt_w(g_filter) : 0), fy + 6, 1, 16, C_TEXT);
}

static void draw_overview(void) {
    /* the cards */
    for (int d = 0; d < D_COUNT; d++) {
        int x, y, w;
        card_rect(d, &x, &y, &w);
        int on = d == g_dev;
        kbnav_add(&g_nav, x, y, w, CARD_H);
        gfx_round_rect(x, y, w, CARD_H, 10, on ? C_CARD2 : C_CARD);
        if (on) {
            gfx_round_frame(x, y, w, CARD_H, 10, C_CARD2, dev_color(d));
        }
        uint32_t c = dev_color(d);
        gfx_round_rect(x + 12, y + 14, 8, 8, 4, c);
        txt(x + 26, y + 11, _(DEV_NAMES[d]), C_DIM);
        char big[32], sub[48];
        dev_value(d, big, sizeof(big), sub, sizeof(sub));
        txt_bold(x + 12, y + 30, big, C_TEXT, 20);
        txt_clip(x + 12, y + 56, sub, w - 20, C_FAINT);
        dev_graph(d, x + 1, y + CARD_H - 22, w - 2, 20, 0);
    }
    /* the chosen one */
    int gx, gy, gw, gh;
    detail_graph_rect(&gx, &gy, &gw, &gh);
    char sub[64];
    dev_details(g_dev, sub, sizeof(sub));
    while (sub[0] == ' ') memmove(sub, sub + 1, strlen(sub));
    txt_bold(gx, gy - 38, _(DEV_NAMES[g_dev]), C_TEXT, 17);
    txt_clip(gx + txt_w_face(_(DEV_NAMES[g_dev]), FONT_SANS_BOLD, 17) + 12, gy - 33, sub, gw - 330, C_FAINT);
    int cores = cpu_count() < 1 ? 1 : cpu_count();
    if (g_dev == D_CPU && cores > 1) {                    /* overall / per core */
        int sx, sy, sw;
        cores_switch_rect(&sx, &sy, &sw);
        gfx_round_rect(sx, sy, sw, 24, 8, C_CARD);
        int half = sw / 2;
        gfx_round_rect(sx + (g_cores_view ? half : 0) + 2, sy + 2, half - 4, 20, 6, C_CARD2);
        kbnav_add(&g_nav, sx, sy, sw, 24);
        txt(sx + (half - txt_w(_("Overall"))) / 2, sy + 5, _("Overall"), g_cores_view ? C_DIM : C_TEXT);
        txt(sx + half + (half - txt_w(_("Per core"))) / 2, sy + 5, _("Per core"), g_cores_view ? C_TEXT : C_DIM);
    }
    gfx_round_rect(gx, gy, gw, gh, 10, TC(0x191E26));
    if (g_dev == D_CPU && g_cores_view && cores > 1) {
        int n = cores > MAX_CORE ? MAX_CORE : cores, per = n <= 4 ? n : (n + 1) / 2, rows = (n + per - 1) / per;
        int cw2 = (gw - 16 - (per - 1) * 8) / per, ch2 = (gh - 16 - (rows - 1) * 8) / rows;
        for (int i = 0; i < n; i++) {
            int x0 = gx + 8 + (i % per) * (cw2 + 8), y0 = gy + 8 + (i / per) * (ch2 + 8);
            gfx_round_rect(x0, y0, cw2, ch2, 6, C_CARD);
            area_graph(x0 + 2, y0 + 18, cw2 - 4, ch2 - 20, g_core_hist[i], NULL, 100, dev_color(D_CPU), 0);
            char cl[24];
            ksnprintf(cl, sizeof(cl), _("Core %d   %d%%"), i, last(g_core_hist[i]));
            txt(x0 + 8, y0 + 4, cl, C_DIM);
        }
    } else if (g_dev == D_GPU && !g_gpu_measured) {
        txt(gx + 18, gy + gh / 2 - 8, _("This GPU does not report its load."), C_DIM);
    } else {
        dev_graph(g_dev, gx + 2, gy + 6, gw - 4, gh - 8, 1);
    }
    /* the details: label over value, in columns */
    int ky = gy + gh + 14, colw = 172, per = gw / colw;
    if (per < 1) per = 1;
    for (int i = 0; i < g_nkv; i++) {
        int cx = gx + (i % per) * colw, cy = ky + (i / per) * 36;
        if (cy + 30 > g_win.y + g_win.h - 6) break;
        txt(cx, cy, g_kk[i], C_FAINT);
        txt_clip(cx, cy + 15, g_kv[i], colw - 12, C_TEXT);
    }
}

/* a column's name: clicking it sorts (the one in effect has an arrow) */
static void col_name(int x, int y, const char* name, int sort_key, int right) {
    char s[40];
    ksnprintf(s, sizeof(s), "%s%s", name, g_sort == sort_key && sort_key ? " v" : "");
    if (right) txt_right(x, y, s, g_sort == sort_key && sort_key ? C_TEXT : C_FAINT);
    else txt(x, y, s, g_sort == sort_key && sort_key ? C_TEXT : C_FAINT);
}

static void cpu_bar(int x, int y, int w, int pct) {
    char a[8];
    gfx_round_rect(x, y + 7, w - 44, 6, 3, C_CARD2);
    if (pct > 0) gfx_round_rect(x, y + 7, 6 + (w - 50) * (pct > 100 ? 100 : pct) / 100, 6, 3, pct >= 60 ? 0x00E8A23Au : dev_color(D_CPU));
    ksnprintf(a, sizeof(a), "%d%%", pct);
    txt_right(x + w, y + 3, a, pct >= 60 ? C_TEXT : C_DIM);
}

static void draw_processes(void) {
    build_visible();
    clamp_scroll();
    int x = in_x(), w = in_w(), hy = body_y() + 6;
    col_name(x + 10, hy, _("Name"), 3, 0);
    if (w >= 600) txt(pcol_stat(), hy, _("Status"), C_FAINT);
    col_name(pcol_cpu(), hy, _("CPU"), 1, 0);
    col_name(pcol_mem() + PC_MEM - 6, hy, _("Memory"), 2, 1);
    gfx_fill_rect(x, rows_y() - 6, w, 1, C_LINE);
    int maxr = rows_max();
    for (int k = 0; k < maxr && g_scroll + k < g_nvis; k++) {
        int i = g_vis[g_scroll + k];
        row_t* r = &g_rows[i];
        int ry = rows_y() + k * ROW_H;
        if (r->kind == R_GROUP) {
            txt(x + 10, ry + 8, r->text, C_ACCENT);
            continue;
        }
        if (i == g_sel) gfx_round_rect(x, ry, w, ROW_H - 2, 7, C_SELROW);
        /* a small mark: an app's window, a running app, a system task */
        uint32_t mk = r->kind == R_WINDOW ? dev_color(D_CPU) : r->kind == R_APP ? 0x0045B87Au : C_FAINT;
        gfx_round_rect(x + 12, ry + 9, 6, 6, 3, mk);
        int nw = (w >= 600 ? pcol_stat() : pcol_cpu()) - (x + 28) - 12;
        txt_clip(x + 28, ry + 5, r->text, nw, C_TEXT);
        if (w >= 600) txt_clip(pcol_stat(), ry + 5, r->status, PC_STAT - 10, C_DIM);
        if (r->cpu >= 0) cpu_bar(pcol_cpu(), ry + 2, PC_CPU - 14, r->cpu);
        if (r->mem) {
            char a[24];
            human_kb(r->mem / 1024, a, sizeof(a));
            txt_right(pcol_mem() + PC_MEM - 6, ry + 5, a, C_DIM);
        }
    }
}

static void draw_tasks(void) {
    snap_tasks();
    build_tvisible();
    clamp_scroll();
    int x = in_x(), w = in_w(), hy = body_y() + 6;
    col_name(tcol(0), hy, "PID", 4, 0);
    col_name(tcol(1), hy, _("Name"), 3, 0);
    txt(tcol(2), hy, _("State"), C_FAINT);
    txt(tcol(3), hy, _("Core"), C_FAINT);
    col_name(tcol(4), hy, _("CPU"), 1, 0);
    col_name(tcol(5), hy, _("CPU time"), 5, 0);
    txt(tcol(6), hy, _("Nice"), C_FAINT);
    gfx_fill_rect(x, rows_y() - 6, w, 1, C_LINE);
    int maxr = rows_max();
    char a[24];
    for (int k = 0; k < maxr && g_scroll + k < g_ntvis; k++) {
        task_info_t* t = &g_tasks[g_tvis[g_scroll + k]];
        int ry = rows_y() + k * ROW_H;
        if ((int)t->pid == g_menu_pid && ctxmenu_is_open()) gfx_round_rect(x, ry, w, ROW_H - 2, 7, C_SELROW);
        ksnprintf(a, sizeof(a), "%u", t->pid);
        txt(tcol(0), ry + 5, a, C_FAINT);
        txt_clip(tcol(1), ry + 5, t->name, tcol(2) - tcol(1) - 12, C_TEXT);
        const char* st = task_state_str(t->state);
        txt(tcol(2), ry + 5, st, C_DIM);
        if (t->cpu >= 0) { ksnprintf(a, sizeof(a), "%d", t->cpu); txt(tcol(3), ry + 5, a, C_DIM); }
        else txt(tcol(3), ry + 5, "-", C_FAINT);
        ksnprintf(a, sizeof(a), "%u%%", t->cpu_pct);
        txt(tcol(4), ry + 5, a, t->cpu_pct >= 50 ? 0x00E8A23Au : t->cpu_pct ? C_TEXT : C_DIM);
        uint32_t s = t->ticks_total / 100;
        ksnprintf(a, sizeof(a), "%u:%02u:%02u", s / 3600, s / 60 % 60, s % 60);
        txt(tcol(5), ry + 5, a, C_DIM);
        ksnprintf(a, sizeof(a), "%d", t->nice);
        txt(tcol(6), ry + 5, a, t->nice < 0 ? dev_color(D_CPU) : t->nice > 0 ? C_FAINT : C_DIM);
    }
}

/* the action bar under the lists */
static void end_rect(int* x, int* y, int* w) { *w = 104; *x = g_win.x + g_win.w - 16 - *w; *y = g_win.y + g_win.h - ACT_H + 6; }
static void switch_rect(int* x, int* y, int* w) { int ex, ey, ew; end_rect(&ex, &ey, &ew); *w = 104; *x = ex - 10 - *w; *y = ey; }

static void draw_actions(void) {
    int y = g_win.y + g_win.h - ACT_H;
    gfx_fill_rect(g_win.x + 1, y, g_win.w - 2, 1, C_LINE);
    char s[96];
    if (g_status[0]) kstrlcpy(s, g_status, sizeof(s));
    else if (g_page == P_TASKS) ksnprintf(s, sizeof(s), _("%d tasks   right-click one: its priority"), g_ntvis);
    else ksnprintf(s, sizeof(s), _("%d apps, %d system tasks"), g_napps, g_nbg);
    txt_clip(g_win.x + 18, y + 14, s, g_win.w - 290, g_status[0] ? C_TEXT : C_FAINT);
    if (g_page != P_PROCS) return;
    int can = g_sel >= 0 && g_sel < g_nrows && g_rows[g_sel].kind != R_GROUP && g_rows[g_sel].kind != R_TASK;
    int ex, ey, ew, sx, sy, sw;
    end_rect(&ex, &ey, &ew);
    switch_rect(&sx, &sy, &sw);
    pill_button(sx, sy, sw, _("Switch to"), can && g_rows[g_sel].kind == R_WINDOW, C_CARD2);
    pill_button(ex, ey, ew, _("End task"), can, C_DANGER);
}

void taskmgr_draw(void) {
    if (!g_open) return;
    kbnav_begin(&g_nav);
    gfx_fill_rect(0, 0, g_win.w, g_win.h, C_BG);
    draw_bar();
    if (g_page == P_OVERVIEW) draw_overview();
    else {
        if (g_page == P_PROCS) draw_processes();
        else draw_tasks();
        draw_actions();
    }
    if (ctxmenu_is_open()) ctxmenu_draw();
    kbnav_draw(&g_nav, TC(0xFFD34E));
}

/* ── input ── */
static const struct { const char* name; int nice; } PRIOS[] = {
    { N_("High"), -10 }, { N_("Above normal"), -5 }, { N_("Normal"), 0 }, { N_("Below normal"), 5 }, { N_("Low"), 10 },
};

static void menu_cb(int id, void* arg) {
    (void)arg;
    if (id == 1) switch_to(g_menu_row);
    else if (id == 2) end_task(g_menu_row);
    else if (id == 3) { g_page = P_TASKS; g_scroll = 0; }
    else if (id >= 10 && id < 15 && g_menu_pid >= 0) {
        int k = id - 10;
        if (task_set_nice(g_menu_pid, PRIOS[k].nice) == 0)
            ksnprintf(g_status, sizeof(g_status), _("Task %d: priority %s (nice %d)"), g_menu_pid, _(PRIOS[k].name), PRIOS[k].nice);
    }
    g_gen++;
}

static void prio_menu(int mx, int my, int pid) {
    g_menu_pid = pid;
    int cur = 0;
    for (int i = 0; i < g_ntasks; i++) if ((int)g_tasks[i].pid == pid) cur = g_tasks[i].nice;
    ctx_item_t items[5];
    for (int k = 0; k < 5; k++) items[k] = (ctx_item_t){ PRIOS[k].name, 10 + k, cur == PRIOS[k].nice ? CTX_CHECK : 0 };
    ctxmenu_open(mx, my, items, 5, menu_cb, NULL);
}

void taskmgr_rclick(int mx, int my) {
    g_gen++;
    int v = vis_at(mx, my);
    if (g_page == P_TASKS) {
        if (v >= 0) prio_menu(mx, my, (int)g_tasks[g_tvis[v]].pid);
        return;
    }
    if (g_page != P_PROCS || v < 0) return;
    int r = g_vis[v];
    if (g_rows[r].kind == R_GROUP) return;
    g_sel = r;
    g_menu_row = r;
    if (g_rows[r].kind == R_TASK) { prio_menu(mx, my, g_rows[r].pid); return; }
    ctx_item_t items[] = {
        { _("Switch to"), 1, g_rows[r].kind != R_WINDOW },
        { _("End task"), 2, 0 },
        { CTX_SEP, 0, 0 },
        { _("Show in Tasks"), 3, 0 },
    };
    ctxmenu_open(mx, my, items, 4, menu_cb, NULL);
}

/* a click on a column's name: sort by it (again: back to as they come) */
static int header_click(int mx, int my) {
    int hy = body_y();
    if (my < hy || my >= hy + 24) return 0;
    int key = 0;
    if (g_page == P_PROCS) {
        if (mx >= pcol_mem()) key = 2;
        else if (mx >= pcol_cpu()) key = 1;
        else if (mx < in_x() + 200) key = 3;
    } else {
        if (mx >= tcol(5) && mx < tcol(6)) key = 5;
        else if (mx >= tcol(4) && mx < tcol(5)) key = 1;
        else if (mx >= tcol(1) && mx < tcol(2)) key = 3;
        else if (mx >= tcol(0) && mx < tcol(1)) key = 4;
    }
    if (!key) return 1;
    g_sort = g_sort == key ? 0 : key;
    g_scroll = 0;
    return 1;
}

void taskmgr_click(int mx, int my) {
    if (!taskmgr_contains(mx, my)) return;
    int ly = my - g_win.y;
    g_gen++;
    if (ctxmenu_is_open()) { ctxmenu_click(mx, my); return; }
    kbnav_mouse(&g_nav);
    g_filter_focus = 0;
    /* the view switch */
    if (ly >= BAR_Y && ly < BAR_Y + BAR_H) {
        for (int i = 0; i < P_COUNT; i++) {
            int sx, sw;
            seg_rect(i, &sx, &sw);
            if (mx >= sx && mx < sx + sw) { if (g_page != i) { g_page = i; g_sel = -1; g_scroll = 0; g_sort = 0; g_status[0] = 0; } return; }
        }
        int fx, fy, fw;
        filter_rect(&fx, &fy, &fw);
        if (g_page != P_OVERVIEW && mx >= fx && mx < fx + fw) g_filter_focus = 1;
        return;
    }
    if (g_page == P_OVERVIEW) {
        for (int d = 0; d < D_COUNT; d++) {
            int x, y, w;
            card_rect(d, &x, &y, &w);
            if (inside(mx, my, x, y, w, CARD_H)) { g_dev = d; return; }
        }
        int sx, sy, sw;
        cores_switch_rect(&sx, &sy, &sw);
        if (g_dev == D_CPU && cpu_count() > 1 && inside(mx, my, sx, sy, sw, 24)) g_cores_view = mx >= sx + sw / 2;
        return;
    }
    if (header_click(mx, my)) return;
    if (g_page == P_PROCS) {
        int ex, ey, ew, sx, sy, sw;
        end_rect(&ex, &ey, &ew);
        switch_rect(&sx, &sy, &sw);
        if (inside(mx, my, ex, ey, ew, 28)) { end_task(g_sel); return; }
        if (inside(mx, my, sx, sy, sw, 28)) { switch_to(g_sel); return; }
        int v = vis_at(mx, my);
        static uint32_t last_ms;
        static int last_row = -1;
        if (v >= 0 && g_rows[g_vis[v]].kind != R_GROUP) {
            int r = g_vis[v];
            uint32_t now = timer_ms();
            if (r == last_row && now - last_ms < 450) switch_to(r);   /* double-click */
            last_row = r;
            last_ms = now;
            g_sel = r;
        } else g_sel = -1;
    }
}

/* typing: the filter (Esc empties it, then closes the window) */
void taskmgr_key(char c) {
    if (!g_open) return;
    int n = (int)strlen(g_filter);
    if (c == 27) {
        if (g_filter[0] || g_filter_focus) { g_filter[0] = 0; g_filter_focus = 0; }
        else { taskmgr_close(); return; }
    } else if (g_page == P_OVERVIEW) {
        if (c >= '1' && c <= '5') g_dev = c - '1';       /* 1..5: a device */
        else return;
    } else if (c == '\b') { if (n) g_filter[n - 1] = 0; g_filter_focus = 1; }
    else if ((unsigned char)c > 32 && (unsigned char)c < 127 && n < (int)sizeof(g_filter) - 1) {
        g_filter[n] = c; g_filter[n + 1] = 0; g_filter_focus = 1; g_scroll = 0;
    } else return;
    g_gen++;
}

int taskmgr_navkey(int code) {
    if (!g_open) return 0;
    g_gen++;
    if (code == KB_DEL && g_page == P_PROCS && g_sel >= 0) { end_task(g_sel); return 1; }
    if (g_page == P_PROCS && (code == KB_UP || code == KB_DOWN) && g_nvis) {
        int v = -1;
        for (int i = 0; i < g_nvis; i++) if (g_vis[i] == g_sel) v = i;
        do { v += code == KB_UP ? -1 : 1; } while (v >= 0 && v < g_nvis && g_rows[g_vis[v]].kind == R_GROUP);
        if (v >= 0 && v < g_nvis) g_sel = g_vis[v];
        for (int i = 0; i < g_nvis; i++) if (g_vis[i] == g_sel) v = i;
        if (v < g_scroll) g_scroll = v;
        if (v >= g_scroll + rows_max()) g_scroll = v - rows_max() + 1;
        return 1;
    }
    if (g_page == P_PROCS && code == KB_ENTER && g_sel >= 0) { switch_to(g_sel); return 1; }
    if (g_page == P_OVERVIEW && (code == KB_LEFT || code == KB_RIGHT)) {
        g_dev = (g_dev + (code == KB_LEFT ? D_COUNT - 1 : 1)) % D_COUNT;
        return 1;
    }
    int cx, cy;
    int r = kbnav_key(&g_nav, code, &cx, &cy);
    if (r == 1) {
        int shown = g_nav.shown, focus = g_nav.focus;
        taskmgr_click(cx, cy);
        g_nav.shown = shown;
        g_nav.focus = focus;
    }
    return r != 0;
}

void taskmgr_mouse(int mx, int my, int left) {
    (void)left;
    if (ctxmenu_is_open()) { ctxmenu_hover(mx, my); g_gen++; }
}

void taskmgr_wheel(int mx, int my, int dz) {
    (void)mx; (void)my;
    if (g_page == P_OVERVIEW) return;
    g_scroll += dz * 3;
    clamp_scroll();
    g_gen++;
}

win_geom_t* taskmgr_geom(void) { return &g_win; }
