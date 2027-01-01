/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * The system's settings without their window (that is apps/settings, in
 * ring 3): what it shows, as text in /proc/sysconf, /proc/sysapps and
 * /proc/wpthumbs, and what it changes, with two commands -
 *
 *   sysconf ...   the desktop user's own preferences: wallpaper, theme,
 *                 fonts, taskbar, sound, mouse, keyboard, language, screen,
 *                 brightness, Wi-Fi, one's own password (the desktop's user
 *                 or root, as before: the window was the desktop's)
 *   sysadm ...    what changes the system for everyone: the network, the
 *                 clock, what starts at boot, users, apps, the system update,
 *                 the PC's name (an administrator: kernel/elevate.c asks)
 *
 * and what stayed in the kernel because the rest of it uses it:
 * settings_boot() (applies /etc/settings.conf), settings_set / _get,
 * settings_install_font (deskctl font, sysconf font install).
 */
#include "settings.h"
#include "sysconf.h"
#include "setupctl.h"
#include "svc.h"
#include "../net/firewall.h"
#include "../net/ipv6.h"
#include "../net/wifi.h"
#include "../net/net.h"
#include "../net/netconf.h"
#include "../net/netpolicy.h"
#include "../net/httpd.h"
#include "../net/sshd.h"
#include "../net/rdpd.h"
#include "../shell/shell.h"
#include "i18n.h"
#include "theme.h"
#include "hostname.h"
#include "gfx.h"
#include "display.h"
#include "gpu.h"
#include "buildinfo.h"
#include "kstring.h"
#include "serial.h"
#include "terminal.h"
#include "kheap.h"
#include "timer.h"
#include "fs.h"
#include "config.h"
#include "audio.h"
#include "keyboard.h"
#include "usb.h"
#include "wallpaper.h"
#include "wallpaper_data.h"
#include "wallpaper_gallery.h"
#include "sysinfo.h"
#include "rtc.h"
#include "passwd.h"
#include "fsdisk.h"
#include "login.h"
#include "touchpad.h"
#include "osk.h"
#include "font.h"
#include "fb.h"
#include "gui.h"
#include "image.h"
#include "pkg.h"
#include "repo.h"
#include "app.h"
#include "task.h"
#include "tz.h"
#include "acpi_sleep.h"
#include "laptop.h"
#include "users.h"
#include "elevate.h"
#include "../usb/ucsi.h"

void shell_power(int reboot);

/* ── /etc/settings.conf ── */

void settings_set(const char* key, const char* value) {
    if (cfg_set(CFG_SETTINGS, key, value, "# Banana OS settings (the Settings app writes this)\n") == 0) cfg_persist();
}
int settings_get(const char* key, char* out, int cap) { return cfg_get(CFG_SETTINGS, key, out, cap); }

static int is_ttf(const char* n) {
    uint32_t l = (uint32_t)strlen(n);
    return l > 4 && (!strcmp(n + l - 4, ".ttf") || !strcmp(n + l - 4, ".TTF"));
}

/* a .ttf file becomes an installed font (copied to FONT_DIR with the
 * system's rights, as the desktop's own Settings did) */
int settings_install_font(const char* path, char* msg, int cap) {
    const char* b = strrchr(path, '/');
    b = b ? b + 1 : path;
    char dst[FS_PATH_LEN], err[96];
    int from = fs_find_file(path);                       /* (who asks has to be allowed to read it: what follows has the system's rights) */
    if (from < 0 || !fs_access_entry(0, from, 4)) { ksnprintf(msg, (uint32_t)cap, "cannot read %s", path); return -1; }
    ksnprintf(dst, sizeof(dst), "%s/%s", FONT_DIR, b);
    int copied = 0;
    if (strcmp(dst, path) != 0) {
        if (fs_find_file(dst) >= 0) {
            int have = font_user_find(dst);
            if (have >= 0) { ksnprintf(msg, (uint32_t)cap, "%s is installed already", font_user_name(have)); return -1; }
        }
        const fs_cred_t* oc = fs_cred_swap(NULL);
        fs_mkdir_p(FONT_DIR);
        int rc = fs_copy(path, dst);
        fs_cred_swap(oc);
        if (rc < 0) { ksnprintf(msg, (uint32_t)cap, "could not copy it to %s", FONT_DIR); return -1; }
        copied = 1;
    }
    int face = font_user_load(dst, err, sizeof(err));
    if (face < 0) {
        if (copied) { const fs_cred_t* oc = fs_cred_swap(NULL); fs_delete(dst, 0); fs_cred_swap(oc); }
        ksnprintf(msg, (uint32_t)cap, "%s: %s", b, err);
        return -1;
    }
    ksnprintf(msg, (uint32_t)cap, "Installed %s - choose where it is used in Settings > Fonts", font_user_name(face));
    return 0;
}

void settings_boot(void) {
    char v[32];
    i18n_boot();                        /* the language (English unless chosen) */
    gpu_radeon_boot();                  /* the experimental Radeon driver, when asked for */
    if (cfg_get(CFG_SETTINGS, "volume", v, sizeof(v))) {
        uint32_t n = 0;
        if (k_parse_u32(v, &n) && n <= 100) audio_set_volume((int)n);
    }
    if (cfg_get(CFG_SETTINGS, "keyboard", v, sizeof(v))) keyboard_set_layout(v);
    rtc_boot();                         /* whether the clock chip keeps UTC */
    tz_boot();                          /* the time zone */
    if (cfg_get(CFG_SETTINGS, "tp_tap", v, sizeof(v))) tp_tap_to_click = strcmp(v, "0") != 0;
    if (cfg_get(CFG_SETTINGS, "tp_natural", v, sizeof(v))) tp_natural_scroll = strcmp(v, "0") != 0;
    if (cfg_get(CFG_SETTINGS, "mouse_speed", v, sizeof(v))) {
        uint32_t n = 0;
        if (k_parse_u32(v, &n)) mouse_set_speed((int)n);
    }
    if (cfg_get(CFG_SETTINGS, "ui_font", v, sizeof(v))) gfx_set_smooth_text(strcmp(v, "classic") != 0);
    {
        static int idx[64];
        int n = fs_list_files(FONT_DIR, idx, 64);
        for (int i = 0; i < n && i < 64; i++) {
            fs_file_t* f = fs_file_info(idx[i]);
            char p[FS_PATH_LEN], err[96];
            if (!f || !is_ttf(f->name)) continue;
            ksnprintf(p, sizeof(p), "%s/%s", FONT_DIR, f->name);
            if (font_user_load(p, err, sizeof(err)) < 0) klog("fonts: %s: %s\n", p, err);
        }
        char p[FS_PATH_LEN];
        if (cfg_get(CFG_SETTINGS, "ui_face", p, sizeof(p)) && p[0])
            font_set_ui(!strcmp(p, "mono") ? FONT_MONO : font_user_find(p));
        if (cfg_get(CFG_SETTINGS, "doc_font", p, sizeof(p)) && p[0]) font_set_doc(font_user_find(p));
    }
    if (cfg_get(CFG_SETTINGS, "text_size", v, sizeof(v))) {
        uint32_t n = 0;
        if (k_parse_u32(v, &n)) gfx_set_text_size((int)n);
    }
    if (cfg_get(CFG_SETTINGS, "resolution", v, sizeof(v))) {       /* "1024x768" */
        uint32_t w = 0, h = 0;
        const char* xp = strchr(v, 'x');
        if (xp && k_parse_u32(v, &w) && k_parse_u32(xp + 1, &h)) display_set_mode((int)w, (int)h);
    }
}

/* ── the window's requests: a page, a message (gui.c, `settings PAGE`) ── */

static uint32_t g_req_seq;
static int      g_req_page = -1;
static char     g_req_status[96], g_req_app[PKG_NAME_MAX];

void sysconf_request(int page, const char* status, const char* app) {
    g_req_page = page;
    kstrlcpy(g_req_status, status ? status : "", sizeof(g_req_status));
    kstrlcpy(g_req_app, app ? app : "", sizeof(g_req_app));
    g_req_seq++;
}

/* ── the system update (it runs in a kernel task: it writes the disk) ── */

static char         g_up_where[120], g_up_build[48];
static int          g_up_found = -1;
static volatile int g_up_busy;
static volatile int g_up_result = 1;      /* 1 none yet, 2 already the same, else an FSDISK_ code */

static const char* const UP_FILES[] = { "/home/banana/Downloads/Banana_OS.iso", "/home/banana/Banana_OS.iso",
                                        "/mnt/usb/Banana_OS.iso", "/mnt/usb1/Banana_OS.iso" };

static void up_scan(void) {
    if (g_up_busy) return;
    g_up_found = fsdisk_source_info(g_up_where, sizeof(g_up_where), g_up_build, sizeof(g_up_build));
    for (unsigned i = 0; !g_up_found && !fsdisk_update_file()[0] && i < sizeof(UP_FILES) / sizeof(UP_FILES[0]); i++)
        if (fs_find_file(UP_FILES[i]) >= 0 && fsdisk_set_update_file(UP_FILES[i]) == FSDISK_OK)
            g_up_found = fsdisk_source_info(g_up_where, sizeof(g_up_where), g_up_build, sizeof(g_up_build));
    g_up_result = 1;
}

static void up_task(void) {
    ata_disk_t d;
    int rc;
    if (!fsdisk_find_install(&d)) rc = FSDISK_ERR_NO_INSTALL;
    else {
        int same = fsdisk_compare_boot();
        rc = same == 1 ? 2 : same < 0 ? same : fsdisk_update_on(&d);
    }
    g_up_result = rc;
    g_up_busy = 0;
}

/* ── text out ── */

typedef struct { char* p; uint32_t n, cap; } out_t;
static void put(out_t* o, const char* fmt, ...) {
    if (o->n + 1 >= o->cap) return;
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    int k = kvsnprintf(o->p + o->n, o->cap - o->n, fmt, ap);
    __builtin_va_end(ap);
    if (k > 0) o->n += (uint32_t)k < o->cap - o->n ? (uint32_t)k : o->cap - o->n - 1;
}
/* a text field: tabs and newlines out */
static const char* clean(const char* s, char* buf, int cap) {
    int k = 0;
    for (; s && *s && k < cap - 1; s++) buf[k++] = *s == '\t' || *s == '\n' || *s == '\r' ? ' ' : *s;
    buf[k] = 0;
    return buf;
}

static int rc_on(const char* name) {
    char v[8];
    return cfg_get(CFG_SERVICES, name, v, sizeof(v)) && strcmp(v, "yes") == 0;
}
static uint16_t rc_port(const char* name, uint16_t def) {
    char key[32], v[8];
    uint32_t n;
    ksnprintf(key, sizeof(key), "%s_port", name);
    if (cfg_get(CFG_SERVICES, key, v, sizeof(v)) && k_parse_u32(v, &n) && n > 0 && n < 65536) return (uint16_t)n;
    return def;
}
static void rc_set(const char* name, int on, uint16_t port) {
    cfg_set(CFG_SERVICES, name, on ? "yes" : NULL, RC_CONF_HEADER);
    if (port) {
        char key[32], v[8];
        ksnprintf(key, sizeof(key), "%s_port", name);
        ksnprintf(v, sizeof(v), "%u", port);
        cfg_set(CFG_SERVICES, key, on ? v : NULL, RC_CONF_HEADER);
    }
    cfg_persist();
}

static wifi_radio_t* radio_at(int want) {
    int at = 0;
    for (int i = 0; i < net_device_count(); i++) {
        wifi_radio_t* r = wifi_from_device(net_device_at(i));
        if (r && at++ == want) return r;
    }
    return NULL;
}

/* /proc/nettray: what the network panel (apps/nettray) shows - the active
 * network, every adapter, the Wi-Fi radios and the networks they found */
void sysconf_net_print(char* buf, uint32_t cap) {
    out_t o = { buf, 0, cap };
    char a[128];
    buf[0] = 0;
    netif_t* nf = net_if();
    if (nf && nf->dev) {
        char ip[16], mk[16], gw[16], dn[16];
        ip4_to_str(nf->ip, ip); ip4_to_str(nf->netmask, mk); ip4_to_str(nf->gateway, gw); ip4_to_str(nf->dns, dn);
        put(&o, "net %d %d %s %s %s %s %u\t%s\n", nf->configured, nf->dhcp, ip, mk, gw, dn, nf->lease_s, nf->dev->ifname);
    } else put(&o, "net 0 0 0.0.0.0 0.0.0.0 0.0.0.0 0.0.0.0 0\t\n");
    for (int i = 0; i < net_device_count(); i++) {
        netdev_t* d = net_device_at(i);
        if (!d || !d->present) continue;
        int link = d->link_up ? d->link_up(d) != 0 : -1;
        put(&o, "nd %d %d %d %d %d %u %u %02x%02x%02x%02x%02x%02x\t%s\t%s\n", i, nf && d == nf->dev, d->is_wifi != 0, d->is_usb != 0, link,
            d->rx_bytes, d->tx_bytes, d->mac[0], d->mac[1], d->mac[2], d->mac[3], d->mac[4], d->mac[5], d->ifname,
            clean(d->model ? d->model : d->name ? d->name : "", a, sizeof(a)));
    }
    for (int r = 0; ; r++) {
        wifi_radio_t* w = radio_at(r);
        if (!w) break;
        put(&o, "wr %d %d %d %d\t%s\t%s\n", r, w->state, w->ap.rssi, w->nap, w->nd.ifname, wifi_state_name(w));
        for (int k = 0; k < w->nap; k++) {
            wifi_ap_t* ap = &w->aps[k];
            put(&o, "wap %d %d %d %d %d %02x%02x%02x%02x%02x%02x ", r, k, ap->rssi, ap->wpa2, ap->privacy,
                ap->bssid[0], ap->bssid[1], ap->bssid[2], ap->bssid[3], ap->bssid[4], ap->bssid[5]);
            for (unsigned q = 0; q < ap->ssid_len && q < 32; q++) put(&o, "%02x", ap->ssid[q]);
            put(&o, ap->ssid_len ? "\n" : "-\n");
        }
    }
}

/* /proc/sysconf: a line each, `kind fields...` with text last after tabs */
void sysconf_print(char* buf, uint32_t cap) {
    out_t o = { buf, 0, cap };
    char a[128], b[128], c[128];
    buf[0] = 0;
    const user_t* me = session_user();
    put(&o, "req %u %d\t%s\t%s\n", g_req_seq, g_req_page, clean(g_req_status, a, sizeof(a)), g_req_app);
    put(&o, "me %u %d %d\t%s\n", session_uid(), user_is_admin(session_uid()), passwd_is_set(me ? me->name : PASSWD_USER), me ? me->name : PASSWD_USER);
    put(&o, "live %d %d %d\n", sysinfo_live_boot(), fsdisk_is_installed(), fsdisk_find_install(NULL));

    /* Wallpaper (its choice read now if the desktop never started) */
    wallpaper_load_config();
    put(&o, "wpdef %d\ndesk %d\n", WALLPAPER_DEFAULT_PRESET, gui_is_enabled());
    put(&o, "wp %d %d %u\t%s\n", wallpaper_current_preset(), (int)wallpaper_current_mode(), wallpaper_generation(), clean(wallpaper_current_file(), a, sizeof(a)));
    for (int i = 0; i < wallpaper_preset_count(); i++) {
        const wallpaper_preset_t* p = wallpaper_preset(i);
        put(&o, "wpp %d %x %d\t%s\n", i, p ? p->base : 0u, p && p->pixels ? 1 : 0, p ? clean(p->name, a, sizeof(a)) : "?");
    }
    put(&o, "wpg");
    for (int s = 0; s < wallpaper_preset_count(); s++) put(&o, " %d", wallpaper_gallery_preset(s));
    put(&o, "\n");
    for (int i = 0; i < wallpaper_recent_count(); i++) put(&o, "wpr %d\t%s\n", i, clean(wallpaper_recent(i), a, sizeof(a)));

    /* Themes (read by the desktop when it starts, or here: `theme` in text mode) */
    if (!theme_count()) theme_init();
    for (int i = 0; i < theme_count(); i++) {
        const theme_t* t = theme_get(i);
        if (!t) continue;
        put(&o, "th %d %d %x", i, i == theme_current(), t->accent);
        for (int k = 0; k < TH_SHADES; k++) put(&o, " %x", t->shade[k]);
        put(&o, "\t%s\t%d\t%s", clean(t->name, a, sizeof(a)), t->light, clean(t->author, b, sizeof(b)));
        put(&o, "\t%s\t%s\n", clean(t->path, a, sizeof(a)), clean(t->wallpaper, b, sizeof(b)));
    }

    /* Fonts */
    put(&o, "fonts %d %d %d %d\n", gfx_text_size(), gfx_smooth_text(), font_ui(), font_doc());
    for (int i = 0; i < font_user_count(); i++) {
        int f = font_user_face(i);
        put(&o, "uf %d\t%s\t%s\n", f, clean(font_user_path(f), a, sizeof(a)), clean(font_user_name(f), b, sizeof(b)));
    }

    /* Screen */
    const fb_info_t* fi = fb_info();
    char saved[24] = "";
    cfg_get(CFG_SETTINGS, "boot_resolution", saved, sizeof(saved));
    put(&o, "screen %u %u %d\t%s\n", fi ? fi->width : 0, fi ? fi->height : 0, display_can_change(), saved);
    display_mode_t modes[48];
    int n = display_modes(modes, 16);
    for (int i = 0; i < n; i++) put(&o, "mode %d %d\n", modes[i].w, modes[i].h);
    n = display_boot_modes(modes, 48);
    for (int i = 0; i < n; i++) put(&o, "bmode %d %d\n", modes[i].w, modes[i].h);

    /* Taskbar, sound, mouse, keyboard, language */
    put(&o, "tb %d %d\n", gui_taskbar_style(), gui_taskbar_desks());
    put(&o, "vol %d\t%s\n", audio_get_volume(), clean(audio_device_name(), a, sizeof(a)));
    touchpad_describe(b, sizeof(b));
    put(&o, "mouse %d %d %d\t%s\n", mouse_get_speed(), tp_tap_to_click, tp_natural_scroll, clean(b, a, sizeof(a)));
    put(&o, "kbcur\t%s\n", keyboard_layout_name() ? keyboard_layout_name() : "");
    for (int i = 0; i < keyboard_layout_count(); i++) {
        const char* what = NULL;
        const char* name = keyboard_layout_at(i, &what);
        put(&o, "kb %d\t%s\t%s\n", i, name, clean(what ? what : name, a, sizeof(a)));
    }
    for (int i = 0; i < i18n_count(); i++) put(&o, "lang %d %d\t%s\t%s\n", i, i == i18n_current(), i18n_code(i), i18n_name(i));

    /* Network */
    netif_t* nf = net_if();
    if (nf && nf->dev) {
        char ip[16], mk[16], gw[16], dn[16];
        ip4_to_str(nf->ip, ip); ip4_to_str(nf->netmask, mk); ip4_to_str(nf->gateway, gw); ip4_to_str(nf->dns, dn);
        int link = nf->dev->link_up ? nf->dev->link_up(nf->dev) != 0 : -1;
        put(&o, "net %d 1 %d %d %d %d %s %s %s %s\t%s\t%s\t%s\n", netconf_priority(), nf->configured, nf->dhcp, link, net_device_count(),
            ip, mk, gw, dn, nf->dev->ifname, clean(nf->dev->model ? nf->dev->model : nf->dev->name, a, sizeof(a)), dhcp_state_str());
    } else put(&o, "net %d 0 0 0 -1 %d 0 0 0 0\t\t\t\n", netconf_priority(), net_device_count());
    put(&o, "fw %d %d\n", fw_enabled(), ipv6_enabled());
    for (int r = 0; ; r++) {
        wifi_radio_t* w = radio_at(r);
        if (!w) break;
        put(&o, "wr %d %d\t%s\t%s\n", r, w->nap, w->nd.ifname, wifi_state_name(w));
        for (int k = 0; k < w->nap; k++) {
            wifi_ap_t* ap = &w->aps[k];
            put(&o, "wap %d %d %d %d %d %02x%02x%02x%02x%02x%02x ", r, k, ap->rssi, ap->wpa2, ap->privacy,
                ap->bssid[0], ap->bssid[1], ap->bssid[2], ap->bssid[3], ap->bssid[4], ap->bssid[5]);
            for (unsigned q = 0; q < ap->ssid_len && q < 32; q++) put(&o, "%02x", ap->ssid[q]);
            put(&o, ap->ssid_len ? "\n" : "-\n");
        }
    }

    /* Date & time */
    {
        rtc_datetime_t t;
        uint32_t utc = rtc_now_utc();
        int ok = rtc_read_datetime(&t) == 0 && t.month >= 1 && t.month <= 12;
        put(&o, "time %u %u %d %d %d %u %u %u %u %u %u\n", utc, rtc_now(), rtc_keeps_utc(), tz_current(), ok,
            ok ? t.year : 0, ok ? t.month : 0, ok ? t.day : 0, ok ? t.hour : 0, ok ? t.minute : 0, ok ? t.second : 0);
        for (int i = 0; i < tz_count(); i++) {
            const tz_zone_t* z = tz_get(i);
            char off[16];
            tz_format_offset(tz_offset_at(i, utc), off, sizeof(off));
            put(&o, "tz %d %d\t%s\t%s\n", i, tz_is_summer(i, utc), off, z ? clean(z->label, a, sizeof(a)) : "?");
        }
    }

    /* Startup */
    put(&o, "svc desktop %d 0 0\n", rc_on("desktop"));
    put(&o, "svc httpd %d %u %d\n", rc_on("httpd"), rc_port("httpd", 80), httpd_running());
    put(&o, "svc sshd %d %u %d\n", rc_on("sshd"), rc_port("sshd", 22), sshd_running());
    put(&o, "svc rdpd %d %u %d\n", rc_on("rdpd"), rc_port("rdpd", 3389), rdpd_running());
    put(&o, "login %d %d %d\n", login_enabled(), login_required(), users_any_password());

    /* Users */
    {
        const user_t* p[USERS_MAX];
        int m = users_people(p, USERS_MAX);
        for (int i = 0; i < m; i++) put(&o, "user %u %d %d\t%s\n", p[i]->uid, user_is_admin(p[i]->uid), passwd_is_set(p[i]->name), p[i]->name);
        put(&o, "elev %d %d %d\n", elevate_gui_wants_password(), elevate_remember_minutes(), home_redirect_enabled());
        put(&o, "homeskip\t%s\n", clean(home_redirect_list(), a, sizeof(a)));
        put(&o, "shell\t%s\n", shell_terminal_path());
    }

    /* About */
    const sysinfo_t* si = sysinfo_get();
    char reason[160];
    put(&o, "host\t%s\n", hostname_get());
    put(&o, "si %d %u %d\t%s\n", si ? si->uefi : 0, si ? si->mem_kb : 0, !acpi_s3_status(reason, sizeof(reason)),
        si ? clean(si->cpu_brand[0] ? si->cpu_brand : si->cpu_vendor, a, sizeof(a)) : "");
    put(&o, "heap %u %u %u\n", kheap_used_bytes(), kheap_total_bytes(), fs_evictable_bytes());
    put(&o, "fsuse %u %u %u %u\n", fs_used_files(), fs_max_files(), fs_used_dirs(), fs_max_dirs());
    gpu_t* gp = gpu_active();
    if (gp) put(&o, "gpu\t%s\t%s\n", clean(gp->name, a, sizeof(a)), gp->driver);
    {
        uint64_t used = 0, capb = 0;
        if (fsdisk_is_installed()) fsdisk_space(&used, &capb);
        put(&o, "disk %u %u\n", (uint32_t)((used + 1048575u) >> 20), (uint32_t)(capb >> 20));
    }
    put(&o, "build\t%s\t%s\n", banana_build(), banana_commit());

    /* System update */
    {
        uint32_t done = 0, total = 0;
        if (g_up_busy) fsdisk_progress(&done, &total);
        put(&o, "upd %d %d %d %u %u\t%s\t%s\n", g_up_found, g_up_busy && fsdisk_copies_apps() ? 2 : g_up_busy, g_up_result, done, total,
            clean(g_up_where, a, sizeof(a)), clean(g_up_build, b, sizeof(b)));
    }

    /* Power & USB-C */
    {
        static laptop_info_t p;
        laptop_get_info(&p);
        put(&o, "pw %d %d %d %d %d %d %d %d\n", p.runtime, p.battery_count, p.ac_present, p.ac_online, p.lid, p.brightness,
            p.brightness_pending, gpu_backlight(-1));
        for (int i = 0; i < p.battery_count && i < LAPTOP_BATTERIES; i++) {
            laptop_battery_t* bt = &p.batteries[i];
            put(&o, "bat %d %d %d %d %d %d %u %u %u\t%s\n", i, bt->present, bt->valid, bt->percent, bt->minutes, bt->unit,
                bt->state, bt->full, bt->remaining, clean(bt->model, a, sizeof(a)));
        }
        ucsi_t* u = &p.usbc;
        const char* why = !u->last_error ? "" : u->last_error == UCSI_ERROR_FIRMWARE ? ucsi_ppm_error_text(u->ppm_error) : ucsi_error_text(u->last_error);
        put(&o, "usbc %d %d %u %d\t%s\n", u->ready, u->failed, u->num_ports, u->last_error != 0, clean(why, c, sizeof(c)));
        for (unsigned i = 0; u->ready && i < u->num_ports && i < UCSI_PORT_MAX; i++) {
            ucsi_port_t* q = &u->ports[i];
            put(&o, "port %u %d %d %d %d %d %d %u %u %u\n", i, q->valid, q->connected, q->source, q->mode, q->charging,
                q->contract_valid, q->millivolts, q->milliamps, q->milliwatts);
        }
    }
}

/* /proc/wpthumbs: the presets' pictures, small (every second pixel of the
 * gallery's thumbnail): `wpt I RRGGBB...` (WP_THUMB_W/2 x WP_THUMB_H/2) */
void sysconf_thumbs_print(char* buf, uint32_t cap) {
    out_t o = { buf, 0, cap };
    buf[0] = 0;
    put(&o, "size %d %d\n", WP_THUMB_W / 2, WP_THUMB_H / 2);
    for (int i = 0; i < wallpaper_preset_count(); i++) {
        const wallpaper_preset_t* p = wallpaper_preset(i);
        if (!p || !p->pixels) continue;
        put(&o, "wpt %d ", i);
        for (int yy = 0; yy < WP_THUMB_H; yy += 2)
            for (int xx = 0; xx < WP_THUMB_W; xx += 2) {
                int sx = xx * WALLPAPER_IMG_W / WP_THUMB_W, sy = yy * WALLPAPER_IMG_H / WP_THUMB_H;
                const uint8_t* px = p->pixels + (sy * WALLPAPER_IMG_W + sx) * 3;
                put(&o, "%02x%02x%02x", px[0], px[1], px[2]);
            }
        put(&o, "\n");
    }
    /* the user's pictures, the same size: `wrt I RRGGBB...` */
    for (int i = 0; i < wallpaper_recent_count(); i++) {
        const uint32_t* px = wallpaper_recent_thumb(i, WP_THUMB_W, WP_THUMB_H);
        if (!px) continue;
        put(&o, "wrt %d ", i);
        for (int yy = 0; yy < WP_THUMB_H; yy += 2)
            for (int xx = 0; xx < WP_THUMB_W; xx += 2) put(&o, "%06x", px[yy * WP_THUMB_W + xx] & 0xFFFFFFu);
        put(&o, "\n");
    }
}

/* /proc/sysapps: the installed apps (not the system's own), with what
 * they take and a newer version the sources have */
static void dir_usage(const char* path, int depth, uint32_t* files, uint32_t* bytes) {
    static int fi[256];
    int n = fs_list_files(path, fi, 256);
    for (int i = 0; i < n && i < 256; i++) {
        fs_file_t* f = fs_file_info(fi[i]);
        if (f) { (*files)++; *bytes += f->size; }
    }
    if (depth >= 4) return;
    int di[32];
    int nd = fs_list_dirs(path, di, 32);
    for (int i = 0; i < nd && i < 32; i++) {
        const fs_dir_t* d = fs_get_dir(di[i]);
        char p[FS_PATH_LEN];
        if (!d) continue;
        ksnprintf(p, sizeof(p), "%s/%s", path, d->name);
        dir_usage(p, depth + 1, files, bytes);
    }
}

static volatile int g_app_busy;               /* sysadm app update: the package lists are being rewritten */

void sysconf_apps_print(char* buf, uint32_t cap) {
    out_t o = { buf, 0, cap };
    buf[0] = 0;
    put(&o, "busy %d\n", g_app_busy);
    if (g_app_busy) return;
    static pkg_info_t al[256];
    int n = pkg_list(al, 256);
    char a[128], b[128];
    for (int i = 0; i < n && i < 256; i++) {
        pkg_info_t* p = &al[i];
        if (banana_system_component(p->name)) continue;
        char path[FS_PATH_LEN];
        ksnprintf(path, sizeof(path), "%s/%s", PKG_DIR, p->name);
        uint32_t files = 0, bytes = 0;
        dir_usage(path, 0, &files, &bytes);
        char newest[24];
        const char* newer = repo_newest(p->name, newest, sizeof(newest)) && repo_vercmp(newest, p->version) > 0 ? newest : "";
        put(&o, "app %u %u %d\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n", bytes, files, repo_is_auto(p->name), p->name,
            clean(p->title, a, sizeof(a)), p->version, p->type, p->category, clean(p->author, b, sizeof(b)),
            newer, clean(p->description, a, sizeof(a)));
    }
}

/* ── the commands ── */

static void say(const char* fmt, ...) {
    char line[200];
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    kvsnprintf(line, sizeof(line), fmt, ap);
    __builtin_va_end(ap);
    terminal_writeln(line);
}

/* a path the caller named: readable with their rights */
static int may_read(const char* path) {
    int fi = fs_find_file(path);
    return fi >= 0 && fs_access_entry(0, fi, 4);
}

/* a secret in a file (a password, so it is on no command line): read with
 * the caller's rights, then wiped and deleted; lines into out[] */
int sysconf_read_secret(const char* path, char out[][72], int max) {
    for (int i = 0; i < max; i++) out[i][0] = 0;
    int fi = fs_find_file(path);
    if (fi < 0 || !fs_access_entry(0, fi, 4)) return -1;
    fs_file_t* f = fs_get_file(fi);
    if (!f) return -1;
    const char* p = f->content ? f->content : "";
    uint32_t len = f->size, k = 0;
    int line = 0;
    for (uint32_t i = 0; i < len && line < max; i++) {
        if (p[i] == '\n') { out[line][k] = 0; line++; k = 0; continue; }
        if (k < 71) out[line][k++] = p[i];
        out[line][k] = 0;
    }
    char zero[128];
    memset(zero, 0, sizeof(zero));
    fs_write_path(path, zero, len < sizeof(zero) ? len : sizeof(zero));
    fs_delete(path, 0);
    return line + (k > 0);
}
static void wipe(char s[][72], int n) { volatile char* p = (volatile char*)s; for (int i = 0; i < n * 72; i++) p[i] = 0; }

static int num(const char* s, int* out) {
    int neg = s && *s == '-';
    uint32_t v = 0;
    if (!s || !k_parse_u32(s + neg + (s[0] == '+'), &v)) return 0;
    *out = neg ? -(int)v : (int)v;
    return 1;
}

static const image_mode_t MODES[4] = { IMAGE_FILL, IMAGE_FIT, IMAGE_STRETCH, IMAGE_CENTER };

static void cmd_sysconf(int argc, char** argv) {
    const char* w = argc > 1 ? argv[1] : "";
    const char* x = argc > 2 ? argv[2] : "";
    int v = 0;
    char err[112];
    err[0] = 0;
    if (!strcmp(w, "wallpaper")) {
        wallpaper_load_config();                        /* (the console's: before the desktop's first start) */
        if (!strcmp(x, "preset") && argc == 4 && num(argv[3], &v) && v >= 0 && v < wallpaper_preset_count()) { wallpaper_set_preset(v); say("ok"); return; }
        if (!strcmp(x, "file") && (argc == 4 || (argc == 5 && num(argv[4], &v) && v >= 0 && v < 4))) {   /* PATH [MODE] */
            if (!may_read(argv[3])) { say("sysconf: cannot read %s", argv[3]); return; }
            if (wallpaper_set_file(argv[3], MODES[v], err, sizeof(err)) == 0) say("ok"); else say("sysconf: not a usable picture: %s", err);
            return;
        }
        if (!strcmp(x, "mode") && argc == 4 && num(argv[3], &v) && v >= 0 && v < 4) {
            if (wallpaper_set_mode(MODES[v], err, sizeof(err)) == 0) say("ok"); else say("sysconf: choose a picture first");
            return;
        }
        if (!strcmp(x, "forget") && argc == 4 && num(argv[3], &v) && v >= 0 && v < wallpaper_recent_count()) { wallpaper_recent_remove(v); say("ok"); return; }
    } else if (!strcmp(w, "theme")) {
        if (!strcmp(x, "apply") && argc == 4 && num(argv[3], &v) && v >= 0 && v < theme_count()) { theme_apply(v); say("ok"); return; }
        if (!strcmp(x, "install") && argc == 4) {
            if (!may_read(argv[3])) { say("sysconf: cannot read %s", argv[3]); return; }
            int i = theme_install(argv[3], err, sizeof(err));
            if (i < 0) { say("sysconf: %s", err); return; }
            theme_apply(i);
            say("ok %s", theme_get(i)->name);
            return;
        }
        if (!strcmp(x, "add") && argc == 4) {            /* (installed, not chosen) */
            if (!may_read(argv[3])) { say("sysconf: cannot read %s", argv[3]); return; }
            int i = theme_install(argv[3], err, sizeof(err));
            if (i < 0) say("sysconf: %s", err); else say("ok %s", theme_get(i)->name);
            return;
        }
        if (!strcmp(x, "check") && argc == 4) {
            static theme_t t;
            if (!may_read(argv[3])) { say("sysconf: cannot read %s", argv[3]); return; }
            fs_file_t* f = fs_get_file(fs_find_file(argv[3]));
            if (!f || theme_parse(f->content ? f->content : "", f->size, &t, err, sizeof(err)) != 0) { say("sysconf: %s", f ? err : "cannot read it"); return; }
            char l[160];
            int n = ksnprintf(l, sizeof(l), "ok %x", t.accent);
            for (int k = 0; k < TH_SHADES; k++) n += ksnprintf(l + n, sizeof(l) - (size_t)n, " %x", t.shade[k]);
            say("%s\t%s", l, t.name);
            return;
        }
        if (!strcmp(x, "export") && (argc == 5 || argc == 6) && num(argv[3], &v) && v >= 0 && v < theme_count()) {   /* N FILE [NAME] */
            if (theme_export(v, argc == 6 ? argv[5] : NULL, argv[4]) == 0) say("ok"); else say("sysconf: could not write %s", argv[4]);
            return;
        }
    } else if (!strcmp(w, "font")) {
        if (!strcmp(x, "size") && argc == 4 && num(argv[3], &v) && v >= 0 && v < GFX_TEXT_SIZES) {
            gfx_set_text_size(v);
            settings_set("text_size", argv[3]);
            gui_text_changed();
            say("ok");
            return;
        }
        if (!strcmp(x, "ui") && argc == 4) {
            if (!strcmp(argv[3], "classic")) { gfx_set_smooth_text(0); settings_set("ui_font", "classic"); }
            else {
                if (!num(argv[3], &v) || !font_available(v)) { say("sysconf: no such font"); return; }
                gfx_set_smooth_text(1);
                font_set_ui(v);
                settings_set("ui_font", "smooth");
                settings_set("ui_face", v == FONT_SANS ? "" : v == FONT_MONO ? "mono" : font_user_path(v));
            }
            gui_text_changed();
            say("ok");
            return;
        }
        if (!strcmp(x, "doc") && argc == 4 && num(argv[3], &v) && (v == FONT_SANS || font_available(v)) && v != FONT_MONO) {
            font_set_doc(v == FONT_SANS ? -1 : v);
            settings_set("doc_font", v == FONT_SANS ? "" : font_user_path(v));
            gui_text_changed();
            say("ok");
            return;
        }
        if (!strcmp(x, "remove") && argc == 4 && num(argv[3], &v) && font_user_path(v)[0]) {
            char path[FS_PATH_LEN];
            kstrlcpy(path, font_user_path(v), sizeof(path));
            int was_ui = font_ui() == v, was_doc = font_doc() == v;
            font_user_unload(v);
            const fs_cred_t* oc = fs_cred_swap(NULL);
            fs_delete(path, 0);
            fs_cred_swap(oc);
            if (was_ui) settings_set("ui_face", "");
            if (was_doc) settings_set("doc_font", "");
            gui_text_changed();
            say("ok");
            return;
        }
        if (!strcmp(x, "install") && argc == 4) {
            if (!may_read(argv[3])) { say("sysconf: cannot read %s", argv[3]); return; }
            if (settings_install_font(argv[3], err, sizeof(err)) == 0) gui_text_changed();
            say("%s", err);
            return;
        }
    } else if (!strcmp(w, "taskbar")) {
        if (!strcmp(x, "style") && argc == 4 && num(argv[3], &v) && v >= 0 && v <= 2) { gui_set_taskbar_style(v); say("ok"); return; }
        if (!strcmp(x, "desks") && argc == 4 && num(argv[3], &v)) { gui_set_taskbar_desks(v != 0); say("ok"); return; }
    } else if (!strcmp(w, "volume") && argc == 3 && num(x, &v) && v >= 0 && v <= 100) {
        audio_set_volume(v);
        settings_set("volume", x);
        say("ok");
        return;
    } else if (!strcmp(w, "beep")) { audio_beep(880, 150); say("ok"); return; }
    else if (!strcmp(w, "mouse")) {
        if (!strcmp(x, "speed") && argc == 4 && num(argv[3], &v)) {
            mouse_set_speed(v);
            char s[8];
            ksnprintf(s, sizeof(s), "%d", mouse_get_speed());
            settings_set("mouse_speed", s);
            say("ok %d", mouse_get_speed());
            return;
        }
        if ((!strcmp(x, "tap") || !strcmp(x, "natural")) && argc == 4 && num(argv[3], &v)) {
            if (x[0] == 't') { tp_tap_to_click = v != 0; settings_set("tp_tap", v ? "1" : "0"); }
            else { tp_natural_scroll = v != 0; settings_set("tp_natural", v ? "1" : "0"); }
            say("ok");
            return;
        }
    } else if (!strcmp(w, "osk")) {                        /* the on-screen keyboard: shown or hidden now; its button on the taskbar */
        if (argc == 3 && (!strcmp(x, "show") || !strcmp(x, "hide"))) { osk_show(x[0] == 's'); gui_request_redraw(); }
        else if (argc == 4 && !strcmp(x, "button") && num(argv[3], &v)) { osk_set_button(v); gui_request_redraw(); }
        else if (argc != 2) { say("usage: sysconf osk [show | hide | button 0|1]"); return; }
        say("ok %s, button %d", osk_shown() ? "shown" : "hidden", osk_button());
        return;
    } else if (!strcmp(w, "keyboard") && argc == 3) {
        if (keyboard_set_layout(x) == 0) { settings_set("keyboard", x); say("ok"); } else say("sysconf: no layout %s", x);
        return;
    } else if (!strcmp(w, "language") && argc == 3) {
        if (i18n_set(x) == 0) say("ok"); else say("sysconf: no language %s", x);
        return;
    } else if (!strcmp(w, "screen") && argc == 5) {
        int sw = 0, sh = 0;
        if (!num(argv[3], &sw) || !num(argv[4], &sh)) { say("usage: sysconf screen mode|boot W H"); return; }
        if (!strcmp(x, "mode")) {
            if (display_set_mode(sw, sh) == 0) {
                char s[32];
                ksnprintf(s, sizeof(s), "%dx%d", sw, sh);
                settings_set("resolution", s);
                say("ok");
            } else say("sysconf: %d x %d: this display cannot show it", sw, sh);
            return;
        }
        if (!strcmp(x, "boot")) {
            int rc = display_set_boot_mode(sw, sh);
            say(rc == 0 ? "ok" : rc == -3 ? "sysconf: this computer does not offer that size (see: resolution)" : rc == -2 ? "sysconf: live CD: choose the size in the Banana Boot menu (Left / Right)"
                                          : "sysconf: could not write the boot settings to the disk");
            return;
        }
    } else if (!strcmp(w, "backlight") && argc == 3 && num(x, &v)) {
        if (gpu_backlight(-1) < 0) { say("sysconf: no brightness control"); return; }
        gpu_backlight_step(v);
        say("ok");
        return;
    } else if (!strcmp(w, "net") && !strcmp(x, "use") && argc == 4) {
        /* (the network panel's "Use this one": the adapter the system uses) */
        for (int i = 0; i < net_device_count(); i++) {
            netdev_t* d = net_device_at(i);
            if (d && d->present && !strcmp(d->ifname, argv[3])) {
                if (net_if()->dev != d) net_select_device(d);
                say("ok");
                return;
            }
        }
        say("sysconf: no network adapter %s", argv[3]);
        return;
    } else if (!strcmp(w, "wifi")) {
        int r = 0;
        wifi_radio_t* rd = argc > 3 && num(argv[3], &r) ? radio_at(r) : NULL;
        if (!rd) { say("sysconf: no such Wi-Fi radio"); return; }
        if (!strcmp(x, "scan")) { say(wifi_scan(rd) ? "sysconf: disconnect before scanning, or wait for the current operation" : "ok"); return; }
        if (!strcmp(x, "disconnect")) { wifi_disconnect(rd); say("ok"); return; }
        if (!strcmp(x, "connect") && argc == 6) {        /* R BSSID FILE (the password, may be empty) */
            int k = -1;
            for (int i = 0; i < rd->nap && k < 0; i++) {
                char hx[13];
                const uint8_t* bs = rd->aps[i].bssid;
                ksnprintf(hx, sizeof(hx), "%02x%02x%02x%02x%02x%02x", bs[0], bs[1], bs[2], bs[3], bs[4], bs[5]);
                if (!strcmp(hx, argv[4])) k = i;
            }
            char pw[1][72];
            if (sysconf_read_secret(argv[5], pw, 1) < 0) { say("sysconf: cannot read the password"); return; }
            if (k < 0) { wipe(pw, 1); say("sysconf: network changed; select it again"); return; }
            wifi_ap_t ap = rd->aps[k];
            int rc = wifi_connect(rd, ap.ssid, ap.ssid_len, pw[0], !ap.privacy);
            wipe(pw, 1);
            say(rc ? "sysconf: cannot join: disconnect first, check password/security, or scan again" : "ok");
            return;
        }
    } else if (!strcmp(w, "passwd") && argc == 3) {     /* FILE: current, new - one's own password */
        char pw[2][72];
        const user_t* me = session_user();
        const char* name = me ? me->name : PASSWD_USER;
        if (sysconf_read_secret(x, pw, 2) < 0) { say("sysconf: cannot read the password"); return; }
        if ((int)strlen(pw[1]) < PASSWD_MIN) say("sysconf: the password needs at least %d characters", PASSWD_MIN);
        else if (passwd_is_set(name) && !passwd_check(name, pw[0])) say("sysconf: that is not your current password");
        else if (passwd_set(name, pw[1]) != 0) say("sysconf: could not save the password");
        else say("ok");
        wipe(pw, 2);
        return;
    } else if (!strcmp(w, "update")) {                  /* looking only: writing it is sysadm's */
        if (!strcmp(x, "scan")) { if (argc > 3 && !strcmp(argv[3], "again")) fsdisk_set_update_file(NULL); up_scan(); say("ok"); return; }
        if (!strcmp(x, "file") && argc == 4) {
            if (!may_read(argv[3])) { say("sysconf: cannot read %s", argv[3]); return; }
            if (fsdisk_set_update_file(argv[3]) != FSDISK_OK) { g_up_found = 0; say("sysconf: that file is not a Banana OS ISO (Banana_OS.iso)"); return; }
            g_up_found = fsdisk_source_info(g_up_where, sizeof(g_up_where), g_up_build, sizeof(g_up_build));
            g_up_result = 1;
            say("ok");
            return;
        }
    } else if (!strcmp(w, "shell") && argc == 3) {      /* the Terminal's */
        const char* why = shell_terminal_set(x);
        if (why) say("sysconf: %s", why); else say("ok");
        return;
    } else if (!strcmp(w, "sleep")) {
        if (acpi_s3_suspend(0, err, sizeof(err)) == 0) say("ok"); else say("sysconf: %s", err);
        return;
    } else if (!strcmp(w, "restart")) { say("ok"); shell_power(1); return; }
    say("usage: sysconf wallpaper|theme|font|taskbar|volume|beep|mouse|keyboard|language|screen|backlight|wifi|passwd|update|sleep|restart ...");
}

static void cmd_sysadm(int argc, char** argv) {
    const char* w = argc > 1 ? argv[1] : "";
    const char* x = argc > 2 ? argv[2] : "";
    int v = 0;
    char err[112];
    err[0] = 0;
    if (!strcmp(w, "net") && !strcmp(x, "firewall") && argc >= 4) {      /* (an order: net/firewall.h; with or without a card) */
        char o[200];
        o[0] = 0;
        for (int i = 3; i < argc; i++) { if (i > 3) kstrlcat(o, " ", sizeof(o)); kstrlcat(o, argv[i], sizeof(o)); }
        int rc = fw_order(o);
        say(!rc ? "ok" : rc == -5 ? "ok (until the computer restarts: it could not be saved)" : rc == -28 ? "sysadm: there are too many rules" :
            rc == -2 ? "sysadm: there is no such rule" : "sysadm: this rule is not understood");
        return;
    }
    if (!strcmp(w, "net")) {
        if (!strcmp(x, "priority") && argc == 4 && num(argv[3], &v) && v >= NET_PRIORITY_AUTO && v <= NET_PRIORITY_WIFI) {
            say(netconf_set_priority(v) < 0 ? "ok (applied; could not be saved)" : "ok");
            return;
        }
        netif_t* nf = net_if();
        if (!nf || !nf->dev) { say("sysadm: no network card"); return; }
        if (!strcmp(x, "static") && argc >= 5) {
            ip4_t ip[4] = { 0, 0, 0, 0 };
            for (int f = 0; f < 4 && f + 3 < argc; f++)
                if (strcmp(argv[f + 3], "-") && !str_to_ip4(argv[f + 3], &ip[f])) { say("sysadm: \"%s\" is not an address like 192.168.1.20", argv[f + 3]); return; }
            net_set_static(ip[0], ip[1], ip[2], ip[3]);
            say(netconf_save_static(nf->dev, ip[0], ip[1], ip[2], ip[3]) ? "ok (kept for the next boots)" : "ok (until the computer restarts)");
            return;
        }
        if (!strcmp(x, "dhcp")) { if (!nf->dhcp) netconf_use_dhcp(); nf->configured = 0; dhcp_start(); say("ok"); return; }
        if (!strcmp(x, "ipv6") && argc == 4) { ipv6_enable(!strcmp(argv[3], "on")); say("ok"); return; }
    } else if (!strcmp(w, "time")) {
        if (!strcmp(x, "set") && argc == 4) {            /* the local time, seconds */
            uint32_t t = 0;
            if (!k_parse_u32(argv[3], &t) || rtc_set_time(t) != 0) { say("sysadm: the clock holds 2000-2099 only"); return; }
            say("ok");
            return;
        }
        if (!strcmp(x, "utc") && argc == 4 && num(argv[3], &v)) { if ((v != 0) != rtc_keeps_utc()) rtc_set_keeps_utc(v != 0); say("ok"); return; }
        if (!strcmp(x, "zone") && argc == 4 && num(argv[3], &v) && v >= 0 && v < tz_count()) { tz_set(v); say("ok"); return; }
    } else if (!strcmp(w, "service") && argc == 4) {
        const char* s = x;
        uint16_t def = !strcmp(s, "httpd") ? 80 : !strcmp(s, "sshd") ? 22 : !strcmp(s, "rdpd") ? 3389 : 0;
        if (strcmp(s, "desktop") && !def) { say("sysadm: no service %s", s); return; }
        if (!strcmp(argv[3], "boot-on") || !strcmp(argv[3], "boot-off")) { rc_set(s, argv[3][5] == 'o' && argv[3][6] == 'n', def ? rc_port(s, def) : 0); say("ok"); return; }
        if (!def) { say("sysadm: the desktop starts with the computer only"); return; }
        if (!strcmp(argv[3], "stop")) {
            if (def == 80) httpd_stop(); else if (def == 22) sshd_stop(); else rdpd_stop();
            say("ok");
            return;
        }
        if (!strcmp(argv[3], "start")) {
            int rc = def == 80 ? httpd_start(rc_port(s, def), err, sizeof(err)) : def == 22 ? sshd_start(rc_port(s, def), err, sizeof(err))
                                                                                              : rdpd_start(rc_port(s, def), err, sizeof(err));
            if (rc == 0) say("ok"); else say("sysadm: %s: %s", s, err);
            return;
        }
    } else if (!strcmp(w, "login") && argc == 3) { login_set_enabled(!strcmp(x, "on")); say("ok"); return; }
    else if (!strcmp(w, "user")) {
        if (!strcmp(x, "add") && argc == 5 && num(argv[4], &v)) {
            if (user_add(argv[3], NULL, v != 0, err, sizeof(err)) == 0) say("ok"); else say("sysadm: %s", err);
            return;
        }
        if (!strcmp(x, "del") && argc == 4) {
            if (user_del(argv[3], 0, err, sizeof(err)) == 0) say("ok"); else say("sysadm: %s", err);
            return;
        }
        if (!strcmp(x, "admin") && argc == 5 && num(argv[4], &v)) {
            if (user_set_admin(argv[3], v != 0, err, sizeof(err)) == 0) say("ok"); else say("sysadm: %s", err);
            return;
        }
    } else if (!strcmp(w, "passwd") && argc == 4) {    /* USER FILE: another user's password (the new one) */
        char pw[2][72];
        if (sysconf_read_secret(argv[3], pw, 2) < 0) { say("sysadm: cannot read the password"); return; }
        if ((int)strlen(pw[1]) < PASSWD_MIN) say("sysadm: the password needs at least %d characters", PASSWD_MIN);
        else if (passwd_set(x, pw[1]) != 0) say("sysadm: could not save the password");
        else say("ok");
        wipe(pw, 2);
        return;
    } else if (!strcmp(w, "elevate")) {
        if (!strcmp(x, "password") && argc == 4 && num(argv[3], &v)) { elevate_set_gui_password(v != 0); say("ok"); return; }
        if (!strcmp(x, "minutes") && argc == 4 && num(argv[3], &v) && v >= 0) { elevate_set_remember_minutes(v); say("ok"); return; }
    } else if (!strcmp(w, "homeredirect") && argc == 3 && num(x, &v)) { home_redirect_set(v != 0); say("ok"); return; }
    else if (!strcmp(w, "homeskip") && argc == 4 && num(argv[3], &v)) { home_redirect_skip(x, v != 0); say("ok"); return; }
    else if (!strcmp(w, "hostname") && argc == 3) {
        int rc = hostname_set(x);
        say(rc == -1 ? "sysadm: use 1-63 letters, digits or hyphens; no hyphen at either end" : rc ? "sysadm: could not save the PC name" : "ok");
        return;
    } else if (!strcmp(w, "app") && argc == 4) {
        if (!strcmp(x, "update")) {
            if (g_app_busy) { say("sysadm: another update is running"); return; }
            g_app_busy = 1;
            int rc = repo_install(argv[3], 0, NULL, NULL, err, sizeof(err));
            g_app_busy = 0;
            if (rc == 0) say("ok"); else say("sysadm: %s", err);
            return;
        }
        if (!strcmp(x, "remove")) {
            if (g_app_busy) { say("sysadm: wait for the update to finish"); return; }
            if (repo_remove(argv[3], err, sizeof(err)) == 0) say("ok"); else say("sysadm: %s", err);
            return;
        }
    } else if (!strcmp(w, "update") && !strcmp(x, "online")) {      /* init's service `update`: apps/init/update.svc */
#ifdef __x86_64__
        if (svc_ask("update", 1, 0, 10000, err, sizeof(err)) == 0) say("ok"); else say("sysadm: %s", err);
#else
        say("sysadm: the 32-bit system is updated from its USB stick, CD or ISO file");
#endif
        return;
    } else if (!strcmp(w, "update") && !strcmp(x, "stop")) {
#ifdef __x86_64__
        if (setupctl_running()) say("sysadm: the new system is being written to the disk: it cannot be stopped now");
        else if (svc_ask("update", 0, 0, 15000, err, sizeof(err)) == 0) say("ok");
        else say("sysadm: %s", err);
#endif
        return;
    } else if (!strcmp(w, "update") && !strcmp(x, "check") && argc == 4) {      /* once a day, by the desktop: on | off */
        cfg_set(CFG_UPDATE, "check", strcmp(argv[3], "off") ? NULL : "no", UPDATE_CONF_HEADER);
        cfg_persist();
        say("ok");
        return;
    } else if (!strcmp(w, "update") && !strcmp(x, "start")) {
        if (g_up_busy || g_up_found != 1) { say("sysadm: nothing to update from"); return; }
        g_up_busy = 1;
        g_up_result = 1;
        if (task_create("sysupdate", up_task) < 0) { g_up_busy = 0; g_up_result = FSDISK_ERR_IO; say("sysadm: could not start it"); return; }
        say("ok");
        return;
    }
    say("usage: sysadm net|time|service|login|user|passwd|elevate|homeredirect|hostname|app|update ...");
}

/* the shell's dispatch (shell/syscmds.c): 1 if it was one of these */
int sysconf_command(int argc, char** argv) {
    int adm = !strcmp(argv[0], "sysadm");
    if (!adm && strcmp(argv[0], "sysconf")) return 0;
    const fs_cred_t* c = fs_cred_current();
    if (!adm && c && c->uid != UID_ROOT && c->uid != session_uid()) { say("sysconf: only the desktop's user or root"); return 1; }
    if (adm) cmd_sysadm(argc, argv); else cmd_sysconf(argc, argv);
    return 1;
}
