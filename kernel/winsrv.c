/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The apps' windows: the system's half (winsrv.h). The desktop's is
 * gui/appwin.c. */
#include "winsrv.h"
#include "app.h"
#include "fb.h"
#include "keyboard.h"
#include "kheap.h"
#include "kstring.h"
#include "mouse_capture.h"
#include "theme.h"
#include "timer.h"
#include "uaccess.h"

#define EVQ      64
#define DROP_MAX 64

typedef struct {
    int       used;
    winsrv_info_t i;               /* what the desktop is told */
    uint32_t* px;                  /* what the app draws into (the app's own memory if i.app_mem: an app in ring 3) */
    uint32_t* shown;               /* what the desktop shows: px as of the last win_update */
    banana_event_t q[EVQ];
    int       qh, qt;
    int       kill;                /* closed twice: its app is stopped (appwin_kill_requested) */
    char    (*drop)[FS_PATH_LEN];  /* the last files dropped on it */
    int       ndrop;
} win_t;

static win_t    g_win[APPWIN_MAX];
static uint32_t g_serial, g_change, g_looked;      /* (g_looked: the last window the desktop knows of) */
static mouse_capture_t g_capture = { .win = -1, .owner = -1 };
static uint32_t g_capture_escape;
static int      g_kbd = -1, g_kbd_capture, g_kbd_left;     /* (winsrv_focus) */
/* the window that gets the media keys (play / pause, next...) wherever
 * the focus is: the last one that asked (a music player) */
static int      g_media = -1, g_media_owner = -1;

static int scr_w(void) { const fb_info_t* fi = fb_info(); return fi && fi->width ? (int)fi->width : 800; }
static int scr_h(void) { const fb_info_t* fi = fb_info(); return fi && fi->height ? (int)fi->height : 600; }

/* An app's win_update runs on the core the app is on (kernel/app.c
 * syscall_here): its frame copied into `shown` there, not on the boot core.
 * This lock keeps that copy apart from what the boot core does to a
 * window's buffers - drawing `shown`, a new size, closing it (interrupts
 * off while held: the copy runs with them off anyway). */
static volatile int g_lock;
static uintptr_t lock(void) {
    uintptr_t f = 0;
#ifndef APPWIN_HOST_TEST   /* (a host test is a Linux program: no cli there) */
    __asm__ volatile("pushf; pop %0; cli" : "=r"(f) :: "memory");
#endif
    while (__sync_lock_test_and_set(&g_lock, 1)) while (g_lock) __asm__ volatile("pause");
    return f;
}
static void unlock(uintptr_t f) {
    __sync_lock_release(&g_lock);
#ifndef APPWIN_HOST_TEST
    if (f & 0x200) __asm__ volatile("sti" ::: "memory");
#else
    (void)f;
#endif
}

static win_t* get(int id, int owner) {
    if (id < 0 || id >= APPWIN_MAX || !g_win[id].used || g_win[id].i.owner != owner) return NULL;
    return &g_win[id];
}
static win_t* at(int id, uint32_t serial) {
    if (id < 0 || id >= APPWIN_MAX || !g_win[id].used || g_win[id].i.serial != serial) return NULL;
    return &g_win[id];
}
static void changed(win_t* w) { w->i.change = ++g_change; }

/* ── events ── */

static void push(win_t* w, const banana_event_t* ev) {
    uintptr_t f = lock();                   /* (the app may take events on another core: appwin_event_here) */
    int next = (w->qh + 1) % EVQ, last = (w->qh + EVQ - 1) % EVQ;
    /* mouse moves coalesce: only the latest position matters */
    if (ev->type == BANANA_EV_MOUSE_MOVE && w->qh != w->qt && w->q[last].type == BANANA_EV_MOUSE_MOVE) {
        w->q[last] = *ev;
        unlock(f);
        return;
    }
    if (ev->type == BANANA_EV_MOUSE_REL && w->qh != w->qt && w->q[last].type == BANANA_EV_MOUSE_REL &&
        w->q[last].buttons == ev->buttons) {
        w->q[last].x = mouse_capture_add(w->q[last].x, ev->x);
        w->q[last].y = mouse_capture_add(w->q[last].y, ev->y);
        unlock(f);
        return;
    }
    if (next == w->qt && ev->type == BANANA_EV_CAPTURE) w->qt = (w->qt + 1) % EVQ;
    if (next != w->qt) {                    /* (full: dropped) */
        w->q[w->qh] = *ev;
        w->qh = next;
    }
    unlock(f);
}

void winsrv_push(int id, uint32_t serial, const banana_event_t* ev) {
    win_t* w = at(id, serial);
    if (w) push(w, ev);
}

/* per app (its id): the modifiers of the key it read last, and when; a
 * mouse event (or another's) ends them */
#define KM_SLOTS 128
static int      g_km[KM_SLOTS];
static uint32_t g_km_ms[KM_SLOTS];

static void took(int owner, banana_event_t* ev) {
    if (owner < 0) return;
    int s = owner % KM_SLOTS;
    if (ev->type == BANANA_EV_KEY && (ev->buttons & WINSRV_KEY_MODS)) {
        g_km[s] = (ev->buttons & 0xFF) + 1;
        g_km_ms[s] = timer_ms();
        ev->buttons = ev->button = 0;
    } else if (ev->type != BANANA_EV_FOCUS && ev->type != BANANA_EV_RESIZE) g_km[s] = 0;
}

/* the modifiers an app's key_mods() answers: those its last key was typed
 * with while it handles that key (a second at most), else -1 (held now) */
int appwin_key_mods(int owner) {
    if (owner < 0) return -1;
    int s = owner % KM_SLOTS;
    return g_km[s] && timer_ms() - g_km_ms[s] < 1000 ? g_km[s] - 1 : -1;
}

/* ── the mouse given to a window ──
 * Capture belongs to one window with the keyboard, never just to a process. */
int winsrv_capture_pending(void) { return g_capture.win >= 0; }

void winsrv_release_mouse(void) {
    if (g_capture.win < 0) return;
    win_t* w = get(g_capture.win, g_capture.owner);
    int buttons = g_capture.buttons;
    mouse_capture_reset(&g_capture);
    if (!w) return;
    for (int bit = 0; bit < 3; bit++) if (buttons & (1 << bit)) {
        banana_event_t ev = { .type = BANANA_EV_MOUSE_UP, .button = bit + 1 };
        push(w, &ev);
    }
    banana_event_t ev = { .type = BANANA_EV_CAPTURE, .x = 0 };
    push(w, &ev);
}

int winsrv_captured(void) {
    if (g_capture.win < 0) return -1;
    if (!get(g_capture.win, g_capture.owner) || g_kbd != g_capture.win || !g_kbd_capture ||
        keyboard_escape_sequence() != g_capture_escape) winsrv_release_mouse();
    return g_capture.win;
}

int appwin_mouse_captured(int id, int owner) {
    if (!get(id, owner)) return -1;
    return winsrv_captured() == id;
}

int appwin_capture_mouse(int id, int owner, int capture) {
    win_t* w = get(id, owner);
    if (!w) return -1;
    if (!capture) {
        if (g_capture.win == id && g_capture.owner == owner) winsrv_release_mouse();
        return 0;
    }
    if ((int32_t)(w->i.serial - g_looked) > 0) return -2;
    if (g_kbd != id || !g_kbd_capture || keyboard_held_char(27)) return -1;
    winsrv_captured();
    if (g_capture.win == id && g_capture.owner == owner) return 0;
    if (mouse_capture_begin(&g_capture, id, owner, 1)) return -1;
    g_capture_escape = keyboard_escape_sequence();
    g_capture.buttons = g_kbd_left ? 1 : 0;
    banana_event_t ev = { .type = BANANA_EV_CAPTURE, .x = 1, .buttons = g_capture.buttons };
    push(w, &ev);
    return 0;
}

int winsrv_capture_input(const mouse_state_t* m, int width, int height) {
    if (winsrv_captured() < 0) return 0;
    win_t* w = get(g_capture.win, g_capture.owner);
    int dx, dy;
    mouse_capture_motion(&g_capture, m, width, height, &dx, &dy);
    int buttons = (m->btn_left ? 1 : 0) | (m->btn_right ? 2 : 0) | (m->btn_middle ? 4 : 0);
    int diff = buttons ^ g_capture.buttons;
    for (int bit = 0; bit < 3; bit++) if (diff & (1 << bit)) {
        g_capture.buttons = (g_capture.buttons & ~(1 << bit)) | (buttons & (1 << bit));
        banana_event_t ev = { .type = (buttons & (1 << bit)) ? BANANA_EV_MOUSE_DOWN : BANANA_EV_MOUSE_UP,
                              .x = w->i.cw / 2, .y = w->i.ch / 2, .button = bit + 1, .buttons = g_capture.buttons };
        push(w, &ev);
    }
    if (dx || dy) { banana_event_t ev = { .type = BANANA_EV_MOUSE_REL, .x = dx, .y = dy, .buttons = buttons }; push(w, &ev); }
    if (m->dz) { banana_event_t ev = { .type = BANANA_EV_WHEEL, .y = m->dz, .buttons = buttons }; push(w, &ev); }
    return 1;
}

void winsrv_focus(int id, int may_capture, int left) {
    g_kbd = id;
    g_kbd_capture = may_capture;
    g_kbd_left = left;
    if (g_capture.win >= 0 && (id != g_capture.win || !may_capture)) winsrv_release_mouse();
}

int appwin_focused_owner(void) {
    return g_kbd >= 0 && g_win[g_kbd].used ? g_win[g_kbd].i.owner : -1;
}

/* ── opening, drawing, sizes, closing ── */

/* the biggest client area that fits on the screen above the taskbar */
static int max_cw(void) { return scr_w() - 2 * APPWIN_BORDER; }
static int max_ch(void) { return scr_h() - APPWIN_BAR_H - APPWIN_TITLE_H - 2 * APPWIN_BORDER; }

/* the picture an app draws into is its own memory (it may not write the
 * kernel's); the kernel's windows (Remote Desktop) keep kernel memory */
static uint32_t* px_alloc(int app, int owner, size_t bytes) {
    return app ? (uint32_t*)app_mem_alloc(owner, bytes) : (uint32_t*)kmalloc(bytes);
}
static void px_free(int app, int owner, uint32_t* px) {
    if (app) app_mem_free(owner, px);
    else kfree(px);
}

static int open_win(int owner, const char* title, int w, int h, int app, int popup) {
    if (w < 32) w = 32;
    if (h < 16) h = 16;
    if (w > max_cw()) w = max_cw();
    if (h > max_ch()) h = max_ch();
    int id = 0;
    while (id < APPWIN_MAX && g_win[id].used) id++;
    if (id == APPWIN_MAX) return -1;
    size_t n = (size_t)w * (size_t)h;
    uint32_t* px = px_alloc(app, owner, n * 4);
    uint32_t* shown = (uint32_t*)kmalloc(n * 4);
    if (!px || !shown) { if (px) px_free(app, owner, px); kfree(shown); return -1; }
    uint32_t bg = popup ? BANANA_CLEAR : TC(0xFFFFFF);        /* (a popup: nothing shown until it draws) */
    uintptr_t open = user_open();
    memset32(px, bg, n);
    user_close(open);
    memset32(shown, bg, n);
    win_t* a = &g_win[id];
    uintptr_t f = lock();
    memset(a, 0, sizeof(*a));
    a->px = px;
    a->shown = shown;
    a->i.serial = ++g_serial;
    a->i.owner = owner;
    a->i.app_mem = app;
    a->i.started_ms = app ? app_started_ms(owner) : 0;
    a->i.cw = w;
    a->i.ch = h;
    a->i.popup = popup;
    a->used = 1;
    unlock(f);
    kstrlcpy_utf8(a->i.title, title && *title ? title : "App", sizeof(a->i.title));
    if (app) kstrlcpy(a->i.app, app_name_of(owner), sizeof(a->i.app));
    changed(a);
    return id;
}

int appwin_open(int owner, const char* title, int w, int h) { return open_win(owner, title, w, h, 0, 0); }
int appwin_open_app(int app, const char* title, int w, int h) { return open_win(app, title, w, h, 1, 0); }

int appwin_open_popup(int kind, int app, int w, int h) {
    if (kind < 0 || kind >= APPWIN_POPUPS) return -1;
    for (int i = 0; i < APPWIN_MAX; i++) if (g_win[i].used && g_win[i].i.popup == kind + 1) return -1;
    return open_win(app, "", w, h, 1, kind + 1);
}

void appwin_popup_done(int id, int owner) {
    win_t* w = get(id, owner);
    if (w && w->i.popup) { w->i.done++; changed(w); }
}

uint32_t* appwin_pixels(int id, int owner) {
    win_t* w = get(id, owner);
    return w ? w->px : NULL;
}

/* the frame the app finished becomes the one shown: the desktop never
 * shows a picture the app is still drawing (no flashing while it redraws) */
void appwin_update(int id, int owner) {
    uintptr_t f = lock();
    win_t* w = get(id, owner);
    if (w) {
        if (w->shown) user_copy(w->shown, w->px, (size_t)w->i.cw * (size_t)w->i.ch * 4);
        w->i.gen++;                 /* (its pixels only: not a `change`) */
    }
    unlock(f);
}

/* the pending size takes effect: a new pixel buffer, the old picture
 * copied into its top-left corner (the app redraws on BANANA_EV_RESIZE) */
static void apply_resize(win_t* w) {
    winsrv_info_t* i = &w->i;
    if (!i->pending) return;
    i->pending = 0;
    changed(w);
    if (i->pw == i->cw && i->ph == i->ch) return;
    size_t n = (size_t)i->pw * (size_t)i->ph;
    uint32_t* np = px_alloc(i->app_mem, i->owner, n * 4);
    uint32_t* ns = (uint32_t*)kmalloc(n * 4);
    if (!np || !ns) { if (np) px_free(i->app_mem, i->owner, np); kfree(ns); return; }   /* no memory: stays as it is */
    memset32(ns, TC(0xFFFFFF), n);
    int cw = i->cw < i->pw ? i->cw : i->pw, ch = i->ch < i->ph ? i->ch : i->ph;
    for (int y = 0; y < ch; y++) memcpy(ns + (size_t)y * (size_t)i->pw, w->shown + (size_t)y * (size_t)i->cw, (size_t)cw * 4);
    user_copy(np, ns, n * 4);
    uintptr_t f = lock();
    uint32_t* op = w->px;
    uint32_t* os = w->shown;
    w->px = np;
    w->shown = ns;
    i->cw = i->pw;
    i->ch = i->ph;
    i->gen++;
    unlock(f);
    px_free(i->app_mem, i->owner, op);
    kfree(os);
}

int appwin_event(int id, int owner, banana_event_t* ev) {
    uintptr_t f = lock();
    win_t* w = get(id, owner);
    if (!w || w->qh == w->qt) { unlock(f); return 0; }
    banana_event_t e = w->q[w->qt];
    w->qt = (w->qt + 1) % EVQ;
    unlock(f);
    *ev = e;                                 /* (the program's memory: not under the lock, kernel/ubuf.h) */
    took(owner, ev);
    /* only now, with the app inside this call, can its buffer change */
    if (ev->type == BANANA_EV_RESIZE) {
        apply_resize(w);
        ev->x = w->i.cw;
        ev->y = w->i.ch;
    }
    return 1;
}

/* the same on the core the app is on: 1 an event, 0 none, -1 the boot
 * core must do it (a new size: buffers allocated - or no such window) */
int appwin_event_here(int id, int owner, banana_event_t* ev) {
    uintptr_t f = lock();
    win_t* w = get(id, owner);
    int rc = !w ? -1 : w->qh == w->qt ? 0 : w->q[w->qt].type == BANANA_EV_RESIZE ? -1 : 1;
    if (rc == 1) {
        *ev = w->q[w->qt];
        w->qt = (w->qt + 1) % EVQ;
    }
    unlock(f);
    if (rc == 1) took(owner, ev);
    return rc;
}

void winsrv_resize(int id, uint32_t serial, int cw, int ch) {
    win_t* w = at(id, serial);
    if (!w || cw < 32 || ch < 16 || cw > scr_w() || ch > scr_h()) return;
    int had = w->i.pending;
    w->i.pending = 1;
    w->i.pw = cw;
    w->i.ph = ch;
    changed(w);
    if (had) return;                                         /* one event; the latest size wins */
    banana_event_t ev = { .type = BANANA_EV_RESIZE, .x = cw, .y = ch };
    push(w, &ev);
}

void appwin_set_resizable(int id, int owner, int min_w, int min_h) {
    win_t* w = get(id, owner);
    if (!w) return;
    w->i.resizable = 1;
    w->i.min_w = min_w < 32 ? 32 : min_w;
    w->i.min_h = min_h < 16 ? 16 : min_h;
    changed(w);
}

static void destroy(int id) {
    win_t* w = &g_win[id];
    if (!w->used) return;
    if (g_capture.win == id) winsrv_release_mouse();
    uintptr_t f = lock();
    uint32_t* op = w->px;
    uint32_t* os = w->shown;
    w->px = w->shown = NULL;
    w->used = 0;
    unlock(f);
    if (op) px_free(w->i.app_mem, w->i.owner, op);
    kfree(os);
    if (w->drop) { kfree(w->drop); w->drop = NULL; }
    w->ndrop = 0;
    w->i.serial = 0;
    changed(w);
}

void appwin_close(int id, int owner) {
    if (get(id, owner)) destroy(id);
}
void appwin_close_owner(int owner) {
    for (int i = 0; i < APPWIN_MAX; i++) if (g_win[i].used && g_win[i].i.owner == owner) destroy(i);
}

void appwin_set_title(int id, int owner, const char* title) {
    win_t* w = get(id, owner);
    if (w && title) { kstrlcpy_utf8(w->i.title, title, sizeof(w->i.title)); changed(w); }
}

void appwin_size(int id, int owner, int* wp, int* hp) {
    win_t* w = get(id, owner);
    if (wp) *wp = w ? w->i.cw : 0;
    if (hp) *hp = w ? w->i.ch : 0;
}

void appwin_set_wheel(int id, int owner) {
    win_t* w = get(id, owner);
    if (w) { w->i.wheel = 1; changed(w); }
}
int appwin_set_raw_keys(int id, int owner, int on) {
    win_t* w = get(id, owner);
    if (!w) return -1;
    w->i.raw_keys = on ? 1 : 0;
    changed(w);
    return 0;
}

/* (the flag is the window's: an owner's number modulo some size would be another
 * app's too - there are more apps than 64, and Ladybird is several of them a window) */
int appwin_kill_requested(int owner) {
    for (int i = 0; i < APPWIN_MAX; i++)
        if (g_win[i].used && g_win[i].i.owner == owner && g_win[i].kill) return 1;
    return 0;
}
void winsrv_stop(int id, uint32_t serial) {
    win_t* w = at(id, serial);
    if (w) w->kill = 1;
}

/* ── files dropped, media keys, raw keys ── */

int winsrv_drop(int id, uint32_t serial, int x, int y, const char (*paths)[FS_PATH_LEN], int n) {
    win_t* w = at(id, serial);
    if (!w || n <= 0) return 0;
    if (n > DROP_MAX) n = DROP_MAX;
    char (*d)[FS_PATH_LEN] = (char (*)[FS_PATH_LEN])kmalloc((uint32_t)n * FS_PATH_LEN);
    if (!d) return 0;
    memcpy(d, paths, (uint32_t)n * FS_PATH_LEN);
    for (int i = 0; i < n; i++) d[i][FS_PATH_LEN - 1] = 0;
    if (w->drop) kfree(w->drop);
    w->drop = d;
    w->ndrop = n;
    banana_event_t ev = { .type = BANANA_EV_DROP, .x = x, .y = y, .key = n };
    push(w, &ev);
    return 1;
}

int appwin_dropped(int id, int owner, int index, char* path, int cap) {
    win_t* w = get(id, owner);
    if (!w || !path || cap <= 0 || index < 0 || index >= w->ndrop) return -1;
    kstrlcpy(path, w->drop[index], (size_t)cap);
    return 0;
}

void appwin_set_media(int id, int owner) {
    if (get(id, owner)) { g_media = id; g_media_owner = owner; }
}
int winsrv_media_key(int key) {
    win_t* w = g_media < 0 ? NULL : get(g_media, g_media_owner);
    if (!w) { g_media = -1; return 0; }
    if (!key) return 0;
    banana_event_t ev = { .type = BANANA_EV_KEY, .key = key };
    push(w, &ev);
    return 1;
}

static int g_raw_on;
int winsrv_raw_pump(void) {
    win_t* w = g_kbd >= 0 && g_win[g_kbd].used ? &g_win[g_kbd] : NULL;
    int want = w && w->i.raw_keys;
    if (want != g_raw_on) { keyboard_capture_raw(want); g_raw_on = want; }
    if (!want) return 0;
    uint8_t code;
    int down, e0;
    while (keyboard_poll_raw(&code, &down, &e0)) {
        banana_event_t ev = { .type = BANANA_EV_SCANCODE, .x = down, .key = code | (e0 ? 0x100 : 0) };
        push(w, &ev);
    }
    return 1;
}

/* ── what the desktop reads ── */

uint32_t winsrv_change(int id) { return id >= 0 && id < APPWIN_MAX ? g_win[id].i.change : 0; }
void winsrv_looked(void) { g_looked = g_serial; }
uint32_t winsrv_serial(void) { return g_serial; }
void winsrv_looked_at(uint32_t serial) { if ((int32_t)(serial - g_looked) > 0 && (int32_t)(g_serial - serial) >= 0) g_looked = serial; }
uint32_t winsrv_gen(int id) { return id >= 0 && id < APPWIN_MAX ? g_win[id].i.gen : 0; }

void winsrv_info(int id, winsrv_info_t* out) {
    if (id < 0 || id >= APPWIN_MAX) { memset(out, 0, sizeof(*out)); return; }
    uintptr_t f = lock();                   /* (gen: another core's) */
    *out = g_win[id].i;
    unlock(f);
}

const uint32_t* winsrv_lock(int id, uint32_t serial, int* w, int* h, uintptr_t* hold) {
    uintptr_t f = lock();
    win_t* a = at(id, serial);
    if (!a || !a->shown) { unlock(f); return NULL; }
    *w = a->i.cw;
    *h = a->i.ch;
    *hold = f;
    return a->shown;
}
void winsrv_unlock(int id, uintptr_t hold) { (void)id; unlock(hold); }
