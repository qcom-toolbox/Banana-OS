/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef WEBHOST_H
#define WEBHOST_H
#include "types.h"
#include "../kernel/timer.h"
#include "../kernel/webdev.h"

/*
 * browser.c, webview.c, media.c and remote_page.c are compiled into the
 * 32-bit kernel, and for 64 bits into a program, apps/webhost
 * (BANANA_WEBHOST). This is what only that one has: the kernel is its side
 * of /dev/webhost (kernel/webdev.h). apps/webhost/sys.c has these.
 */
int   webhost_work(wd_work_t* w);                         /* WD_WORK; the other threads go on. 0, or -errno */
int   webhost_body(int worker, void* to, uint32_t len);   /* WD_BODY */
int   webhost_uses_libjs(void);
void* webhost_pixels(uint32_t bytes);                     /* memory for a picture (kfree) */
void  webhost_picture(int view, const uint32_t* px, int w, int h);        /* the view's, from now on */
void  webhost_note(int view, const char* url, int shown);                 /* where it is: for the next process, should this one end */

void  webhost_wake(void);                                 /* the engine's threads sleep until a page's next tick: there is something now */

/* A page's timers run at a tick, a round trip to its process: every 10 ms
 * while something comes of it, less often while nothing does. */
typedef struct { uint32_t last, every; } webhost_tick_t;
static inline uint32_t tick_left(const webhost_tick_t* k) {       /* ms until the next one */
    uint32_t past = timer_ms() - k->last;
    return past < k->every ? k->every - past : 0;
}
static inline void tick_done(webhost_tick_t* k, int news, int shown) {
    k->last = timer_ms();
    k->every = news ? 10 : shown ? 30 : 100;
}

/* a view that was in the process before, which ended: it says so, and may load its page again (url "": not known) */
void  bview_back(int view, const char* url, int shown, int page);
void  webview_back(int view, const char* url);
char* browser_ended_page(const char* url, uint32_t* len);
#endif
