/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Touchscreens (see touchscreen.h): HID reports -> fingers -> the pointer.
 *
 * The button of a tap goes down where the finger came down, and only once it
 * is lifted, moves or rests: until then it can still become a scroll or a
 * right click. References: Microsoft "Touchscreen Required HID Top-Level
 * Collections" (contacts, the hybrid mode that spreads them over reports).
 */
#include "touchscreen.h"
#include "../gui/osk.h"
#include "kstring.h"
#include "timer.h"
#include "usb.h"

#define REST_MS   600       /* a finger that stays: right click */
#define CLICK_MS  50        /* how long a click's button is held */
#define SLOP      1000      /* less than this far (of 65535: 1.5 % of the screen): it did not move */
#define NOTCH     2200      /* two fingers: one wheel notch each 3.4 % of the screen */

enum { IDLE, TOUCH, DRAG, SCROLL, OVER };       /* OVER: until all fingers are gone */

static int iabs(int v) { return v < 0 ? -v : v; }
static int find(const hid_field_t* f, int nf, uint32_t usage, int finger, int rid) {
    for (int i = 0; i < nf; i++)
        if (f[i].type == HID_INPUT && f[i].app == HID_U(0x0D, 0x04) && f[i].usage == usage && f[i].finger == finger &&
            (rid < 0 || f[i].rid == rid) && !(f[i].flags & 1)) return i;
    return -1;
}

static int g_found;
int tsc_found(void) { return g_found; }

int tsc_setup(touchscreen_t* t, const hid_field_t* f, int nf) {
    memset(t, 0, sizeof(*t));
    /* (fingers in collections of their own, or a screen that knows one, without) */
    int first = find(f, nf, HID_U(0x01, 0x30), 0, -1) >= 0 ? 0 : -1;
    int x0 = find(f, nf, HID_U(0x01, 0x30), first, -1);
    if (x0 < 0 || (f[x0].flags & 4)) return 0;
    t->rid = f[x0].rid;
    for (int k = 0; k < (first < 0 ? 1 : TSC_FINGERS); k++) {
        int fi = first + k;
        t->fx[k] = find(f, nf, HID_U(0x01, 0x30), fi, t->rid);
        t->fy[k] = find(f, nf, HID_U(0x01, 0x31), fi, t->rid);
        t->tip[k] = find(f, nf, HID_U(0x0D, 0x42), fi, t->rid);
        t->conf[k] = find(f, nf, HID_U(0x0D, 0x47), fi, t->rid);
        t->cid[k] = find(f, nf, HID_U(0x0D, 0x51), fi, t->rid);
        if (t->fx[k] < 0 || t->fy[k] < 0 || t->tip[k] < 0) break;
        t->nfing = k + 1;
    }
    t->count = find(f, nf, HID_U(0x0D, 0x54), -1, t->rid);
    g_found += t->nfing > 0;
    return t->nfing > 0;
}

/* ── gestures ── */

static void at(touchscreen_t* t, int x, int y, int buttons) { mouse_inject_abs_src(mouse_src(&t->src), x, y, buttons); }

static void click(touchscreen_t* t, int button) {
    at(t, t->sx, t->sy, button);
    t->button = button;
    t->release_at = timer_ms() + CLICK_MS;
}
static void release(touchscreen_t* t) {
    if (!t->button) return;
    t->button = 0;
    at(t, t->sx, t->sy, 0);
}

static void fingers(touchscreen_t* t) {
    int a = -1, b = -1, n = 0;
    for (int i = 0; i < TSC_SLOTS; i++) {
        if (!t->slot[i].down) continue;
        if (a < 0) a = i; else if (b < 0) b = i;
        n++;
    }
    /* (the finger it goes by stays the same one) */
    if (t->state != IDLE && t->one >= 0 && t->slot[t->one].down && a != t->one) { b = a; a = t->one; }
    switch (t->state) {
    case IDLE:
        if (!n) return;
        if (t->button) { release(t); return; }           /* (a tap right after one: its click ends first, there) */
        t->one = a;
        t->two = -1;
        t->x = t->sx = t->slot[a].x;
        t->y = t->sy = t->slot[a].y;
        t->since = timer_ms();
        t->state = TOUCH;
        at(t, t->x, t->y, 0);                            /* (the pointer is there: menus light up) */
        /* fall through */
    case TOUCH:
        if (n >= 2) {
            t->two = b;
            t->two_y = (t->slot[a].y + t->slot[b].y) / 2;
            t->scrolled = 0;
            t->moved = 0;
            t->state = SCROLL;
            return;
        }
        if (!n) {
            t->state = IDLE;
            click(t, 1);
            return;
        }
        t->x = t->slot[t->one].x;
        t->y = t->slot[t->one].y;
        if (iabs(t->x - t->sx) > SLOP || iabs(t->y - t->sy) > SLOP) {
            at(t, t->sx, t->sy, 1);                      /* (down where it began, read there before it moves) */
            t->state = DRAG;
            t->late = 1;
        }
        return;
    case DRAG:
        if (!t->slot[t->one].down) {
            at(t, t->x, t->y, 0);
            t->state = n ? OVER : IDLE;
            return;
        }
        t->x = t->slot[t->one].x;
        t->y = t->slot[t->one].y;
        t->late = 0;
        at(t, t->x, t->y, 1);
        return;
    case SCROLL:
        if (n < 2) {
            if (!t->moved && timer_ms() - t->since < REST_MS) click(t, 2);     /* two fingers, a tap */
            t->state = n ? OVER : IDLE;
            return;
        }
        if (t->slot[t->one].down && t->two >= 0 && t->slot[t->two].down) {
            int y = (t->slot[t->one].y + t->slot[t->two].y) / 2;
            t->scrolled += y - t->two_y;
            t->two_y = y;
            if (!t->moved && iabs(t->scrolled) > SLOP) t->moved = 1;
            int notches = t->moved ? t->scrolled / NOTCH : 0;
            if (notches) {
                t->scrolled -= notches * NOTCH;
                mouse_inject_wheel(-notches);            /* (fingers go down: what is above comes) */
            }
        } else {                                         /* (another pair of fingers) */
            t->one = a;
            t->two = b;
            t->two_y = (t->slot[a].y + t->slot[b].y) / 2;
        }
        return;
    default:
        if (!n) t->state = IDLE;
    }
}

void tsc_tick(touchscreen_t* t) {
    uint32_t now = timer_ms();
    if (t->button && (int32_t)(now - t->release_at) >= 0) release(t);
    if (t->state == DRAG && t->late) { t->late = 0; at(t, t->x, t->y, 1); }
    if (t->state == TOUCH && now - t->since >= REST_MS) {
        t->state = OVER;
        click(t, 2);
    }
}

/* ── reports ── */

static int across(const hid_field_t* f, int v) {
    if (f->lmax <= f->lmin) return 0;
    int64_t p = ((int64_t)v - f->lmin) * 65535 / ((int64_t)f->lmax - f->lmin);
    return p < 0 ? 0 : p > 65535 ? 65535 : (int)p;
}

void tsc_report(touchscreen_t* t, const hid_field_t* f, int rid, const uint8_t* r, int n) {
    if (rid != t->rid) return;
#define V(i) ((i) < 0 ? 0 : (int)hid_value(r, n, &f[i]))
    uint32_t seen = 0;
    /* how many there are: in the first report of a moment; 0 in the others (hybrid mode) */
    int all = t->count >= 0 ? V(t->count) : -1;
    int here = all > 0 && all < t->nfing ? all : t->nfing;      /* (the rest of the places hold old values) */
    int any = 0, blank = 1;
    for (int k = 0; k < here; k++) { any |= V(t->tip[k]); if (V(t->fx[k]) || V(t->fy[k])) blank = 0; }
    for (int k = 0; k < here; k++) {
        if (f[t->fx[k]].bit + f[t->fx[k]].size > n * 8 || f[t->fy[k]].bit + f[t->fy[k]].size > n * 8) break;     /* (cut short) */
        int id = t->cid[k] >= 0 ? V(t->cid[k]) & (TSC_SLOTS - 1) : k;
        int down = V(t->tip[k]) && (t->conf[k] < 0 || V(t->conf[k]));       /* (not a palm) */
        if (seen & (1u << id)) continue;
        if (!down && all <= 0 && !V(t->fx[k]) && !V(t->fy[k])) continue;    /* (an empty place, not the lifted finger 0) */
        if (t->slot[id].key && !down) { osk_lift(t->slot[id].key); t->slot[id].key = 0; }
        if (down) {
            t->slot[id].x = across(&f[t->fx[k]], V(t->fx[k]));
            t->slot[id].y = across(&f[t->fy[k]], V(t->fy[k]));
            seen |= 1u << id;
            if (!t->slot[id].down && !t->slot[id].key) t->slot[id].key = osk_touch(t->slot[id].x, t->slot[id].y);
        }
        t->slot[id].down = down && !t->slot[id].key;
    }
#undef V
    /* one report has them all: who is not in it is gone, said or not */
    if (t->count < 0 || (all > 0 && all <= t->nfing) || (!any && blank))
        for (int i = 0; i < TSC_SLOTS; i++) {
            if (seen & (1u << i)) continue;
            if (t->slot[i].key) { osk_lift(t->slot[i].key); t->slot[i].key = 0; }
            t->slot[i].down = 0;
        }
    fingers(t);
}

void tsc_gone(touchscreen_t* t) {
    for (int i = 0; i < TSC_SLOTS; i++) if (t->slot[i].key) { osk_lift(t->slot[i].key); t->slot[i].key = 0; }
}
