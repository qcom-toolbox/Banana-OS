/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The emoji panel (Win+.): an app of its own (apps/emojipick, a popup
 * window in ring 3), kept running as the desktop's user; the desktop shows
 * it above the taskbar and hands it the pointer, the wheel and the keys
 * while it is open (popuphost.c). The app types the emoji picked into the
 * window in front, and closes itself (Esc with no search, a pick). */
#include "emojipick.h"
#include "popuphost.h"
#include "appwin.h"

static popuphost_t g_ph = { .kind = APPWIN_POPUP_EMOJI, .pkg = "emojipick", .esc_closes = 0 };

void ep_sync(void) { ph_sync(&g_ph); }
int  ep_is_open(void) { return ph_is_open(&g_ph); }
int  ep_waits(void) { return g_ph.wait != 0; }
void ep_close(void) { ph_close(&g_ph); }
void ep_toggle(const fb_info_t* fi, int bar_h) {
    if (!fi) return;
    ph_toggle(&g_ph, (int)fi->width - 12, (int)fi->height - bar_h - 10);
}
void ep_draw(const fb_info_t* fi, int bar_h) { (void)fi; (void)bar_h; ph_draw(&g_ph); }
int  ep_key(int code) { ph_key(&g_ph, code); return 1; }
void ep_click(const fb_info_t* fi, int bar_h, int mx, int my) {
    (void)fi; (void)bar_h;
    if (ph_contains(&g_ph, mx, my)) ph_click(&g_ph, mx, my);
    else ph_close(&g_ph);
}
int ep_wheel(const fb_info_t* fi, int bar_h, int mx, int my, int dz) {
    (void)fi; (void)bar_h;
    if (!ph_contains(&g_ph, mx, my)) return 0;
    ph_wheel(&g_ph, dz);
    return 1;
}
