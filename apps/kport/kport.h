/* SPDX-License-Identifier: GPL-3.0-or-later */
/* kport: the desktop's own drawing code (gui/gfx.c, kbnav.c, ctxmenu.c,
 * i18n.c) in a ring-3 app. The app compiles those files as they are, with
 * -I kernel -I drivers -I gpu -I fs -I gui, and this gives them what they called in the kernel: the
 * screen (here the app's window), the fonts (the app API's), the theme's
 * colours and the language (from /proc/sysload). */
#ifndef KPORT_H
#define KPORT_H
#include <stdint.h>

/* where drawing goes: the window's pixels, w x h (stride in pixels) */
void kport_target(uint32_t* px, int stride, int w, int h);

/* /proc/sysload read again (the theme, the language, the interface font
 * follow it); 1 if the theme or the language changed: redraw everything */
int  kport_refresh(void);

/* its lines, as read by the last kport_refresh(): each "kind rest" */
int         kport_lines(void);
const char* kport_line(int i);              /* the whole line */
/* the i-th line of a kind, after the kind and its space; NULL past the end */
const char* kport_find(const char* kind, int i);

/* a system command (banana_api_t's kcmd), its output thrown away: its status */
int  kport_cmd(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
/* ... with what it printed in out (cap bytes, NUL-ended) */
int  kport_cmd_out(char* out, int cap, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
/* (64-bit: a command that is a program - unzip, umount, play... - runs as
 * one, from /bin; the others are the system's) */

/* a program run in the folder cwd (NULL: this app's) until it ends: its
 * exit status, or -1 if it did not start. Each line it writes goes to
 * line(), without its end */
int  kport_run(char* const argv[], const char* cwd, void (*line)(void* ctx, const char* s), void* ctx);

#endif
