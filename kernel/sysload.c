/* SPDX-License-Identifier: GPL-3.0-or-later */
/* /proc/sysload (Banana OS's own): what the Task Manager shows, for it to
 * read in ring 3 - a line each, its kind first, numbers, then (last) a
 * name that may hold spaces:
 *   cores N PHYS            core C PCT BUSY_MS
 *   mem TOTAL USED CACHED FREE AVAIL KERNEL FILES LARGEST INSTALLED (KiB)
 *   zswap PAGES BYTES DISK_PAGES SWAP_BYTES
 *   disk READ WRITTEN BUSY_NS     blk BYTES SYSTEM NAME
 *   net RX TX ERRORS DROPPED CONFIGURED IP MAC IFNAME MODEL ("-" none)
 *   gpu LOAD VRAM_USED VRAM NAME|DRIVER   fb W H BPP PITCH
 *   sound NAME    temp C    brand NAME     up MS
 *   app ID PID THREADS MEM NAME
 *   win HANDLE MINIMIZED FOCUSED TITLE
 *   task PID STATE CPU NICE PCT TICKS NAME
 *   theme GEN LIGHT ACCENT SHADE0..7    lang GEN CODE    font UI DOC */
#include "sysload.h"
#include "kstring.h"
#include "kheap.h"
#include "meminfo.h"
#include "zswap.h"
#include "timer.h"
#include "task.h"
#include "smp.h"
#include "app.h"
#include "gui.h"
#include "audio.h"
#include "sensors.h"
#include "sysinfo.h"
#include "disk.h"
#include "blockdev.h"
#include "gpu.h"
#include "fb.h"
#include "theme.h"
#include "i18n.h"
#include "font.h"
#include "../net/net.h"

typedef struct { char* b; uint32_t n, cap; } ob_t;
#define P(...) do { if (o.n < o.cap) { int _k = ksnprintf(o.b + o.n, o.cap - o.n, __VA_ARGS__); \
                    o.n = _k < 0 ? o.n : o.n + (uint32_t)_k > o.cap - 1 ? o.cap - 1 : o.n + (uint32_t)_k; } } while (0)

/* a name on one line: no newline in it */
static const char* one_line(const char* s, char* buf, int cap) {
    int n = 0;
    for (; s && *s && n < cap - 1; s++) buf[n++] = *s == '\n' || *s == '\r' ? ' ' : *s;
    buf[n] = 0;
    return n ? buf : "-";
}

uint32_t sysload_print(char* out, uint32_t cap) {
    ob_t o = { out, 0, cap };
    char nm[96], nm2[96];
    if (!cap) return 0;
    out[0] = 0;
    int cores = cpu_count() < 1 ? 1 : cpu_count();
    P("cores %d %d\n", cores, smp_phys_cores() > 0 ? smp_phys_cores() : cores);
    for (int c = 0; c < cores; c++) P("core %d %u %llu\n", c, task_core_pct(c), (unsigned long long)task_core_busy_ms(c));
    P("up %u\n", timer_ms());

    meminfo_t m;
    meminfo_get(&m);
    P("mem %u %u %u %u %u %u %u %u %u\n", m.total_kb, m.used_kb, m.cached_kb, m.free_kb, m.avail_kb, m.kernel_kb,
      m.files_kb, m.largest_kb, m.installed_kb);
    zswap_stats_t zs;
    zswap_stats(&zs);
    P("zswap %u %llu %u %llu\n", zs.pages, (unsigned long long)zs.bytes, zs.disk_pages, (unsigned long long)zswap_disk_bytes());

    uint64_t rd, wr, busy;
    disk_io_stats(&rd, &wr, &busy);
    P("disk %llu %llu %llu\n", (unsigned long long)rd, (unsigned long long)wr, (unsigned long long)busy);
    for (int i = 0; i < BLOCKDEV_MAX; i++) {
        blockdev_t* bd = blockdev_get(i);
        if (!bd || !bd->present) continue;
        P("blk %llu %d %s\n", (unsigned long long)bd->sectors * (bd->sector_size ? bd->sector_size : 512u), bd->system ? 1 : 0,
          one_line(bd->name, nm, sizeof(nm)));
    }

    netif_t* nif = net_if();
    netdev_t* nd = nif ? nif->dev : NULL;
    if (nd) {
        char ip[16] = "-";
        if (nif->configured) ip4_to_str(nif->ip, ip);
        P("net %u %u %u %u %d %s %02x:%02x:%02x:%02x:%02x:%02x %s %s\n", nd->rx_bytes, nd->tx_bytes, nd->rx_errors + nd->tx_errors,
          nd->rx_dropped, nif->configured ? 1 : 0, ip, nd->mac[0], nd->mac[1], nd->mac[2], nd->mac[3], nd->mac[4], nd->mac[5],
          one_line(nd->ifname, nm2, 16), one_line(nd->model, nm, sizeof(nm)));
    }

    gpu_t* g = gpu_active();
    P("gpu %d %llu %llu %s|%s\n", gpu_load(), (unsigned long long)gpu_vram_used(), (unsigned long long)(g ? g->vram : 0),
      one_line(g ? g->name : "", nm, sizeof(nm)), one_line(g ? g->driver : "", nm2, sizeof(nm2)));
    const fb_info_t* fi = fb_info();
    if (fi) P("fb %u %u %u %u\n", fi->width, fi->height, fi->bpp, fi->pitch);
    P("sound %s\n", one_line(audio_device_name(), nm, sizeof(nm)));
    int temp = sensors_cpu_temp();
    if (temp != SENSOR_NONE) P("temp %d\n", temp);
    const sysinfo_t* si = sysinfo_get();
    P("brand %s\n", one_line(si && si->cpu_brand[0] ? si->cpu_brand : "", nm, sizeof(nm)));

    app_info_t* a = (app_info_t*)kmalloc(sizeof(app_info_t) * APP_MAX);
    if (a) {
        int na = app_snapshot(a, APP_MAX);
        for (int i = 0; i < na; i++) P("app %d %d %d %u %s\n", a[i].id, a[i].pid, a[i].threads, a[i].mem, one_line(a[i].name, nm, sizeof(nm)));
        kfree(a);
    }
    gui_win_info_t* w = (gui_win_info_t*)kmalloc(sizeof(gui_win_info_t) * 64);
    if (w) {
        int nw = gui_windows(w, 64);
        for (int i = 0; i < nw; i++) P("win %d %d %d %s\n", w[i].handle, w[i].minimized, w[i].focused, one_line(w[i].title, nm, sizeof(nm)));
        kfree(w);
    }
    int nt = task_count();
    if (nt > TASK_MAX) nt = TASK_MAX;
    task_info_t* t = (task_info_t*)kmalloc(sizeof(task_info_t) * (uint32_t)(nt > 0 ? nt : 1));
    if (t) {
        task_snapshot(t, nt);
        for (int i = 0; i < nt; i++) {
            if (t[i].state == TASK_UNUSED) continue;
            P("task %u %s %d %d %u %u %s\n", t[i].pid, task_state_str(t[i].state), t[i].cpu, t[i].nice, t[i].cpu_pct, t[i].ticks_total,
              one_line(t[i].name, nm, sizeof(nm)));
        }
        kfree(t);
    }

    const theme_t* th = theme_get(theme_current());
    if (th) {
        P("theme %u %d %06x", theme_generation(), th->light, th->accent & 0xFFFFFF);
        for (int i = 0; i < TH_SHADES; i++) P(" %06x", th->shade[i] & 0xFFFFFF);
        P("\n");
    }
    P("lang %u %s\n", i18n_generation(), i18n_lang());
    P("font %d %d\n", font_ui(), font_doc());
    return o.n;
}
