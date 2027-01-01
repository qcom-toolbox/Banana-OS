/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Settings in ring 3 (sx.h): what settings.c called in the kernel. The
 * getters read /proc/sysconf (kernel/sysconf.c), parsed into the kernel's
 * own types; the setters run the sysconf / sysadm commands (the kernel
 * checks the rights: sysadm asks for an administrator on the desktop). */
#include <banana.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include "i18n.h"
#include "kport.h"
#include "sx.h"
#include "timer.h"
#include "kstring.h"
#include "wallpaper.h"
#include "wallpaper_gallery.h"
#include "theme.h"
#include "font.h"
#include "display.h"
#include "fb.h"
#include "audio.h"
#include "touchpad.h"
#include "keyboard.h"
#include "rtc.h"
#include "tz.h"
#include "users.h"
#include "sysinfo.h"
#include "gpu.h"
#include "laptop.h"
#include "pkg.h"
#include "app.h"
#include "image.h"
#include "fs.h"
#include "ata.h"
#include "fsdisk.h"
#include "../net/net.h"
#include "../net/wifi.h"

/* ── /proc/sysconf, its lines ─────────────────────────────────────── */

static char*    g_txt;
static char**   g_ln;
static int      g_nl;
static uint32_t g_gen, g_hash;
static int      g_main_dirty;            /* a command from another thread: read again in the main one */

static char* slurp(const char* path, size_t first) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    size_t cap = first, n = 0;
    char* t = (char*)malloc(cap);
    for (;;) {
        if (!t) { close(fd); return NULL; }
        if (n + 4096 > cap) { cap *= 2; char* nt = (char*)realloc(t, cap); if (!nt) { free(t); close(fd); return NULL; } t = nt; }
        ssize_t r = read(fd, t + n, cap - n - 1);
        if (r <= 0) break;
        n += (size_t)r;
    }
    close(fd);
    t[n] = 0;
    return t;
}

static int split(char* t, char*** out) {
    int nl = 1;
    for (char* p = t; *p; p++) if (*p == '\n') nl++;
    char** ln = (char**)malloc(sizeof(char*) * (size_t)nl);
    if (!ln) return 0;
    nl = 0;
    for (char* p = t; *p;) {
        char* e = strchr(p, '\n');
        if (e) *e = 0;
        ln[nl++] = p;
        if (!e) break;
        p = e + 1;
    }
    *out = ln;
    return nl;
}

/* the i-th line of a kind, after the kind and its separator (space or tab) */
static const char* find(const char* kind, int i) {
    size_t k = strlen(kind);
    for (int j = 0; j < g_nl; j++)
        if (!strncmp(g_ln[j], kind, k) && (g_ln[j][k] == ' ' || g_ln[j][k] == '\t' || !g_ln[j][k]) && i-- == 0)
            return g_ln[j][k] ? g_ln[j] + k + 1 : g_ln[j] + k;
    return NULL;
}
static int count(const char* kind) { int n = 0; while (find(kind, n)) n++; return n; }

/* the k-th tab-separated field of a line (0: the numbers before the first tab) */
static const char* tabf(const char* s, int k, char* out, int cap) {
    out[0] = 0;
    if (!s) return out;
    for (; k > 0; k--) { s = strchr(s, '\t'); if (!s) return out; s++; }
    int n = 0;
    while (s[n] && s[n] != '\t' && n < cap - 1) { out[n] = s[n]; n++; }
    out[n] = 0;
    return out;
}

/* lines whose change needs no new picture: the clock, the heap */
static int noisy(const char* l) {
    return !strncmp(l, "time ", 5) || !strncmp(l, "tz ", 3) || !strncmp(l, "heap ", 5) || !strncmp(l, "upd ", 4) ||
           !strncmp(l, "pw ", 3) || !strncmp(l, "bat ", 4);
}

static void parse(void);

int sx_refresh(void) {
    char* t = slurp("/proc/sysconf", 32768);
    if (!t) return 0;
    char** ln;
    int nl = split(t, &ln);
    if (!nl) { free(t); return 0; }
    uint32_t h = 2166136261u;
    for (int i = 0; i < nl; i++) {
        if (noisy(ln[i])) continue;
        for (const char* p = ln[i]; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
        h = (h ^ '\n') * 16777619u;
    }
    free(g_txt); free(g_ln);
    g_txt = t; g_ln = ln; g_nl = nl;
    parse();
    g_main_dirty = 0;
    if (h == g_hash) return 0;
    g_hash = h;
    g_gen++;
    return 1;
}
uint32_t sx_generation(void) {
    if (g_main_dirty && banana_thread_id() == 0) sx_refresh();
    return g_gen;
}

/* ── commands ─────────────────────────────────────────────────────── */

static banana_mutex_t g_cmd_lock = BANANA_MUTEX_INIT;

int sx_cmd(char* msg, int cap, const char* fmt, ...) {
    char line[256], out[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    banana_lock(&g_cmd_lock);
    kport_cmd_out(out, sizeof(out), "%s", line);
    banana_unlock(&g_cmd_lock);
    out[strcspn(out, "\r\n")] = 0;
    int ok = !strncmp(out, "ok", 2) && (!out[2] || out[2] == ' ');
    if (msg && cap > 0) {
        const char* m = out;
        if (!strncmp(m, "sysconf: ", 9) || !strncmp(m, "sysadm: ", 8)) m = strchr(m, ' ') + 1;
        else if (ok) m = out[2] ? out + 3 : "";
        kstrlcpy(msg, m[0] || ok ? m : _("the system did not answer"), (size_t)cap);
    }
    if (banana_thread_id() == 0) { sx_refresh(); kport_refresh(); }
    else g_main_dirty = 1;
    return ok ? 0 : -1;
}

/* a path for a command line, in quotes */
static const char* q(const char* p, char* out, int cap) {
    snprintf(out, (size_t)cap, strchr(p, '"') ? "'%s'" : "\"%s\"", p);
    return out;
}

/* a secret in a file only this user reads: its path (the command wipes and deletes it) */
int sx_secret(char* path, int cap, const char* l1, const char* l2) {
    static unsigned seq;
    snprintf(path, (size_t)cap, "%s/.settings-%u-%u", fs_home_path(), (unsigned)__banana->ticks_ms(), ++seq);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    char buf[160];
    int n = snprintf(buf, sizeof(buf), "%s\n%s\n", l1 ? l1 : "", l2 ? l2 : "");
    int ok = write(fd, buf, (size_t)n) == n;
    memset(buf, 0, sizeof(buf));
    close(fd);
    if (!ok) { unlink(path); return -1; }
    return 0;
}

/* ── what the lines hold ──────────────────────────────────────────── */

#define WPP_MAX  96
#define WPR_MAX  16
#define TH_MAX   32
#define UF_MAX   16
#define MODES_MAX 48
#define KB_MAX   48
#define TZ_MAX   128
#define WR_MAX   4

static int  g_req_seq = -1, g_req_page = -1;
static char g_req_status[96], g_req_app[64];
static int  g_req_new;

static uint32_t g_me_uid;
static int  g_me_admin, g_me_pw, g_live, g_installed, g_found_install;

static wallpaper_preset_t g_wpp[WPP_MAX];
static char g_wpp_name[WPP_MAX][40];
static int  g_nwpp, g_wp_preset, g_wp_mode, g_wpg[WPP_MAX];
static uint32_t g_wp_gen;
static char g_wp_file[160], g_wpr[WPR_MAX][160];
static int  g_nwpr;

static theme_t g_th[TH_MAX];
static int  g_nth, g_th_cur;

static int  g_text_size, g_smooth, g_font_ui, g_font_doc;
static int  g_uf_face[UF_MAX], g_nuf;
static char g_uf_path[UF_MAX][128], g_uf_name[UF_MAX][48];

static fb_info_t g_screen;
static int  g_can_change, g_nmodes, g_nbmodes;
static char g_boot_res[24];
static display_mode_t g_modes[MODES_MAX], g_bmodes[MODES_MAX];

static int  g_tb_style, g_tb_desks, g_vol, g_speed;
static char g_audio_dev[64], g_tp_desc[128], g_kb_cur[32];
int tp_tap_to_click = 1, tp_natural_scroll = 1;
static int  g_nkb;
static char g_kb_name[KB_MAX][24], g_kb_label[KB_MAX][48];

static int  g_net_prio, g_net_has, g_link, g_ndev, g_fw, g_ipv6;
static netif_t  g_nf;
static netdev_t g_nd;
static char g_nd_model[64], g_dhcp_state[32];

static wifi_radio_t* g_wr;               /* WR_MAX of them (big: their networks) */
static int  g_nwr;
static char g_wr_state[WR_MAX][24];

static uint32_t g_utc, g_local;
static int  g_keeps_utc, g_tz_cur, g_time_ok, g_ntz;
static rtc_datetime_t g_dt;
static tz_zone_t g_tz[TZ_MAX];
static char g_tz_label[TZ_MAX][64], g_tz_off[TZ_MAX][12];
static int  g_tz_summer[TZ_MAX];

static int  g_login_en, g_login_req, g_any_pw;
static user_t g_users[USERS_MAX];
static int  g_user_admin[USERS_MAX], g_user_pw[USERS_MAX], g_nusers;
static int  g_elev_pw, g_elev_min, g_home_redir;

static char g_host[64], g_build[24], g_commit[24];
static sysinfo_t g_si;
static int  g_sleep_ok, g_has_gpu;
static uint32_t g_heap_u, g_heap_t, g_heap_c, g_fs[4], g_disk_used, g_disk_cap;
static gpu_t g_gpu;
static char g_gpu_driver[24];

static int  g_up_found = -1, g_up_busy, g_up_result = 1;
static uint32_t g_up_done, g_up_total;
static char g_up_where[120], g_up_build[48];

static laptop_info_t g_pw;
static int  g_backlight = -1, g_usbc_haserr;
static char g_usbc_err[128];

/* a hex string's bytes */
static int hexbytes(const char* s, uint8_t* out, int max) {
    int n = 0;
    while (n < max && s[0] && s[1]) {
        unsigned v;
        if (sscanf(s, "%2x", &v) != 1) break;
        out[n++] = (uint8_t)v;
        s += 2;
    }
    return n;
}

static void parse(void) {
    const char* l;
    char a[160], b[160];

    if ((l = find("req", 0))) {
        int seq = 0, page = -1;
        sscanf(l, "%d %d", &seq, &page);
        if (seq != g_req_seq) {
            if (g_req_seq >= 0) g_req_new = 1;
            g_req_seq = seq;
            g_req_page = page;
            tabf(l, 1, g_req_status, sizeof(g_req_status));
            tabf(l, 2, g_req_app, sizeof(g_req_app));
        }
    }
    if ((l = find("me", 0))) sscanf(l, "%u %d %d", &g_me_uid, &g_me_admin, &g_me_pw);
    if ((l = find("live", 0))) sscanf(l, "%d %d %d", &g_live, &g_installed, &g_found_install);

    /* Wallpaper */
    if ((l = find("wp", 0))) { sscanf(l, "%d %d %u", &g_wp_preset, &g_wp_mode, &g_wp_gen); tabf(l, 1, g_wp_file, sizeof(g_wp_file)); }
    g_nwpp = 0;
    for (int i = 0; (l = find("wpp", i)) && g_nwpp < WPP_MAX; i++) {
        int k = 0, pix = 0;
        unsigned base = 0;
        sscanf(l, "%d %x %d", &k, &base, &pix);
        wallpaper_preset_t* p = &g_wpp[g_nwpp];
        memset(p, 0, sizeof(*p));
        tabf(l, 1, g_wpp_name[g_nwpp], sizeof(g_wpp_name[0]));
        p->name = g_wpp_name[g_nwpp];
        p->base = base;
        p->pixels = pix ? (const uint8_t*)1 : NULL;     /* (drawn from /proc/wpthumbs: sx_thumb) */
        g_nwpp++;
    }
    if ((l = find("wpg", 0))) {
        const char* s = l;
        for (int i = 0; i < g_nwpp; i++) {
            int v = i, used = 0;
            if (sscanf(s, " %d%n", &v, &used) == 1) s += used;
            g_wpg[i] = v;
        }
    }
    g_nwpr = 0;
    for (int i = 0; (l = find("wpr", i)) && g_nwpr < WPR_MAX; i++) tabf(l, 1, g_wpr[g_nwpr++], sizeof(g_wpr[0]));

    /* Themes */
    g_nth = 0;
    for (int i = 0; (l = find("th", i)) && g_nth < TH_MAX; i++) {
        theme_t* t = &g_th[g_nth];
        memset(t, 0, sizeof(*t));
        int k = 0, cur = 0;
        unsigned acc = 0, s[TH_SHADES] = { 0 };
        sscanf(l, "%d %d %x %x %x %x %x %x %x %x %x", &k, &cur, &acc, &s[0], &s[1], &s[2], &s[3], &s[4], &s[5], &s[6], &s[7]);
        t->accent = acc;
        for (int j = 0; j < TH_SHADES; j++) t->shade[j] = s[j];
        tabf(l, 1, t->name, sizeof(t->name));
        if (cur) g_th_cur = g_nth;
        g_nth++;
    }

    /* Fonts */
    if ((l = find("fonts", 0))) sscanf(l, "%d %d %d %d", &g_text_size, &g_smooth, &g_font_ui, &g_font_doc);
    g_nuf = 0;
    for (int i = 0; (l = find("uf", i)) && g_nuf < UF_MAX; i++) {
        sscanf(l, "%d", &g_uf_face[g_nuf]);
        tabf(l, 1, g_uf_path[g_nuf], sizeof(g_uf_path[0]));
        tabf(l, 2, g_uf_name[g_nuf], sizeof(g_uf_name[0]));
        g_nuf++;
    }

    /* Screen */
    if ((l = find("screen", 0))) {
        unsigned w = 0, h = 0;
        sscanf(l, "%u %u %d", &w, &h, &g_can_change);
        g_screen.width = w;
        g_screen.height = h;
        tabf(l, 1, g_boot_res, sizeof(g_boot_res));
    }
    g_nmodes = g_nbmodes = 0;
    for (int i = 0; (l = find("mode", i)) && g_nmodes < MODES_MAX; i++) { sscanf(l, "%d %d", &g_modes[g_nmodes].w, &g_modes[g_nmodes].h); g_nmodes++; }
    for (int i = 0; (l = find("bmode", i)) && g_nbmodes < MODES_MAX; i++) { sscanf(l, "%d %d", &g_bmodes[g_nbmodes].w, &g_bmodes[g_nbmodes].h); g_nbmodes++; }

    /* Taskbar, sound, mouse, keyboard */
    if ((l = find("tb", 0))) sscanf(l, "%d %d", &g_tb_style, &g_tb_desks);
    if ((l = find("vol", 0))) { sscanf(l, "%d", &g_vol); tabf(l, 1, g_audio_dev, sizeof(g_audio_dev)); }
    if ((l = find("mouse", 0))) { sscanf(l, "%d %d %d", &g_speed, &tp_tap_to_click, &tp_natural_scroll); tabf(l, 1, g_tp_desc, sizeof(g_tp_desc)); }
    if ((l = find("kbcur", 0))) kstrlcpy(g_kb_cur, l, sizeof(g_kb_cur));
    g_nkb = 0;
    for (int i = 0; (l = find("kb", i)) && g_nkb < KB_MAX; i++) {
        tabf(l, 1, g_kb_name[g_nkb], sizeof(g_kb_name[0]));
        tabf(l, 2, g_kb_label[g_nkb], sizeof(g_kb_label[0]));
        g_nkb++;
    }

    /* Network */
    if ((l = find("net", 0))) {
        char ip[16] = "", mk[16] = "", gw[16] = "", dn[16] = "";
        int conf = 0, dhcp = 0;
        sscanf(l, "%d %d %d %d %d %d %15s %15s %15s %15s", &g_net_prio, &g_net_has, &conf, &dhcp, &g_link, &g_ndev, ip, mk, gw, dn);
        memset(&g_nf, 0, sizeof(g_nf));
        g_nf.configured = conf;
        g_nf.dhcp = dhcp;
        str_to_ip4(ip, &g_nf.ip); str_to_ip4(mk, &g_nf.netmask); str_to_ip4(gw, &g_nf.gateway); str_to_ip4(dn, &g_nf.dns);
        tabf(l, 1, g_nd.ifname, sizeof(g_nd.ifname));
        tabf(l, 2, g_nd_model, sizeof(g_nd_model));
        tabf(l, 3, g_dhcp_state, sizeof(g_dhcp_state));
        g_nd.model = g_nd_model;
        g_nd.name = g_nd_model;
        g_nf.dev = g_net_has ? &g_nd : NULL;
    }
    if ((l = find("fw", 0))) sscanf(l, "%d %d", &g_fw, &g_ipv6);
    if (!g_wr) g_wr = (wifi_radio_t*)calloc(WR_MAX, sizeof(wifi_radio_t));
    g_nwr = 0;
    for (int i = 0; g_wr && (l = find("wr", i)) && g_nwr < WR_MAX; i++) {
        wifi_radio_t* r = &g_wr[g_nwr];
        int k = 0, nap = 0;
        sscanf(l, "%d %d", &k, &nap);
        r->nap = 0;
        tabf(l, 1, r->nd.ifname, sizeof(r->nd.ifname));
        tabf(l, 2, g_wr_state[g_nwr], sizeof(g_wr_state[0]));
        g_nwr++;
    }
    for (int i = 0; g_wr && (l = find("wap", i)); i++) {
        int rr = 0, k = 0, rssi = 0, wpa2 = 0, priv = 0;
        char bs[16] = "", ss[72] = "";
        if (sscanf(l, "%d %d %d %d %d %15s %71s", &rr, &k, &rssi, &wpa2, &priv, bs, ss) < 6 || rr < 0 || rr >= g_nwr) continue;
        wifi_radio_t* r = &g_wr[rr];
        if (r->nap >= WIFI_AP_MAX) continue;
        wifi_ap_t* ap = &r->aps[r->nap++];
        memset(ap, 0, sizeof(*ap));
        ap->rssi = rssi; ap->wpa2 = wpa2; ap->privacy = priv;
        hexbytes(bs, ap->bssid, 6);
        ap->ssid_len = strcmp(ss, "-") ? (uint8_t)hexbytes(ss, ap->ssid, 32) : 0;
    }

    /* Date & time */
    if ((l = find("time", 0))) {
        unsigned y = 0, mo = 0, d = 0, hh = 0, mi = 0, se = 0;
        sscanf(l, "%u %u %d %d %d %u %u %u %u %u %u", &g_utc, &g_local, &g_keeps_utc, &g_tz_cur, &g_time_ok, &y, &mo, &d, &hh, &mi, &se);
        g_dt.year = (uint16_t)y; g_dt.month = (uint8_t)mo; g_dt.day = (uint8_t)d;
        g_dt.hour = (uint8_t)hh; g_dt.minute = (uint8_t)mi; g_dt.second = (uint8_t)se;
    }
    g_ntz = 0;
    for (int i = 0; (l = find("tz", i)) && g_ntz < TZ_MAX; i++) {
        int k = 0;
        sscanf(l, "%d %d", &k, &g_tz_summer[g_ntz]);
        tabf(l, 1, g_tz_off[g_ntz], sizeof(g_tz_off[0]));
        tabf(l, 2, g_tz_label[g_ntz], sizeof(g_tz_label[0]));
        memset(&g_tz[g_ntz], 0, sizeof(g_tz[0]));
        g_tz[g_ntz].label = g_tz_label[g_ntz];
        g_tz[g_ntz].id = g_tz_label[g_ntz];
        g_ntz++;
    }

    /* Startup, users */
    if ((l = find("login", 0))) sscanf(l, "%d %d %d", &g_login_en, &g_login_req, &g_any_pw);
    g_nusers = 0;
    for (int i = 0; (l = find("user", i)) && g_nusers < USERS_MAX; i++) {
        user_t* u = &g_users[g_nusers];
        memset(u, 0, sizeof(*u));
        sscanf(l, "%u %d %d", &u->uid, &g_user_admin[g_nusers], &g_user_pw[g_nusers]);
        tabf(l, 1, u->name, sizeof(u->name));
        g_nusers++;
    }
    if ((l = find("elev", 0))) sscanf(l, "%d %d %d", &g_elev_pw, &g_elev_min, &g_home_redir);

    /* About */
    if ((l = find("host", 0))) kstrlcpy(g_host, l, sizeof(g_host));
    if ((l = find("si", 0))) {
        sscanf(l, "%d %u %d", &g_si.uefi, &g_si.mem_kb, &g_sleep_ok);
        tabf(l, 1, g_si.cpu_brand, sizeof(g_si.cpu_brand));
    }
    if ((l = find("heap", 0))) sscanf(l, "%u %u %u", &g_heap_u, &g_heap_t, &g_heap_c);
    if ((l = find("fsuse", 0))) sscanf(l, "%u %u %u %u", &g_fs[0], &g_fs[1], &g_fs[2], &g_fs[3]);
    g_has_gpu = 0;
    if ((l = find("gpu", 0))) {
        g_has_gpu = 1;
        tabf(l, 0, g_gpu.name, sizeof(g_gpu.name));             /* (find() is past the first tab) */
        tabf(l, 1, g_gpu_driver, sizeof(g_gpu_driver));
        g_gpu.driver = g_gpu_driver;
    }
    if ((l = find("disk", 0))) sscanf(l, "%u %u", &g_disk_used, &g_disk_cap);
    if ((l = find("build", 0))) { tabf(l, 0, g_build, sizeof(g_build)); tabf(l, 1, g_commit, sizeof(g_commit)); }

    /* System update */
    if ((l = find("upd", 0))) {
        sscanf(l, "%d %d %d %u %u", &g_up_found, &g_up_busy, &g_up_result, &g_up_done, &g_up_total);
        tabf(l, 1, g_up_where, sizeof(g_up_where));
        tabf(l, 2, g_up_build, sizeof(g_up_build));
    }

    /* Power & USB-C */
    if ((l = find("pw", 0))) {
        memset(&g_pw, 0, sizeof(g_pw));
        sscanf(l, "%d %d %d %d %d %d %d %d", &g_pw.runtime, &g_pw.battery_count, &g_pw.ac_present, &g_pw.ac_online, &g_pw.lid,
               &g_pw.brightness, &g_pw.brightness_pending, &g_backlight);
        for (int i = 0; (l = find("bat", i)) && i < LAPTOP_BATTERIES; i++) {
            laptop_battery_t* bt = &g_pw.batteries[i];
            int k = 0;
            sscanf(l, "%d %d %d %d %d %d %u %u %u", &k, &bt->present, &bt->valid, &bt->percent, &bt->minutes, &bt->unit,
                   &bt->state, &bt->full, &bt->remaining);
            tabf(l, 1, bt->model, sizeof(bt->model));
        }
        if ((l = find("usbc", 0))) {
            unsigned np = 0;
            sscanf(l, "%d %d %u %d", &g_pw.usbc.ready, &g_pw.usbc.failed, &np, &g_usbc_haserr);
            g_pw.usbc.num_ports = (uint8_t)(np < UCSI_PORT_MAX ? np : UCSI_PORT_MAX);
            g_pw.usbc.last_error = (ucsi_error_t)(g_usbc_haserr ? 1 : 0);
            tabf(l, 1, g_usbc_err, sizeof(g_usbc_err));
        }
        for (int i = 0; (l = find("port", i)) && i < UCSI_PORT_MAX; i++) {
            ucsi_port_t* p = &g_pw.usbc.ports[i];
            unsigned k = 0;
            sscanf(l, "%u %d %d %d %d %d %d %u %u %u", &k, &p->valid, &p->connected, &p->source, &p->mode, &p->charging,
                   &p->contract_valid, &p->millivolts, &p->milliamps, &p->milliwatts);
        }
    }
    (void)a; (void)b;
}

/* ── the window's requests ────────────────────────────────────────── */

int sx_request(int* page, char* status, int scap, char* app, int acap) {
    if (!g_req_new) return 0;
    g_req_new = 0;
    *page = g_req_page;
    kstrlcpy(status, g_req_status, (size_t)scap);
    kstrlcpy(app, g_req_app, (size_t)acap);
    return 1;
}

/* ── the kernel's functions, from what was read ───────────────────── */

/* Wallpaper: the presets' pictures, small (/proc/wpthumbs) */
static uint32_t* g_thumb[WPP_MAX];
static uint32_t* g_rthumb[WPR_MAX];
static int       g_tw, g_th_h;
static uint32_t  g_thumbs_key;

static void thumbs_read(void) {
    uint32_t key = g_wp_gen * 31u + (uint32_t)g_nwpr;
    for (int i = 0; i < g_nwpr; i++) for (const char* p = g_wpr[i]; *p; p++) key = key * 33u + (uint8_t)*p;
    if (key == g_thumbs_key && g_tw) return;
    g_thumbs_key = key;
    char* t = slurp("/proc/wpthumbs", 262144);
    if (!t) return;
    char** ln;
    int nl = split(t, &ln);
    for (int i = 0; i < WPP_MAX; i++) { free(g_thumb[i]); g_thumb[i] = NULL; }
    for (int i = 0; i < WPR_MAX; i++) { free(g_rthumb[i]); g_rthumb[i] = NULL; }
    for (int j = 0; j < nl; j++) {
        const char* l = ln[j];
        if (!strncmp(l, "size ", 5)) { sscanf(l + 5, "%d %d", &g_tw, &g_th_h); continue; }
        int rec = !strncmp(l, "wrt ", 4);
        if (!rec && strncmp(l, "wpt ", 4)) continue;
        int i = -1, used = 0;
        if (sscanf(l + 4, "%d %n", &i, &used) < 1 || i < 0 || i >= (rec ? WPR_MAX : WPP_MAX) || g_tw <= 0 || g_th_h <= 0) continue;
        const char* s = l + 4 + used;
        int n = g_tw * g_th_h;
        uint32_t* px = (uint32_t*)malloc((size_t)n * 4u);
        if (!px) continue;
        for (int k = 0; k < n; k++) {
            unsigned v = 0;
            if (s[0] && sscanf(s, "%6x", &v) == 1) s += 6;
            px[k] = v;
        }
        if (rec) g_rthumb[i] = px; else g_thumb[i] = px;
    }
    free(ln);
    free(t);
}

/* preset i's picture, (WP_THUMB_W / 2) x (WP_THUMB_H / 2): NULL if none */
const uint32_t* sx_thumb(int i, int* w, int* h) {
    thumbs_read();
    *w = g_tw; *h = g_th_h;
    return i >= 0 && i < WPP_MAX ? g_thumb[i] : NULL;
}

int  wallpaper_preset_count(void) { return g_nwpp; }
const wallpaper_preset_t* wallpaper_preset(int i) { return i >= 0 && i < g_nwpp ? &g_wpp[i] : NULL; }
int  wallpaper_current_preset(void) { return g_wp_preset; }
image_mode_t wallpaper_current_mode(void) { return (image_mode_t)g_wp_mode; }
const char* wallpaper_current_file(void) { return g_wp_file; }
uint32_t wallpaper_generation(void) { return g_wp_gen; }
int  wallpaper_gallery_preset(int slot) { return slot >= 0 && slot < g_nwpp ? g_wpg[slot] : 0; }
int  wallpaper_recent_count(void) { return g_nwpr; }
const char* wallpaper_recent(int i) { return i >= 0 && i < g_nwpr ? g_wpr[i] : ""; }
const uint32_t* wallpaper_recent_thumb(int i, int w, int h) {
    static uint32_t big[WP_THUMB_W * WP_THUMB_H];
    thumbs_read();
    if (i < 0 || i >= WPR_MAX || !g_rthumb[i] || w != WP_THUMB_W || h != WP_THUMB_H || g_tw * 2 != w || g_th_h * 2 != h) return NULL;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) big[y * w + x] = g_rthumb[i][(y / 2) * g_tw + x / 2];
    return big;
}
void wallpaper_recent_remove(int i) { sx_cmd(NULL, 0, "sysconf wallpaper forget %d", i); }
void wallpaper_set_preset(int i) { sx_cmd(NULL, 0, "sysconf wallpaper preset %d", i); }
int  wallpaper_set_file(const char* path, image_mode_t mode, char* err, uint32_t errlen) {
    char qp[300], m[160];
    (void)mode;
    int rc = sx_cmd(m, sizeof(m), "sysconf wallpaper file %s", q(path, qp, sizeof(qp)));
    if (rc && err) kstrlcpy(err, strncmp(m, "not a usable picture: ", 22) ? m : m + 22, errlen);
    return rc;
}
int  wallpaper_set_mode(image_mode_t mode, char* err, uint32_t errlen) {
    static const image_mode_t M[4] = { IMAGE_FILL, IMAGE_FIT, IMAGE_STRETCH, IMAGE_CENTER };
    int k = 0;
    for (int i = 0; i < 4; i++) if (M[i] == mode) k = i;
    return sx_cmd(err, (int)errlen, "sysconf wallpaper mode %d", k);
}
int  wallpaper_is_image_name(const char* name) {
    const char* dot = strrchr(name, '.');
    if (!dot) return 0;
    return !strcasecmp(dot, ".png") || !strcasecmp(dot, ".jpg") || !strcasecmp(dot, ".jpeg") || !strcasecmp(dot, ".bmp") || !strcasecmp(dot, ".gif");
}

/* Themes */
int  theme_count(void) { return g_nth; }
int  theme_current(void) { return g_th_cur; }
const theme_t* theme_get(int i) { return i >= 0 && i < g_nth ? &g_th[i] : NULL; }
int  theme_apply(int i) { return sx_cmd(NULL, 0, "sysconf theme apply %d", i); }
int  theme_install(const char* path, char* err, int cap) {
    char qp[300], m[160];
    if (sx_cmd(m, sizeof(m), "sysconf theme install %s", q(path, qp, sizeof(qp)))) { kstrlcpy(err, m, (size_t)cap); return -1; }
    for (int i = 0; i < g_nth; i++) if (!strcmp(g_th[i].name, m)) return i;
    return g_th_cur;
}
int  theme_export(int i, const char* name, const char* path) {
    char qp[300];
    (void)name;
    return sx_cmd(NULL, 0, "sysconf theme export %d %s", i, q(path, qp, sizeof(qp)));
}

/* Fonts: the system's (font_ui / font_doc are kport's: this window's own) */
int  sx_text_size(void) { return g_text_size; }
int  sx_smooth_text(void) { return g_smooth; }
int  sx_font_ui(void) { return g_font_ui; }
int  sx_font_doc(void) { return g_font_doc; }
int  font_user_count(void) { return g_nuf; }
int  font_user_face(int i) { return i >= 0 && i < g_nuf ? g_uf_face[i] : -1; }
static int uf(int face) { for (int i = 0; i < g_nuf; i++) if (g_uf_face[i] == face) return i; return -1; }
const char* font_user_name(int face) { int i = uf(face); return i < 0 ? "" : g_uf_name[i]; }
const char* font_user_path(int face) { int i = uf(face); return i < 0 ? "" : g_uf_path[i]; }
void gui_text_changed(void) {}

/* Screen */
const fb_info_t* sx_screen(void) { return &g_screen; }
int  display_can_change(void) { return g_can_change; }
int  display_modes(display_mode_t* out, int max) { int n = 0; for (; n < g_nmodes && n < max; n++) out[n] = g_modes[n]; return n; }
int  display_boot_modes(display_mode_t* out, int max) { int n = 0; for (; n < g_nbmodes && n < max; n++) out[n] = g_bmodes[n]; return n; }
int  display_set_mode(int w, int h) { return sx_cmd(NULL, 0, "sysconf screen mode %d %d", w, h); }
int  display_set_boot_mode(int w, int h) {
    char m[160];
    if (!sx_cmd(m, sizeof(m), "sysconf screen boot %d %d", w, h)) return 0;
    return strstr(m, "live CD") ? -2 : -1;
}
int  cfg_get(const char* path, const char* key, char* out, int cap) {
    (void)path;
    if (!strcmp(key, "boot_resolution") && g_boot_res[0]) { kstrlcpy(out, g_boot_res, (size_t)cap); return 1; }
    return 0;
}

/* Taskbar */
int  gui_taskbar_style(void) { return g_tb_style; }
/* the on-screen keyboard (gui/osk.h; the system has it) */
static int g_osk, g_osk_btn;
static uint32_t g_osk_at;
static void osk_ask(const char* what) {
    char m[64];
    if (sx_cmd(m, sizeof(m), "sysconf osk%s", what) != 0) return;
    const char* b = strstr(m, "button ");
    g_osk = strstr(m, "shown") != NULL;
    g_osk_btn = b && b[7] == '1';
    g_osk_at = timer_ms();
}
static void osk_look(void) { if (!g_osk_at || timer_ms() - g_osk_at > 500) osk_ask(""); }
int  osk_shown(void) { osk_look(); return g_osk; }
int  osk_button(void) { osk_look(); return g_osk_btn; }
void osk_show(int on) { osk_ask(on ? " show" : " hide"); }
void osk_set_button(int on) { osk_ask(on ? " button 1" : " button 0"); }
int  gui_taskbar_desks(void) { return g_tb_desks; }
void gui_set_taskbar_style(int style) { sx_cmd(NULL, 0, "sysconf taskbar style %d", style); }
void gui_set_taskbar_desks(int on) { sx_cmd(NULL, 0, "sysconf taskbar desks %d", on != 0); }

/* Sound and the pointer: dragged sliders send a value at most every 100 ms
 * (sx_volume_done / sx_speed_done send the last one) */
static int g_vol_local = -1, g_speed_local = -1;
static uint32_t g_vol_sent, g_speed_sent;
int  audio_get_volume(void) { return g_vol_local >= 0 ? g_vol_local : g_vol; }
void audio_set_volume(int percent) {
    g_vol_local = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    uint32_t now = __banana->ticks_ms();
    if (now - g_vol_sent >= 100) { g_vol_sent = now; sx_cmd(NULL, 0, "sysconf volume %d", g_vol_local); }
}
void sx_volume_done(void) {
    if (g_vol_local >= 0) sx_cmd(NULL, 0, "sysconf volume %d", g_vol_local);
    g_vol_local = -1;
}
const char* audio_device_name(void) { return g_audio_dev; }
void audio_beep(int hz, int ms) { (void)hz; (void)ms; sx_cmd(NULL, 0, "sysconf beep"); }
int  mouse_get_speed(void) { return g_speed_local >= 0 ? g_speed_local : g_speed; }
void mouse_set_speed(int speed) {
    g_speed_local = speed < 1 ? 1 : speed > 10 ? 10 : speed;
    uint32_t now = __banana->ticks_ms();
    if (now - g_speed_sent >= 100) { g_speed_sent = now; sx_cmd(NULL, 0, "sysconf mouse speed %d", g_speed_local); }
}
void sx_speed_done(void) {
    if (g_speed_local >= 0) sx_cmd(NULL, 0, "sysconf mouse speed %d", g_speed_local);
    g_speed_local = -1;
}
void touchpad_describe(char* out, int cap) { kstrlcpy(out, g_tp_desc, (size_t)cap); }

/* Keyboard */
const char* keyboard_layout_name(void) { return g_kb_cur; }
int  keyboard_layout_count(void) { return g_nkb; }
const char* keyboard_layout_at(int i, const char** label) {
    if (i < 0 || i >= g_nkb) { if (label) *label = ""; return ""; }
    if (label) *label = g_kb_label[i];
    return g_kb_name[i];
}
int  keyboard_set_layout(const char* name) { return sx_cmd(NULL, 0, "sysconf keyboard %s", name); }

/* Network */
void ip4_to_str(ip4_t ip, char out[16]) {
    snprintf(out, 16, "%u.%u.%u.%u", (unsigned)(ip >> 24) & 255, (unsigned)(ip >> 16) & 255, (unsigned)(ip >> 8) & 255, (unsigned)ip & 255);
}
int  str_to_ip4(const char* s, ip4_t* out) {
    unsigned a, b, c, d;
    char tail;
    if (!s || sscanf(s, "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) != 4 || a > 255 || b > 255 || c > 255 || d > 255) { *out = 0; return 0; }
    *out = IP4(a, b, c, d);
    return 1;
}
static int link_cb(struct netdev* nd) { (void)nd; return g_link; }
netif_t* net_if(void) { g_nd.link_up = g_link < 0 ? NULL : link_cb; return &g_nf; }
int  net_device_count(void) { return g_ndev; }
int  netconf_priority(void) { return g_net_prio; }
int  netconf_set_priority(int priority) {
    char m[160];
    if (sx_cmd(m, sizeof(m), "sysadm net priority %d", priority)) return -1;
    return strstr(m, "could not") ? -1 : 0;
}
const char* dhcp_state_str(void) { return g_dhcp_state; }
int  fw_enabled(void) { return g_fw; }
void fw_enable(int on) { sx_cmd(NULL, 0, "sysadm net firewall %s", on ? "on" : "off"); }
static uint32_t g_fw_read;
const sx_fw_t* sx_firewall(void) {
    static sx_fw_t f;
    if (g_fw_read && timer_ms() - g_fw_read < 1000) return &f;
    g_fw_read = timer_ms() | 1;
    memset(&f, 0, sizeof(f));
    FILE* in = fopen("/proc/net/firewall", "r");
    char l[256];
    while (in && fgets(l, sizeof(l), in)) {
        l[strcspn(l, "\n")] = 0;
        char* t;
        if (!strncmp(l, "Firewall: on", 12)) f.on = 1;
        else if (!strcmp(l, "  ping from outside: answered")) f.ping = 1;
        else if (!strncmp(l, "  rule ", 7) && (t = strstr(l, ": ")) && f.nrules < 64) snprintf(f.rule[f.nrules++], sizeof(f.rule[0]), "%s", t + 2);
        else if (!strncmp(l, "blocked: ", 9) && f.nlog < 6) snprintf(f.log[f.nlog++], sizeof(f.log[0]), "%s", l + 9);
    }
    if (in) fclose(in);
    return &f;
}
int sx_fw_order(char* msg, int cap, const char* order) {
    int rc = sx_cmd(msg, cap, "sysadm net firewall %s", order);
    g_fw_read = 0;
    return rc;
}
int  ipv6_enabled(void) { return g_ipv6; }
void ipv6_enable(int on) { sx_cmd(NULL, 0, "sysadm net ipv6 %s", on ? "on" : "off"); }
/* the manual address: 1 if it is kept for the next boots, -1 if refused (msg) */
int  sx_net_static(ip4_t ip, ip4_t mask, ip4_t gw, ip4_t dns, char* msg, int cap) {
    char v[4][16];
    ip4_t a[4] = { ip, mask, gw, dns };
    for (int i = 0; i < 4; i++) { if (a[i]) ip4_to_str(a[i], v[i]); else strcpy(v[i], "-"); }
    char m[160];
    if (sx_cmd(m, sizeof(m), "sysadm net static %s %s %s %s", v[0], v[1], v[2], v[3])) { kstrlcpy(msg, m, (size_t)cap); return -1; }
    return strstr(m, "kept") != NULL;
}

/* Wi-Fi: the radios by number */
int  sx_radios(void) { return g_nwr; }
wifi_radio_t* sx_radio(int i) { return g_wr && i >= 0 && i < g_nwr ? &g_wr[i] : NULL; }
static int radio_no(const wifi_radio_t* r) { return g_wr && r >= g_wr && r < g_wr + g_nwr ? (int)(r - g_wr) : 0; }
const char* wifi_state_name(const wifi_radio_t* r) { return g_wr_state[radio_no(r)]; }
int  wifi_scan(wifi_radio_t* r) { return sx_cmd(NULL, 0, "sysconf wifi scan %d", radio_no(r)); }
void wifi_disconnect(wifi_radio_t* r) { sx_cmd(NULL, 0, "sysconf wifi disconnect %d", radio_no(r)); }
int  sx_wifi_connect(wifi_radio_t* r, const wifi_ap_t* ap, const char* password) {
    char path[160];
    if (sx_secret(path, sizeof(path), password, NULL)) return -1;
    const uint8_t* b = ap->bssid;
    int rc = sx_cmd(NULL, 0, "sysconf wifi connect %d %02x%02x%02x%02x%02x%02x %s", radio_no(r), b[0], b[1], b[2], b[3], b[4], b[5], path);
    unlink(path);                                /* (the command deleted it - unless it never read it) */
    return rc;
}

/* Date & time: the clock, as of the last read (a second ago at most) */
uint32_t rtc_now_utc(void) { return g_utc; }
uint32_t rtc_now(void) { return g_local; }
int  sx_read_datetime(rtc_datetime_t* out) { *out = g_dt; return g_time_ok ? 0 : -1; }
int  rtc_keeps_utc(void) { return g_keeps_utc; }
void rtc_set_keeps_utc(int on) { sx_cmd(NULL, 0, "sysadm time utc %d", on != 0); }
int  rtc_set_time(uint32_t t) { return sx_cmd(NULL, 0, "sysadm time set %u", t); }
static int leap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
static const uint8_t MDAYS[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
void rtc_split_time(uint32_t t, rtc_datetime_t* out) {
    uint32_t days = t / 86400u, s = t % 86400u;
    int y = 1970;
    while (days >= (uint32_t)(365 + leap(y))) { days -= (uint32_t)(365 + leap(y)); y++; }
    int m = 0;
    while (m < 11 && days >= (uint32_t)(MDAYS[m] + (m == 1 && leap(y)))) { days -= (uint32_t)(MDAYS[m] + (m == 1 && leap(y))); m++; }
    out->year = (uint16_t)y; out->month = (uint8_t)(m + 1); out->day = (uint8_t)(days + 1);
    out->hour = (uint8_t)(s / 3600); out->minute = (uint8_t)(s / 60 % 60); out->second = (uint8_t)(s % 60);
}
uint32_t rtc_make_time(int year, int month, int day, int hour, int minute, int second) {
    uint32_t days = 0;
    for (int y = 1970; y < year; y++) days += (uint32_t)(365 + leap(y));
    for (int m = 1; m < month && m <= 12; m++) days += (uint32_t)(MDAYS[m - 1] + (m == 2 && leap(year)));
    days += (uint32_t)(day - 1);
    return days * 86400u + (uint32_t)(hour * 3600 + minute * 60 + second);
}
void rtc_format(uint32_t t, char* out, int cap) {
    rtc_datetime_t d;
    rtc_split_time(t, &d);
    snprintf(out, (size_t)cap, "%04u-%02u-%02u %02u:%02u:%02u", d.year, d.month, d.day, d.hour, d.minute, d.second);
}
int  tz_count(void) { return g_ntz; }
int  tz_current(void) { return g_tz_cur; }
const tz_zone_t* tz_get(int i) { return i >= 0 && i < g_ntz ? &g_tz[i] : (g_ntz ? &g_tz[0] : NULL); }
int  tz_is_summer(int i, uint32_t utc) { (void)utc; return i >= 0 && i < g_ntz ? g_tz_summer[i] : 0; }
const char* sx_tz_offset(int i) { return i >= 0 && i < g_ntz ? g_tz_off[i] : ""; }
int  tz_set(int i) { return sx_cmd(NULL, 0, "sysadm time zone %d", i); }

/* Startup */
int  sx_svc(const char* name, int* port, int* running) {
    const char* l;
    for (int i = 0; (l = find("svc", i)); i++) {
        char nm[16];
        int on = 0;
        *port = 0; *running = 0;
        if (sscanf(l, "%15s %d %d %d", nm, &on, port, running) == 4 && !strcmp(nm, name)) return on;
    }
    return 0;
}
static int svc_running(const char* n) { int p, r; sx_svc(n, &p, &r); return r; }
int  httpd_running(void) { return svc_running("httpd"); }
int  sshd_running(void) { return svc_running("sshd"); }
int  rdpd_running(void) { return svc_running("rdpd"); }
static int svc_start(const char* n, char* err, int cap) {
    char m[160];
    if (!sx_cmd(m, sizeof(m), "sysadm service %s start", n)) return 0;
    size_t k = strlen(n);
    kstrlcpy(err, !strncmp(m, n, k) && m[k] == ':' ? m + k + 2 : m, (size_t)cap);
    return -1;
}
int  httpd_start(uint16_t port, char* err, int cap) { (void)port; return svc_start("httpd", err, cap); }
int  sshd_start(uint16_t port, char* err, int cap) { (void)port; return svc_start("sshd", err, cap); }
int  rdpd_start(uint16_t port, char* err, int cap) { (void)port; return svc_start("rdpd", err, cap); }
void httpd_stop(void) { sx_cmd(NULL, 0, "sysadm service httpd stop"); }
void sshd_stop(void) { sx_cmd(NULL, 0, "sysadm service sshd stop"); }
void rdpd_stop(void) { sx_cmd(NULL, 0, "sysadm service rdpd stop"); }
void sx_svc_boot(const char* name, int on) { sx_cmd(NULL, 0, "sysadm service %s boot-%s", name, on ? "on" : "off"); }
int  login_enabled(void) { return g_login_en; }
int  login_required(void) { return g_login_req; }
void login_set_enabled(int on) { sx_cmd(NULL, 0, "sysadm login %s", on ? "on" : "off"); }
int  users_any_password(void) { return g_any_pw; }

/* Users and passwords */
uint32_t session_uid(void) { return g_me_uid; }
const user_t* session_user(void) { for (int i = 0; i < g_nusers; i++) if (g_users[i].uid == g_me_uid) return &g_users[i]; return NULL; }
int  users_people(const user_t** out, int max) { int n = 0; for (; n < g_nusers && n < max; n++) out[n] = &g_users[n]; return n; }
int  user_is_admin(uint32_t uid) {
    for (int i = 0; i < g_nusers; i++) if (g_users[i].uid == uid) return g_user_admin[i];
    return uid == g_me_uid ? g_me_admin : 0;
}
int  passwd_is_set(const char* user) {
    for (int i = 0; i < g_nusers; i++) if (!strcmp(g_users[i].name, user)) return g_user_pw[i];
    return g_me_pw;
}
int  user_add(const char* name, const char* full, int admin, char* err, int ecap) { (void)full; return sx_cmd(err, ecap, "sysadm user add %s %d", name, admin != 0); }
int  user_del(const char* name, int rm, char* err, int ecap) { (void)rm; return sx_cmd(err, ecap, "sysadm user del %s", name); }
int  user_set_admin(const char* name, int admin, char* err, int ecap) { return sx_cmd(err, ecap, "sysadm user admin %s %d", name, admin != 0); }
/* one's own password (the current one checked by the kernel), another user's (an administrator's) */
int  sx_passwd_self(const char* current, const char* pw, char* msg, int cap) {
    char path[160];
    if (sx_secret(path, sizeof(path), current, pw)) { kstrlcpy(msg, _("Could not save the password"), (size_t)cap); return -1; }
    int rc = sx_cmd(msg, cap, "sysconf passwd %s", path);
    unlink(path);
    return rc;
}
int  sx_passwd_user(const char* user, const char* pw, char* msg, int cap) {
    char path[160];
    if (sx_secret(path, sizeof(path), "", pw)) { kstrlcpy(msg, _("Could not save the password"), (size_t)cap); return -1; }
    int rc = sx_cmd(msg, cap, "sysadm passwd %s %s", user, path);
    unlink(path);
    return rc;
}
int  elevate_gui_wants_password(void) { return g_elev_pw; }
int  elevate_remember_minutes(void) { return g_elev_min; }
void elevate_set_gui_password(int on) { sx_cmd(NULL, 0, "sysadm elevate password %d", on != 0); }
void elevate_set_remember_minutes(int minutes) { sx_cmd(NULL, 0, "sysadm elevate minutes %d", minutes); }
int  home_redirect_enabled(void) { return g_home_redir; }
void home_redirect_set(int on) { sx_cmd(NULL, 0, "sysadm homeredirect %d", on != 0); }

/* About */
const char* hostname_get(void) { return g_host; }
int  hostname_set(const char* name) {
    char m[160];
    if (!sx_cmd(m, sizeof(m), "sysadm hostname %s", name[0] ? name : "\"\"")) return 0;
    return strstr(m, "letters") ? -1 : -2;
}
const sysinfo_t* sysinfo_get(void) { return &g_si; }
int  sysinfo_live_boot(void) { return g_live; }
uint32_t kheap_used_bytes(void) { return g_heap_u; }
uint32_t kheap_total_bytes(void) { return g_heap_t; }
uint32_t fs_evictable_bytes(void) { return g_heap_c; }
uint32_t fs_used_files(void) { return g_fs[0]; }
uint32_t fs_max_files(void) { return g_fs[1]; }
uint32_t fs_used_dirs(void) { return g_fs[2]; }
uint32_t fs_max_dirs(void) { return g_fs[3]; }
gpu_t* gpu_active(void) { return g_has_gpu ? &g_gpu : NULL; }
int  fsdisk_is_installed(void) { return g_installed; }
int  fsdisk_find_install(ata_disk_t* out) { (void)out; return g_found_install; }
void fsdisk_space(uint64_t* used, uint64_t* cap) { *used = (uint64_t)g_disk_used << 20; *cap = (uint64_t)g_disk_cap << 20; }
const char* banana_build(void) { return g_build; }
const char* banana_commit(void) { return g_commit; }
int  acpi_s3_status(char* reason, int cap) { if (cap > 0) reason[0] = 0; return g_sleep_ok ? 0 : -1; }
int  acpi_s3_suspend(unsigned seconds, char* reason, int cap) { (void)seconds; return sx_cmd(reason, cap, "sysconf sleep"); }
void shell_power(int restart) { (void)restart; sx_cmd(NULL, 0, "sysconf restart"); }

/* System update */
int  sx_up_found(void) { return g_up_found; }
int  sx_up_busy(void) { return g_up_busy; }
int  sx_up_result(void) { return g_up_result; }
const char* sx_up_where(void) { return g_up_where; }
const char* sx_up_build(void) { return g_up_build; }

static sx_newest_t g_new = { .got = -2 };
static struct timespec g_new_at;                /* the last look began: what the service said before it is old */
const sx_newest_t* sx_newest(void) { return &g_new; }

static void newest_line(void* ctx, const char* s) {
    sx_newest_t* n = (sx_newest_t*)ctx;
    char what[8];
    if (sscanf(s, "%7s %d %d %11s", what, &n->build, &n->mb, n->date) == 4 && (!strcmp(what, "newer") || !strcmp(what, "same"))) n->got = what[0] == 'n';
    else if (!strcmp(s, "none")) n->got = 0;
    else if (!strncmp(s, "error ", 6)) kstrlcpy(n->text, s + 6, sizeof(n->text));
}
static int newest_worker(void* arg) {
    (void)arg;
    static char* const argv[] = { "/bin/update", "--check", "--plain", NULL };
    sx_newest_t n = { .got = -1 };
    if (kport_run(argv, NULL, newest_line, &n) < 0) kstrlcpy(n.text, "/bin/update does not start", sizeof(n.text));
    g_new = n;
    return 0;
}
void sx_newest_look(void) {
    if (g_new.looking) return;
    clock_gettime(CLOCK_REALTIME, &g_new_at);
    g_new.looking = 1;
    if (banana_thread(newest_worker, NULL) < 0) { g_new.looking = 0; g_new.got = -1; }
}

/* (apps/setup/main.c, state(): "STAGE DONE TOTAL BUILD PID<tab>TEXT") */
int sx_net_up(sx_net_up_t* s) {
    char b[400];
    int pid = 0, fd = open("/run/update/state", O_RDONLY);
    struct stat st;
    memset(s, 0, sizeof(*s));
    if (fd < 0) return 0;
    ssize_t n = read(fd, b, sizeof(b) - 1);
    int bad = n <= 0 || fstat(fd, &st) != 0;
    close(fd);
    if (bad) return 0;
    b[n] = 0;
    b[strcspn(b, "\n")] = 0;
    char* t = strchr(b, '\t');
    if (!t) return 0;
    *t++ = 0;
    if (sscanf(b, "%11s %d %d %d %d", s->stage, &s->done, &s->total, &s->build, &pid) != 5) return 0;
    kstrlcpy(s->text, t, sizeof(s->text));
    int ended = !strcmp(s->stage, "done") || !strcmp(s->stage, "error") || !strcmp(s->stage, "stopped") || !strcmp(s->stage, "same");
    if (!strcmp(s->stage, "done")) return s->build > atoi(g_build);          /* (until the restart it asks for) */
    if (ended) return st.st_mtim.tv_sec > g_new_at.tv_sec || (st.st_mtim.tv_sec == g_new_at.tv_sec && st.st_mtim.tv_nsec > g_new_at.tv_nsec);
    s->running = pid > 0 && (kill(pid, 0) == 0 || errno == EPERM);
    return s->running;
}

/* repod copies the system's apps to the disk (apps/repod/image.c): how far,
 * in MB; 0: it does not */
int sx_copying(int* done, int* all) {
    char b[32];
    int fd = open("/var/lib/pkg/copying", O_RDONLY);
    ssize_t n = fd < 0 ? 0 : read(fd, b, sizeof(b) - 1);
    if (fd >= 0) close(fd);
    b[n > 0 ? n : 0] = 0;
    return sscanf(b, "%d %d", done, all) == 2;
}
int sx_update_daily(void) {
    char b[400];
    int fd = open("/etc/update.conf", O_RDONLY);
    ssize_t n = fd < 0 ? 0 : read(fd, b, sizeof(b) - 1);
    if (fd >= 0) close(fd);
    b[n > 0 ? n : 0] = 0;
    for (char* p = b; (p = strstr(p, "check=no")); p++) if (p == b || p[-1] == '\n') return 0;
    return 1;
}
void fsdisk_progress(uint32_t* done, uint32_t* total) { *done = g_up_done; *total = g_up_total; }

/* Power & USB-C */
void laptop_get_info(laptop_info_t* out) { *out = g_pw; }
int  gpu_backlight(int percent) { (void)percent; return g_backlight; }
int  gpu_backlight_step(int delta) { return sx_cmd(NULL, 0, "sysconf backlight %d", delta); }
const char* sx_usbc_error(void) { return g_usbc_err; }

/* Apps (/proc/sysapps: it counts the apps' files, so only when asked) */
static sx_app_t g_apps[64];
static int g_napps;
int  sx_apps(sx_app_t* out, int max, int* busy) {
    char* t = slurp("/proc/sysapps", 16384);
    *busy = 0;
    if (!t) return 0;
    char** ln;
    int nl = split(t, &ln), n = 0;
    for (int j = 0; j < nl; j++) {
        const char* l = ln[j];
        if (!strncmp(l, "busy ", 5)) { *busy = atoi(l + 5); continue; }
        if (strncmp(l, "app ", 4) || n >= 64) continue;
        sx_app_t* a = &g_apps[n];
        memset(a, 0, sizeof(*a));
        sscanf(l + 4, "%u %u %d", &a->bytes, &a->files, &a->is_auto);
        tabf(l, 1, a->name, sizeof(a->name));
        tabf(l, 2, a->title, sizeof(a->title));
        tabf(l, 3, a->version, sizeof(a->version));
        tabf(l, 4, a->type, sizeof(a->type));
        tabf(l, 5, a->category, sizeof(a->category));
        tabf(l, 6, a->author, sizeof(a->author));
        tabf(l, 7, a->newer, sizeof(a->newer));
        tabf(l, 8, a->description, sizeof(a->description));
        n++;
    }
    free(ln);
    free(t);
    if (*busy) return 0;
    g_napps = n;
    for (int i = 0; i < n && i < max; i++) out[i] = g_apps[i];
    return n < max ? n : max;
}
int  repo_is_auto(const char* name) { for (int i = 0; i < g_napps; i++) if (!strcmp(g_apps[i].name, name)) return g_apps[i].is_auto; return 0; }
int  repo_remove(const char* name, char* msg, int mcap) { return sx_cmd(msg, mcap, "sysadm app remove %s", name); }
/* the running copies of an app: /proc/sysload's `app ID PID THREADS MEM NAME` */
int  sx_app_running(const char* name, int* ids, int max) {
    const char* l;
    int k = 0;
    for (int i = 0; (l = kport_find("app", i)); i++) {
        int id = 0, pid = 0, th = 0, used = 0;
        unsigned mem = 0;
        if (sscanf(l, "%d %d %d %u %n", &id, &pid, &th, &mem, &used) < 4) continue;
        if (strcmp(l + used, name)) continue;
        if (ids && k < max) ids[k] = id;
        k++;
    }
    return k;
}
int  app_kill(int id) { return kport_cmd("taskctl end %d", id); }
int  pkg_run(const char* name, int argc, char** argv, int from_desktop, char* err, int ecap) {
    (void)from_desktop;
    return __banana->app_run(name, argc, argv, err, ecap) < 0 ? -1 : 0;
}
int  gui_open_notepad(const char* path) {
    char* av[1] = { (char*)path };
    char err[96];
    return __banana->app_run("notepad", 1, av, err, sizeof(err)) >= 0;
}

/* a folder and those above it */
int  fs_mkdir_p(const char* path) {
    char p[256];
    kstrlcpy(p, path, sizeof(p));
    for (char* s = p + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(p, 0755); *s = '/'; }
    return mkdir(p, 0755) == 0 || access(p, F_OK) == 0 ? 0 : -1;
}
