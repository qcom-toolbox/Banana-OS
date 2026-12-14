/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "popuphost.h"
#include "appwin.h"
#include "gui.h"
#include "kbnav.h"
#include "timer.h"
#include "../sdk/include/banana_api.h"

static void show(popuphost_t* p) {
    int w, h;
    appwin_popup_size(p->kind, &w, &h);
    appwin_popup_show(p->kind, p->right - w, p->bottom, p->bottom);
    p->wait = 0;
}

void ph_sync(popuphost_t* p) {
    gui_popup_ensure(p->kind, p->pkg, &p->started, &p->warned);
    if (p->wait && appwin_popup_owner(p->kind) >= 0) show(p);
    else if (p->wait && timer_ms() - p->wait > 5000) p->wait = 0;
}

void ph_toggle(popuphost_t* p, int right, int bottom) {
    if (ph_is_open(p)) { ph_close(p); return; }
    p->right = right;
    p->bottom = bottom;
    if (appwin_popup_owner(p->kind) >= 0) show(p);
    else p->wait = timer_ms() | 1;           /* (its app is starting: shown once it is there) */
}

void ph_close(popuphost_t* p) { p->wait = 0; appwin_popup_hide(p->kind); }
int  ph_is_open(const popuphost_t* p) { return p->wait || appwin_popup_shown(p->kind); }
int  ph_contains(const popuphost_t* p, int mx, int my) { return appwin_popup_shown(p->kind) && appwin_popup_contains(mx, my); }
void ph_draw(const popuphost_t* p) { if (appwin_popup_shown(p->kind)) appwin_popup_draw(); }

void ph_key(popuphost_t* p, int code) {
    if (code == 27 || code == KB_ESC) {
        if (appwin_popup_shown(p->kind)) appwin_popup_key(27);
        if (p->esc_closes) ph_close(p);
        return;
    }
    int k = code == KB_LEFT ? BANANA_KEY_LEFT : code == KB_RIGHT ? BANANA_KEY_RIGHT : code == KB_TAB ? '\t' :
            code == KB_ENTER ? '\n' : code == KB_SPACE ? ' ' : code;      /* (UP, DOWN, HOME... DEL: the same; KB_BACKTAB as is) */
    if (appwin_popup_shown(p->kind)) appwin_popup_key(k);
}

void ph_click(const popuphost_t* p, int mx, int my) { if (appwin_popup_shown(p->kind)) appwin_popup_mouse(mx, my, 1); }
void ph_wheel(const popuphost_t* p, int dz) { if (appwin_popup_shown(p->kind)) appwin_popup_wheel(dz); }
