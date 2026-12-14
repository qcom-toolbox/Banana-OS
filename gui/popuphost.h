/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POPUPHOST_H
#define POPUPHOST_H

#include "types.h"

/*
 * A desktop panel that is an app of its own in ring 3 (a popup window,
 * appwin.h): the calendar (apps/calpanel), the emoji panel
 * (apps/emojipick). The desktop keeps its app running as the session's
 * user, shows it anchored by its right edge and its bottom, hides it, and
 * hands it the pointer, the wheel and the keys while it is shown. The app
 * hides itself (win_popup_done) when it is done.
 */
typedef struct {
    int         kind;           /* APPWIN_POPUP_* */
    const char* pkg;            /* its package ("calpanel") */
    int         esc_closes;     /* Esc closes it here (else the app decides) */
    /* (state) */
    int         right, bottom;  /* where it was asked for */
    uint32_t    wait;           /* asked for while its app starts: since (ms, | 1) */
    uint32_t    started;
    int         warned;
} popuphost_t;

/* (the desktop's own task, each pass) the app running; shown once it is */
void ph_sync(popuphost_t* p);
/* shown (or hidden, if it is): its right edge at right, its bottom at bottom */
void ph_toggle(popuphost_t* p, int right, int bottom);
void ph_close(popuphost_t* p);
int  ph_is_open(const popuphost_t* p);
int  ph_contains(const popuphost_t* p, int mx, int my);
void ph_draw(const popuphost_t* p);
/* the desktop's key codes (ASCII, KB_*) handed to the app as its own */
void ph_key(popuphost_t* p, int code);
void ph_click(const popuphost_t* p, int mx, int my);
void ph_wheel(const popuphost_t* p, int dz);

#endif
