/* SPDX-License-Identifier: GPL-3.0-or-later */
/* settings [--page N] [--status TEXT] [--app NAME]: the Settings window
 * (settings.c). The desktop starts one (`settings PAGE`, its menus); while
 * it is open, the desktop's requests come through /proc/sysconf's `req`. */
#include <banana.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "i18n.h"
#include "kport.h"
#include "sx.h"
#include "stapp.h"
#include "kbnav.h"
#include "gfx.h"

static int g_win;

static void target(void) {
    int w = 0, h = 0;
    __banana->win_size(g_win, &w, &h);
    kport_target(__banana->win_pixels(g_win), w, w, h);
    settings_size(w, h);
}

/* a key as the desktop gave it to the kernel's windows (kbnav.h) */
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
    default: return 0;
    }
}

static void key(int k) {
    int code = nav_code(k);
    if (code) {
        if (settings_navkey(code)) return;
        if (code == KB_TAB || code == KB_BACKTAB) settings_key('\t');
        else if (code == KB_ENTER) settings_key('\n');
        return;
    }
    if (k == 23) { settings_close(); return; }           /* Ctrl+W */
    if (k == ' ') { if (!settings_navkey(KB_SPACE)) settings_key(' '); return; }
    if (k == 8 || k == 127) { settings_key('\b'); return; }
    if (k > 0 && k < 256) settings_key((char)k);
}

/* a page, a message, an app: from the command line or the desktop */
static void show(int page, const char* status, const char* app) {
    if (app && app[0]) settings_show_app(app);
    else if (page >= 0) settings_open_page(page);
    if (status && status[0]) settings_show_status(status);
}

int main(int argc, char** argv) {
    int page = -1;
    const char* status = NULL;
    const char* app = NULL;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--page")) page = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--status")) status = argv[i + 1];
        else if (!strcmp(argv[i], "--app")) app = argv[i + 1];
    }
    kport_refresh();                                 /* (the theme, and the language: the title is in it) */
    g_win = __banana->win_open(_("Settings"), 780, 528);
    if (g_win < 0) { fputs("settings: Settings is part of the desktop - run `startx` first\n", stderr); return 1; }
    __banana->win_set_resizable(g_win, 680, 480);
    __banana->win_wheel(g_win);
    sx_refresh();
    gfx_init();
    settings_open();
    target();
    show(page, status, app);
    {   /* (a request the desktop made before this window was up is not one to replay) */
        int p;
        char s[96], a[64];
        sx_request(&p, s, sizeof(s), a, sizeof(a));
    }
    uint32_t shown = 0, refreshed = __banana->ticks_ms();
    int left = 0, mx = 0, my = 0;
    while (settings_is_open()) {
        banana_event_t ev;
        int any = 0;
        while (__banana->win_event(g_win, &ev)) {
            any = 1;
            switch (ev.type) {
            case BANANA_EV_CLOSE: settings_close(); break;
            case BANANA_EV_RESIZE: target(); break;
            case BANANA_EV_MOUSE_DOWN:
                mx = ev.x; my = ev.y;
                if (ev.button == 2) settings_rclick(ev.x, ev.y);
                else if (ev.button == 1) { left = 1; settings_click(ev.x, ev.y); }
                break;
            case BANANA_EV_MOUSE_UP: mx = ev.x; my = ev.y; if (ev.button == 1) left = 0; settings_mouse(ev.x, ev.y, left); break;
            case BANANA_EV_MOUSE_MOVE: mx = ev.x; my = ev.y; settings_mouse(ev.x, ev.y, left); break;
            case BANANA_EV_WHEEL: settings_wheel(mx, my, ev.y); break;
            case BANANA_EV_KEY: key(ev.key); break;
            }
            if (!settings_is_open()) break;
        }
        if (!settings_is_open()) break;
        uint32_t now = __banana->ticks_ms();
        if (now - refreshed >= 1000) {                /* the system's settings, the theme, the language */
            refreshed = now;
            if (kport_refresh()) __banana->win_set_title(g_win, _("Settings"));
            sx_refresh();
            int p;
            char s[96], a[64];
            if (sx_request(&p, s, sizeof(s), a, sizeof(a))) show(p, s, a);
        }
        uint32_t sig = settings_signature();
        if (sig != shown || !shown) {
            settings_draw(NULL);
            __banana->win_update(g_win);
            shown = sig ? sig : 1;
        } else if (!any) __banana->sleep_ms(30);
    }
    __banana->win_close(g_win);
    return 0;
}
