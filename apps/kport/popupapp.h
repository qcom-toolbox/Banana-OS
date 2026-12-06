/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POPUPAPP_H
#define POPUPAPP_H

/* For a desktop panel in ring 3 (a popup window: apps/calpanel,
 * apps/emojipick), shared by them: header only. */
#include <banana.h>
#include "kbnav.h"

/* its popup window: -1 when this is not the installed panel or not run by
 * the desktop's user (another user's panel may still be ending: a few tries) */
static inline int popupapp_open(int w, int h) {
    for (int tries = 0; tries < 25; tries++) {
        int win = __banana->win_popup(w, h);
        if (win >= 0) return win;
        __banana->sleep_ms(200);
    }
    return -1;
}

/* the app's keys as the panels' (ASCII, KB_*: kbnav.h) */
static inline int popupapp_code(int k) {
    switch (k) {
    case BANANA_KEY_LEFT:  return KB_LEFT;
    case BANANA_KEY_RIGHT: return KB_RIGHT;
    case KB_BACKTAB:       return KB_BACKTAB;
    case '\t':             return (__banana->key_mods() & BANANA_MOD_SHIFT) ? KB_BACKTAB : KB_TAB;
    case '\r': case '\n':  return KB_ENTER;
    case ' ':              return KB_SPACE;
    case 27:               return KB_ESC;
    default:               return k;                   /* (UP, DOWN, HOME... DELETE: the same numbers) */
    }
}

#endif
