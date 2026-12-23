/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef WINSRV_H
#define WINSRV_H

#include "fs.h"
#include "types.h"
#include "usb.h"
#include "../sdk/include/banana_api.h"

/*
 * The apps' windows as the system keeps them (kernel/app.c's win_* calls):
 * whose each one is, the picture its app draws into and the one the desktop
 * shows, its size and title, and the events its app has not read yet.
 *
 * Where a window is on the screen, what is above it, its frame, and who
 * gets a key or a click is the desktop's (gui/appwin.c). It reads the
 * table - a window whose `change` is another number has something new -
 * and gives back events. It holds no pointer into it: a window may be
 * closed, and its place used again, between two of its frames (`serial`
 * says which window it is).
 */

#define APPWIN_MAX 32

/* what a window looks like around its picture (gui/appwin.c draws it; a new
 * window's size has to leave room for it) */
#define APPWIN_TITLE_H 20
#define APPWIN_BORDER  3
#define APPWIN_BAR_H   28

/* ── app side (owner: the app's process id) ── */
int       appwin_open(int owner, const char* title, int w, int h);   /* id, or -1 */
/* an app's window (owner: its app id): the picture is in the app's memory */
int       appwin_open_app(int app, const char* title, int w, int h);
uint32_t* appwin_pixels(int id, int owner);
void      appwin_update(int id, int owner);
int       appwin_event_here(int id, int owner, banana_event_t* ev);   /* (another core: -1 = the boot core does it) */
int       appwin_event(int id, int owner, banana_event_t* ev);
void      appwin_close(int id, int owner);
void      appwin_close_owner(int owner);        /* every window of an app that ends */
void      appwin_set_title(int id, int owner, const char* title);
void      appwin_size(int id, int owner, int* w, int* h);
/* the user may resize / maximize it (the app gets BANANA_EV_RESIZE) */
void      appwin_set_resizable(int id, int owner, int min_w, int min_h);
/* 0; -1: not now; -2: the desktop has not looked since this window opened -
 * whether it has the keyboard is not known yet (a frame later it is) */
int       appwin_capture_mouse(int id, int owner, int capture);
int       appwin_mouse_captured(int id, int owner);
/* 1 once the user clicked an app window's close button twice (the app
 * did not quit on the first BANANA_EV_CLOSE): the app is stopped */
int       appwin_kill_requested(int owner);
int       appwin_dropped(int id, int owner, int index, char* path, int cap);
/* media keys: the window that asked for them (win_media_keys) gets them, wherever the focus is */
void      appwin_set_media(int id, int owner);
void      appwin_set_wheel(int id, int owner);     /* wheel events instead of arrow keys */
int       appwin_set_raw_keys(int id, int owner, int on);   /* (win_raw_keys) */
int       appwin_key_mods(int owner); /* the modifiers of the key the app read last (-1: none) */
int       appwin_focused_owner(void);            /* the app whose window has the keyboard, -1 */

/* the desktop's popups (win_popup): the Start menu (apps/startmenu), the
 * network panel (apps/nettray) - windows with no frame, hidden until shown,
 * not in the order or on the taskbar; one of each kind, one shown at a time */
#define APPWIN_POPUP_START 0
#define APPWIN_POPUP_NET   1
#define APPWIN_POPUP_CAL   2
#define APPWIN_POPUP_EMOJI 3
#define APPWIN_POPUPS      4
int       appwin_open_popup(int kind, int app, int w, int h);   /* id, -1 (there is one already) */
void      appwin_popup_done(int id, int owner);       /* by the app (win_popup_done) */

/* ── desktop side ── */
typedef struct {
    uint32_t change;            /* another number: something below is new (not the picture) */
    uint32_t serial;            /* which window (never the same number twice); 0: none in this place */
    uint32_t gen;               /* another number: its picture is new */
    int      owner, app_mem;    /* its app; 0: a window of the kernel's own */
    uint32_t started_ms;        /* when its app's program started (0: not known) */
    int      cw, ch;            /* the picture's size */
    int      pending, pw, ph;   /* the size it was asked to take, until its app has read that */
    int      resizable, min_w, min_h;
    int      wheel, raw_keys;
    int      popup;             /* a popup's kind + 1 */
    uint32_t done;              /* (a popup) another number: its app says it is done */
    char     title[64];
    char     app[32];           /* its app's name */
} winsrv_info_t;

uint32_t winsrv_change(int id);                    /* the two numbers alone, to see whether to look */
uint32_t winsrv_gen(int id);
void     winsrv_looked(void);                      /* the desktop has read every change there is */
uint32_t winsrv_serial(void);                      /* the last window opened */
void     winsrv_looked_at(uint32_t serial);        /* ... every one up to this window */
void     winsrv_info(int id, winsrv_info_t* out);
/* the picture shown of window `serial`, held still until winsrv_unlock;
 * NULL (and nothing held): it is gone */
const uint32_t* winsrv_lock(int id, uint32_t serial, int* w, int* h, uintptr_t* hold);
void     winsrv_unlock(int id, uintptr_t hold);
#ifdef BANANA_DESKTOP                              /* (apps/desktop/shim.c: into the picture shared with the system) */
void     winsrv_blit(int id, uint32_t serial, int x, int y, int w, int h, int clear);
#endif

void     winsrv_push(int id, uint32_t serial, const banana_event_t* ev);
/* a new size for it (BANANA_EV_RESIZE; one event, the latest size wins) */
void     winsrv_resize(int id, uint32_t serial, int w, int h);
void     winsrv_stop(int id, uint32_t serial);     /* its app is to be stopped (appwin_kill_requested) */
/* files let go over it: BANANA_EV_DROP at x, y of its picture; 1, or 0 */
int      winsrv_drop(int id, uint32_t serial, int x, int y, const char (*paths)[FS_PATH_LEN], int n);
/* the window with the keyboard (-1: none, or not a window of an app's).
 * may_capture: it may take the mouse now; left: the button is held in it */
void     winsrv_focus(int id, int may_capture, int left);
int      winsrv_media_key(int key);                /* BANANA_KEY_PLAY...: 1 if a window took it */
/* while the window with the keyboard wants raw keys (win_raw_keys) they go
 * to it as they come: 1 then */
int      winsrv_raw_pump(void);

/* the mouse given to a window (win_capture_mouse) */
int      winsrv_captured(void);                    /* that window's id, -1. Looks for Escape first */
int      winsrv_capture_pending(void);             /* read-only: a timer interrupt may ask */
void     winsrv_release_mouse(void);
int      winsrv_capture_input(const mouse_state_t* m, int screen_w, int screen_h);   /* 1: the window had it */

/* a key event's modifiers (as it was typed), in buttons: taken off when the
 * app reads it (appwin_key_mods) */
#define WINSRV_KEY_MODS 0x100

#endif
