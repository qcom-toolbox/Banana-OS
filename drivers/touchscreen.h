/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef TOUCHSCREEN_H
#define TOUCHSCREEN_H

#include "types.h"
#include "hidparse.h"

/*
 * Touchscreens, shared by the drivers that read them (drivers/i2chid.c,
 * laptops and tablets; usb/usbhid.c): the fingers of a HID report, and what
 * they mean for the pointer:
 *
 *   tap                        a click there (two taps: a double click)
 *   one finger moves           drags what is under it
 *   one finger rests           right click (0.6 s)
 *   two fingers move           scroll: the page follows them
 *   two fingers tap            right click
 */

#define TSC_FINGERS 10
#define TSC_SLOTS   16

typedef struct {
    /* the report and its fields (indexes into the device's fields, -1: none) */
    int rid, nfing;
    int tip[TSC_FINGERS], conf[TSC_FINGERS], cid[TSC_FINGERS], fx[TSC_FINGERS], fy[TSC_FINGERS];
    int count;                      /* how many fingers there are, in all its reports of this moment */
    struct { int down, x, y, key; } slot[TSC_SLOTS];     /* 0..65535 across / down the screen; key: it is on the on-screen keyboard (gui/osk.h), down is 0 then */
    /* the gesture */
    int      state, one, two;       /* the slots of the finger, or the two, it goes by */
    int      sx, sy, x, y;          /* where it began, and is */
    int      two_y, scrolled;       /* two fingers: their middle, what no notch was made of yet */
    int      moved, late;           /* late: a drag has begun, its first move is still to be sent */
    int      button;                /* held for a moment (a click) */
    uint32_t since, release_at;
    int      src;                   /* its own buttons (kernel/usb.h mouse_source), 0 until first used */
} touchscreen_t;

/* 1: these fields are a touchscreen's (HID application 0D/04), and t is ready */
int  tsc_setup(touchscreen_t* t, const hid_field_t* f, int nf);
/* how many touchscreens were found since the start */
int  tsc_found(void);
/* one input report (the bytes after its ID) */
void tsc_report(touchscreen_t* t, const hid_field_t* f, int rid, const uint8_t* r, int n);
/* it was unplugged: no finger stays on the on-screen keyboard */
void tsc_gone(touchscreen_t* t);
/* called often: what goes by time (a resting finger, the end of a click) */
void tsc_tick(touchscreen_t* t);

#endif
