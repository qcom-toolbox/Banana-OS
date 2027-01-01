/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "appwin.h"
#include "theme.h"
#include "keyboard.h"
#include "winframe.h"
#include "gfx.h"
#include "kstring.h"
#include "timer.h"

#define TITLE_H  APPWIN_TITLE_H
#define BORDER   APPWIN_BORDER

#define C_PANEL  TC(0x1D232C)
#define C_TITLE  TC(0x384562)

/* a window on the desktop: what kernel/winsrv.c said of it at the last look
 * (appwin_sync), and where it is */
typedef struct {
    int       used;
    uint32_t  serial;              /* which window (winsrv.h) */
    uint32_t  seen;                /* its `change` then */
    int       owner, app_mem;
    char      title[64];
    char      app[32];             /* its app's name */
    int       cw, ch;              /* client (picture) size */
    int       resizable, min_w, min_h;   /* (only for apps that asked: win_set_resizable) */
    int       pending, pw, ph;     /* a new client size, applied when the app reads BANANA_EV_RESIZE */
    int       wheel;               /* wants BANANA_EV_WHEEL (win_wheel) */
    int       popup;               /* a desktop popup's kind + 1: no frame, not in g_order */
    uint32_t  done;                /* (winsrv.h) */

    int       x, y;                /* outer top-left */
    int       dragging, ddx, ddy, dpx, dpy;   /* (dpx, dpy: where the drag started) */
    int       close_clicks;
    int       min;                 /* minimized (taskbar) */
    int       last_mx, last_my, last_left, inside_down;
    uint32_t  drawn_gen;           /* the picture the desktop last drew (appwin_fast_frame) */
    int       resizing, rdx, rdy;
    int       maxed, sx, sy, sw, sh;
    int       fullscreen, fx, fy, fw, fh;
    int       snapped;             /* in a half or quarter of the screen (sx.. restore it) */
    int       hidden;              /* on another virtual desktop (gui/gui.c): not shown */
    uint32_t  title_ms;
} awin_t;

#define GRIP 14

static awin_t   g_w[APPWIN_MAX];
static int      g_order[APPWIN_MAX];  /* back to front: window ids */
static int      g_norder;
static int      g_focused;            /* the app windows are the desktop's front window */
static uint32_t g_gen;                  /* the windows' layout: added, moved, resized, titles, focus */
static uint32_t g_drawn_gen;            /* g_gen as the desktop last drew everything */
static int      g_drawn_focused;
static int      g_esc;                /* ESC [ sequence state for the keyboard */
static int      g_captured = -1;      /* the window with the mouse (win_capture_mouse) at the last look */
static int      g_new_window;         /* a window opened since appwin_take_new(): 1 in front, -1 behind */
static uint32_t g_last_click_ms;      /* the desktop saw a mouse button go down (appwin_note_click) */
static int      g_popup[APPWIN_POPUPS] = { -1, -1, -1, -1 };
static int      g_popup_shown = -1;   /* the kind shown, or -1 */

static int scr_w(void) { const fb_info_t* fi = fb_info(); return fi && fi->width ? (int)fi->width : 800; }
static int scr_h(void) { const fb_info_t* fi = fb_info(); return fi && fi->height ? (int)fi->height : 600; }
static int client_x(const awin_t* w){return w->fullscreen?(scr_w()-w->cw)/2:w->x+BORDER;}
static int client_y(const awin_t* w){return w->fullscreen?(scr_h()-w->ch)/2:w->y+TITLE_H+BORDER;}
static int outer_w(const awin_t* w) { return w->fullscreen ? scr_w() : w->cw + 2 * BORDER; }
static int outer_h(const awin_t* w) { return w->fullscreen ? scr_h() : w->ch + TITLE_H + 2 * BORDER; }
static int id_of(const awin_t* w) { return (int)(w - g_w); }
/* the biggest client area that fits on the screen above the taskbar */
static int max_cw(void) { return scr_w() - 2 * BORDER; }
static int max_ch(void) { return scr_h() - APPWIN_BAR_H - TITLE_H - 2 * BORDER; }

static void push(awin_t* w, const banana_event_t* ev) { winsrv_push(id_of(w), w->serial, ev); }

static void push_simple(awin_t* w, int type, int x, int y, int button, int key) {
    banana_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.x = x;
    ev.y = y;
    ev.button = button;
    ev.buttons = button;
    ev.key = key;
    push(w, &ev);
}

/* a key for the app, with the modifiers held as it was typed (in buttons,
 * marked: taken off when the app reads it - appwin_key_mods) */
#define KEY_MODS_MARK WINSRV_KEY_MODS
static void push_key(awin_t* w, int key) {
    banana_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = BANANA_EV_KEY;
    ev.key = key;
    ev.buttons = KEY_MODS_MARK | (keyboard_char_mods() & 0xFF);
    push(w, &ev);
}

static void tell_focus(void);

static void raise(int id) {
    int pos = -1;
    for (int i = 0; i < g_norder; i++) if (g_order[i] == id) pos = i;
    if (pos < 0) return;
    for (int i = pos; i < g_norder - 1; i++) g_order[i] = g_order[i + 1];
    g_order[g_norder - 1] = id;
    g_gen++;
    tell_focus();
}

static void unlink_order(int id) {
    int n = 0;
    for (int i = 0; i < g_norder; i++) if (g_order[i] != id) g_order[n++] = g_order[i];
    g_norder = n;
}

/* the topmost window that is not minimized */
static awin_t* front(void) {
    for (int i = g_norder - 1; i >= 0; i--) if (!g_w[g_order[i]].min && !g_w[g_order[i]].hidden) return &g_w[g_order[i]];
    return NULL;
}

/* the system knows which window has the keyboard: it gives that one the
 * scancodes and the mouse if it asks for them, and takes the mouse back when
 * another one gets the keyboard */
static void tell_focus(void) {
    awin_t* w = g_focused ? front() : NULL;
    winsrv_focus(w ? id_of(w) : -1, w && !w->dragging && !w->resizing, w ? w->last_left : 0);
}

/* the window with the mouse is another one since the last look (or none) */
static int look_captured(void) {
    int id = winsrv_captured();
    if (id == g_captured) return id;
    if (g_captured >= 0) g_w[g_captured].inside_down = g_w[g_captured].last_left = 0;
    if (id >= 0) g_w[id].inside_down = 0;
    g_captured = id;
    g_gen++;
    return id;
}
int appwin_capture_pending(void) { return winsrv_capture_pending(); }
void appwin_release_mouse(void) { winsrv_release_mouse(); look_captured(); }
int appwin_capture_active(void) { tell_focus(); return look_captured() >= 0; }
int appwin_capture_input(const mouse_state_t* m, int width, int height) {
    return appwin_capture_active() && winsrv_capture_input(m, width, height);
}

/* ── windows opened, closed, changed ── */

void appwin_note_click(void) { g_last_click_ms = timer_ms(); }

/* A program's first window, if it opens late, does not take the keyboard
 * from the one in use: the person typed or clicked since the program
 * started (a slow start, they went on with something else) and the window
 * in front is not that program's - it opens just behind the front window
 * instead. A program that has a window already opens the next in front:
 * that is its own doing (Ladybird's new tab, Ctrl+Shift+T, is a window). */
static int open_behind(int owner, int self, uint32_t st) {
    if (!st) return 0;
    for (int j = 0; j < APPWIN_MAX; j++)
        if (j != self && g_w[j].used && g_w[j].owner == owner && g_w[j].app_mem) return 0;
    uint32_t k = keyboard_last_press_ms(), c = g_last_click_ms;
    uint32_t last = (int32_t)(k - c) > 0 ? k : c;
    if (!last || (int32_t)(last - (st + 400)) <= 0) return 0;   /* (the launching key or click: before) */
    awin_t* f = front();
    return !(f && g_focused && f->owner == owner);       /* (its own window has the keyboard: in front) */
}

static void gone(int id) {
    awin_t* w = &g_w[id];
    if (g_captured == id) g_captured = -1;
    if (w->popup && g_popup[w->popup - 1] == id) {
        g_popup[w->popup - 1] = -1;
        if (g_popup_shown == w->popup - 1) g_popup_shown = -1;
    }
    unlink_order(id);
    w->used = 0;
    w->serial = 0;
    g_gen++;
}

/* a new window's place: cascaded, in front - or, opening late, just behind
 * the front one. A popup stays hidden until it is shown. */
static void place_new(int id, uint32_t started_ms) {
    awin_t* w = &g_w[id];
    if (w->popup) {
        w->hidden = 1;
        g_popup[w->popup - 1] = id;
        return;
    }
    w->x = 120 + (id % 4) * 28;
    w->y = 40 + (id % 4) * 24;
    if (w->x + outer_w(w) > scr_w()) w->x = scr_w() - outer_w(w);
    if (w->y + outer_h(w) > scr_h() - APPWIN_BAR_H) w->y = scr_h() - APPWIN_BAR_H - outer_h(w);
    if (w->x < 0) w->x = 0;
    if (w->y < 0) w->y = 0;
    int behind = w->app_mem ? open_behind(w->owner, id, started_ms) : 0;
    if (behind && g_norder > 0) {                      /* (just under the front window) */
        int top = g_order[g_norder - 1];
        g_order[g_norder - 1] = id;
        g_order[g_norder++] = top;
    } else g_order[g_norder++] = id;
    g_new_window = behind ? -1 : 1;
}

static void popup_hide(int tell);

static void look(int id) {
    winsrv_info_t i;
    awin_t* w = &g_w[id];
    winsrv_info(id, &i);
    if (w->used && w->serial != i.serial) gone(id);
    w->seen = i.change;
    if (!i.serial) return;
    int fresh = !w->used;
    if (fresh) {
        memset(w, 0, sizeof(*w));
        w->used = 1;
        w->seen = i.change;
        w->serial = i.serial;
        w->owner = i.owner;
        w->app_mem = i.app_mem;
        w->popup = i.popup;
        w->done = i.done;
        kstrlcpy(w->app, i.app, sizeof(w->app));
    }
    kstrlcpy(w->title, i.title, sizeof(w->title));
    w->cw = i.cw;
    w->ch = i.ch;
    w->resizable = i.resizable;
    w->min_w = i.min_w;
    w->min_h = i.min_h;
    w->wheel = i.wheel;
    w->pending = i.pending;
    if (i.pending && !w->resizing) { w->pw = i.pw; w->ph = i.ph; }
    if (fresh) place_new(id, i.started_ms);
    if (w->done != i.done) {
        w->done = i.done;
        if (g_popup_shown == w->popup - 1) popup_hide(0);
    }
    g_gen++;
}

void appwin_sync(void) {
    /* (in the order they happened: two windows opened since are stacked so) */
    for (;;) {
        int next = -1;
        uint32_t least = 0;
        for (int i = 0; i < APPWIN_MAX; i++) {
            uint32_t c = winsrv_change(i);
            if (c == g_w[i].seen) continue;
            if (next < 0 || (int32_t)(c - least) < 0) { next = i; least = c; }
        }
        if (next < 0) break;
        look(next);
    }
    winsrv_looked();
    tell_focus();
}

/* asks the app to take a new client size */
static void request_resize(awin_t* w, int cw, int ch) {
    if (cw < w->min_w) cw = w->min_w;
    if (ch < w->min_h) ch = w->min_h;
    int limit_w=w->fullscreen?scr_w():max_cw(),limit_h=w->fullscreen?scr_h():max_ch();
    if (cw > limit_w) cw = limit_w;
    if (ch > limit_h) ch = limit_h;
    if (cw == w->cw && ch == w->ch && !w->pending) return;
    w->pending = 1;
    w->pw = cw;
    w->ph = ch;
    winsrv_resize(id_of(w), w->serial, cw, ch);
    g_gen++;
}

int appwin_is_open(void) { return g_norder > 0; }

static int win_at(int mx, int my) {
    for (int i = g_norder - 1; i >= 0; i--) {
        awin_t* w = &g_w[g_order[i]];
        if (!w->min && !w->hidden && mx >= w->x && mx < w->x + outer_w(w) && my >= w->y && my < w->y + outer_h(w)) return g_order[i];
    }
    return -1;
}

int appwin_contains(int mx, int my) { return win_at(mx, my) >= 0; }

int appwin_drop(int mx, int my, const char (*paths)[FS_PATH_LEN], int n) {
    int id = win_at(mx, my);
    if (id < 0 || n <= 0) return 0;
    awin_t* w = &g_w[id];
    raise(id);
    int cx = mx - client_x(w), cy = my - client_y(w);
    if (cx < 0) cx = 0;
    if (cy < 0) cy = 0;
    if (cx >= w->cw) cx = w->cw - 1;
    if (cy >= w->ch) cy = w->ch - 1;
    return winsrv_drop(id, w->serial, cx, cy, paths, n);
}

/* over the resize grip of the app window under the mouse, or resizing one */
int appwin_resize_cursor(int mx, int my) {
    for (int i = 0; i < g_norder; i++) if (g_w[g_order[i]].resizing) return 1;
    int id = win_at(mx, my);
    if (id < 0) return 0;
    awin_t* w = &g_w[id];
    return w->resizable && mx >= w->x + outer_w(w) - GRIP && my >= w->y + outer_h(w) - GRIP;
}

uint32_t appwin_signature(void) {
    uint32_t s = g_gen * 2654435761u ^ (uint32_t)g_focused * 97u;
    for (int i = 0; i < APPWIN_MAX; i++)
        if (g_w[i].used && !(g_w[i].popup && g_w[i].hidden)) s ^= (winsrv_gen(i) + 1) * 40503u * (uint32_t)(i + 1) ^ (uint32_t)(g_w[i].x << 16 | g_w[i].y);
    return s;
}

#ifdef BANANA_DESKTOP
/* (the program never sees the windows' pictures: the system copies one into the shared picture) */
static void blit(const awin_t* w, int x0, int y0) { winsrv_blit(id_of(w), w->serial, x0, y0, w->cw, w->ch, 0); }
#else
static void blit(const awin_t* w, int x0, int y0) {
    int stride, tw, th, cw, ch;
    uint32_t* dst = fb_target(&stride, &tw, &th);
    if (!dst) return;
    uintptr_t hold;                         /* (a frame copied on another core meanwhile: whole) */
    const uint32_t* px = winsrv_lock(id_of(w), w->serial, &cw, &ch, &hold);
    if (!px) return;                        /* (closed since the last look) */
    for (int y = 0; y < ch && y < w->ch; y++) {
        int ty = y0 + y;
        if (ty < 0 || ty >= th) continue;
        int xs = x0 < 0 ? -x0 : 0, n = cw < w->cw ? cw : w->cw;
        int xe = x0 + n > tw ? tw - x0 : n;
        if (xe > xs) memcpy(dst + (size_t)ty * (size_t)stride + x0 + xs, px + (size_t)y * (size_t)cw + xs,
                            (size_t)(xe - xs) * 4);
    }
    winsrv_unlock(id_of(w), hold);
}
#endif

/* A game's frame on its own: when only the front window's pixels changed
 * since the desktop last drew, they go into the desktop's picture where its
 * client area is - nothing else is drawn again (gui/gui.c then draws what
 * is over it and shows that rectangle). 1 and the rectangle, or 0: the
 * whole desktop has to be drawn. Before, every frame of a game redrew the
 * wallpaper, the icons, every window and the taskbar, and compared the
 * whole screen with the last one: the desktop took ~30% of the CPU. */
int appwin_fast_frame(int* x, int* y, int* w, int* h) {
    awin_t* f = front();
    if (!f || g_gen != g_drawn_gen || g_focused != g_drawn_focused || winsrv_gen(id_of(f)) == f->drawn_gen || f->resizing || f->pending || f->dragging) return 0;
    for (int i = 0; i < APPWIN_MAX; i++)
        if (g_w[i].used && &g_w[i] != f && winsrv_gen(i) != g_w[i].drawn_gen) return 0;   /* (another one changed too) */
    f->drawn_gen = winsrv_gen(id_of(f));    /* (before: a frame that comes while it is copied is drawn next time) */
    blit(f, client_x(f), client_y(f));
    *x = client_x(f); *y = client_y(f); *w = f->cw; *h = f->ch;
    return 1;
}

void appwin_draw(const fb_info_t* fi) {
    (void)fi;
    g_drawn_gen = g_gen;
    g_drawn_focused = g_focused;
    for (int i = 0; i < APPWIN_MAX; i++) g_w[i].drawn_gen = winsrv_gen(i);
    for (int i = 0; i < g_norder; i++) {
        awin_t* w = &g_w[g_order[i]];
        if (w->min || w->hidden) continue;
        if(w->fullscreen){gfx_fill_rect(0,0,scr_w(),scr_h(),0);blit(w,client_x(w),client_y(w));continue;}
        int active = g_focused && w == front();
        int W = outer_w(w), H = outer_h(w);
        win_draw_frame(w->x, w->y, W, H, TITLE_H - 2, active, w->maxed);
        int icon = W > 200 && w->app_mem && w->app[0];      /* its program's icon before the title */
        if (icon) appwin_icon(w->app, w->x + 10, w->y + 5, win_title_bg(active));
        win_draw_title(w->x + (icon ? 32 : 12), w->y + 8, w->title, W - (w->resizable ? 100 : 76) - (icon ? 20 : 0), active, win_title_bg(active));
        win_draw_button_row(w->x + W, w->y + 5, 14, w->resizable, w->maxed);
        blit(w, w->x + BORDER, w->y + TITLE_H + BORDER);
        if (w->resizable) gfx_draw_grip(w->x + W, w->y + H);
        if (w->resizing || w->pending) {
            /* the size it is about to get */
            int ow = w->pw + 2 * BORDER, oh = w->ph + TITLE_H + 2 * BORDER;
            gfx_fill_rect(w->x, w->y, ow, 2, TC(0xF4D35E));
            gfx_fill_rect(w->x, w->y + oh - 2, ow, 2, TC(0xF4D35E));
            gfx_fill_rect(w->x, w->y, 2, oh, TC(0xF4D35E));
            gfx_fill_rect(w->x + ow - 2, w->y, 2, oh, TC(0xF4D35E));
        }
    }
}

int appwin_fullscreen(int id) {
    return id>=0&&id<APPWIN_MAX&&g_w[id].used&&g_w[id].fullscreen;
}
void appwin_toggle_fullscreen(int id) {
    if(id<0||id>=APPWIN_MAX||!g_w[id].used)return;
    awin_t* w=&g_w[id];
    if(!w->fullscreen){
        w->fx=w->x;w->fy=w->y;w->fw=w->pending?w->pw:w->cw;w->fh=w->pending?w->ph:w->ch;
        w->fullscreen=1;w->x=w->y=0;
        if(w->resizable)request_resize(w,scr_w(),scr_h());
    }else{
        w->fullscreen=0;w->x=w->fx;w->y=w->fy;
        if(w->resizable)request_resize(w,w->fw,w->fh);
    }
    w->dragging=w->resizing=0;g_gen++;
}

static void toggle_maximize(awin_t* w) {
    if (!w->resizable) return;
    if (!w->maxed) {
        if (!w->snapped) { w->sx = w->x; w->sy = w->y; w->sw = w->cw; w->sh = w->ch; }
        w->x = 0; w->y = 0;
        w->maxed = 1;
        w->snapped = 0;
        request_resize(w, max_cw(), max_ch());
    } else {
        w->x = w->sx; w->y = w->sy;
        w->maxed = 0;
        request_resize(w, w->sw, w->sh);
    }
}

/* into a half / quarter (SNAP_HALF) or the whole screen (SNAP_MAX): the
 * outer rectangle r; the app is asked for the client size that fills it */
static void snap_to(awin_t* w, const win_rect_t* r, int where) {
    if (!w->resizable) return;
    if (!w->maxed && !w->snapped) { w->sx = w->x; w->sy = w->y; w->sw = w->cw; w->sh = w->ch; }
    w->x = r->x;
    w->y = r->y;
    w->maxed = where == SNAP_MAX;
    w->snapped = where == SNAP_HALF;
    request_resize(w, r->w - 2 * BORDER, r->h - TITLE_H - 2 * BORDER);
    g_gen++;
}

/* ── the window manager's hold on them (gui/gui.c) ── */

void appwin_set_hidden(int id, int hidden) {
    if (id < 0 || id >= APPWIN_MAX || !g_w[id].used || g_w[id].hidden == (hidden ? 1 : 0)) return;
    g_w[id].hidden = hidden ? 1 : 0;
    g_gen++;
    tell_focus();
}

int appwin_get_rect(int id, int* x, int* y, int* w, int* h) {
    if (id < 0 || id >= APPWIN_MAX || !g_w[id].used) return 0;
    awin_t* a = &g_w[id];
    *x = a->x; *y = a->y;
    *w = a->fullscreen ? scr_w() : a->pending ? a->pw + 2 * BORDER : outer_w(a);
    *h = a->fullscreen ? scr_h() : a->pending ? a->ph + TITLE_H + 2 * BORDER : outer_h(a);
    return 1;
}

int appwin_state(int id, int* maxed, int* snapped, int* resizable) {
    if (id < 0 || id >= APPWIN_MAX || !g_w[id].used) return 0;
    if (maxed) *maxed = g_w[id].maxed;
    if (snapped) *snapped = g_w[id].snapped;
    if (resizable) *resizable = g_w[id].resizable;
    return 1;
}

void appwin_snap(int id, const win_rect_t* r, int where) {
    if (id < 0 || id >= APPWIN_MAX || !g_w[id].used) return;
    awin_t* w = &g_w[id];
    if(w->fullscreen)appwin_toggle_fullscreen(id);
    if (where == SNAP_NONE) {                         /* back to its own size */
        if (!w->maxed && !w->snapped) return;
        w->x = w->sx; w->y = w->sy;
        w->maxed = w->snapped = 0;
        request_resize(w, w->sw, w->sh);
        g_gen++;
        return;
    }
    snap_to(w, r, where);
}

void appwin_move(int id, int x, int y) {
    if (id < 0 || id >= APPWIN_MAX || !g_w[id].used) return;
    if(g_w[id].fullscreen)return;
    g_w[id].x = x;
    g_w[id].y = y;
    g_gen++;
}

void appwin_start_drag(int id, int mx, int my) {
    if (id < 0 || id >= APPWIN_MAX || !g_w[id].used) return;
    awin_t* w = &g_w[id];
    if(w->fullscreen)return;
    raise(id);
    w->dragging = 1;
    w->ddx = mx - w->x;
    w->ddy = my - w->y;
    w->dpx = mx;
    w->dpy = my;
}

/* the window under (mx, my), -1; *title: the point is on its title bar */
int appwin_at(int mx, int my, int* title) {
    int id = win_at(mx, my);
    if (title) *title = id >= 0 && !g_w[id].fullscreen && my < g_w[id].y + TITLE_H + 2;
    return id;
}

void appwin_click(int mx, int my) {
    int id = win_at(mx, my);
    if (id < 0) return;
    awin_t* w = &g_w[id];
    raise(id);
    int W = outer_w(w);
    if (!w->fullscreen && my < w->y + TITLE_H + 2) {
        int tbtn = win_button_hit(w->x + W, w->y + 5, 14, w->resizable, mx, my);
        if (tbtn == WIN_BTN_MAX) { toggle_maximize(w); return; }
        if (tbtn == WIN_BTN_CLOSE) {
            /* first click: the app is asked to close; a second one stops it */
            if (++w->close_clicks >= 2) winsrv_stop(id, w->serial);
            push_simple(w, BANANA_EV_CLOSE, 0, 0, 0, 0);
            return;
        }
        if (tbtn == WIN_BTN_MIN) {                         /* minimize to the taskbar */
            w->min = 1;
            g_gen++;
            return;
        }
        uint32_t now = timer_ms();
        if (w->resizable && now - w->title_ms < 400) {     /* double-click: maximize / restore */
            w->title_ms = 0;
            toggle_maximize(w);
            return;
        }
        w->title_ms = now;
        w->dragging = 1;
        w->ddx = mx - w->x;
        w->dpx = mx;
        w->dpy = my;
        w->ddy = my - w->y;
        return;
    }
    if (!w->fullscreen && w->resizable && mx >= w->x + W - GRIP && my >= w->y + outer_h(w) - GRIP) {
        w->resizing = 1;
        w->maxed = 0;
        w->pw = w->cw;
        w->ph = w->ch;
        w->rdx = w->x + W - mx;
        w->rdy = w->y + outer_h(w) - my;
        return;
    }
    int cx = mx - client_x(w), cy = my - client_y(w);
    if (cx >= 0 && cy >= 0 && cx < w->cw && cy < w->ch) {
        push_simple(w, BANANA_EV_MOUSE_DOWN, cx, cy, 1, 0);
        w->inside_down = 1;
    }
}

void appwin_rclick(int mx, int my) {
    int id = win_at(mx, my);
    if (id < 0) return;
    awin_t* w = &g_w[id];
    raise(id);
    int cx = mx - client_x(w), cy = my - client_y(w);
    if (cx >= 0 && cy >= 0 && cx < w->cw && cy < w->ch) {
        push_simple(w, BANANA_EV_MOUSE_DOWN, cx, cy, 2, 0);
        push_simple(w, BANANA_EV_MOUSE_UP, cx, cy, 2, 0);
    }
}

void appwin_mouse(int mx, int my, int left) {
    if(appwin_capture_active())return;
    for (int i = 0; i < APPWIN_MAX; i++) {
        awin_t* w = &g_w[i];
        if (!w->used) continue;
        if (w->dragging) {
            win_rect_t r;
            int z = w->resizable ? winframe_snap_zone(mx, my, &r) : SNAP_NONE;
            if (!left) {
                w->dragging = 0;
                winframe_set_preview(NULL);
                if (z) snap_to(w, &r, z);            /* let go over a snap zone: it goes there */
            } else {
                /* snapped or maximized, dragged away: back to its own size */
                if ((w->maxed || w->snapped) && (mx - w->dpx > 6 || w->dpx - mx > 6 || my - w->dpy > 6 || w->dpy - my > 6)) {
                    int ow0 = outer_w(w) > 0 ? outer_w(w) : 1;
                    w->ddx = w->ddx * (w->sw + 2 * BORDER) / ow0;
                    w->maxed = w->snapped = 0;
                    request_resize(w, w->sw, w->sh);
                }
                winframe_set_preview(z ? &r : NULL);
                int nx = mx - w->ddx, ny = my - w->ddy;
                if (nx < -outer_w(w) + 40) nx = -outer_w(w) + 40;
                if (nx > scr_w() - 40) nx = scr_w() - 40;
                if (ny < 0) ny = 0;
                if (ny > scr_h() - 50) ny = scr_h() - 50;
                if (nx != w->x || ny != w->y) { w->x = nx; w->y = ny; g_gen++; }
            }
        }
        if (w->resizing) {
            int ncw = mx + w->rdx - w->x - 2 * BORDER, nch = my + w->rdy - w->y - TITLE_H - 2 * BORDER;
            if (ncw < w->min_w) ncw = w->min_w;
            if (nch < w->min_h) nch = w->min_h;
            if (ncw > max_cw()) ncw = max_cw();
            if (nch > max_ch()) nch = max_ch();
            if (ncw != w->pw || nch != w->ph) { w->pw = ncw; w->ph = nch; g_gen++; }
            if (!left) {                     /* let go: the app gets the new size */
                w->resizing = 0;
                request_resize(w, w->pw, w->ph);
            }
        }
        int cx = mx - client_x(w), cy = my - client_y(w);
        int in = cx >= 0 && cy >= 0 && cx < w->cw && cy < w->ch;
        if (!left && w->last_left && w->inside_down) {
            push_simple(w, BANANA_EV_MOUSE_UP, cx, cy, 1, 0);
            w->inside_down = 0;
        }
        /* moves inside the window, or anywhere while a button is held in it */
        if ((mx != w->last_mx || my != w->last_my) && (in || w->inside_down) && !w->dragging &&
            front() == w) {
            banana_event_t ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = BANANA_EV_MOUSE_MOVE;
            ev.x = cx;
            ev.y = cy;
            ev.buttons = left ? 1 : 0;
            push(w, &ev);
        }
        w->last_mx = mx;
        w->last_my = my;
        w->last_left = left;
    }
}

void appwin_close_all(void) {
    appwin_sync();
    appwin_release_mouse();
    for (int i = 0; i < APPWIN_MAX; i++)
        if (g_w[i].used) push_simple(&g_w[i], BANANA_EV_CLOSE, 0, 0, 0, 0);
}

int appwin_raw_pump(void) { return winsrv_raw_pump(); }

void appwin_focus(int focused) {
    appwin_sync();
    int was = g_focused;
    g_focused = focused;
    tell_focus();                           /* (the mouse is let go before the window hears it) */
    if (focused == was) return;
    awin_t* w = front();
    if (w) push_simple(w, BANANA_EV_FOCUS, focused, 0, 0, 0);
    g_gen++;
}

/* the wheel over an app's window: arrow keys, three per notch */
void appwin_wheel(int mx, int my, int dz) {
    int id = win_at(mx, my);
    if (id < 0 || !dz) return;
    if (g_w[id].wheel) { push_simple(&g_w[id], BANANA_EV_WHEEL, mx - g_w[id].x, dz, 0, 0); return; }
    int n = (dz < 0 ? -dz : dz) * 3;
    if (n > 30) n = 30;
    for (int i = 0; i < n; i++) push_simple(&g_w[id], BANANA_EV_KEY, 0, 0, 0, dz > 0 ? BANANA_KEY_DOWN : BANANA_KEY_UP);
}

void appwin_key(char c) {
    awin_t* w = front();
    if (!w) return;
    int k = (unsigned char)c;
    /* arrow keys come as ESC [ A..D (Home/End/PgUp/PgDn: H F 5~ 6~) */
    if (g_esc == 1) {
        if (c == '[') { g_esc = 2; return; }
        g_esc = 0;
        push_key(w, 27);
    } else if (g_esc == 2) {
        g_esc = 0;
        switch (c) {
        case 'A': k = BANANA_KEY_UP; break;
        case 'B': k = BANANA_KEY_DOWN; break;
        case 'C': k = BANANA_KEY_RIGHT; break;
        case 'D': k = BANANA_KEY_LEFT; break;
        case 'H': k = BANANA_KEY_HOME; break;
        case 'F': k = BANANA_KEY_END; break;
        case '5': k = BANANA_KEY_PGUP; g_esc = 3; break;
        case '6': k = BANANA_KEY_PGDN; g_esc = 3; break;
        case '3': k = BANANA_KEY_DELETE; g_esc = 3; break;
        case 'P': k = BANANA_KEY_DELETE; break;
        case 'I': k = BANANA_KEY_PGUP; break;          /* (the keyboard's own: drivers/keyboard.c) */
        case 'G': k = BANANA_KEY_PGDN; break;
        default: return;
        }
        push_key(w, k);
        return;
    } else if (g_esc == 3) {           /* the '~' after 5 / 6 / 3 */
        g_esc = 0;
        if (c == '~') return;
    }
    if (c == 27) { g_esc = 1; return; }
    push_key(w, k);
}

/* an Esc with nothing after it (appwin_key keeps one waiting for a '['): sent */
void appwin_key_esc(void) {
    awin_t* w = front();
    if (g_esc == 1 && w) push_key(w, 27);
    g_esc = 0;
}

/* ── taskbar / Task Manager ───────────────────────────────────────── */

int appwin_info(int id, char* title, int cap, int* minimized) {
    if (id < 0 || id >= APPWIN_MAX || !g_w[id].used || g_w[id].popup) return 0;
    if (title) kstrlcpy_utf8(title, g_w[id].title, (size_t)cap);
    if (minimized) *minimized = g_w[id].min;
    return 1;
}

int appwin_owner_of(int id) { return id >= 0 && id < APPWIN_MAX && g_w[id].used ? g_w[id].owner : -1; }

int appwin_of_app(const char* name) {
    appwin_sync();
    for (int id = 0; id < APPWIN_MAX; id++)
        if (g_w[id].used && !g_w[id].popup && g_w[id].app_mem && !strcmp(g_w[id].app, name)) return id;
    return -1;
}

const char* appwin_app(int id) { return id >= 0 && id < APPWIN_MAX && g_w[id].used && g_w[id].app_mem ? g_w[id].app : ""; }

int appwin_front_id(void) {
    awin_t* w = front();
    return w ? (int)(w - g_w) : -1;
}

void appwin_minimize(int id, int min) {
    if (id < 0 || id >= APPWIN_MAX || !g_w[id].used) return;
    g_w[id].min = min ? 1 : 0;
    g_gen++;
    tell_focus();
}

void appwin_activate(int id) {
    if (id < 0 || id >= APPWIN_MAX || !g_w[id].used) return;
    g_w[id].min = 0;
    raise(id);
}

void appwin_request_close(int id) {
    if (id < 0 || id >= APPWIN_MAX || !g_w[id].used) return;
    awin_t* w = &g_w[id];
    if (winsrv_captured() == id) appwin_release_mouse();
    if (++w->close_clicks >= 2) winsrv_stop(id, w->serial);
    push_simple(w, BANANA_EV_CLOSE, 0, 0, 0, 0);
}

int appwin_any_visible(void) {
    return front() != NULL;
}

int appwin_take_new(void) {
    appwin_sync();
    int n = g_new_window;
    g_new_window = 0;
    return n;
}

void appwin_fkey(int k) {
    awin_t* w = front();
    if (!w) return;
    int c = KEYF_CODE(k), key = 0;
    int mods = ((k & KEYF_SHIFT) ? BANANA_MOD_SHIFT : 0) | ((k & KEYF_CTRL) ? BANANA_MOD_CTRL : 0) | ((k & KEYF_ALT) ? BANANA_MOD_ALT : 0);
    if (c == KEYF_MENU) { c = KEYF_F1 + 9; mods = BANANA_MOD_SHIFT; }            /* the Menu key: Shift+F10 */
    if (c >= KEYF_F1 && c < KEYF_F1 + 12) {
        banana_event_t ev = { .type = BANANA_EV_KEY, .key = BANANA_KEY_F1 + (c - KEYF_F1), .buttons = KEY_MODS_MARK | mods };
        push(w, &ev);
        return;
    }
    if (c == KEYF_PLAY) key = BANANA_KEY_PLAY;
    else if (c == KEYF_STOP) key = BANANA_KEY_STOP;
    else if (c == KEYF_NEXT) key = BANANA_KEY_NEXT;
    else if (c == KEYF_PREV) key = BANANA_KEY_PREV;
    if (key) push_simple(w, BANANA_EV_KEY, 0, 0, 0, key);
}

int appwin_media_key(int k) {
    int key = k == KEYF_PLAY ? BANANA_KEY_PLAY : k == KEYF_STOP ? BANANA_KEY_STOP :
              k == KEYF_NEXT ? BANANA_KEY_NEXT : k == KEYF_PREV ? BANANA_KEY_PREV : 0;
    return winsrv_media_key(key);
}

/* ── the desktop's popups: the Start menu (apps/startmenu), the network
 * panel (apps/nettray) ─────────────────────────────────────────────────
 * Windows with no frame that are not in the windows' order, the taskbar or
 * the Task Manager: hidden until the desktop shows one above the taskbar
 * (BANANA_EV_SHOW), hidden again by the desktop (BANANA_EV_HIDE: a click
 * elsewhere, its button again, a key) or by the app (win_popup_done,
 * after it started something). One of each kind; one shown at a time, and
 * while it is shown the desktop hands it the pointer, the wheel and the
 * keys. Its BANANA_CLEAR pixels are not drawn (rounded corners, a panel
 * smaller than its window). */
static awin_t* popup_of(int kind) {
    if (kind < 0 || kind >= APPWIN_POPUPS) return NULL;
    int id = g_popup[kind];
    if (id < 0 || !g_w[id].used || g_w[id].popup != kind + 1) {
        g_popup[kind] = -1;
        if (g_popup_shown == kind) g_popup_shown = -1;
        return NULL;
    }
    return &g_w[id];
}
static awin_t* popup(void) { return g_popup_shown >= 0 ? popup_of(g_popup_shown) : NULL; }

int appwin_popup_owner(int kind) { appwin_sync(); awin_t* w = popup_of(kind); return w ? w->owner : -1; }
int appwin_popup_shown(int kind) { return popup() && g_popup_shown == kind; }
void appwin_popup_size(int kind, int* w, int* h) {
    awin_t* p = popup_of(kind);
    *w = p ? p->cw : 0;
    *h = p ? (p->pending ? p->ph : p->ch) : 0;
}

static void popup_hide(int tell) {
    awin_t* w = popup();
    if (!w) return;
    g_popup_shown = -1;
    w->hidden = 1;
    if (tell) push_simple(w, BANANA_EV_HIDE, 0, 0, 0, 0);
    g_gen++;
}

/* shown at x, its bottom at `bottom` (the taskbar's top), at most max_h high */
void appwin_popup_show(int kind, int x, int bottom, int max_h) {
    awin_t* w = popup_of(kind);
    if (!w) return;
    if (g_popup_shown >= 0 && g_popup_shown != kind) popup_hide(1);     /* (one at a time) */
    int h = w->pending ? w->ph : w->ch;
    if (h > max_h && max_h >= 16) {             /* a smaller screen: a smaller popup (BANANA_EV_RESIZE) */
        w->pending = 1;
        w->pw = w->cw;
        w->ph = h = max_h;
        winsrv_resize(id_of(w), w->serial, w->cw, max_h);
    }
    w->x = x;
    w->y = bottom - h;
    w->hidden = 0;
    g_popup_shown = kind;
    g_esc = 0;
    push_simple(w, BANANA_EV_SHOW, scr_w(), scr_h(), 0, 0);
    g_gen++;
}

void appwin_popup_hide(int kind) { if (g_popup_shown == kind) popup_hide(1); }
int appwin_popup_contains(int mx, int my) {
    awin_t* w = popup();
    return w && mx >= w->x && mx < w->x + w->cw && my >= w->y && my < w->y + w->ch;
}

/* the pointer: a move (button 0), a press (1 left, 2 right) - a press comes
 * with its release */
void appwin_popup_mouse(int mx, int my, int button) {
    awin_t* w = popup();
    if (!w) return;
    int x = mx - w->x, y = my - w->y;
    if (!button) { push_simple(w, BANANA_EV_MOUSE_MOVE, x, y, 0, 0); return; }
    push_simple(w, BANANA_EV_MOUSE_DOWN, x, y, button, 0);
    push_simple(w, BANANA_EV_MOUSE_UP, x, y, button, 0);
}

void appwin_popup_wheel(int dz) {
    awin_t* w = popup();
    if (w && dz) push_simple(w, BANANA_EV_WHEEL, 0, dz, 0, 0);
}

void appwin_popup_key(int key) {
    awin_t* w = popup();
    if (w && key) push_simple(w, BANANA_EV_KEY, 0, 0, 0, key);
}

/* drawn over everything but the pointer: the Start menu with a soft
 * shadow (the network panel draws its own), then its picture */
void appwin_popup_draw(void) {
    awin_t* w = popup();
    if (!w) return;
    int stride, tw, th;
    uint32_t* dst = fb_target(&stride, &tw, &th);
    if (!dst) return;
    if (g_popup_shown == APPWIN_POPUP_START) gfx_soft_shadow(w->x, w->y, w->cw, w->ch, 10, 16, 4, 130);
    w->drawn_gen = winsrv_gen(id_of(w));
#ifdef BANANA_DESKTOP
    winsrv_blit(id_of(w), w->serial, w->x, w->y, w->cw, w->ch, 1);
#else
    int cw, ch;
    uintptr_t hold;
    const uint32_t* px = winsrv_lock(id_of(w), w->serial, &cw, &ch, &hold);
    if (!px) return;
    for (int y = 0; y < ch && y < w->ch; y++) {
        int ty = w->y + y;
        if (ty < 0 || ty >= th) continue;
        const uint32_t* s = px + (size_t)y * (size_t)cw;
        uint32_t* d = dst + (size_t)ty * (size_t)stride;
        for (int x = 0; x < cw && x < w->cw; x++) {
            int tx = w->x + x;
            if (tx >= 0 && tx < tw && s[x] != BANANA_CLEAR) d[tx] = s[x];
        }
    }
    winsrv_unlock(id_of(w), hold);
#endif
}
