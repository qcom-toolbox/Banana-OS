/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef HOST_H
#define HOST_H
/* apps/webhost: main.c (the service, a user's requests), sys.c (what the
 * kernel is for web/browser.c and the others), fetch.c (its http_fetch) */
#include <stdint.h>

#define VIEWS 48                         /* web/webview.c's 32 and web/browser.c's 16 */

/* The code of web/ was written for the kernel's tasks: one runs at a time,
 * until it sleeps. So here: a thread runs with this lock, and lets go of it
 * only where it waits (task_sleep_ms, a worker, the network). */
void host_lock(void);
void host_unlock(void);
void host_news(void);                    /* the threads that sleep look for something to do at once */
int  host_ioctl(unsigned long req, void* arg);       /* /dev/webhost/UID; 0, or -errno. Without the lock where it waits */
void host_init(void);

/* the views, by the number web/ gave them and by the kernel's */
typedef struct { int used, local, number; char* note; unsigned seen; } view_t;      /* seen: its last request (a[3]) */
extern view_t g_views[VIEWS];
view_t* view_local(int local);
void views_say(void);                    /* the kernel hears what changed of them (WD_SAYS): before the lock goes, and before an answer */
#endif
