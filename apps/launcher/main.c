/* SPDX-License-Identifier: GPL-3.0-or-later */
/* launcher: the Apps window (the desktop's Apps entry, `apps`) - the
 * installed desktop apps as tiles: click one to start it, right-click for
 * Open / Details (Settings > Apps) / Uninstall. Was kernel/launcher.c,
 * drawn by the kernel; the same window, here in ring 3, with the
 * package manager's calls of the app API (repo_list, app_run,
 * repo_remove) instead of the kernel's own. */
#include <banana.h>
#include <stdio.h>
#include <string.h>
#include "kport.h"
#include "kbnav.h"
#include "ctxmenu.h"
#include "gfx.h"
#include "i18n.h"
#include "theme.h"

#define TOOL_Y   6
#define GRID_Y   34
#define TILE_W   120
#define TILE_H   76
#define MAX_APPS 48
#define MAX_PKGS 256
#define EXAMPLES_DIR "/usr/share/extras"

#define C_PANEL  TC(0x1D232C)
#define C_TEXT   TC(0xE8EEF6)
#define C_DIM    TC(0xAAB6C6)
#define C_TILE   TC(0x262E3A)

#include "catalog.h"
typedef launcher_app_t app_t;

static int      g_win, g_w = 520, g_h = 360, g_open = 1;
static app_t    g_apps[MAX_APPS];
static int      g_napps;
static uint32_t g_scan_ms;
static int      g_scroll;
static char     g_status[120];
static uint32_t g_gen;
static int      g_menu_app = -1;
static kbnav_t  g_nav;
static banana_pkg_t g_pkgs[MAX_PKGS];

static int inside(int mx, int my, int x, int y, int w, int h) {
    return mx >= x && mx < x + w && my >= y && my < y + h;
}

/* the two buttons at the top: x and width */
static int tool_w(int i) { return gfx_text_width(i ? _("Refresh") : _("Get apps...")) + 24; }
static int tool_x(int i) { return i ? 8 + tool_w(0) + 6 : 8; }

static void set_status(const char* s) { snprintf(g_status, sizeof(g_status), "%s", s); g_gen++; }

/* the installed apps with a window of their own (kernel pkg_is_desktop):
 * gui, not one of the system's own parts */
static void rescan(void) {
    int n = __banana->repo_list(g_pkgs, MAX_PKGS);
    if (n > MAX_PKGS) n = MAX_PKGS;
    if (n < 0) n = 0;
    int k = launcher_pick(g_pkgs, n, g_apps, MAX_APPS);
    uint32_t sig = 0;
    for (int i = 0; i < k; i++)
        for (const char* s = g_apps[i].name; *s; s++) sig = sig * 31u + (uint8_t)*s;
    static uint32_t last_sig;
    if (k != g_napps || sig != last_sig) g_gen++;
    g_napps = k;
    last_sig = sig;
    g_scan_ms = __banana->ticks_ms();
}

static int cols(void) { int c = (g_w - 16) / (TILE_W + 8); return c < 1 ? 1 : c; }
static int rows_visible(void) { int r = (g_h - GRID_Y - 24) / (TILE_H + 8); return r < 1 ? 1 : r; }

static int tile_rect(int i, int* x, int* y) {
    int c = cols();
    int row = i / c - g_scroll;
    if (row < 0 || row >= rows_visible()) return 0;
    *x = 8 + (i % c) * (TILE_W + 8);
    *y = GRID_Y + row * (TILE_H + 8);
    return 1;
}

static int tile_at(int mx, int my) {
    for (int i = 0; i < g_napps; i++) {
        int x, y;
        if (tile_rect(i, &x, &y) && inside(mx, my, x, y, TILE_W, TILE_H)) return i;
    }
    return -1;
}

static uint32_t name_color(const char* s) {
    static const uint32_t pal[] = { 0x003A7BD5u, 0x0057B65Au, 0x00E07040u, 0x008A5CD0u, 0x00D0A030u, 0x0030A8A8u, 0x00C04C70u };
    uint32_t h = 0;
    while (*s) h = h * 31u + (uint8_t)*s++;
    return pal[h % 7];
}

static void run_app(int i) {
    char err[128] = "", msg[200];
    char* argv[1] = { g_apps[i].name };
    if (__banana->app_run(g_apps[i].name, 1, argv, err, sizeof(err)) < 0) snprintf(msg, sizeof(msg), "%s: %s", _(g_apps[i].title), err);
    else snprintf(msg, sizeof(msg), _("Started %s"), _(g_apps[i].title));
    set_status(msg);
}

static void menu_cb(int id, void* arg) {
    (void)arg;
    int i = g_menu_app;
    if (i < 0 || i >= g_napps) return;
    if (id == 1) run_app(i);
    else if (id == 2) kport_cmd("settings apps %s", g_apps[i].name);      /* Settings > Apps, this one selected */
    else if (id == 3) {
        char msg[160] = "";
        __banana->repo_remove(g_apps[i].name, msg, sizeof(msg));
        rescan();
        set_status(msg);
    }
}

static void rclick(int mx, int my) {
    int i = tile_at(mx, my);
    if (i < 0) return;
    g_menu_app = i;
    ctx_item_t items[] = {
        { _("Open"), 1, 0 },
        { _("Details"), 2, 0 },
        { CTX_SEP, 0, 0 },
        { _("Uninstall"), 3, 0 },
    };
    ctxmenu_open(mx, my, items, 4, menu_cb, NULL);
}

static void click(int mx, int my) {
    g_gen++;
    kbnav_mouse(&g_nav);
    if (my >= TOOL_Y && my < TOOL_Y + 18) {
        if (mx >= tool_x(0) && mx < tool_x(0) + tool_w(0)) {
            char err[96];
            char* argv[1] = { (char*)"store" };
            if (__banana->app_run("store", 1, argv, err, sizeof(err)) >= 0) set_status(_("Opening the App Store..."));
            else { kport_cmd("deskctl open %s", EXAMPLES_DIR); set_status(_("Double-click a .bpk to install it")); }
        }
        else if (mx >= tool_x(1) && mx < tool_x(1) + tool_w(1)) { rescan(); set_status(_("Refreshed")); }
        return;
    }
    int i = tile_at(mx, my);
    if (i >= 0) run_app(i);
    else if (my > GRID_Y) {
        int total_rows = (g_napps + cols() - 1) / cols();
        if (my > g_h / 2 && g_scroll + rows_visible() < total_rows) g_scroll++;
        else if (my <= g_h / 2 && g_scroll > 0) g_scroll--;
    }
}

static int navkey(int code) {
    g_gen++;
    int cx, cy;
    int r = kbnav_key(&g_nav, code, &cx, &cy);
    if (r == 1) {
        int shown = g_nav.shown, focus = g_nav.focus;
        click(cx, cy);
        g_nav.shown = shown;
        g_nav.focus = focus;
    }
    return r != 0;
}

static void draw(void) {
    int W = g_w, H = g_h;
    gfx_fill_rect(0, 0, W, H, C_PANEL);
    kbnav_begin(&g_nav);
    for (int i = 0; i < 2; i++) {
        kbnav_add(&g_nav, tool_x(i), TOOL_Y, tool_w(i), 18);
        gfx_bevel(tool_x(i), TOOL_Y, tool_w(i), 18, TC(0x303740), TC(0x535D6E), TC(0x15191F));
        gfx_draw_text(tool_x(i) + 12, TOOL_Y + 5, i ? _("Refresh") : _("Get apps..."), C_TEXT, TC(0x303740));
    }
    if (g_napps == 0) {
        gfx_draw_text(16, GRID_Y + 10, _("No apps installed yet."), C_TEXT, C_PANEL);
        gfx_draw_text(16, GRID_Y + 30, _("Get apps... opens the App Store; or double-click a .bpk"), C_DIM, C_PANEL);
        gfx_draw_text(16, GRID_Y + 44, _("(try /usr/share/extras, a USB stick in /mnt/usb, or a"), C_DIM, C_PANEL);
        gfx_draw_text(16, GRID_Y + 58, _("download), or type: pkg install <file.bpk>"), C_DIM, C_PANEL);
        gfx_draw_text(16, GRID_Y + 82, _("Build your own with the Linux SDK (sdk/)."), C_DIM, C_PANEL);
    }
    for (int i = 0; i < g_napps; i++) {
        int tx, ty;
        if (!tile_rect(i, &tx, &ty)) continue;
        gfx_bevel(tx, ty, TILE_W, TILE_H, C_TILE, TC(0x404C60), TC(0x141920));
        kbnav_add(&g_nav, tx, ty, TILE_W, TILE_H);
        uint32_t ic = name_color(g_apps[i].name);
        int ix = tx + (TILE_W - 32) / 2;
        uint32_t hi = 0x00FFFFFFu & (ic + TC(0x303030)), lo = TC(0x101010);
        gfx_fill_rect(ix, ty + 8, 32, 32, ic);
        gfx_fill_rect(ix, ty + 8, 32, 1, hi); gfx_fill_rect(ix, ty + 8, 1, 32, hi);
        gfx_fill_rect(ix, ty + 39, 32, 1, lo); gfx_fill_rect(ix + 31, ty + 8, 1, 32, lo);
        char letter[2] = { g_apps[i].title[0], 0 };
        if (letter[0] >= 'a' && letter[0] <= 'z') letter[0] -= 32;
        gfx_draw_text_cells(ix + 8, ty + 16, 2, letter, TC(0xFFFFFF), ic);
        const char* t = _(g_apps[i].title);
        int tl = gfx_text_width(t);
        gfx_draw_text_clip(tl < TILE_W - 8 ? tx + (TILE_W - tl) / 2 : tx + 4, ty + 48, t, TILE_W - 8, C_TEXT, C_TILE);
        const char* kind = strcmp(g_apps[i].type, "gui") == 0 ? _("desktop") : _("terminal");
        gfx_draw_text(tx + (TILE_W - gfx_text_width(kind)) / 2, ty + 60, kind, C_DIM, C_TILE);
    }
    int total_rows = (g_napps + cols() - 1) / cols();
    if (total_rows > rows_visible()) {
        char more[64];
        snprintf(more, sizeof(more), _("rows %d-%d of %d (click above/below to scroll)"), g_scroll + 1,
                 g_scroll + rows_visible(), total_rows);
        int mx = tool_x(1) + tool_w(1) + 12;
        gfx_draw_text_clip(mx, TOOL_Y + 5, more, W - mx - 8, C_DIM, C_PANEL);
    }
    gfx_fill_rect(0, H - 16, W, 16, TC(0x161B22));
    char st[120];
    if (g_status[0]) snprintf(st, sizeof(st), "%s", g_status);
    else snprintf(st, sizeof(st), tr_n(g_napps, "%d app - click to open, right-click for more", "%d apps - click to open, right-click for more"), g_napps);
    int maxc = (W - 16) / 8;
    if (maxc < (int)sizeof(st) && maxc > 0) st[maxc] = 0;
    gfx_draw_text(8, H - 12, st, C_DIM, TC(0x161B22));
    kbnav_draw(&g_nav, TC(0xFFD34E));
}

static void target(void) {
    __banana->win_size(g_win, &g_w, &g_h);
    kport_target(__banana->win_pixels(g_win), g_w, g_w, g_h);
    g_gen++;
}

static int nav_code(int k) {
    switch (k) {
    case BANANA_KEY_UP: return KB_UP;
    case BANANA_KEY_DOWN: return KB_DOWN;
    case BANANA_KEY_LEFT: return KB_LEFT;
    case BANANA_KEY_RIGHT: return KB_RIGHT;
    case BANANA_KEY_HOME: return KB_HOME;
    case BANANA_KEY_END: return KB_END;
    case BANANA_KEY_PGUP: return KB_PGUP;
    case BANANA_KEY_PGDN: return KB_PGDN;
    case '\t': return (__banana->key_mods() & BANANA_MOD_SHIFT) ? KB_BACKTAB : KB_TAB;
    case '\r': case '\n': return KB_ENTER;
    case ' ': return KB_SPACE;
    case 27: return KB_ESC;
    default: return 0;
    }
}

int main(void) {
    kport_refresh();                                 /* (the theme, and the language: the title is in it) */
    g_win = __banana->win_open(_("Apps"), 520, 360);
    if (g_win < 0) { fputs("launcher: the Apps window is part of the desktop (startx) - `pkg list` lists the apps here\n", stderr); return 1; }
    __banana->win_set_resizable(g_win, 280, 180);
    __banana->win_wheel(g_win);
    target();
    gfx_init();
    rescan();
    uint32_t shown = 0, refreshed = __banana->ticks_ms();
    while (g_open) {
        banana_event_t ev;
        int any = 0;
        while (__banana->win_event(g_win, &ev)) {
            any = 1;
            switch (ev.type) {
            case BANANA_EV_CLOSE: g_open = 0; break;
            case BANANA_EV_RESIZE: target(); break;
            case BANANA_EV_MOUSE_DOWN:
                if (ctxmenu_is_open()) { if (ev.button == 1) ctxmenu_click(ev.x, ev.y); else ctxmenu_close(); g_gen++; break; }
                if (ev.button == 2) rclick(ev.x, ev.y);
                else if (ev.button == 1) click(ev.x, ev.y);
                break;
            case BANANA_EV_MOUSE_MOVE: if (ctxmenu_is_open()) ctxmenu_hover(ev.x, ev.y); break;
            case BANANA_EV_WHEEL: {
                int total_rows = (g_napps + cols() - 1) / cols();
                if (ev.y > 0 && g_scroll > 0) g_scroll--;
                else if (ev.y < 0 && g_scroll + rows_visible() < total_rows) g_scroll++;
                g_gen++;
                break;
            }
            case BANANA_EV_KEY: {
                int code = nav_code(ev.key);
                if (ctxmenu_is_open() && code) { ctxmenu_key(code); g_gen++; break; }
                if (code == KB_ESC || ev.key == 23) { g_open = 0; break; }   /* Esc, Ctrl+W */
                if (code) navkey(code);
                break;
            }
            }
        }
        uint32_t now = __banana->ticks_ms();
        if (now - refreshed >= 1000) {
            refreshed = now;
            if (kport_refresh()) { shown = 0; __banana->win_set_title(g_win, _("Apps")); }
        }
        if (now - g_scan_ms > 1500) rescan();          /* apps installed meanwhile */
        if (!g_open) break;
        uint32_t sig = (g_gen * 2654435761u) ^ ctxmenu_signature() ^ (uint32_t)g_napps * 7919u;
        if (sig != shown || !shown) {
            draw();
            if (ctxmenu_is_open()) ctxmenu_draw();
            __banana->win_update(g_win);
            shown = sig ? sig : 1;
        } else if (!any) __banana->sleep_ms(30);
    }
    __banana->win_close(g_win);
    return 0;
}
