/* SPDX-License-Identifier: GPL-3.0-or-later */
/* startmenu: the desktop's Start menu, in ring 3. It was gui/startmenu.c,
 * drawn by the kernel; the same menu (menu.c), here in a popup window of
 * its own (win_popup): the desktop starts this app as its user, shows the
 * window above the Start button (BANANA_EV_SHOW), hands it the pointer
 * and the keys, and hides it again (BANANA_EV_HIDE). What the menu opens,
 * pins or turns off it asks of the desktop with deskctl (action, show,
 * pin, unpin, shortcut); what it may offer comes from `deskctl menu`; the
 * programs are the package manager's (repo_list, as the Apps window).
 * It stays running, hidden, so the menu is there at once. */
#include <banana.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "kport.h"
#include "kbnav.h"
#include "ctxmenu.h"
#include "gfx.h"
#include "i18n.h"
#include "theme.h"
#include "progicons.h"
#include "menu.h"

#define MENU_H   500
#define MAX_PKGS 256

int g_installer, g_sleep_ok, g_users = 1;
launcher_app_t g_pkgs[48];
int g_npkgs;

static int      g_win = -1, g_w, g_h, g_shown, g_run = 1;
static int      g_fresh;                /* reset since it was last used: nothing to do when shown */
static uint32_t g_gen;
static char     g_pinned[24][PKG_NAME_MAX + 8];
static int      g_npinned;
static banana_pkg_t g_all[MAX_PKGS];

static void target(void) {
    __banana->win_size(g_win, &g_w, &g_h);
    kport_target(__banana->win_pixels(g_win), g_w, g_w, g_h);
    g_gen++;
}

/* the installed desktop apps (as the Apps window: not the system's own parts) */
static uint32_t hash(const void* p, int n, uint32_t h) {
    for (int i = 0; i < n; i++) h = (h ^ ((const unsigned char*)p)[i]) * 16777619u;
    return h;
}

static int rescan(void) {
    static uint32_t last;
    int n = __banana->repo_list(g_all, MAX_PKGS);
    if (n > MAX_PKGS) n = MAX_PKGS;
    memset(g_pkgs, 0, sizeof(g_pkgs));
    int k = n > 0 ? launcher_pick(g_all, n, g_pkgs, 48) : 0;
    g_npkgs = 0;
    for (int i = 0; i < k; i++) if (!startmenu_own(g_pkgs[i].title)) g_pkgs[g_npkgs++] = g_pkgs[i];
    memset(g_pkgs + g_npkgs, 0, (size_t)(48 - g_npkgs) * sizeof(g_pkgs[0]));
    for (int i = 1; i < g_npkgs; i++)                        /* A-Z by their names, as the kernel's list was */
        for (int j = i; j > 0 && strcasecmp(g_pkgs[j].title, g_pkgs[j - 1].title) < 0; j--) {
            launcher_app_t t = g_pkgs[j]; g_pkgs[j] = g_pkgs[j - 1]; g_pkgs[j - 1] = t;
        }
    uint32_t h = hash(g_pkgs, g_npkgs * (int)sizeof(g_pkgs[0]), 2166136261u);
    int changed = h != last;
    last = h;
    return changed;
}

/* what the desktop lets it offer, and what is pinned to the taskbar */
static int desk_info(void) {
    static char out[2048];
    static uint32_t last;
    kport_cmd_out(out, sizeof(out), "deskctl menu");
    uint32_t h = hash(out, (int)strlen(out), 2166136261u);
    int changed = h != last;
    last = h;
    g_npinned = 0;
    for (char* l = out; l && *l; ) {
        char* nl = strchr(l, '\n');
        if (nl) *nl = 0;
        if (!strncmp(l, "installer ", 10)) g_installer = atoi(l + 10);
        else if (!strncmp(l, "sleep ", 6)) g_sleep_ok = atoi(l + 6);
        else if (!strncmp(l, "users ", 6)) g_users = atoi(l + 6);
        else if (!strncmp(l, "pinned ", 7) && g_npinned < 24) {
            strncpy(g_pinned[g_npinned], l + 7, sizeof(g_pinned[0]) - 1);
            g_pinned[g_npinned][sizeof(g_pinned[0]) - 1] = 0;
            g_npinned++;
        }
        l = nl ? nl + 1 : NULL;
    }
    return changed;
}

/* ── what the menu asks for ───────────────────────────────────────── */

static const char* const BUILTIN[] = { [SM_TERMINAL] = "Terminal", [SM_FILES] = "Files", [SM_BROWSER] = "Browser",
    [SM_NOTEPAD] = "Notepad", [SM_APPS] = "Apps", [SM_TASKMGR] = "Task Manager", [SM_SETTINGS] = "Settings",
    [SM_DEVMGR] = "Device Manager", [SM_DISKMGR] = "Disk Management" };
static const char* const POWER[] = { [SM_INSTALL] = "install", [SM_SHUTDOWN] = "shutdown", [SM_RESTART] = "restart",
    [SM_LOCK] = "lock", [SM_QUIT] = "quit", [SM_SLEEP] = "sleep", [SM_SWITCH] = "switch" };
#define NSM (int)(sizeof(POWER) / sizeof(POWER[0]))

static const char* builtin(int sm) { return sm > 0 && sm < (int)(sizeof(BUILTIN) / sizeof(BUILTIN[0])) ? BUILTIN[sm] : NULL; }

/* "app:NAME" for the desktop: a built-in program's name or an installed app's */
static void target_of(int sm, const char* app, char* out, int cap) {
    const char* b = builtin(sm);
    snprintf(out, (size_t)cap, "app:%s", b ? b : app);
}

/* the menu closes itself once it asked for something */
static void done(void) {
    __banana->win_popup_done(g_win);
    g_shown = 0;
    ctxmenu_close();
    startmenu_reset();
    g_fresh = 1;
    g_gen++;
}

void host_action(int sm) {
    char t[64];
    if (builtin(sm)) { target_of(sm, NULL, t, sizeof(t)); kport_cmd("deskctl action \"%s\"", t); }
    else if (sm > 0 && sm < NSM && POWER[sm]) kport_cmd("deskctl action %s", POWER[sm]);
    done();
}

void host_run_app(const char* name) {
    kport_cmd("deskctl action \"app:%s\"", name);
    done();
}

void host_open_path(const char* path) {
    kport_cmd(strchr(path, '"') ? "deskctl show '%s'" : "deskctl show \"%s\"", path);
    done();
}

void host_close(void) { done(); }

void host_program_icon(int sm, const char* app, int x, int y, int big, uint32_t bg) {
    progicon_scale = big ? 2 : 1;
    switch (sm) {
    case SM_TERMINAL: progicon_terminal(x, y, bg); break;
    case SM_FILES:    progicon_files(x, y, bg); break;
    case SM_BROWSER:  progicon_browser(x, y, bg); break;
    case SM_NOTEPAD:  progicon_notepad(x, y, bg); break;
    case SM_APPS:     progicon_apps(x, y, bg); break;
    case SM_TASKMGR:  progicon_taskmgr(x, y, bg); break;
    case SM_DEVMGR:   progicon_devmgr(x, y, bg); break;
    case SM_DISKMGR:  progicon_diskmgr(x, y, bg); break;
    case SM_SETTINGS: progicon_settings(x, y, bg); break;
    case SM_INSTALL:  progicon_install(x, y, bg); break;
    default:          progicon_app(app ? app : "", x, y, bg); break;
    }
    progicon_scale = 1;
}

/* a right-click on a program: open it, a shortcut on the desktop, pin it */
enum { SMM_OPEN = 1, SMM_DESKTOP, SMM_PIN, SMM_UNPIN };
static struct { int sm; char app[PKG_NAME_MAX], label[48]; } g_smm;

static int pinned(const char* t) {
    for (int i = 0; i < g_npinned; i++) if (!strcmp(g_pinned[i], t)) return 1;
    return 0;
}

static void menu_cb(int id, void* arg) {
    (void)arg;
    char t[64];
    target_of(g_smm.sm, g_smm.app, t, sizeof(t));
    if (id == SMM_OPEN) {
        if (g_smm.sm) host_action(g_smm.sm); else host_run_app(g_smm.app);
    } else if (id == SMM_DESKTOP) {
        kport_cmd("deskctl shortcut \"%s\" \"%s\"", g_smm.label, t);
    } else if (id == SMM_PIN || id == SMM_UNPIN) {
        kport_cmd("deskctl %s \"%s\"", id == SMM_PIN ? "pin" : "unpin", t);
        desk_info();
    }
    g_gen++;
}

static void rclick(int mx, int my) {
    const fb_info_t* fi = fb_info();
    if (!startmenu_program_at(fi, mx, my, &g_smm.sm, g_smm.app, sizeof(g_smm.app), g_smm.label, sizeof(g_smm.label))) return;
    if (g_smm.sm) g_smm.app[0] = 0;
    char t[64];
    target_of(g_smm.sm, g_smm.app, t, sizeof(t));
    int p = pinned(t);
    ctx_item_t items[] = {
        { _("Open"), SMM_OPEN, 0 },
        { CTX_SEP, 0, 0 },
        { _("Add to desktop"), SMM_DESKTOP, 0 },
        { p ? _("Unpin from taskbar") : _("Pin to taskbar"), p ? SMM_UNPIN : SMM_PIN, 0 },
    };
    ctxmenu_open(mx, my, items, 4, menu_cb, NULL);
}

static int nav_code(int k) {
    switch (k) {
    case BANANA_KEY_UP: return KB_UP;
    case BANANA_KEY_DOWN: return KB_DOWN;
    case BANANA_KEY_LEFT: return KB_LEFT;
    case BANANA_KEY_RIGHT: return KB_RIGHT;
    case BANANA_KEY_HOME: return KB_HOME;
    case BANANA_KEY_END: return KB_END;
    case '\t': return KB_TAB;
    case '\r': case '\n': return KB_ENTER;
    case ' ': return KB_SPACE;
    case 27: return KB_ESC;
    default: return 0;
    }
}

static void key(int k) {
    if (ctxmenu_is_open()) {
        int code = nav_code(k);
        if (code) ctxmenu_key(code);
        return;
    }
    switch (k) {
    case BANANA_KEY_UP:    startmenu_arrow('A'); break;
    case BANANA_KEY_DOWN:  startmenu_arrow('B'); break;
    case BANANA_KEY_RIGHT: startmenu_arrow('C'); break;
    case BANANA_KEY_LEFT:  startmenu_arrow('D'); break;
    case 27:               startmenu_escape(); break;
    case '\r':             startmenu_key('\n'); break;
    case 127:              startmenu_key('\b'); break;
    default:               if (k > 0 && k < 256) startmenu_key((char)k); break;
    }
}

static void draw(void) {
    uint32_t* px = __banana->win_pixels(g_win);
    for (long i = 0; i < (long)g_w * g_h; i++) px[i] = BANANA_CLEAR;      /* (its rounded corners: the desktop shows through) */
    startmenu_draw(fb_info());
    if (ctxmenu_is_open()) ctxmenu_draw();
    __banana->win_update(g_win);
}

/* the window: as wide as the menu is (the language decides), 500 high (less on a small screen) */
static int open_popup(void) {
    for (int tries = 0; tries < 25; tries++) {                 /* (another user's menu may still be ending) */
        g_win = __banana->win_popup(startmenu_width(), MENU_H);
        if (g_win >= 0) return 0;
        __banana->sleep_ms(200);
    }
    return -1;
}

int main(void) {
    if (!BANANA_HAS(__banana, win_popup)) { fputs("startmenu: this system has no Start menu window (win_popup)\n", stderr); return 1; }
    kport_refresh();
    gfx_init();
    if (open_popup() != 0) { fputs("startmenu: the desktop's Start menu: only with the desktop, as its user\n", stderr); return 1; }
    target();
    rescan();
    desk_info();
    startmenu_reset();
    g_fresh = 1;
    uint32_t shown_sig = 0, drawn = 0, refreshed = __banana->ticks_ms(), scanned = refreshed;
    while (g_run) {
        banana_event_t ev;
        int any = 0;
        while (__banana->win_event(g_win, &ev)) {
            any = 1;
            switch (ev.type) {
            case BANANA_EV_CLOSE: g_run = 0; break;                 /* the desktop quits */
            case BANANA_EV_RESIZE: target(); break;
            case BANANA_EV_SHOW:                                    /* (ready: read and drawn while hidden) */
                g_shown = 1;
                if (!g_fresh) { startmenu_reset(); g_gen++; }
                g_fresh = 0;
                break;
            case BANANA_EV_HIDE:
                g_shown = 0;
                ctxmenu_close();
                startmenu_reset();                                  /* (fresh for the next time) */
                g_fresh = 1;
                g_gen++;
                break;
            case BANANA_EV_MOUSE_MOVE:
                if (ctxmenu_is_open()) ctxmenu_hover(ev.x, ev.y);
                else startmenu_hover(fb_info(), ev.x, ev.y);
                g_gen++;
                break;
            case BANANA_EV_MOUSE_DOWN:
                if (ctxmenu_is_open()) {
                    if (ev.button == 1 && ctxmenu_contains(ev.x, ev.y)) ctxmenu_click(ev.x, ev.y);
                    else ctxmenu_close();
                } else if (ev.button == 2) rclick(ev.x, ev.y);
                else if (ev.button == 1) startmenu_click(fb_info(), ev.x, ev.y);
                g_gen++;
                break;
            case BANANA_EV_WHEEL: startmenu_wheel(ev.y); g_gen++; break;
            case BANANA_EV_KEY: key(ev.key); g_gen++; break;
            }
        }
        if (!g_run) break;
        uint32_t now = __banana->ticks_ms();
        if (now - refreshed >= (g_shown ? 1000u : 3000u)) {           /* the theme, the language */
            refreshed = now;
            if (kport_refresh()) {
                g_gen++;
                if (!g_shown && startmenu_width() != g_w) {         /* (another language: another width) */
                    __banana->win_close(g_win);
                    if (open_popup() != 0) return 1;
                    target();
                }
            }
        }
        if (!g_shown && now - scanned >= 3000u) {                /* apps installed, pins, ... meanwhile */
            scanned = now;
            if (rescan() | desk_info()) { startmenu_reset(); g_fresh = 1; g_gen++; }
        }
        uint32_t sig = g_gen * 2654435761u + startmenu_signature() * 40503u + ctxmenu_signature();
        if (sig != shown_sig || !drawn) {   /* (a sum: with ^, gen 1 cancelled the menu own signature) */
            draw();
            shown_sig = sig;
            drawn = 1;
        } else if (!any) {
            __banana->sleep_ms(g_shown ? 10 : 30);      /* (hidden: a Ctrl+T is seen within 30 ms) */
        }
    }
    __banana->win_close(g_win);
    return 0;
}
