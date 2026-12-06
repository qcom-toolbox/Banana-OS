/* SPDX-License-Identifier: GPL-3.0-or-later */
/* calpanel: the calendar a click on the taskbar's clock opens, in ring 3.
 * It was the kernel's (kernel/calpanel.c); the same panel (panel.c), here
 * in a popup window of its own (win_popup): the desktop starts this app as
 * its user, shows the window above the clock (BANANA_EV_SHOW), hands it
 * the pointer and the keys, and hides it again (BANANA_EV_HIDE). It stays
 * running, hidden, so it opens at once. */
#include <banana.h>
#include <stdio.h>
#include <string.h>
#include "kport.h"
#include "kbnav.h"
#include "gfx.h"
#include "calpanel.h"
#include "popupapp.h"

extern const int CAL_PW, CAL_PH;

static int      g_win = -1, g_w, g_h, g_shown, g_run = 1;
static uint32_t g_gen;

static void target(void) {
    __banana->win_size(g_win, &g_w, &g_h);
    kport_target(__banana->win_pixels(g_win), g_w, g_w, g_h);
    g_gen++;
}

static void clear(void) {
    uint32_t* px = __banana->win_pixels(g_win);
    for (long i = 0; i < (long)g_w * g_h; i++) px[i] = BANANA_CLEAR;
}

static void draw(void) {
    clear();
    cal_draw();
    __banana->win_update(g_win);
}

/* (the panel: its right edge at the window's, its bottom at the window's) */
static void open_panel(void) { cal_toggle(g_w, g_h + 6); }

int main(void) {
    if (!BANANA_HAS(__banana, win_popup)) { fputs("calpanel: this system has no popup windows (win_popup)\n", stderr); return 1; }
    kport_refresh();
    gfx_init();
    g_win = popupapp_open(CAL_PW, CAL_PH);
    if (g_win < 0) { fputs("calpanel: the desktop's calendar: only with the desktop, as its user\n", stderr); return 1; }
    target();
    uint32_t shown_sig = 0, refreshed = __banana->ticks_ms(), clock_at = refreshed;
    int drawn = 0, second = -1;
    while (g_run) {
        banana_event_t ev;
        int any = 0;
        while (__banana->win_event(g_win, &ev)) {
            any = 1;
            switch (ev.type) {
            case BANANA_EV_CLOSE: g_run = 0; break;                 /* the desktop quits */
            case BANANA_EV_RESIZE: target(); if (cal_is_open()) { cal_close(); open_panel(); } break;
            case BANANA_EV_SHOW: g_shown = 1; if (!cal_is_open()) open_panel(); break;
            case BANANA_EV_HIDE:                                    /* (cleared: nothing old shows when it opens again) */
                g_shown = 0;
                cal_close();
                clear();
                __banana->win_update(g_win);
                break;
            case BANANA_EV_MOUSE_DOWN: if (ev.button == 1) cal_click(ev.x, ev.y); break;
            case BANANA_EV_KEY: cal_key(popupapp_code(ev.key)); break;
            }
            g_gen++;
        }
        if (!g_run) break;
        if (g_shown && !cal_is_open()) {                         /* (closed by itself: Esc, Enter) */
            g_shown = 0;
            __banana->win_popup_done(g_win);
            clear();
            __banana->win_update(g_win);
        }
        uint32_t now = __banana->ticks_ms();
        if (now - refreshed >= (g_shown ? 1000u : 3000u)) {         /* the theme, the language */
            refreshed = now;
            if (kport_refresh()) g_gen++;
        }
        if (g_shown && now - clock_at >= 200u) {                   /* the clock's seconds */
            clock_at = now;
            banana_time_t t;
            __banana->localtime(&t);
            if (t.second != second) { second = t.second; g_gen++; }
        }
        if (g_shown && (g_gen != shown_sig || !drawn)) {
            draw();
            shown_sig = g_gen;
            drawn = 1;
        } else if (!any) {
            __banana->sleep_ms(g_shown ? 10 : 30);
        }
        if (!g_shown) drawn = 0;
    }
    __banana->win_close(g_win);
    return 0;
}
