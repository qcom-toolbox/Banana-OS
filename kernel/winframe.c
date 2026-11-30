/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "winframe.h"
#include "theme.h"
#include "fb.h"
#include "timer.h"
#include "gfx.h"

void win_clamp(win_geom_t* g) {
    const fb_info_t* fi = fb_info();
    int sw = fi ? (int)fi->width : 800, sh = fi ? (int)fi->height - WIN_TASKBAR : 572;
    if (g->fullscreen) {
        /* The shared frame is 3 px around a 20 px title bar. Clip it offscreen. */
        if(sw>2560)sw=2560;
        if(sh>1600-WIN_TASKBAR)sh=1600-WIN_TASKBAR;
        g->x=-3;g->y=-23;g->w=sw+6;g->h=sh+WIN_TASKBAR+26;
        return;
    }
    if (sw > 2560) sw = 2560;               /* the desktop's backbuffer (kernel/gui.c) */
    if (sh > 1600 - WIN_TASKBAR) sh = 1600 - WIN_TASKBAR;
    if (g->w < g->min_w) g->w = g->min_w;
    if (g->h < g->min_h) g->h = g->min_h;
    if (g->w > sw) g->w = sw;
    if (g->h > sh) g->h = sh;
    if (g->x + g->w > sw) g->x = sw - g->w;
    if (g->y + g->h > sh) g->y = sh - g->h;
    if (g->x < 0) g->x = 0;
    if (g->y < 0) g->y = 0;
}

void win_place_new(win_geom_t* g) {
    static int cascade;
    if (!g->placed && !g->maxed && !g->snapped && !g->fullscreen) {
        win_rect_t a;
        winframe_work_area(&a);
        int w = g->w, h = g->h;
        if (w > a.w - 16) w = a.w - 16;              /* a small screen: it fits, with a margin */
        if (h > a.h - 16) h = a.h - 16;
        if (w < g->min_w) w = g->min_w;
        if (h < g->min_h) h = g->min_h;
        static const int STEP[5] = { 0, 28, 56, -28, -56 };   /* the first one in the middle */
        int step = STEP[cascade % 5];
        cascade++;
        g->w = w; g->h = h;
        g->x = a.x + (a.w - w) / 2 + step;
        g->y = a.y + (a.h - h) / 2 + step - 8;       /* (a little above the middle: it reads better) */
        g->placed = 1;
    }
    win_clamp(g);
}

void win_toggle_fullscreen(win_geom_t* g) {
    if(!g)return;
    if(!g->fullscreen){g->fx=g->x;g->fy=g->y;g->fw=g->w;g->fh=g->h;g->fullscreen=1;}
    else {g->fullscreen=0;g->x=g->fx;g->y=g->fy;g->w=g->fw;g->h=g->fh;}
    g->dragging=g->resizing=0;
    win_clamp(g);
}

/* ── snapping ───────────────────────────────────────────────────────── */

static win_rect_t g_preview;
static int        g_have_preview;

void winframe_work_area(win_rect_t* r) {
    const fb_info_t* fi = fb_info();
    int sw = fi ? (int)fi->width : 800, sh = fi ? (int)fi->height - WIN_TASKBAR : 572;
    if (sw > 2560) sw = 2560;
    if (sh > 1600 - WIN_TASKBAR) sh = 1600 - WIN_TASKBAR;
    r->x = 0; r->y = 0; r->w = sw; r->h = sh;
}

void winframe_snap_rect(char where, win_rect_t* r) {
    win_rect_t a;
    winframe_work_area(&a);
    int hw = a.w / 2, hh = a.h / 2;
    *r = a;
    switch (where) {
    case 'l': r->w = hw; break;
    case 'r': r->x = hw; r->w = a.w - hw; break;
    case '1': r->w = hw; r->h = hh; break;
    case '2': r->x = hw; r->w = a.w - hw; r->h = hh; break;
    case '3': r->y = hh; r->w = hw; r->h = a.h - hh; break;
    case '4': r->x = hw; r->y = hh; r->w = a.w - hw; r->h = a.h - hh; break;
    default: break;                          /* 'm': the whole work area */
    }
}

int winframe_snap_zone(int mx, int my, win_rect_t* r) {
    win_rect_t a;
    winframe_work_area(&a);
    const int E = 3;                         /* the edge: the last pixels of the screen */
    int corner = a.h / 5 < 60 ? 60 : a.h / 5;
    char where = 0;
    if (mx <= a.x + E) where = my < a.y + corner ? '1' : my > a.y + a.h - corner ? '3' : 'l';
    else if (mx >= a.x + a.w - 1 - E) where = my < a.y + corner ? '2' : my > a.y + a.h - corner ? '4' : 'r';
    else if (my <= a.y + E) where = 'm';
    if (!where) return SNAP_NONE;
    winframe_snap_rect(where, r);
    return where == 'm' ? SNAP_MAX : SNAP_HALF;
}

void winframe_set_preview(const win_rect_t* r) {
    if (r) { g_preview = *r; g_have_preview = 1; }
    else g_have_preview = 0;
}

int winframe_preview(win_rect_t* r) {
    if (g_have_preview && r) *r = g_preview;
    return g_have_preview;
}

void win_snap(win_geom_t* g, const win_rect_t* r, int where) {
    if (!g->maxed && !g->snapped) { g->sx = g->x; g->sy = g->y; g->sw = g->w; g->sh = g->h; }
    g->x = r->x; g->y = r->y; g->w = r->w; g->h = r->h;
    g->maxed = where == SNAP_MAX;
    g->snapped = where == SNAP_HALF;
    g->dragging = g->resizing = 0;
    win_clamp(g);
}

void win_unsnap(win_geom_t* g) {
    if (!g->maxed && !g->snapped) return;
    g->x = g->sx; g->y = g->sy; g->w = g->sw; g->h = g->sh;
    g->maxed = g->snapped = 0;
    win_clamp(g);
}

/* ── shading (the frame being drawn: the desktop's backbuffer) ──────── */

void winframe_tint(int x, int y, int w, int h, uint32_t rgb, int alpha) {
    int stride = 0, W = 0, H = 0;
    uint32_t* t = fb_target(&stride, &W, &H);
    if (!t || alpha <= 0) return;
    if (alpha > 255) alpha = 255;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > W) w = W - x;
    if (y + h > H) h = H - y;
    if (w <= 0 || h <= 0) return;
    uint32_t tr = (rgb >> 16) & 255u, tg = (rgb >> 8) & 255u, tb = rgb & 255u, ia = (uint32_t)(256 - alpha), a = (uint32_t)alpha;
    for (int row = 0; row < h; row++) {
        uint32_t* p = t + (y + row) * stride + x;
        for (int i = 0; i < w; i++) {
            uint32_t c = p[i];
            uint32_t r = (((c >> 16) & 255u) * ia + tr * a) >> 8;
            uint32_t gg = (((c >> 8) & 255u) * ia + tg * a) >> 8;
            uint32_t b = ((c & 255u) * ia + tb * a) >> 8;
            p[i] = (r << 16) | (gg << 8) | b;
        }
    }
}

void winframe_shade(int x, int y, int w, int h, int alpha) {
    winframe_tint(x, y, w, h, 0, alpha);
}

void winframe_shadow(int x, int y, int w, int h) {
    /* soft all around, a little more below: the window floats over the desktop */
    gfx_soft_shadow(x, y, w, h, 8, 16, 4, 120);
}

int win_title_press(win_geom_t* g, int mx, int my) {
    if(g->fullscreen)return 0;
    uint32_t now = timer_ms();
    if (now - g->title_ms < 400) {
        g->title_ms = 0;
        if (!g->maxed) {
            if (!g->snapped) { g->sx = g->x; g->sy = g->y; g->sw = g->w; g->sh = g->h; }
            g->x = 0; g->y = 0; g->w = 10000; g->h = 10000;
            g->maxed = 1;
            g->snapped = 0;
        } else {
            g->x = g->sx; g->y = g->sy; g->w = g->sw; g->h = g->sh;
            g->maxed = 0;
        }
        win_clamp(g);
        return 1;
    }
    g->title_ms = now;
    g->dragging = 1;
    g->dx = mx - g->x;
    g->dy = my - g->y;
    g->px = mx;
    g->py = my;
    return 0;
}

int win_grip_press(win_geom_t* g, int mx, int my) {
    if(g->fullscreen)return 0;
    if (mx < g->x + g->w - WIN_GRIP || my < g->y + g->h - WIN_GRIP) return 0;
    g->resizing = 1;
    g->maxed = 0;
    g->dx = g->x + g->w - mx;
    g->dy = g->y + g->h - my;
    return 1;
}

int win_mouse(win_geom_t* g, int mx, int my, int left) {
    if(g->fullscreen)return 0;
    if (!left) {
        int changed = 0;
        if (g->dragging) {                    /* let go over a snap zone: it goes there */
            win_rect_t r;
            int z = winframe_snap_zone(mx, my, &r);
            if (z) { win_snap(g, &r, z); changed = 1; }
            winframe_set_preview(NULL);
        }
        g->dragging = 0;
        g->resizing = 0;
        return changed;
    }
    int ox = g->x, oy = g->y, ow = g->w, oh = g->h;
    if (g->dragging) {
        /* a snapped or maximized window, dragged away: back to its own size,
         * the pointer at the same place of its title bar */
        if ((g->maxed || g->snapped) && (mx - g->px > 6 || g->px - mx > 6 || my - g->py > 6 || g->py - my > 6)) {
            int ow0 = g->w > 0 ? g->w : 1;
            g->w = g->sw;
            g->h = g->sh;
            g->dx = g->dx * g->w / ow0;
            g->maxed = g->snapped = 0;
        }
        if (!g->maxed && !g->snapped) {
            g->x = mx - g->dx;
            g->y = my - g->dy;
        }
        win_rect_t r;
        winframe_set_preview(winframe_snap_zone(mx, my, &r) ? &r : NULL);
    } else if (g->resizing) {
        g->snapped = 0;
        g->w = mx + g->dx - g->x;
        g->h = my + g->dy - g->y;
    } else {
        return 0;
    }
    win_clamp(g);
    return g->x != ox || g->y != oy || g->w != ow || g->h != oh;
}

/* ── title-bar buttons ─────────────────────────────────────────────
 * [_] minimize   [#] maximize / restore   [x] close, 20 px wide with 4 px
 * between them, the close button 8 px from the right edge. */

static int g_min_request;

/* the pointer, and the button rows drawn in this frame: which button the
 * pointer is over, so it can be lit (and the desktop draws again when that
 * changes: winframe_hover_key) */
#define ROWS_MAX 48
static int g_ptr_x = -1, g_ptr_y = -1;
static struct { int right, y, h, has_max; } g_rows[ROWS_MAX];
static int g_nrows;
/* the title bar of the frame drawn last (win_draw_frame_ex) */
static int g_fr_set, g_fr_right, g_fr_top, g_fr_bar;

void winframe_begin_frame(int mx, int my) { g_ptr_x = mx; g_ptr_y = my; g_nrows = 0; }

uint32_t winframe_hover_key(int mx, int my) {
    for (int i = g_nrows - 1; i >= 0; i--) {
        int b = win_button_hit(g_rows[i].right, g_rows[i].y, g_rows[i].h, g_rows[i].has_max, mx, my);
        if (b) return (uint32_t)(i * 4 + b);
    }
    return 0;
}

/* a square outline 1 px wide, its corners softened */
static void soft_square(int x, int y, int w, int h, uint32_t c) {
    gfx_fill_rect(x + 1, y, w - 2, 1, c);
    gfx_fill_rect(x + 1, y + h - 1, w - 2, 1, c);
    gfx_fill_rect(x, y + 1, 1, h - 2, c);
    gfx_fill_rect(x + w - 1, y + 1, 1, h - 2, c);
    gfx_blend_px(x, y, c, 110); gfx_blend_px(x + w - 1, y, c, 110);
    gfx_blend_px(x, y + h - 1, c, 110); gfx_blend_px(x + w - 1, y + h - 1, c, 110);
}

/* Flat buttons, the way current desktops draw them: just a thin glyph on
 * the title bar; under the pointer a soft rounded highlight (red for close).
 * They keep their old places (20 px wide, 4 px apart), so every window's
 * clicks still land where they did. */
void win_draw_button_row(int right, int y, int h, int has_max, int maxed) {
    if (g_nrows < ROWS_MAX) {
        g_rows[g_nrows].right = right; g_rows[g_nrows].y = y; g_rows[g_nrows].h = h; g_rows[g_nrows].has_max = has_max;
        g_nrows++;
    }
    int hover = win_button_hit(right, y, h, has_max, g_ptr_x, g_ptr_y);
    /* glyphs that read on the title bar under them: light on a dark one, dark on a light one */
    uint32_t under = 0;
    {
        int stride, tw, th;
        uint32_t* t = fb_target(&stride, &tw, &th);
        int sx = right - 30, sy = y + 1;
        if (t && sx >= 0 && sy >= 0 && sx < tw && sy < th) under = t[sy * stride + sx];
    }
    int light_bar = (((under >> 16) & 255) * 3 + ((under >> 8) & 255) * 6 + (under & 255)) / 10 > 150;
    const uint32_t fg = light_bar ? 0x00303640u : TC(0xD8DEE8), fg_hot = light_bar ? 0x00101418u : TC(0xFFFFFF);
    const uint32_t hot_bg = light_bar ? 0x00DDE1E7u : TC(0x3A4250);
    /* the glyphs' centre line: the middle of the title bar drawn just before
     * (win_draw_frame_ex) when these buttons are on it - the callers' rows
     * sit a pixel or two high of it - else the middle of the row */
    int cy = y + h / 2, bh = h + 6;
    if (g_fr_set && right >= g_fr_right - 1 && right <= g_fr_right + 1 && y >= g_fr_top && y < g_fr_top + g_fr_bar) {
        cy = g_fr_top + g_fr_bar / 2;
        bh = g_fr_bar - 4;
    }
    int by = cy - bh / 2;                                /* the highlight: centred on the glyphs */

    int cx = right - 28;
    if (hover == WIN_BTN_CLOSE) gfx_round_rect(cx - 2, by, 24, bh, 5, 0x00D23F3Fu);
    {   /* x: two anti-aliased strokes, 8 px */
        uint32_t c = hover == WIN_BTN_CLOSE ? 0x00FFFFFFu : fg;
        int x0 = (cx + 6) * 16, y0 = (cy - 4) * 16, d = 8 * 16;
        gfx_line_aa16(x0, y0, x0 + d, y0 + d, c);
        gfx_line_aa16(x0, y0 + d, x0 + d, y0, c);
    }
    int mx = cx - 24;
    if (has_max) {
        if (hover == WIN_BTN_MAX) gfx_round_rect(mx - 2, by, 24, bh, 5, hot_bg);
        uint32_t c = hover == WIN_BTN_MAX ? fg_hot : fg;
        if (maxed) {                                     /* restore: two squares */
            soft_square(mx + 8, cy - 5, 8, 8, c);
            gfx_fill_rect(mx + 5, cy - 2, 8, 8, hover == WIN_BTN_MAX ? hot_bg : under);
            soft_square(mx + 5, cy - 2, 8, 8, c);
        } else {
            soft_square(mx + 5, cy - 5, 10, 10, c);
        }
        mx -= 24;
    }
    if (hover == WIN_BTN_MIN) gfx_round_rect(mx - 2, by, 24, bh, 5, hot_bg);
    gfx_fill_rect(mx + 5, cy, 10, 1, hover == WIN_BTN_MIN ? fg_hot : fg);   /* _ */
}

/* ── the window itself ───────────────────────────────────────────────
 * One look for every window: a rounded frame with a hairline edge, the
 * title bar a shade lighter than the body and run into it without a bevel,
 * the title in the interface font. Square when maximized. */
#define WIN_RADIUS 8

void win_draw_frame_ex(int x, int y, int w, int h, int title_h, int active, int maxed,
                       uint32_t body, uint32_t title_bg, uint32_t line) {
    int r = maxed ? 0 : WIN_RADIUS;
    gfx_round_frame(x, y, w, h, r, body, line);
    /* the title bar: the top of the window, rounded with it */
    gfx_round_rect_ex(x + 1, y + 1, w - 2, title_h + 2, r ? r - 1 : 0, title_bg, 256, 3);
    gfx_fill_rect(x + 1, y + title_h + 3, w - 2, 1, gfx_mix(title_bg, line, active ? 140 : 90));
    /* where its title bar is: its buttons are centred on it */
    g_fr_set = 1; g_fr_right = x + w; g_fr_top = y + 1; g_fr_bar = title_h + 2;
}

void win_draw_frame(int x, int y, int w, int h, int title_h, int active, int maxed) {
    uint32_t body = TC(0x1D232C);
    uint32_t tbg = active ? TC(0x252C37) : TC(0x1F252E);
    uint32_t line = active ? TC(0x434D5E) : TC(0x343B47);
    win_draw_frame_ex(x, y, w, h, title_h, active, maxed, body, tbg, line);
}

uint32_t win_title_bg(int active) { return active ? TC(0x252C37) : TC(0x1F252E); }

void win_draw_title(int x, int y, const char* title, int max_w, int active, uint32_t bg) {
    gfx_draw_text_clip(x, y, title, max_w, active ? TC(0xF2F5FA) : TC(0x9AA6B6), bg);
}

int win_button_hit(int right, int y, int h, int has_max, int mx, int my) {
    if (my < y || my >= y + h) return WIN_BTN_NONE;
    int cx = right - 28;
    if (mx >= cx && mx < cx + 20) return WIN_BTN_CLOSE;
    int bx = cx - 24;
    if (has_max) {
        if (mx >= bx && mx < bx + 20) return WIN_BTN_MAX;
        bx -= 24;
    }
    if (mx >= bx && mx < bx + 20) return WIN_BTN_MIN;
    return WIN_BTN_NONE;
}

void win_toggle_max(win_geom_t* g) {
    if (!g->maxed) {
        if (!g->snapped) { g->sx = g->x; g->sy = g->y; g->sw = g->w; g->sh = g->h; }
        g->snapped = 0;
        g->x = 0; g->y = 0; g->w = 10000; g->h = 10000;
        g->maxed = 1;
    } else {
        g->x = g->sx; g->y = g->sy; g->w = g->sw; g->h = g->sh;
        g->maxed = 0;
    }
    g->dragging = g->resizing = 0;
    win_clamp(g);
}

void win_draw_buttons(const win_geom_t* g, int by, int bh) {
    win_draw_button_row(g->x + g->w, g->y + by, bh, 1, g->maxed);
}

int win_button_press(win_geom_t* g, int by, int bh, int mx, int my) {
    int b = win_button_hit(g->x + g->w, g->y + by, bh, 1, mx, my);
    if (b == WIN_BTN_MAX) win_toggle_max(g);
    else if (b == WIN_BTN_MIN) g_min_request = 1;
    return b;
}

int winframe_take_minimize(void) {
    int r = g_min_request;
    g_min_request = 0;
    return r;
}
