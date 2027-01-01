/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nettray.h"
#include "i18n.h"
#include "theme.h"
#include "gfx.h"
#include "kstring.h"
#include "timer.h"
#include "../net/net.h"
#include "../net/wifi.h"
#include "kbnav.h"

/* ── the connections ─────────────────────────────────────────────────
 * One entry per registered network adapter, including native Wi-Fi state
 * and signal strength from the station core. */

enum { NT_WIRED, NT_USB, NT_WIFI };
enum { ST_OFF, ST_NO_LINK, ST_CONNECTING, ST_CONNECTED };   /* (ST_OFF: present, not in use) */

typedef struct {
    netdev_t* dev;
    int       kind;
    int       active;               /* the one the system uses (one at a time for now) */
    int       state;
    int       signal;               /* Wi-Fi: 0..4 bars */
} nt_conn_t;

#define NT_MAX 16

static int link_of(netdev_t* d) { return d->link_up ? d->link_up(d) != 0 : 1; }

static int collect(nt_conn_t* out, int max) {
    netif_t* nif = net_if();
    int n = 0;
    for (int i = 0; i < net_device_count() && n < max; i++) {
        netdev_t* d = net_device_at(i);
        if (!d || !d->present) continue;
        nt_conn_t* c = &out[n++];
        c->dev = d;
        c->kind = d->is_wifi ? NT_WIFI : d->is_usb ? NT_USB : NT_WIRED;
        c->active = d == nif->dev;
        c->signal = 0;
        wifi_radio_t* radio=wifi_from_device(d);
        if(radio && radio->state==WIFI_UP) {
            int dbm=radio->ap.rssi;c->signal=dbm>=-50?4:dbm>=-65?3:dbm>=-75?2:1;
        }
        if (!c->active) c->state = ST_OFF;
        else if (!link_of(d)) c->state = ST_NO_LINK;
        else c->state = nif->configured ? ST_CONNECTED : ST_CONNECTING;
    }
    return n;
}

/* the state the icon shows: the active connection's, or none at all */
static int overall(nt_conn_t* c, int n, int* kind) {
    for (int i = 0; i < n; i++) if (c[i].active) { *kind = c[i].kind; return c[i].state; }
    *kind = NT_WIRED;
    return -1;
}

static __attribute__((unused)) const char* kind_name(int k)   /* (the panel's: apps/nettray) */ { return k == NT_WIFI ? "Wi-Fi" : k == NT_USB ? _("USB Ethernet") : _("Ethernet"); }

static const char* state_name(int s) {
    switch (s) {
    case ST_CONNECTED:  return _("Connected");
    case ST_CONNECTING: return _("Getting an address...");
    case ST_NO_LINK:    return _("Cable unplugged");
    default:            return _("Not in use");
    }
}

/* ── the icon ──────────────────────────────────────────────────────── */

static void px(int x, int y, uint32_t c) { gfx_fill_rect(x, y, 1, 1, c); }

/* a small red cross: no network */
static void cross(int x, int y, uint32_t c) {
    for (int i = 0; i < 6; i++) { px(x + i, y + i, c); px(x + i + 1, y + i, c); px(x + 5 - i, y + i, c); px(x + 6 - i, y + i, c); }
}

/* kind's glyph in 16x16 at x, y: a screen on its stand (wired), the same
 * with a plug (USB), or bars (Wi-Fi), lit by state */
static void draw_glyph(int x, int y, int kind, int state, int signal, uint32_t bg) {
    uint32_t frame = TC(0xC8D2DE), lit = TC(0x68A8F0), dim = TC(0x3A4556);
    uint32_t screen = state == ST_CONNECTED ? lit : state == ST_CONNECTING ? TC(0xC9A45C) : dim;
    (void)bg;
    if (kind == NT_WIFI) {
        for (int b = 0; b < 4; b++) {
            int h = 4 + b * 3;
            gfx_fill_rect(x + 1 + b * 4, y + 15 - h, 3, h, state == ST_CONNECTED && b < signal ? frame : dim);
        }
    } else {
        gfx_fill_rect(x + 1, y + 1, 14, 10, frame);          /* the screen */
        gfx_fill_rect(x + 2, y + 2, 12, 8, screen);
        gfx_fill_rect(x + 6, y + 11, 4, 2, frame);           /* its stand */
        gfx_fill_rect(x + 4, y + 13, 8, 2, frame);
        if (kind == NT_USB) { gfx_fill_rect(x + 12, y + 12, 4, 3, frame); px(x + 13, y + 15, frame); }
        if (state == ST_CONNECTING && (timer_ms() / 400) % 2) gfx_fill_rect(x + 5, y + 5, 6, 2, TC(0xFFFFFF));
    }
    if (state == ST_NO_LINK || state < 0) cross(x + 9, y + 8, TC(0xE05A4A));
}

void nettray_draw_icon(int x, int y, uint32_t bg, int hover) {
    nt_conn_t c[NT_MAX];
    int n = collect(c, NT_MAX), kind, st = overall(c, n, &kind);
    if (hover) gfx_fill_rect(x - 2, y - 3, NETTRAY_ICON_W, 22, TC(0x303A4A));
    int sig = 0;
    for (int i = 0; i < n; i++) if (c[i].active) sig = c[i].signal;
    draw_glyph(x, y, kind, st, sig, hover ? TC(0x303A4A) : bg);
}

void nettray_summary(char* out, int cap) {
    netif_t* nif = net_if();
    nt_conn_t c[NT_MAX];
    int n = collect(c, NT_MAX), kind, st = overall(c, n, &kind);
    if (st < 0) { kstrlcpy(out, n ? _("Not connected") : _("No network adapter"), (size_t)cap); return; }
    if (st == ST_CONNECTED) {
        char ip[16];
        ip4_to_str(nif->ip, ip);
        ksnprintf(out, (size_t)cap, _("%s - Connected, %s"), nif->dev->ifname, ip);
    } else {
        wifi_radio_t* r=wifi_from_device(nif->dev);
        ksnprintf(out,(size_t)cap,"%s - %s",nif->dev->ifname,r?_(wifi_state_name(r)):state_name(st));
    }
}

#if !defined(BANANA_USER_WORKER) || defined(BANANA_DESKTOP)
/* ── the panel: apps/nettray, a popup window in ring 3 ────────────────
 * The panel is an app of its own (apps/nettray/panel.c), kept running as
 * the desktop's user like the Start menu; the desktop shows it above the
 * tray (appwin_popup_show) and hands it the pointer and the keys while it
 * is open. What it changes goes through sysconf (the desktop user's: the
 * adapter in use, Wi-Fi scan / connect / disconnect). */
#include "appwin.h"
#include "gui.h"
#include "../sdk/include/banana_api.h"

static int      g_right, g_bar_y;
static uint32_t g_wait;                     /* asked for while its app starts: since (ms, | 1) */
static uint32_t g_started;
static int      g_warned;

static void show(void) {
    int w, h;
    appwin_popup_size(APPWIN_POPUP_NET, &w, &h);
    /* (its window: the panel 4 pixels in from the left, its shadow 4 out
     * below and right; the panel's bottom 4 above the taskbar) */
    appwin_popup_show(APPWIN_POPUP_NET, g_right - (w - 4), g_bar_y, g_bar_y);
    g_wait = 0;
}

/* (the desktop's own task, each pass) the app running; shown once it is */
void nettray_sync(void) {
    gui_popup_ensure(APPWIN_POPUP_NET, "nettray", &g_started, &g_warned);
    if (g_wait && appwin_popup_owner(APPWIN_POPUP_NET) >= 0) show();
    else if (g_wait && timer_ms() - g_wait > 5000) g_wait = 0;
}

void nettray_toggle(int right_x, int bar_y) {
    if (nettray_is_open()) { nettray_close(); return; }
    g_right = right_x;
    g_bar_y = bar_y;
    if (appwin_popup_owner(APPWIN_POPUP_NET) >= 0) show();
    else g_wait = timer_ms() | 1;
}

void nettray_close(void) { g_wait = 0; appwin_popup_hide(APPWIN_POPUP_NET); }
int  nettray_is_open(void) { return g_wait || appwin_popup_shown(APPWIN_POPUP_NET); }
int  nettray_waits(void) { return g_wait != 0; }
int  nettray_contains(int mx, int my) { return appwin_popup_shown(APPWIN_POPUP_NET) && appwin_popup_contains(mx, my); }
void nettray_draw(void) { if (appwin_popup_shown(APPWIN_POPUP_NET)) appwin_popup_draw(); }

/* the desktop's key codes (ASCII, KB_*) as the app's (ASCII, BANANA_KEY_*) */
int nettray_key(int code) {
    if (code == 27 || code == KB_ESC) { appwin_popup_key(27); nettray_close(); return 0; }
    int k = code == KB_LEFT ? BANANA_KEY_LEFT : code == KB_RIGHT ? BANANA_KEY_RIGHT : code == KB_TAB ? '\t' :
            code == KB_ENTER ? '\n' : code == KB_SPACE ? ' ' : code;      /* (UP, DOWN, HOME... DEL: the same; KB_BACKTAB as is) */
    if (appwin_popup_shown(APPWIN_POPUP_NET)) appwin_popup_key(k);
    return 0;
}
int  nettray_click(int mx, int my) { if (appwin_popup_shown(APPWIN_POPUP_NET)) appwin_popup_mouse(mx, my, 1); return 0; }
/* (each pass of the desktop: only when the pointer moved, or the panel was
 * just shown - each move is a redraw in the app) */
void nettray_hover(int mx, int my) {
    static int lmx = -1, lmy = -1, was;
    int sh = appwin_popup_shown(APPWIN_POPUP_NET);
    if (sh && (mx != lmx || my != lmy || !was)) appwin_popup_mouse(mx, my, 0);
    lmx = mx; lmy = my; was = sh;
}

/* the icon's state (the panel's own picture is the window's) */
uint32_t nettray_sig(void) {
    nt_conn_t c[NT_MAX];
    int n = collect(c, NT_MAX);
    uint32_t s = (uint32_t)n * 131u + (uint32_t)nettray_is_open() * 7u + net_if()->ip;
    for (int i = 0; i < n; i++) s = s * 31u + (uint32_t)c[i].state * 5u + (uint32_t)c[i].active + (uint32_t)c[i].signal * 19u;
    for (int i = 0; i < n; i++) if (c[i].state == ST_CONNECTING) s += timer_ms() / 400u;   /* (the blinking) */
    return s;
}
#endif
