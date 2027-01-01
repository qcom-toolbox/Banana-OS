/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef APPWIN_H
#define APPWIN_H

#include "fs.h"
#include "types.h"
#include "fb.h"
#include "winframe.h"
#include "usb.h"
#include "winsrv.h"
#include "../sdk/include/banana_api.h"

/*
 * The apps' windows on the desktop: where each one is, their order, frames
 * and popups, and which one gets the mouse and - while one is in front -
 * the keyboard. gui/gui.c draws them with its own. What a window holds
 * (its picture, its size, its events) is kernel/winsrv.c's: appwin_sync()
 * looks at what changed there.
 */

#define APPWIN_VT  1002          /* gui_focused_vt() while an app window is in front */

/* windows opened, closed, renamed, resized since the last look. Every frame
 * does it; also for whoever asks about the windows between two frames */
void      appwin_sync(void);
/* the mouse given to a window (win_capture_mouse) */
int       appwin_capture_active(void); /* check focus/Escape, release if needed */
int       appwin_capture_pending(void); /* read-only; cursor timer may use it */
void      appwin_release_mouse(void);
int       appwin_capture_input(const mouse_state_t* m,int screen_w,int screen_h);

/* ── desktop side ── */
int      appwin_is_open(void);
void     appwin_draw(const fb_info_t* fi);
/* only the front window's pixels changed: drawn alone, its client rectangle (1), or 0 */
int  appwin_fast_frame(int* x, int* y, int* w, int* h);
int      appwin_contains(int mx, int my);
/* files let go over an app window: it gets BANANA_EV_DROP (1 if one was there) */
int      appwin_drop(int mx, int my, const char (*paths)[FS_PATH_LEN], int n);
int      appwin_resize_cursor(int mx, int my);
void     appwin_wheel(int mx, int my, int dz);   /* as arrow keys to the window under it */   /* the mouse shows the resize arrows */
void     appwin_click(int mx, int my);
void     appwin_mouse(int mx, int my, int left);
uint32_t appwin_signature(void);
void     appwin_close_all(void);                /* the desktop quits: ask every app to close */
void     appwin_key(char c);                    /* a key while an app window is in front */
void     appwin_key_esc(void);                  /* an Esc with no [ after it: sent alone */
void     appwin_fkey(int k);                    /* F1-F12 (KEYF_*) for the front app window */
int      appwin_media_key(int k);             /* a media key (KEYF_*): 1 if a window took it */
void     appwin_rclick(int mx, int my);
void     appwin_focus(int focused);             /* the app windows went to front / back */

/* taskbar / Task Manager: window id 0..APPWIN_MAX-1 */
int      appwin_info(int id, char* title, int cap, int* minimized);   /* 0 if unused */
int      appwin_owner_of(int id);                /* its app's id, -1 if unused */
int      appwin_of_app(const char* name);        /* the first window of a running app named so, -1 */
void appwin_icon(const char* app, int x, int y, uint32_t bg);   /* (gui/gui.c) a program's icon, 14 x 14 */
const char* appwin_app(int id);                 /* the name of the program it belongs to, "" if none */
int appwin_fullscreen(int id);
void appwin_toggle_fullscreen(int id);
int      appwin_front_id(void);                 /* the topmost visible one, -1 */
void     appwin_minimize(int id, int min);
void     appwin_activate(int id);               /* restore + raise */
void     appwin_request_close(int id);          /* as its close button */
int      appwin_any_visible(void);
/* 1 once after a window opened (the desktop brings it to the front) */
int      appwin_take_new(void);     /* a window opened since: 1 in front, -1 behind the front one, 0 none */
void     appwin_note_click(void);    /* a mouse button went down (a window opening later stays behind) */

/* the desktop's popups (APPWIN_POPUP_*: kernel/winsrv.h), one shown at a time */
int      appwin_popup_owner(int kind);               /* its app's id, -1 if there is none */
int      appwin_popup_shown(int kind);
void     appwin_popup_size(int kind, int* w, int* h);
void     appwin_popup_show(int kind, int x, int bottom, int max_h);   /* (hides another one shown) */
void     appwin_popup_hide(int kind);                /* by the desktop: BANANA_EV_HIDE */
/* (the desktop's task) the keys as scancodes to the focused window that
 * wants them: 1 if it has the keyboard now */
int      appwin_raw_pump(void);
/* the one shown: */
int      appwin_popup_contains(int mx, int my);
void     appwin_popup_mouse(int mx, int my, int button);   /* 0 a move, 1 / 2 a click */
void     appwin_popup_wheel(int dz);
void     appwin_popup_key(int key);                  /* typed: a character or a BANANA_KEY_* */
void     appwin_popup_draw(void);

/* the window manager (gui/gui.c): virtual desktops hide windows, and
 * snapping, moving and dragging (Alt+drag) work on any of them */
void     appwin_set_hidden(int id, int hidden);
int      appwin_get_rect(int id, int* x, int* y, int* w, int* h);   /* outer; 0 if unused */
int      appwin_state(int id, int* maxed, int* snapped, int* resizable);
void     appwin_snap(int id, const win_rect_t* r, int where);        /* SNAP_NONE: back to its size */
void     appwin_move(int id, int x, int y);
void     appwin_start_drag(int id, int mx, int my);
int      appwin_at(int mx, int my, int* title);                     /* the window there, -1 */

#endif
