/* SPDX-License-Identifier: GPL-3.0-or-later */
/* nettray: the taskbar's network panel, in ring 3. It was the kernel's
 * (kernel/nettray.c); the same panel (panel.c), here in a popup window of
 * its own (win_popup): the desktop starts this app as its user, shows the
 * window above the network icon (BANANA_EV_SHOW), hands it the pointer and
 * the keys, and hides it again (BANANA_EV_HIDE). It reads the network from
 * /proc/nettray and changes it with sysconf (netshim.c); its Settings
 * buttons open Settings. It stays running, hidden, so it opens at once. */
#include <banana.h>
#include <stdio.h>
#include <string.h>
#include "kport.h"
#include "kbnav.h"
#include "gfx.h"
#include "nettray.h"
#include "netshim.h"

#define WIN_W (360 + 8)                 /* the panel, 4 pixels in, its shadow 4 out */
#define WIN_H 480

static int      g_win = -1, g_w, g_h, g_shown, g_run = 1;
static uint32_t g_gen;

static void target(void) {
    __banana->win_size(g_win, &g_w, &g_h);
    kport_target(__banana->win_pixels(g_win), g_w, g_w, g_h);
    g_gen++;
}

static void draw(void) {
    uint32_t* px = __banana->win_pixels(g_win);
    for (long i = 0; i < (long)g_w * g_h; i++) px[i] = BANANA_CLEAR;      /* (what the panel leaves: the desktop shows through) */
    nettray_draw();
    __banana->win_update(g_win);
}

static void act(int r) {
    if (r == NETTRAY_SETTINGS) kport_cmd("settings network");
    else if (r == NETTRAY_WIFI_SETTINGS) kport_cmd("settings wifi");
}

/* the app's keys as the panel's (ASCII, KB_*) */
static int code(int k) {
    switch (k) {
    case BANANA_KEY_LEFT:  return KB_LEFT;
    case BANANA_KEY_RIGHT: return KB_RIGHT;
    case KB_BACKTAB:       return KB_BACKTAB;
    case '\t':             return (__banana->key_mods() & BANANA_MOD_SHIFT) ? KB_BACKTAB : '\t';
    case '\r':             return '\n';
    default:               return k;                   /* (UP, DOWN, HOME... DELETE: the same numbers) */
    }
}

static int open_popup(void) {
    for (int tries = 0; tries < 25; tries++) {                 /* (another user's panel may still be ending) */
        g_win = __banana->win_popup(WIN_W, WIN_H);
        if (g_win >= 0) return 0;
        __banana->sleep_ms(200);
    }
    return -1;
}

int main(void) {
    if (!BANANA_HAS(__banana, win_popup)) { fputs("nettray: this system has no popup windows (win_popup)\n", stderr); return 1; }
    kport_refresh();
    gfx_init();
    if (open_popup() != 0) { fputs("nettray: the desktop's network panel: only with the desktop, as its user\n", stderr); return 1; }
    target();
    netshim_refresh();
    uint32_t shown_sig = 0, refreshed = __banana->ticks_ms(), read_at = refreshed;
    int drawn = 0;
    while (g_run) {
        banana_event_t ev;
        int any = 0;
        while (__banana->win_event(g_win, &ev)) {
            any = 1;
            switch (ev.type) {
            case BANANA_EV_CLOSE: g_run = 0; break;                 /* the desktop quits */
            case BANANA_EV_RESIZE: target(); if (nettray_is_open()) { nettray_close(); nettray_toggle(WIN_W - 4, g_h); } break;
            case BANANA_EV_SHOW:
                g_shown = 1;
                netshim_refresh();
                read_at = __banana->ticks_ms();
                if (!nettray_is_open()) nettray_toggle(WIN_W - 4, g_h);     /* (the panel's bottom 4 above the window's) */
                break;
            case BANANA_EV_HIDE:                                    /* (cleared: nothing old shows when it opens again) */
                g_shown = 0;
                nettray_close();
                { uint32_t* px = __banana->win_pixels(g_win); for (long i = 0; i < (long)g_w * g_h; i++) px[i] = BANANA_CLEAR; }
                __banana->win_update(g_win);
                break;
            case BANANA_EV_MOUSE_MOVE: nettray_hover(ev.x, ev.y); break;
            case BANANA_EV_MOUSE_DOWN: if (ev.button == 1) act(nettray_click(ev.x, ev.y)); break;
            case BANANA_EV_KEY: act(nettray_key(code(ev.key))); break;
            }
            g_gen++;
        }
        if (!g_run) break;
        if (g_shown && !nettray_is_open()) {                     /* (closed by itself: Esc, a Settings button) */
            g_shown = 0;
            __banana->win_popup_done(g_win);
            uint32_t* px = __banana->win_pixels(g_win);
            for (long i = 0; i < (long)g_w * g_h; i++) px[i] = BANANA_CLEAR;
            __banana->win_update(g_win);
        }
        uint32_t now = __banana->ticks_ms();
        if (now - refreshed >= (g_shown ? 1000u : 3000u)) {         /* the theme, the language */
            refreshed = now;
            if (kport_refresh()) g_gen++;
        }
        if (g_shown && now - read_at >= 500u) {                     /* the network, twice a second while open */
            read_at = now;
            if (netshim_refresh()) g_gen++;
        }
        uint32_t sig = g_gen * 2654435761u + nettray_sig() * 40503u;
        if (g_shown && (sig != shown_sig || !drawn)) {
            draw();
            shown_sig = sig;
            drawn = 1;
        } else if (!any) {
            __banana->sleep_ms(g_shown ? 10 : 30);
        }
        if (!g_shown) drawn = 0;
    }
    __banana->win_close(g_win);
    return 0;
}
