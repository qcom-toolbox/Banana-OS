/* SPDX-License-Identifier: GPL-3.0-or-later */
/* diskmgr: Disk Management's window (diskmgr.c) - `diskmgr gui`, diskmgmt.msc */
#include <banana.h>
#include <stdio.h>
#include "i18n.h"
#include "kport.h"
#include "diskmgr.h"
#include "kbnav.h"
#include "ctxmenu.h"
#include "gfx.h"

static int g_win;

static void target(void) {
    int w = 0, h = 0;
    __banana->win_size(g_win, &w, &h);
    kport_target(__banana->win_pixels(g_win), w, w, h);
    diskmgr_resize(w, h);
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
    case ' ': return KB_SPACE;
    case 27: return KB_ESC;
    default: return 0;
    }
}

int main(void) {
    kport_refresh();                                 /* (the theme, and the language: the title is in it) */
    g_win = __banana->win_open(_("Disk Management"), 760, 530);
    if (g_win < 0) { fputs("diskmgr: the Disk Management window is part of the desktop (startx) - `diskmgr` lists the disks here\n", stderr); return 1; }
    __banana->win_set_resizable(g_win, 560, 380);
    __banana->win_wheel(g_win);
    target();
    gfx_init();
    diskmgr_open();
    uint32_t shown = 0, refreshed = __banana->ticks_ms();
    while (diskmgr_is_open()) {
        banana_event_t ev;
        int any = 0;
        while (__banana->win_event(g_win, &ev)) {
            any = 1;
            switch (ev.type) {
            case BANANA_EV_CLOSE: diskmgr_close(); break;
            case BANANA_EV_RESIZE: target(); break;
            case BANANA_EV_MOUSE_DOWN:
                if (ctxmenu_is_open()) { if (ev.button == 1) ctxmenu_click(ev.x, ev.y); else ctxmenu_close(); break; }
                if (ev.button == 2) diskmgr_rclick(ev.x, ev.y);
                else if (ev.button == 1) diskmgr_click(ev.x, ev.y);
                break;
            case BANANA_EV_MOUSE_MOVE: if (ctxmenu_is_open()) ctxmenu_hover(ev.x, ev.y); break;
            case BANANA_EV_WHEEL: diskmgr_wheel(ev.x, ev.y, ev.y); break;
            case BANANA_EV_KEY: {
                int code = nav_code(ev.key);
                if (ctxmenu_is_open() && code) { ctxmenu_key(code); break; }
                if (ev.key == BANANA_KEY_DELETE) code = KB_DEL;
                if (code == KB_SPACE) code = 0;                     /* (a space: typed into its dialog) */
                if (code && diskmgr_navkey(code)) break;
                if (ev.key == ' ' && diskmgr_navkey(KB_SPACE)) break;
                if (ev.key == 13) ev.key = 10;                     /* (Enter) */
                if (ev.key > 0 && ev.key < 256) diskmgr_key((char)ev.key);   /* (Esc: closes it, or its dialog) */
                break;
            }
            }
        }
        uint32_t now = __banana->ticks_ms();
        if (now - refreshed >= 1000) {                /* the theme, the language */
            refreshed = now;
            if (kport_refresh()) { shown = 0; __banana->win_set_title(g_win, _("Disk Management")); }
        }
        if (!diskmgr_is_open()) break;
        uint32_t sig = diskmgr_signature() ^ ctxmenu_signature();     /* (it looks for plugged devices once a second) */
        if (sig != shown || !shown) {
            diskmgr_draw(NULL);
            if (ctxmenu_is_open()) ctxmenu_draw();
            __banana->win_update(g_win);
            shown = sig ? sig : 1;
        } else if (!any) __banana->sleep_ms(30);
    }
    __banana->win_close(g_win);
    return 0;
}
