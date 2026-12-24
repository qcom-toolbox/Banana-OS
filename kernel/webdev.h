/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef WEBDEV_H
#define WEBDEV_H
#include "types.h"
#include "../sdk/include/banana_api.h"

/*
 * The web engine's broker is a program on the 64-bit system: apps/webhost
 * has the browser's tabs and the apps' web views - their addresses,
 * histories, cookies, downloads, sound, and what a page may ask for. It is
 * a service of init's, with a process for each user who has a view open,
 * which runs as that user. The kernel passes the apps' web_* calls on to it,
 * starts the restricted processes the pages live in (apps/webworker and the
 * others), keeps their limits, and carries what they and webhost say.
 *
 * /dev/webhost (root, one opener) is the service's: a read gives "UID\n", a
 * user who has a view and no process. It opens /dev/webhost/UID, starts one
 * with it as its descriptor 0, and forgets it. /dev/webhost/self is any
 * program's: the workers' half only (webhost --selftest).
 *
 * /dev/webhost/UID: a read gives bytes of the next requests, each a wh_req_t
 * and its len bytes; a write is one whole answer. The rest are ioctls: a
 * structure read and written in place; 0, or a negative errno.
 */
typedef struct {
    uint32_t id;                         /* for its answer; 0: nobody waits for one */
    uint32_t op;                         /* WH_* */
    int32_t  view;                       /* which: a number of the kernel's; WH_IS_TAB: a browser's tab, else an app's web view */
    int32_t  a[4];
    uint32_t len;                        /* the bytes after it */
    uint32_t cap;                        /* its answer's, at most */
} wh_req_t;
typedef struct { uint32_t id; int32_t rc; uint32_t len; } wh_answer_t;        /* and its len bytes */

/* (the app's number for it - 0..31, a tab 64..79 - and above it how many had that one before) */
#define WH_IS_TAB(v)  ((v) & 0x40)
#define WH_NOTE       9216u              /* a view's note, at most */
#define WH_BYTES      (32u << 20)        /* a request's bytes, at most (web_load_html) */
#define WH_TEXT       (64u << 10)        /* an answer's */

enum {
    WH_OPEN = 1,                         /* a: w, h */
    WH_BACK,                             /* a: w, h, had it a page; the note: it was in the process before, which died */
    WH_CLOSE,
    WH_LOAD,                             /* the address */
    WH_HTML,                             /* the page, a 0, its address, a 0 */
    WH_SIZE,                             /* a: w, h */
    WH_EVENT,                            /* a banana_event_t */
    WH_SCROLL, WH_GO,                    /* a: how far */
    WH_POST,                             /* the message */
    WH_ASKS = 32,                        /* from here on: answered */
    WH_POLL = 32,                        /* rc: web_poll()'s */
    WH_INFO,                             /* rc: loading; the title, a 0, the address, a 0 */
    WH_CTL,                              /* a: BANANA_WEBCTL_*; its in. rc, its out */
    WH_EVAL,                             /* the script. rc, the text */
    WH_MESSAGE,                          /* rc, the text */
    WH_COOKIES,                          /* (no view) the address. The header lines */
    WH_SAVE                              /* the address. rc 1: its download may have the cookies */
};

#define WD_REQ(n, type) (0x57000000ul | (unsigned long)(n) << 16 | sizeof(type))
#define WD_IS(req)      (((req) >> 24) == 0x57)
#define WD_SIZE(req)    ((req) & 0xFFFFu)

/* ── the workers ── a restricted process, fixed programs. A block of the
 * caller's that is in a memory file is used where it is; else it is copied
 * when the call is made (WD_PLAIN at most) */
#define WD_PLAIN (256u << 10)
enum { WD_LEGACY, WD_LIBJS, WD_MEDIA, WD_GPU, WD_PROBE };
typedef struct { int32_t kind, worker; char err[120]; } wd_start_t;
#define WD_START WD_REQ(1, wd_start_t)

enum { WD_ONLY_WAIT, WD_CALL, WD_REPLY };                    /* give */
enum { WD_NOTHING, WD_DONE, WD_ASKS, WD_GONE };              /* event */
typedef struct {
    int32_t  worker;
    uint32_t give;                       /* WD_CALL: a command; WD_REPLY: the answer to its WD_ASKS */
    uint64_t head;                       /* ... its ww_command_t, or ww_response_t */
    uint64_t in;                         /* ... the bytes that go with it (their number is in it) */
    uint64_t out;                        /* a command's: where its result goes */
    uint32_t out_cap, wall_ms, cpu_ms;   /* ... and its limits */
    uint32_t wait_ms;                    /* then: until something comes, at most */
    uint64_t state, ask;                 /* room for a ww_state_t (WD_DONE), a ww_resource_t (WD_ASKS) */
    int32_t  event;
    uint32_t out_used, body_used;        /* (WD_DONE: body: WD_BODY) */
    uint32_t memory;                     /* what it held, at most */
} wd_work_t;
#define WD_WORK  WD_REQ(2, wd_work_t)
typedef struct { int32_t worker; uint32_t len; uint64_t to; } wd_body_t;      /* the form's body, or what WW_NAVBODY was used for */
#define WD_BODY  WD_REQ(3, wd_body_t)
typedef struct { int32_t worker, alive, stop; uint32_t memory; char note[128]; } wd_worker_t;   /* stop: 1 CPU time, 2 time */
#define WD_WORKER WD_REQ(4, wd_worker_t)
typedef struct { int32_t worker; uint32_t wait_ms; } wd_stop_t;                /* it ends (waited for at most wait_ms); its number is free */
#define WD_STOP  WD_REQ(5, wd_stop_t)

/* ── the views ── */
typedef struct { int32_t view, w, h; uint32_t pad; uint64_t px; } wd_picture_t;   /* what web_draw() copies from: in a memory file */
#define WD_PICTURE WD_REQ(6, wd_picture_t)
typedef struct { int32_t view; uint32_t len; uint64_t from; } wd_note_t;
#define WD_NOTE  WD_REQ(7, wd_note_t)

/* what web_poll() and BANANA_WEBCTL_STATE say of a view, told when it changes: apps look 60 times a second.
 * seen: the last request it knows of (a[3]); with a newer one on its way, the process is asked (WH_POLL, WH_CTL) */
typedef struct { int32_t view; uint32_t seen; int32_t news, level; banana_webstate_t state; } wd_says_t;
#define WD_SAYS  WD_REQ(10, wd_says_t)
#define WD_LEVEL (BANANA_WEB_LOADING | BANANA_WEB_MESSAGE)   /* level: these, as they are; news: the others, since it was told */

typedef struct { int32_t libjs; } wd_engine_t;               /* `browser --libjs`, `--legacy` */
#define WD_ENGINE WD_REQ(8, wd_engine_t)
typedef struct { char line[240]; } wd_log_t;                 /* for the system's log */
#define WD_LOG   WD_REQ(9, wd_log_t)

/* the system's side (kernel/webdev.c; web_* calls: web/browser.h, web/webview.h) */
#ifndef BANANA_USER_WORKER
#include "uspace.h"
int  webdev_open(const char* name, uint32_t pid);        /* NULL: the service's: 0; else its number, or -errno */
void webdev_close(int which);
int  webdev_news(int which);                             /* 1: a read has something */
int  webdev_holds(uint32_t pid);                         /* this process has one of the devices */
long webdev_read(int which, void* out, uint32_t cap);    /* bytes; -11: nothing yet */
void webdev_wait(int which, uint32_t ms);                /* a user's process: until there is, or ms */
long webdev_write(int which, const void* p, uint32_t len);
/* the ioctls: the structure is the kernel's copy; -11: nothing yet, wait on
 * webdev_seq() and try again (kernel/app.c) */
long webdev_ioctl(int which, unsigned long req, void* arg, uspace_t* us);
volatile int* webdev_seq(int which, int worker);         /* moves with whatever happens to that worker */
void webdev_worker_gone(int app, uint32_t generation);   /* a restricted process ended */
#endif
#endif
