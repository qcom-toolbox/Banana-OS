/* SPDX-License-Identifier: GPL-3.0-or-later */
/* taskmgr [cpu | cores | gpu]: the Task Manager's window (taskmgr.c) */
#include <banana.h>
#include <stdio.h>
#include <string.h>
#include "i18n.h"
#include "kport.h"
#include "taskmgr.h"
#include "kbnav.h"
#include "ctxmenu.h"
#include "gfx.h"

static int g_win;

static void target(void) {
    int w = 0, h = 0;
    __banana->win_size(g_win, &w, &h);
    kport_target(__banana->win_pixels(g_win), w, w, h);
    taskmgr_resize(w, h);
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
    case BANANA_KEY_DELETE: return KB_DEL;
    case '\t': return (__banana->key_mods() & BANANA_MOD_SHIFT) ? KB_BACKTAB : KB_TAB;
    case '\r': case '\n': return KB_ENTER;
    default: return 0;
    }
}

int main(int argc, char** argv) {
    kport_refresh();                                 /* (the theme, and the language: the title is in it) */
    g_win = __banana->win_open(_("Task Manager"), 760, 500);
    if (g_win < 0) { fputs("taskmgr: the Task Manager is part of the desktop (startx) - try `top` here\n", stderr); return 1; }
    __banana->win_set_resizable(g_win, 600, 380);
    __banana->win_wheel(g_win);
    target();
    gfx_init();                                   /* (gui/gfx.c: draws only once told there is a screen) */
    taskmgr_open();
    if (argc > 1) {
        int what = !strcmp(argv[1], "cores") ? 1 : !strcmp(argv[1], "gpu") ? 2 : !strcmp(argv[1], "cpu") ? 0 : -1;
        if (what >= 0) taskmgr_show_perf(what);
    }
    uint32_t shown = 0, refreshed = __banana->ticks_ms();
    int left = 0;
    while (taskmgr_is_open()) {
        banana_event_t ev;
        int any = 0;
        while (__banana->win_event(g_win, &ev)) {
            any = 1;
            switch (ev.type) {
            case BANANA_EV_CLOSE: taskmgr_close(); break;
            case BANANA_EV_RESIZE: target(); break;
            case BANANA_EV_MOUSE_DOWN:
                if (ev.button == 2) taskmgr_rclick(ev.x, ev.y);
                else if (ev.button == 1) { left = 1; taskmgr_click(ev.x, ev.y); }
                break;
            case BANANA_EV_MOUSE_UP: if (ev.button == 1) left = 0; taskmgr_mouse(ev.x, ev.y, left); break;
            case BANANA_EV_MOUSE_MOVE: taskmgr_mouse(ev.x, ev.y, left); break;
            case BANANA_EV_WHEEL: taskmgr_wheel(0, 0, ev.y); break;
            case BANANA_EV_KEY: {
                int code = nav_code(ev.key);
                if (ctxmenu_is_open() && (code || ev.key == 27)) { ctxmenu_key(code ? code : KB_ESC); break; }
                if (code) { taskmgr_navkey(code); break; }
                if (ev.key == ' ' ) { if (!taskmgr_navkey(KB_SPACE)) taskmgr_key(' '); break; }
                if (ev.key == 8 || ev.key == 127) { taskmgr_key('\b'); break; }
                if (ev.key > 0 && ev.key < 256) taskmgr_key((char)ev.key);
                break;
            }
            }
        }
        uint32_t now = __banana->ticks_ms();
        if (now - refreshed >= 1000) {               /* (taskmgr_signature samples once a second too) */
            refreshed = now;
            if (kport_refresh()) { shown = 0; __banana->win_set_title(g_win, _("Task Manager")); }
        }
        uint32_t sig = taskmgr_signature() ^ ctxmenu_signature();
        if (taskmgr_is_open() && (sig != shown || !shown)) {
            taskmgr_draw();
            __banana->win_update(g_win);
            shown = sig ? sig : 1;
        } else if (!any) __banana->sleep_ms(30);
    }
    __banana->win_close(g_win);
    return 0;
}
