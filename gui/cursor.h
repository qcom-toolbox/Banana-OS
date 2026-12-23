/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef GUI_CURSOR_H
#define GUI_CURSOR_H

#include "usb.h"

/*
 * The mouse pointer on the screen. It is drawn over the frame shown, never
 * into the desktop's picture (the back buffer): when only the mouse moves,
 * its old spot is shown again from there and it is drawn elsewhere - no
 * full repaint. A display that has a pointer of its own (gpu/gpu.h) shows
 * it instead. The timer interrupt moves it too (cursor_tick), so what
 * changes where it is (cursor_feed) runs with interrupts off.
 */
enum { CUR_ARROW, CUR_BUSY, CUR_RESIZE };      /* -1: none is shown */

void cursor_screen(int w, int h);              /* the screen's size: it stays inside */
void cursor_feed(const mouse_state_t* m, int* x, int* y);     /* what the mouse did: where it is now */
void cursor_pos(int* x, int* y);
void cursor_set(int x, int y);
void cursor_uncover(void);                     /* its spot shown again without it, before a new frame */
void cursor_draw(int x, int y, int shape);     /* over the frame just shown */
void cursor_follow(int x, int y, int shape);   /* no new frame: only if it moved or looks different */
void cursor_lost(void);                        /* something else is on the screen: it is not drawn any more */
void cursor_image_lost(void);                  /* a new display mode: the display forgot its picture */
void cursor_hide(void);                        /* the display's own pointer off */
void cursor_tick(void);                        /* (the timer interrupt) follows the mouse between frames */

#endif
