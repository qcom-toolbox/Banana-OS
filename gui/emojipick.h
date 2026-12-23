/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef EMOJIPICK_H
#define EMOJIPICK_H

#include "types.h"
#include "fb.h"

/*
 * Win+. (or Win+;): the emoji panel, like Windows'. A panel above the
 * taskbar with the emoji in groups - the ones used lately first - and a
 * search: typing filters them by name. A click, Enter or Space (with no
 * search typed) types the emoji into the window in front, as if it came
 * from the keyboard; Tab / Shift+Tab change the group, Esc clears the
 * search and then closes. The emoji used lately are kept in
 * ~/.config/emoji-recent.
 *
 * The panel is an app (apps/emojipick/panel.c, a popup window in ring 3);
 * in the kernel these functions show it, hide it and pass it the pointer,
 * the wheel and the keys.
 */

int  ep_is_open(void);
int  ep_waits(void);                   /* asked for, its app still starting */
/* (the desktop's own task, each pass) the panel's app kept running, and
 * shown once it is there */
void ep_sync(void);
/* shown (or hidden) above the taskbar (bar_h high) */
void ep_toggle(const fb_info_t* fi, int bar_h);
void ep_close(void);
/* bar_h: the taskbar's height (the panel sits above it) */
void ep_draw(const fb_info_t* fi, int bar_h);
/* a key: KB_* (kbnav.h), '\b' or a typed character; 1 (always ours) */
int  ep_key(int code);
/* a click: on an emoji types it, on a group shows it; outside, the panel closes */
void ep_click(const fb_info_t* fi, int bar_h, int mx, int my);
/* the wheel over the panel scrolls it: 1 if it was over it */
int  ep_wheel(const fb_info_t* fi, int bar_h, int mx, int my, int dz);

#endif
