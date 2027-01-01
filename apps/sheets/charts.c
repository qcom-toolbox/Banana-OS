/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The charts of the sheet in view: drawn over the cells, chosen, moved, made
 * bigger, changed (chart.h: what is in one) */
#include <math.h>
#include "ui.h"
#include "chart.h"
#include "raster.h"
#include "font.h"
#include "kport.h"
#include "kbnav.h"

static int     g_sel = -1, g_sheet;      /* the one chosen, and where */
static chart_t g_copied;                 /* copied or cut */
extern int     g_clip_on, g_clip_chart;  /* (main.c) */
field_t        g_title;                  /* its title, being typed */

static sheet_t* sheet(void) { return B->sheet[B->active]; }
int chart_on(void) {
    if (g_sel >= 0 && (g_sheet != B->active || g_sel >= sheet()->ncharts)) g_sel = -1;
    return g_sel;
}
static void choose(int i) { g_sel = i; g_sheet = B->active; g_gen++; }
void chart_leave(void) { if (g_sel >= 0) { g_sel = -1; g_gen++; } }

/* ── its picture ── (made anew when something in the workbook, its size or the colours changed) */
typedef struct { chart_t c; uint32_t now, paper; char decimal; int w, h; uint32_t* px; uint32_t used; } kept_t;
static kept_t   g_kept[10];
static uint32_t g_turn;
static raster_t g_r;

static void p_shape(pen_t* p, const double* q, int n, uint32_t c) { (void)p; raster_shape(&g_r, q, n, c); }
static void p_line(pen_t* p, const double* q, int n, double wide, uint32_t c) { (void)p; raster_line(&g_r, q, n, wide, c); }
static void p_text(pen_t* p, double x, double foot, const char* s, int bold, int px, uint32_t c) {
    (void)p;
    font_draw(g_r.px, g_r.w, 0, 0, g_r.w, g_r.h, bold ? FONT_SANS_BOLD : FONT_SANS, px, (int)floor(x + 0.5), (int)floor(foot + 0.5), s, (uint32_t)strlen(s), c, 0);
}
static int p_width(int bold, int px, const char* s, int n) { return text_n(s, n, bold ? FONT_SANS_BOLD : FONT_SANS, px); }
void charts_stale(void) { for (int i = 0; i < N(g_kept); i++) g_kept[i].now = 0; }
static pen_t pen(void) {
    uint32_t paper = C_PAGE & 0xFFFFFF;
    return (pen_t){ .shape = p_shape, .line = p_line, .text = p_text, .width = p_width, .paper = paper, .ink = C_INK & 0xFFFFFF, .dim = C_DIM & 0xFFFFFF, .grid = gfx_mix(paper, C_INK, 30) & 0xFFFFFF,
                    .dark = (paper >> 16 & 255) + (paper >> 8 & 255) + (paper & 255) < 384 };
}
static const uint32_t* picture(const chart_t* c) {
    kept_t *k = NULL, *old = &g_kept[0];
    pen_t p = pen();
    for (int i = 0; i < N(g_kept); i++) {
        kept_t* q = &g_kept[i];
        if (q->px && q->now == B->now && q->paper == p.paper && q->decimal == B->decimal && !memcmp(&q->c, c, sizeof(*c))) k = q;
        if (q->used < old->used) old = q;
    }
    if (!k) {
        k = old;
        if (!k->px || k->w != c->w || k->h != c->h) { free(k->px); k->px = malloc((size_t)c->w * (size_t)c->h * 4); k->w = c->w; k->h = c->h; }
        if (!k->px || raster_on(&g_r, k->px, c->w, c->h)) return NULL;
        for (int i = 0; i < c->w * c->h; i++) k->px[i] = p.paper;
        chart_draw(B, c, c->w, c->h, &p);
        raster_off(&g_r);
        k->c = *c;
        k->now = B->now;                                             /* (after: drawing worked formulas out) */
        k->paper = p.paper;
        k->decimal = B->decimal;
    }
    k->used = ++g_turn;
    return k->px;
}

/* ── where ── */
/* its corner in the window, and what it may be seen in: 0 nowhere */
static int place(const chart_t* c, int* x, int* y, int* x0, int* y0) {
    if (!grid_place(c->row, c->col, x, y, x0, y0)) return 0;
    *x += c->dx; *y += c->dy;
    return *x < GRID_R && *y < GRID_B && *x + c->w > *x0 && *y + c->h > *y0;
}
#define KNOB 4
/* the i-th of its eight knobs: around it, from the top left corner */
static void knob(int i, int x, int y, int w, int h, int* kx, int* ky) {
    static const char X[8] = { 0, 1, 2, 2, 2, 1, 0, 0 }, Y[8] = { 0, 0, 0, 1, 2, 2, 2, 1 };
    *kx = x + w * X[i] / 2; *ky = y + h * Y[i] / 2;
}
/* the one at a place, -1: none; *part: -1 itself, 0-7 a knob */
static int at_place(int mx, int my, int* part) {
    int x, y, x0, y0, kx, ky, s = chart_on();
    *part = -1;
    if (mx >= GRID_R || my >= GRID_B) return -1;
    if (s >= 0 && place(&sheet()->charts[s], &x, &y, &x0, &y0)) {
        for (int i = 0; i < 8; i++) { knob(i, x, y, sheet()->charts[s].w, sheet()->charts[s].h, &kx, &ky); if (abs(mx - kx) <= KNOB + 2 && abs(my - ky) <= KNOB + 2 && mx >= x0 - KNOB && my >= y0 - KNOB) { *part = i; return s; } }
    }
    for (int i = sheet()->ncharts; i-- > 0; ) {
        const chart_t* c = &sheet()->charts[i];
        if (place(c, &x, &y, &x0, &y0) && mx >= most(x, x0) && my >= most(y, y0) && mx < x + c->w && my < y + c->h) return i;
    }
    return -1;
}
/* from a place in the window to its anchor */
static void anchor(chart_t* c, int x, int y) {
    int x0, y0, cx, cy;
    c->row = sheet()->frozen_rows ? 0 : V[B->active].top;
    c->col = sheet()->frozen_cols ? 0 : V[B->active].left;
    grid_cell_at(most(x, grid_left()), most(y, GRID_Y + HEAD_H), &c->row, &c->col);
    grid_place(c->row, c->col, &cx, &cy, &x0, &y0);
    c->dx = x - cx; c->dy = y - cy;
    while (c->dx < 0 && c->col > 0) c->dx += col_width(sheet(), --c->col);
    while (c->dy < 0 && c->row > 0) c->dy += row_height(sheet(), --c->row);
    c->dx = most(c->dx, 0); c->dy = most(c->dy, 0);
}

/* ── drawn ── */
static int g_drag = -2, g_px, g_py, g_bx, g_by, g_bw, g_bh, g_moved;  /* -1 it is moved, 0-7 by a knob; where the mouse was, where the chart is now */
static hit_t g_hit;

static void frame(int x, int y, int w, int h, int t, uint32_t c, int x0, int y0) {
#define PART(a, b, d, e) box(most(a, x0), most(b, y0), least(d, GRID_R), least(e, GRID_B), c)
    PART(x, y, x + w, y + t); PART(x, y + h - t, x + w, y + h); PART(x, y, x + t, y + h); PART(x + w - t, y, x + w, y + h);
#undef PART
}
void charts_draw(void) {
    int x, y, x0, y0, s = chart_on();
    for (int i = 0; i < sheet()->ncharts; i++) {
        const chart_t* c = &sheet()->charts[i];
        if (!place(c, &x, &y, &x0, &y0)) continue;
        const uint32_t* px = picture(c);
        int a = most(x, x0), b = least(x + c->w, GRID_R), top = most(y, y0), end = least(y + c->h, GRID_B);
        for (int r = top; px && r < end; r++) memcpy(PX + (size_t)r * (size_t)W + a, px + (size_t)(r - y) * (size_t)c->w + (a - x), (size_t)(b - a) * 4);
        frame(x, y, c->w, c->h, 1, i == s ? C_SEL : C_EDGE, x0, y0);
    }
    if (s < 0 || !place(&sheet()->charts[s], &x, &y, &x0, &y0)) return;
    const chart_t* c = &sheet()->charts[s];
    for (int i = 0; i < c->n && g_drag == -2; i++) {                 /* the cells it shows */
        uint32_t h = c->s[i].color == NO_COLOR || c->kind == CH_PIE ? chart_hue(i, 0) : c->s[i].color;
        if (c->s[i].vals.sheet == B->active) grid_frame(c->s[i].vals, h);
        if (!i && c->s[i].cats.sheet == B->active) grid_frame(c->s[i].cats, C_DIM);
        if (c->kind == CH_PIE) break;
    }
    if (g_drag != -2 && g_moved) { frame(g_bx, g_by, g_bw, g_bh, 2, C_SEL, x0, y0); return; }
    for (int i = 0; i < 8; i++) {
        int kx, ky;
        knob(i, x, y, c->w - 1, c->h - 1, &kx, &ky);
        if (kx < x0 - 1 || ky < y0 - 1 || kx > GRID_R || ky > GRID_B) continue;
        box(kx - KNOB, ky - KNOB, least(kx + KNOB + 1, GRID_R), least(ky + KNOB + 1, GRID_B), C_PAGE);
        box(kx - KNOB + 1, ky - KNOB + 1, least(kx + KNOB, GRID_R), least(ky + KNOB, GRID_B), C_SEL);
    }
}
int chart_title_box(int* x, int* y, int* w) {                        /* where its title is typed */
    int x0, y0, s = chart_on();
    if (s < 0) return 0;
    const chart_t* c = &sheet()->charts[s];
    if (!place(c, x, y, &x0, &y0)) return 0;
    *w = least(most(c->w - 16, 120), GRID_R - most(*x, x0) - 16);
    *x = most(*x, x0) + 8; *y = most(*y, y0) + 7;
    return *w > 40;
}
void charts_tip(void) {                                              /* what is under the mouse, beside it */
    if (!g_hit.n || g_drag != -2) return;
    int w = text_w(g_hit.head, 1, 12), lh = text_h(12) + 3, h = 12 + lh * (g_hit.n + 1);
    for (int i = 0; i < g_hit.n; i++) w = most(w, text_w(g_hit.line[i], 0, 12) + 16);
    w = least(w + 20, W - 8);
    int x = g_mx + 14, y = g_my + 14;
    if (x + w > W - 4) x = most(4, g_mx - w - 8);
    if (y + h > H - TABS_H) y = most(4, g_my - h - 8);
    gfx_round_frame(x, y, w, h, 6, C_FIELD, C_EDGE);
    text_at(x + 10, y + 6, x, y, x + w - 6, y + h, g_hit.head, 1, 0, 12, C_INK);
    for (int i = 0; i < g_hit.n; i++) {
        int ly = y + 6 + lh * (i + 1);
        gfx_round_rect(x + 10, ly + lh / 2 - 5, 9, 9, 2, g_hit.hue[i]);
        text_at(x + 26, ly, x, y, x + w - 6, y + h, g_hit.line[i], 0, 0, 12, C_INK);
    }
}

/* ── the mouse ── */
int charts_down(int x, int y, int twice) {                           /* 1: it was on one */
    int part, i = at_place(x, y, &part), x0, y0;
    if (i < 0) { chart_leave(); return 0; }
    if (g_edit && !edit_end(1)) return 1;
    choose(i);
    g_hit.n = 0;
    if (twice && part < 0) { do_it(CMD_CH_TITLE); return 1; }
    const chart_t* c = &sheet()->charts[i];
    place(c, &g_bx, &g_by, &x0, &y0);
    g_bw = c->w; g_bh = c->h;
    g_px = x; g_py = y;
    g_moved = 0;
    g_drag = part;
    return 1;
}
int  charts_busy(void) { return g_drag != -2; }
void charts_drag(int x, int y) {
    static const signed char L[8] = { 1, 0, 0, 0, 0, 0, 1, 1 }, R[8] = { 0, 0, 1, 1, 1, 0, 0, 0 }, T[8] = { 1, 1, 1, 0, 0, 0, 0, 0 }, D[8] = { 0, 0, 0, 0, 1, 1, 1, 0 };
    int i = chart_on(), bx, by, x0, y0;
    if (g_drag == -2 || i < 0) return;
    const chart_t* c = &sheet()->charts[i];
    place(c, &bx, &by, &x0, &y0);
    int dx = x - g_px, dy = y - g_py, k = g_drag;
    if (!g_moved && abs(dx) < 4 && abs(dy) < 4) return;
    g_moved = 1;
    if (k < 0) { g_bx = most(bx + dx, x0 - c->w + 30); g_by = most(by + dy, y0 - c->h + 30); }
    else {
        g_bw = c->w; g_bh = c->h;
        if (R[k]) g_bw = least(most(CHART_LEAST_W, c->w + dx), 4000);
        if (D[k]) g_bh = least(most(CHART_LEAST_H, c->h + dy), 4000);
        if (L[k]) { g_bw = least(most(CHART_LEAST_W, c->w - dx), 4000); g_bx = bx + c->w - g_bw; }
        if (T[k]) { g_bh = least(most(CHART_LEAST_H, c->h - dy), 4000); g_by = by + c->h - g_bh; }
    }
    g_gen++;
}
void charts_up(void) {
    int i = chart_on(), was = g_drag;
    g_drag = -2;
    if (was == -2 || i < 0) return;
    g_gen++;
    if (!g_moved) return;
    chart_t c = sheet()->charts[i];
    c.w = g_bw; c.h = g_bh;
    anchor(&c, g_bx, g_by);
    book_set_chart(B, B->active, i, &c);
}
void charts_over(int x, int y) {                                     /* the mouse goes over the window */
    static hit_t was;
    int part, i = g_edit || g_pop || ctxmenu_is_open() ? -1 : at_place(x, y, &part), cx, cy, x0, y0;
    was = g_hit;
    g_hit.n = 0;
    if (i >= 0 && part < 0) {
        const chart_t* c = &sheet()->charts[i];
        pen_t p = pen();
        place(c, &cx, &cy, &x0, &y0);
        g_hit.x = x - cx; g_hit.y = y - cy;
        chart_hit(B, c, c->w, c->h, &p, &g_hit);
    }
    if (g_hit.n || was.n) g_gen++;
}
int charts_menu(int x, int y) {                                      /* the right button: 1 */
    static const int M[] = { CMD_CUT, CMD_COPY, CMD_PASTE, 0, CMD_CH_TITLE, CMD_CH_COLUMN, CMD_CH_BAR, CMD_CH_LINE, CMD_CH_AREA, CMD_CH_PIE, CMD_CH_POINTS, 0, CMD_CH_STACKED, CMD_CH_LEGEND, CMD_CH_TURN, 0, CMD_CH_DELETE };
    int part, i = at_place(x, y, &part);
    if (i < 0) { chart_leave(); return 0; }
    if (g_edit && !edit_end(1)) return 1;
    choose(i);
    g_hit.n = 0;
    open_at(x, y, M, N(M));
    return 1;
}

/* ── what is done with one ── */
static void put(chart_t* c) {
    int i = book_add_chart(B, B->active, c);
    if (i < 0) say(_("There is no room for that"), 1); else choose(i);
}
static void insert(int kind) {                                       /* of the table around the active cell, or of what is chosen */
    area_t a = table_around();
    chart_t c;
    int x = 0, y = 0, x0, y0;
    if (chart_of(B, a, kind, -1, &c)) { say(_("Choose the cells with the numbers first"), 1); return; }
    /* beside the table or under it, where more of the window is free, smaller
     * if it has to be; over it only if there is no room at all */
    a.r1 = least(a.r1, most(a.r0, sheet()->rows - 1)); a.c1 = least(a.c1, most(a.c0, sheet()->cols - 1));
    int top = GRID_Y + HEAD_H + 10, left = grid_left() + 10, wide = GRID_R - 10 - left, high = GRID_B - 10 - top, bx[3], by[3], bw[3] = { 0 }, bh[3] = { 0 }, best = 2;
    if (a.c1 < COLS_MAX - 1 && grid_place(a.r0, a.c1 + 1, &x, &y, &x0, &y0)) { bx[0] = most(x + 10, x0 + 10); by[0] = most(y, top); bw[0] = least(c.w, GRID_R - 10 - bx[0]); bh[0] = least(c.h, high); by[0] = least(by[0], GRID_B - 10 - bh[0]); }
    if (a.r1 < ROWS_MAX - 1 && grid_place(a.r1 + 1, a.c0, &x, &y, &x0, &y0)) { by[1] = most(y + 10, y0 + 10); bx[1] = most(x, left); bh[1] = least(c.h, GRID_B - 10 - by[1]); bw[1] = least(c.w, wide); bx[1] = least(bx[1], GRID_R - 10 - bw[1]); }
    bw[2] = least(c.w, most(wide, CHART_LEAST_W)); bh[2] = least(c.h, most(high, CHART_LEAST_H)); bx[2] = most(left, GRID_R - 10 - bw[2]); by[2] = most(top, GRID_B - 10 - bh[2]);
    for (int i = 0; i < 2; i++) if (bw[i] >= 260 && bh[i] >= 180 && (best == 2 || bw[i] * bh[i] > bw[best] * bh[best])) best = i;
    c.w = bw[best]; c.h = bh[best];
    anchor(&c, bx[best], by[best]);
    put(&c);
}
static void remade(int i, int kind, int across) {                    /* of the same cells */
    chart_t c = sheet()->charts[i], n;
    area_t a;
    if (chart_cells(&c, &a) || chart_of(B, a, kind, across, &n)) { say(_("This chart is not made of one table"), 1); return; }
    n.row = c.row; n.col = c.col; n.dx = c.dx; n.dy = c.dy; n.w = c.w; n.h = c.h;
    n.stacked = c.stacked;
    if (*c.title && c.n > 1) memcpy(n.title, c.title, sizeof(n.title));
    memcpy(n.cat_title, c.cat_title, sizeof(n.cat_title));
    memcpy(n.num_title, c.num_title, sizeof(n.num_title));
    book_set_chart(B, B->active, i, &n);
}
static void kind(int i, int k) {
    chart_t c = sheet()->charts[i];
    if (c.kind == k) return;
    if ((k == CH_POINTS) != (c.kind == CH_POINTS)) { remade(i, k, chart_across(&c)); return; }
    if (k == CH_PIE) c.legend = LEG_RIGHT; else if (c.kind == CH_PIE) c.legend = c.n > 1 ? LEG_BOTTOM : LEG_NONE;
    c.kind = (uint8_t)k;
    c.upward = 0;
    for (int s = 0; s < c.n; s++) c.s[s].kind = (uint8_t)k;
    book_set_chart(B, B->active, i, &c);
}
void chart_titled(int keep) {
    int i = chart_on();
    if (!keep || i < 0 || !strcmp(sheet()->charts[i].title, g_title.t)) return;
    chart_t c = sheet()->charts[i];
    size_t n = strlen(g_title.t);
    if (n >= sizeof(c.title)) { n = sizeof(c.title) - 1; while (n && ((unsigned char)g_title.t[n] & 0xC0) == 0x80) n--; }
    memset(c.title, 0, sizeof(c.title));
    memcpy(c.title, g_title.t, n);
    book_set_chart(B, B->active, i, &c);
}
int chart_do(int cmd) {                                              /* 1: it was for a chart */
    int i = chart_on();
    if (cmd >= CMD_CH_COLUMN && cmd <= CMD_CH_POINTS) { if (i >= 0) kind(i, cmd - CMD_CH_COLUMN); else insert(cmd - CMD_CH_COLUMN); return 1; }
    if (cmd == CMD_PASTE && g_clip_chart && copied_here()) {
        chart_t c = g_copied;
        for (int s = 0; s < c.n; s++) if (c.s[s].vals.sheet >= B->nsheets || c.s[s].cats.sheet >= B->nsheets || c.s[s].name.sheet >= B->nsheets) return 1;
        if (i >= 0 && !memcmp(&sheet()->charts[i], &c, sizeof(c))) { c.dx += 24; c.dy += 24; }
        else { int x, y, x0, y0; if (!place(&c, &x, &y, &x0, &y0)) anchor(&c, grid_left() + 24, GRID_Y + HEAD_H + 24); }
        put(&c);
        g_copied = c;
        return 1;
    }
    if (i < 0) return 0;
    chart_t c = sheet()->charts[i];
    area_t a;
    switch (cmd) {
    case CMD_CUT: case CMD_COPY: if (chart_cells(&c, &a)) a = c.s[0].vals; copy_cells(a, 0); g_clip_on = 0; g_copied = c; g_clip_chart = 1; if (cmd == CMD_CUT) { book_remove_chart(B, B->active, i); g_sel = -1; } return 1;
    case CMD_CLEAR: case CMD_CLEAR_ALL: case CMD_CH_DELETE: book_remove_chart(B, B->active, i); g_sel = -1; return 1;
    case CMD_CH_TITLE: return 0;                                     /* (main.c: its field) */
    case CMD_CH_STACKED: c.stacked = !c.stacked; break;
    case CMD_CH_LEGEND: c.legend = c.legend ? LEG_NONE : c.kind == CH_PIE ? LEG_RIGHT : LEG_BOTTOM; break;
    case CMD_CH_TURN: remade(i, c.kind, !chart_across(&c)); return 1;
    default: return 0;
    }
    book_set_chart(B, B->active, i, &c);
    return 1;
}
int chart_off(int cmd) {
    int i = chart_on();
    if (i < 0) return cmd == CMD_CH_TITLE || cmd == CMD_CH_STACKED || cmd == CMD_CH_LEGEND || cmd == CMD_CH_TURN || cmd == CMD_CH_DELETE;
    return cmd == CMD_CH_STACKED && (sheet()->charts[i].kind == CH_PIE || sheet()->charts[i].kind == CH_POINTS || sheet()->charts[i].n < 2);
}
int chart_is(int cmd) {
    int i = chart_on();
    if (i < 0) return 0;
    if (cmd >= CMD_CH_COLUMN && cmd <= CMD_CH_POINTS) return sheet()->charts[i].kind == cmd - CMD_CH_COLUMN;
    return cmd == CMD_CH_STACKED ? sheet()->charts[i].stacked : cmd == CMD_CH_LEGEND ? sheet()->charts[i].legend : 0;
}
int chart_key(int k, int mods, int code) {                           /* 1: it was for the chart chosen */
    int i = chart_on(), step = mods & BANANA_MOD_CTRL ? 1 : 10, x, y, x0, y0;
    if (i < 0) return 0;
    if (code == KB_ESC) { chart_leave(); return 1; }
    if (k == BANANA_KEY_DELETE || k == '\b') { chart_do(CMD_CH_DELETE); return 1; }
    if (code == KB_ENTER || k == BANANA_KEY_F1 + 1) { do_it(CMD_CH_TITLE); return 1; }
    if (k == '\t' && !(mods & BANANA_MOD_CTRL)) { choose((i + 1) % sheet()->ncharts); return 1; }
    int dx = k == BANANA_KEY_LEFT ? -step : k == BANANA_KEY_RIGHT ? step : 0, dy = k == BANANA_KEY_UP ? -step : k == BANANA_KEY_DOWN ? step : 0;
    if (dx || dy) {
        chart_t c = sheet()->charts[i];
        if (mods & BANANA_MOD_SHIFT) { c.w = least(most(CHART_LEAST_W, c.w + dx), 4000); c.h = least(most(CHART_LEAST_H, c.h + dy), 4000); }
        else if (place(&c, &x, &y, &x0, &y0)) anchor(&c, most(x + dx, x0 - c.w + 30), most(y + dy, y0 - c.h + 30));
        book_set_chart(B, B->active, i, &c);
        return 1;
    }
    return 0;
}
