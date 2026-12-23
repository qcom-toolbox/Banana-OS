/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The administrator prompt on the screen (what it asks: kernel/elevate.c).
 * Whoever shows the desktop draws it last, over everything, and gives it
 * the clicks first; a password typed here is seen by nobody else. After a
 * click that was its own, or a key, the screen is to be drawn again. */
#ifndef EPROMPT_H
#define EPROMPT_H
#include "fb.h"

void eprompt_draw(const fb_info_t* fi);    /* nothing if no question is open */
int  eprompt_click(int mx, int my);        /* 1: the click was its own */
void eprompt_key(char c);                  /* (while elevate_prompt_focused()) */

#endif
