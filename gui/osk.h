/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * The on-screen keyboard: for a touchscreen, or a mouse when the real
 * keyboard is missing. It has the keys of the chosen layout (gui/kblayouts.c)
 * with what each gives right now (Shift, AltGr), and presses them as a real
 * keyboard would, so dead accents, shortcuts and games work the same.
 *
 * Whoever shows the screen draws it over everything and gives it the mouse
 * first: the desktop (kernel/screendev.c, or gui/gui.c in the 32-bit
 * kernel) and the login screen (gui/login.c).
 */
#ifndef OSK_H
#define OSK_H
#include "fb.h"

int  osk_shown(void);
void osk_show(int on);                     /* hidden: no key stays held */
/* where it is on this screen: over a bar of that height at the bottom, or at the top */
void osk_place(const fb_info_t* fi, int bar);
void osk_rect(int* x, int* y, int* w, int* h);
int  osk_bottom_h(void);                   /* what it takes of the bottom of the screen: 0 hidden, or at the top */
void osk_draw(void);
/* the pointer, each time it is looked at. 1: it is the keyboard's (pressed on
 * it: until it is let go) */
int  osk_mouse(int x, int y, int down);
int  osk_button(void);                     /* its button belongs on the taskbar: there is a touchscreen, unless Settings > Keyboard says */
void osk_set_button(int on);
/* a touchscreen's fingers, straight from its driver (0..65535 across and down):
 * keys go down when they are touched, and the next may before the last is up.
 * A number for osk_lift, or 0: not on the keyboard */
int  osk_touch(int x, int y);
void osk_lift(int finger);
int  osk_take_dirty(void);                 /* 1: it looks different since the last time: to be drawn again */

#endif
