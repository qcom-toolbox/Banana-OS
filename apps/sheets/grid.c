/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Sheets' cells on the screen: drawing them, choosing, scrolling, the widths
 * of columns, filling by dragging the corner */
#include "ui.h"
#include "font.h"

view_t V[SHEETS_MAX];

#define SEEN 600                         /* rows, or columns, in view at most */
static int g_nc, g_c[SEEN], g_cx[SEEN], g_cw[SEEN];
static int g_nr, g_r[SEEN], g_ry[SEEN], g_rh[SEEN];
static int g_head = 46;                  /* the rows' numbers: how wide */
enum { D_NONE, D_CELLS, D_COLS, D_ROWS, D_WIDTH, D_HEIGHT, D_FILL, D_VBAR, D_HBAR, D_POINT };
static int g_drag, g_at, g_from, g_dx, g_dy;
static area_t g_fill;                    /* what the corner was dragged over */
static int g_pr, g_pc;                   /* the cell a formula's reference began at */

static sheet_t* sheet(void) { return B->sheet[B->active]; }
static view_t*  view(void) { return &V[B->active]; }

static void frame(int x0, int y0, int x1, int y1, int t, uint32_t c, int cx0, int cy0) {       /* kept right of cx0, below cy0 and inside the cells */
    int r = GRID_R, b = GRID_B;
    box(most(x0, cx0), most(y0, cy0), least(x1, r), least(y0 + t, b), c);
    box(most(x0, cx0), most(y1 - t, cy0), least(x1, r), least(y1, b), c);
    box(most(x0, cx0), most(y0, cy0), least(x0 + t, r), least(y1, b), c);
    box(most(x1 - t, cx0), most(y0, cy0), least(x1, r), least(y1, b), c);
}

/* ── what is in view ── */
static int frozen(int cols) {                                        /* how many stay in view: none if they would take most of the window */
    const sheet_t* s = sheet();
    int n = cols ? s->frozen_cols : s->frozen_rows, px = 0;
    for (int i = 0; i < n; i++) if ((px += cols ? col_width(s, i) : row_height(s, i)) > (cols ? GRID_R - g_head : GRID_B - GRID_Y - HEAD_H) * 2 / 3) return 0;
    return n;
}
void grid_layout(void) {
    const sheet_t* s = sheet();
    view_t* v = view();
    int fr = frozen(0), fc = frozen(1);
    v->top = least(most(v->top, fr), ROWS_MAX - 1);
    v->left = least(most(v->left, fc), COLS_MAX - 1);
    g_nr = g_nc = 0;
    for (int r = fr ? 0 : v->top, y = GRID_Y + HEAD_H; r < ROWS_MAX && y < GRID_B && g_nr < SEEN; r = r + 1 == fr ? v->top : r + 1) {
        g_r[g_nr] = r; g_ry[g_nr] = y;
        y += g_rh[g_nr++] = row_height(s, r);
    }
    g_head = g_nr && g_r[g_nr - 1] >= 99999 ? 62 : 46;
    for (int c = fc ? 0 : v->left, x = g_head; c < COLS_MAX && x < GRID_R && g_nc < SEEN; c = c + 1 == fc ? v->left : c + 1) {
        g_c[g_nc] = c; g_cx[g_nc] = x;
        x += g_cw[g_nc++] = col_width(s, c);
    }
}
static int row_seen(int r) { for (int i = 0; i < g_nr; i++) if (g_r[i] == r) return i; return -1; }
static int col_seen(int c) { for (int i = 0; i < g_nc; i++) if (g_c[i] == c) return i; return -1; }
static int area_rect(area_t a, int* x0, int* y0, int* x1, int* y1);
int grid_rect(int r, int c, int* x, int* y, int* w, int* h) {
    int i = row_seen(r), k = col_seen(c);
    const area_t* m = sheet_merge(sheet(), r, c);
    if (m) {
        int x1, y1;
        if (!area_rect(*m, x, y, &x1, &y1)) return 0;
        *w = x1 - *x; *h = y1 - *y;
        return 1;
    }
    if (i < 0 || k < 0) return 0;
    *x = g_cx[k]; *y = g_ry[i]; *w = g_cw[k]; *h = g_rh[i];
    return 1;
}
/* the part of an area in view: 0 none */
static int area_rect(area_t a, int* x0, int* y0, int* x1, int* y1) {
    int any = 0;
    for (int i = 0; i < g_nr; i++) if (g_r[i] >= a.r0 && g_r[i] <= a.r1) { if (!any) *y0 = g_ry[i]; *y1 = g_ry[i] + g_rh[i]; any = 1; }
    if (!any) return 0;
    for (int i = any = 0; i < g_nc; i++) if (g_c[i] >= a.c0 && g_c[i] <= a.c1) { if (!any) *x0 = g_cx[i]; *x1 = g_cx[i] + g_cw[i]; any = 1; }
    return any;
}
int grid_cell_at(int x, int y, int* r, int* c) {
    int in = x >= g_head && x < GRID_R && y >= GRID_Y + HEAD_H && y < GRID_B;
    *r = g_nr ? g_r[0] : 0;
    *c = g_nc ? g_c[0] : 0;
    for (int i = 0; i < g_nr; i++) if (y >= g_ry[i]) *r = g_r[i];
    for (int i = 0; i < g_nc; i++) if (x >= g_cx[i]) *c = g_c[i];
    return in;
}

int grid_left(void) { return g_head; }
static int far_to(const sheet_t* s, int cols, int from, int to) {    /* in pixels; no further than 30000 */
    int px = 0;
    for (int i = least(from, to); i < most(from, to) && px < 30000; i++) px += cols ? col_width(s, i) : row_height(s, i);
    return to < from ? -px : px;
}
int grid_place(int r, int c, int* x, int* y, int* x0, int* y0) {
    const sheet_t* s = sheet();
    int fr = frozen(0), fc = frozen(1);
    *x0 = g_head; *y0 = GRID_Y + HEAD_H;
    if (c >= fc) *x0 += far_to(s, 1, 0, fc);
    if (r >= fr) *y0 += far_to(s, 0, 0, fr);
    *x = *x0 + (c >= fc ? far_to(s, 1, view()->left, c) : far_to(s, 1, 0, c));
    *y = *y0 + (r >= fr ? far_to(s, 0, view()->top, r) : far_to(s, 0, 0, r));
    return abs(*x) < 20000 && abs(*y) < 20000;
}

area_t chosen(void) {
    const view_t* v = view();
    area_t a = { B->active, least(v->r, v->r2), least(v->c, v->c2), most(v->r, v->r2), most(v->c, v->c2) };
    return SEL_ALL_ROWS(a) || SEL_ALL_COLS(a) ? a : sheet_widen(sheet(), a);
}
int one_chosen(area_t a) {
    if (a.r0 == a.r1 && a.c0 == a.c1) return 1;
    const area_t* m = sheet_merge(sheet(), a.r0, a.c0);
    return m && m->r0 == a.r0 && m->c0 == a.c0 && m->r1 == a.r1 && m->c1 == a.c1;
}
/* a part of cells made one: the first of them, which has what they hold */
static void to_first(int* r, int* c) {
    const area_t* m = sheet_merge(sheet(), *r, *c);
    if (m) { *r = m->r0; *c = m->c0; }
}
void grid_show(int r, int c) {
    const sheet_t* s = sheet();
    view_t* v = view();
    int fr = frozen(0), fc = frozen(1);
    if (r >= fr) {
        int room = GRID_B - GRID_Y - HEAD_H, px = 0, first;
        for (int i = 0; i < fr; i++) room -= row_height(s, i);
        for (first = r; first >= fr && (px += row_height(s, first)) <= room; first--) {}
        if (v->top > r) v->top = r; else if (v->top < first + 1) v->top = least(first + 1, r);
    }
    if (c >= fc) {
        int room = GRID_R - g_head, px = 0, first;
        for (int i = 0; i < fc; i++) room -= col_width(s, i);
        for (first = c; first >= fc && (px += col_width(s, first)) <= room; first--) {}
        if (v->left > c) v->left = c; else if (v->left < first + 1) v->left = least(first + 1, c);
    }
    grid_layout();
    g_gen++;
}
void grid_choose(int r, int c, int r2, int c2, int show) {
    view_t* v = view();
    v->r = least(most(r, 0), ROWS_MAX - 1); v->c = least(most(c, 0), COLS_MAX - 1);
    v->r2 = least(most(r2, 0), ROWS_MAX - 1); v->c2 = least(most(c2, 0), COLS_MAX - 1);
    area_t a = { 0, least(v->r, v->r2), least(v->c, v->c2), most(v->r, v->r2), most(v->c, v->c2) };
    if (!SEL_ALL_ROWS(a) && !SEL_ALL_COLS(a)) {
        int one = v->r == v->r2 && v->c == v->c2;
        to_first(&v->r, &v->c);
        if (one) { v->r2 = v->r; v->c2 = v->c; }
    }
    if (show) grid_show(v->r, v->c);
    g_gen++;
}
static int there(int r, int c) { const cell_t* x = sheet_at(sheet(), r, c); return x && (x->type != V_EMPTY || x->f); }
/* from i on, d a step: the end of what is there, or where the next begins */
static int jump_from(int r, int c, int dr, int dc) {
    const sheet_t* s = sheet();
    int last = dr ? ROWS_MAX - 1 : COLS_MAX - 1, used = dr ? s->rows : s->cols, i = dr ? r : c, d = dr + dc;
#define AT(k) (dr ? there(k, c) : there(r, k))
    if (d > 0 && i >= used - 1) return last;
    if (d < 0 && i >= used) i = used;                                /* (nothing out there) */
    if (i + d < 0 || i + d > last) return dr ? r : c;
    if (AT(i) && AT(i + d)) while (i + d >= 0 && i + d <= last && AT(i + d)) i += d;
    else {
        i += d;
        while (i > 0 && i < used && !AT(i)) i += d;
        if (d > 0 && i >= used) i = last;
    }
#undef AT
    return i;
}
void grid_move(int dr, int dc, int extend, int jump) {
    view_t* v = view();
    int r = extend ? v->r2 : v->r, c = extend ? v->c2 : v->c;
    const area_t* m = sheet_merge(sheet(), r, c);
    if (m) { if (dr) r = dr > 0 ? m->r1 : m->r0; if (dc) c = dc > 0 ? m->c1 : m->c0; }           /* (from its edge) */
    if (jump) { int to = jump_from(r, c, dr, dc); if (dr) r = to; else c = to; }
    else { r += dr; c += dc; }
    r = least(most(r, 0), ROWS_MAX - 1);
    c = least(most(c, 0), COLS_MAX - 1);
    if (!extend) { grid_choose(r, c, r, c, 1); return; }
    v->r2 = r; v->c2 = c;
    grid_show(r, c);
}
void grid_page(int dir, int extend) {
    view_t* v = view();
    int n = most(1, g_nr - frozen(0) - 2);
    v->top = least(most(v->top + dir * n, 0), ROWS_MAX - 1);
    grid_move(dir * n, 0, extend, 0);
}
void grid_scroll(int rows, int cols) {
    view_t* v = view();
    v->top = least(most(v->top + rows, 0), ROWS_MAX - 1);
    v->left = least(most(v->left + cols, 0), COLS_MAX - 1);
    grid_layout();
    g_gen++;
}

/* ── drawing ── */
static int light(uint32_t c) { return (int)(((c >> 16 & 255) * 77 + (c >> 8 & 255) * 151 + (c & 255) * 28) >> 8); }
static uint32_t ink_on(uint32_t paper, int filled, uint32_t ink) {
    if (ink == NO_COLOR) return !filled ? C_INK : light(paper) > 140 ? 0x101418 : 0xF4F6FA;
    int d = light(ink) - light(paper);
    if (d > -60 && d < 60) return gfx_mix(ink, light(paper) > 128 ? 0 : 0xFFFFFF, 140);      /* (made for another paper) */
    return ink;
}
static int points(const style_t* st) { return st->size ? least(63, (st->size * 13 + 5) / 11) : 13; }

/* s cut into lines w wide: how many; *each: called for them */
static int lines_of(const char* s, int w, int bold, int px, void (*each)(void*, int, const char*), void* arg) {
    int n = 0;
    char l[1024];
    while (*s || !n) {
        size_t end = strcspn(s, "\n"), take = end < sizeof(l) - 1 ? end : sizeof(l) - 1;
        memcpy(l, s, take);
        l[take] = 0;
        if (text_w(l, bold, px) > w) {                                /* at a space, or in a word longer than the line */
            size_t fit = font_fit(bold ? FONT_SANS_BOLD : FONT_SANS, px, l, (uint32_t)take, w), at = fit;
            while (at && l[at] != ' ') at--;
            take = at ? at : fit ? fit : 1;
            while (take < end && ((unsigned char)s[take] & 0xC0) == 0x80) take++;
            l[take] = 0;
        }
        if (each) each(arg, n, l);
        n++;
        s += take;
        if (*s == ' ' && take < end) s++;
        else if (*s == '\n' && take == end) { s++; if (!*s) break; }
    }
    return n;
}
typedef struct { int x0, x1, y, y1, cy0, al, px; const style_t* st; uint32_t ink; } lines_t;
static void a_line(void* arg, int i, const char* s) {
    const lines_t* l = (const lines_t*)arg;
    int h = text_h(l->px), w = text_w(s, l->st->flags & ST_BOLD, l->px), y = l->y + i * h;
    int x = l->al == AL_RIGHT ? l->x1 - 4 - w : l->al == AL_CENTER ? (l->x0 + l->x1 - w) / 2 : l->x0 + 4;
    text_at(x, y, l->x0, l->cy0, l->x1, l->y1, s, l->st->flags & ST_BOLD, l->st->flags & ST_ITALIC, l->px, l->ink);
}

/* a number in General, with as many digits as fit */
static int fitted(double v, int w, int bold, int px, char* t, size_t cap) {
    for (int d = 10; d > 0; d--) {
        snprintf(t, cap, "%.*g", d, v);
        for (char* p = t; *p; p++) if (*p == '.') *p = B->decimal;
        if (text_w(t, bold, px) <= w) { double back = strtod(t, NULL); return back != 0 || v == 0; }
    }
    return 0;
}

static int taken(int r, int c) { return there(r, c) || sheet_merge(sheet(), r, c); }
/* a cell's text; x0..x1: what it may use, more than its own for a text with nothing beside it */
static void cell_text(int r, int c, int x, int y, int w, int h, int right, int cx0, int cy0) {
    const cell_t* e = sheet_at(sheet(), r, c);
    if (!e || (e->type == V_EMPTY && !e->f)) return;
    char t[2048];
    book_show(B, B->active, r, c, t, sizeof(t));                     /* (its formula is worked out by this) */
    if (!*t) return;
    if (!(e = sheet_at(sheet(), r, c))) return;
    const style_t* st = book_style_at(B, B->active, r, c);
    int bold = st->flags & ST_BOLD, px = points(st), num = e->type == V_NUM, x0 = x, x1 = x + w;
    uint32_t ink = st->color;
    if (num && strchr(st->fmt, '[')) { char u[64]; uint32_t asked = NO_COLOR; num_format(st->fmt, e->num, B->decimal, u, sizeof(u), &asked); if (asked != NO_COLOR) ink = asked; }
    ink = ink_on(st->fill != NO_COLOR ? st->fill : C_PAGE, st->fill != NO_COLOR, ink);
    if (e->type == V_ERR && st->color == NO_COLOR) ink = C_ERR;
    int al = st->align ? st->align : num ? AL_RIGHT : e->type == V_STR ? AL_LEFT : AL_CENTER, lh = text_h(px);
    int bottom = least(y + h, GRID_B);
    if ((st->flags & ST_WRAP) && !num) {
        int n = lines_of(t, w - 8, bold, px, NULL, NULL);
        lines_t l = { x, x + w, n * lh >= h ? y + 1 : y + h - n * lh - 2, bottom, most(y, cy0), al, px, st, ink };
        l.x0 = most(l.x0, x);
        lines_of(t, w - 8, bold, px, a_line, &l);
        return;
    }
    for (char* p = t; *p; p++) if (*p == '\n') *p = ' ';
    int tw = text_w(t, bold, px);
    if (tw > w - 6) {
        if (num) {
            if (*st->fmt || !fitted(e->num, w - 6, bold, px, t, sizeof(t))) { size_t n = 0; do t[n++] = '#', t[n] = 0; while (n < 60 && text_w(t, 0, px) < w - 14); }
            tw = text_w(t, bold, px);
        } else if (e->type == V_STR) {                               /* over the empty ones beside it */
            if (al != AL_RIGHT) for (int k = c + 1; x1 < right && k < COLS_MAX && x1 < x + tw + 8 && !taken(r, k); k++) x1 += col_width(sheet(), k);
            if (al != AL_LEFT) for (int k = c - 1; x0 > cx0 && k >= 0 && x0 > x + w - tw - 8 && !taken(r, k); k--) x0 -= col_width(sheet(), k);
        }
    }
    int tx = al == AL_RIGHT ? x + w - 4 - tw : al == AL_CENTER ? x + (w - tw) / 2 : x + 4, ty = y + h - lh - most(0, (least(h, ROW_H) - lh) / 2);
    const area_t* m = sheet_merge(sheet(), r, c);
    if (m && m->r1 > m->r0) ty = y + most(0, h - lh) / 2;            /* (several rows made one: in the middle) */
    x0 = most(x0, cx0);
    x1 = least(x1, right);
    text_at(tx, ty, x0, most(y, cy0), x1, bottom, t, bold, st->flags & ST_ITALIC, px, ink);
    if (st->flags & ST_UNDERLINE) box(most(tx, x0), most(ty + lh - 2, cy0), least(tx + tw, x1), least(ty + lh - 1, bottom), ink);
    if (st->flags & ST_STRIKE) box(most(tx, x0), most(ty + lh / 2 + 1, cy0), least(tx + tw, x1), least(ty + lh / 2 + 2, bottom), ink);
}

/* cells made one, over the others: their paper, their borders, and the text of the first */
static void merged(const area_t* m, int top) {
    const sheet_t* s = sheet();
    int x0, y0, x1, y1;
    if (!area_rect(*m, &x0, &y0, &x1, &y1)) return;
    int x = x0, y = y0, w = 0, h = 0, r, c, edge[4] = { m->c0 == m->c1, m->r0 == m->r1, 1, 1 };
    for (r = m->r0; row_seen(r) < 0; r++) y -= row_height(s, r);     /* (it may begin out of view) */
    for (c = m->c0; col_seen(c) < 0; c++) x -= col_width(s, c);
    edge[0] = c == m->c0; edge[1] = r == m->r0;
    for (r = m->r0; r <= m->r1 && y + h < GRID_B + 4000; r++) h += row_height(s, r);
    for (c = m->c0; c <= m->c1 && x + w < GRID_R + 4000; c++) w += col_width(s, c);
    edge[2] = col_seen(m->c1) >= 0; edge[3] = row_seen(m->r1) >= 0;
    const style_t *st = book_style_at(B, B->active, m->r0, m->c0), *far = book_style_at(B, B->active, m->r1, m->c1);
    int X1 = least(x1, GRID_R), Y1 = least(y1, GRID_B), bd = st->border | (far->border & (BD_RIGHT | BD_BOTTOM));
    uint32_t line = gfx_mix(C_PAGE, C_INK, 34);
    box(x0, y0, X1, Y1, st->fill != NO_COLOR ? st->fill : C_PAGE);
    if (st->fill == NO_COLOR) { if (x1 <= GRID_R) box(x1 - 1, y0, X1, Y1, line); if (y1 <= GRID_B) box(x0, y1 - 1, X1, Y1, line); }
    cell_text(m->r0, m->c0, x, y, w, h, least(X1, x + w), x0, most(y0, top));
    if ((bd & BD_LEFT) && edge[0]) box(x0 - (x0 > g_head), y0 - 1, x0 + (x0 <= g_head), Y1, C_INK);
    if ((bd & BD_TOP) && edge[1]) box(x0 - 1, y0 - (y0 > top), X1, y0 + (y0 <= top), C_INK);
    if ((bd & BD_RIGHT) && edge[2] && x1 <= GRID_R) box(x1 - 1, y0 - 1, X1, Y1, C_INK);
    if ((bd & BD_BOTTOM) && edge[3] && y1 <= GRID_B) box(x0 - 1, y1 - 1, X1, Y1, C_INK);
}

static void bar_v(int* top, int* len, int* range) {                  /* the vertical scroll bar's thumb */
    int h = GRID_B - GRID_Y - HEAD_H, seen = most(1, g_nr - frozen(0));
    *range = most(sheet()->rows + 30, view()->top + seen + 10);
    *len = least(h, most(28, (int)((int64_t)h * seen / *range)));
    *top = GRID_Y + HEAD_H + (int)((int64_t)(h - *len) * view()->top / most(1, *range - seen));
    if (*top > GRID_B - *len) *top = GRID_B - *len;
}
static void bar_h(int* left, int* len, int* range) {
    int w = GRID_R - g_head, seen = most(1, g_nc - frozen(1));
    *range = most(sheet()->cols + 10, view()->left + seen + 5);
    *len = least(w, most(28, (int)((int64_t)w * seen / *range)));
    *left = g_head + (int)((int64_t)(w - *len) * view()->left / most(1, *range - seen));
    if (*left > GRID_R - *len) *left = GRID_R - *len;
}

extern area_t g_clip_area;               /* what was copied: a dashed frame around it (main.c) */
extern int    g_clip_on;
static void dashes(int x0, int y0, int x1, int y1, uint32_t c, int cx0, int cy0) {
    for (int x = x0; x < x1; x += 8) {
        if (x >= cx0 && x + 5 < GRID_R) { if (y0 >= cy0) box(x, y0, least(x + 5, x1), y0 + 2, c); if (y1 <= GRID_B) box(x, y1 - 2, least(x + 5, x1), y1, c); }
    }
    for (int y = y0; y < y1; y += 8) {
        if (y >= cy0 && y + 5 < GRID_B) { if (x0 >= cx0) box(x0, y, x0 + 2, least(y + 5, y1), c); if (x1 <= GRID_R) box(x1 - 2, y, x1, least(y + 5, y1), c); }
    }
}

void grid_frame(area_t a, uint32_t color) {
    int x0, y0, x1, y1, top = GRID_Y + HEAD_H;
    if (!area_rect(a, &x0, &y0, &x1, &y1)) return;
    shade(x0, y0, least(x1, GRID_R), least(y1, GRID_B), color, 26);
    frame(x0, y0, x1, y1, 2, color, g_head, top);
}

void grid_draw(void) {
    grid_layout();
    const sheet_t* s = sheet();
    const view_t* v = view();
    int top = GRID_Y + HEAD_H, fr = frozen(0), fc = frozen(1);
    uint32_t line = gfx_mix(C_PAGE, C_INK, 34);
    box(0, GRID_Y, W, H - TABS_H, C_PAGE);
    /* papers and lines, then texts (they may go over the next cell), then borders */
    for (int i = 0; i < g_nr; i++) for (int k = 0; k < g_nc; k++) {
        const style_t* st = book_style_at(B, B->active, g_r[i], g_c[k]);
        int x = g_cx[k], y = g_ry[i], x1 = least(x + g_cw[k], GRID_R), y1 = least(y + g_rh[i], GRID_B);
        if (st->fill != NO_COLOR) box(x, y, x1, y1, st->fill);
        else { box(x + g_cw[k] - 1, y, x1, y1, line); box(x, y + g_rh[i] - 1, x1, y1, line); }
    }
    for (int i = 0; i < g_nr; i++) {
        if (g_r[i] >= s->rows) continue;
        /* what begins left of the view, and is long enough to be seen */
        if (g_nc > fc) {
            int c = g_c[fc] - 1, x = g_cx[fc];
            for (int n = 0; c >= fc && n < 24; n++, c--) {
                x -= col_width(s, c);
                if (taken(g_r[i], c)) { if (!sheet_merge(s, g_r[i], c) && sheet_at(s, g_r[i], c)->type == V_STR && !taken(g_r[i], g_c[fc])) cell_text(g_r[i], c, x, g_ry[i], col_width(s, c), g_rh[i], GRID_R, g_cx[fc], i < fr ? top : fr ? g_ry[fr] : top); break; }
            }
        }
        for (int k = 0; k < g_nc && g_c[k] < s->cols; k++) if (!s->nmerges || !sheet_merge(s, g_r[i], g_c[k]))
            cell_text(g_r[i], g_c[k], g_cx[k], g_ry[i], g_cw[k], g_rh[i], k < fc && g_nc > fc ? g_cx[fc] : GRID_R, k >= fc && fc && g_nc > fc ? g_cx[fc] : g_head, top);
    }
    for (int i = 0; i < g_nr; i++) for (int k = 0; k < g_nc; k++) {
        const style_t* st = book_style_at(B, B->active, g_r[i], g_c[k]);
        if (!st->border || (s->nmerges && sheet_merge(s, g_r[i], g_c[k]))) continue;
        int x = g_cx[k], y = g_ry[i], x1 = least(x + g_cw[k], GRID_R), y1 = least(y + g_rh[i], GRID_B);
        uint32_t c = C_INK;
        if (st->border & BD_LEFT) box(x - (k > 0), y - 1, x + (k == 0), y1, c);
        if (st->border & BD_TOP) box(x - 1, y - (i > 0), x1, y + (i == 0), c);
        if (st->border & BD_RIGHT) box(x + g_cw[k] - 1, y - 1, x1, y1, c);
        if (st->border & BD_BOTTOM) box(x - 1, y + g_rh[i] - 1, x1, y1, c);
    }
    for (int i = 0; i < s->nmerges; i++) merged(&s->merges[i], top);
    if (fr && g_nr > fr) box(0, g_ry[fr] - 1, GRID_R, g_ry[fr], C_EDGE);
    if (fc && g_nc > fc) box(g_cx[fc] - 1, GRID_Y, g_cx[fc], GRID_B, C_EDGE);

    /* what is chosen */
    area_t a = chosen();
    int x0, y0, x1, y1, x, y, w, h;
    if (area_rect(a, &x0, &y0, &x1, &y1)) {
        int one = grid_rect(v->r, v->c, &x, &y, &w, &h);
        if (!one_chosen(a)) {                                        /* (the active cell keeps its paper) */
            if (!one) shade(x0, y0, least(x1, GRID_R), least(y1, GRID_B), C_SEL, 60);
            else {
                shade(x0, y0, least(x1, GRID_R), y, C_SEL, 60);
                shade(x0, y + h, least(x1, GRID_R), least(y1, GRID_B), C_SEL, 60);
                shade(x0, y, x, least(y + h, GRID_B), C_SEL, 60);
                shade(x + w, y, least(x1, GRID_R), least(y + h, GRID_B), C_SEL, 60);
            }
        }
        if (!g_edit) {
            frame(x0 - 1, y0 - 1, x1 + 1, y1 + 1, 2, C_SEL, g_head, top);
            if (x1 < GRID_R - 3 && y1 < GRID_B - 3) { box(x1 - 4, y1 - 4, x1 + 4, y1 + 4, C_PAGE); box(x1 - 3, y1 - 3, x1 + 3, y1 + 3, C_SEL); }
        }
    }
    if (g_drag == D_FILL && area_rect(g_fill, &x0, &y0, &x1, &y1)) dashes(x0, y0, x1, y1, C_SEL, g_head, top);
    if (g_clip_on && g_clip_area.sheet == B->active && area_rect(g_clip_area, &x0, &y0, &x1, &y1)) dashes(x0, y0, x1, y1, C_SEL, g_head, top);
    if (g_edit) {
        area_t ref[16];
        uint32_t color[16];
        int n = edit_refs(ref, color, 16);
        for (int i = 0; i < n; i++) if (area_rect(ref[i], &x0, &y0, &x1, &y1)) { shade(x0, y0, least(x1, GRID_R), least(y1, GRID_B), color[i], 34); frame(x0, y0, x1, y1, 2, color[i], g_head, top); }
    }

    charts_draw();

    /* the letters and the numbers */
    box(0, GRID_Y, W, top, C_BAR);
    box(0, top, g_head, GRID_B, C_BAR);
    for (int k = 0; k < g_nc; k++) {
        char t[12];
        int on = g_c[k] >= a.c0 && g_c[k] <= a.c1, all = on && SEL_ALL_ROWS(a);
        if (on) box(g_cx[k], GRID_Y, least(g_cx[k] + g_cw[k], GRID_R), top, all ? C_SEL : gfx_mix(C_BAR, C_SEL, 80));
        col_name(g_c[k], t);
        text_at(g_cx[k] + (g_cw[k] - text_w(t, 0, 12)) / 2, GRID_Y + (HEAD_H - text_h(12)) / 2, g_cx[k], GRID_Y, least(g_cx[k] + g_cw[k], GRID_R), top, t, 0, 0, 12, all ? 0xFFFFFF : on ? C_INK : C_DIM);
        box(g_cx[k] + g_cw[k] - 1, GRID_Y + 3, least(g_cx[k] + g_cw[k], GRID_R), top - 3, C_LINE);
    }
    for (int i = 0; i < g_nr; i++) {
        char t[12];
        int on = g_r[i] >= a.r0 && g_r[i] <= a.r1, all = on && SEL_ALL_COLS(a);
        if (on) box(0, g_ry[i], g_head, least(g_ry[i] + g_rh[i], GRID_B), all ? C_SEL : gfx_mix(C_BAR, C_SEL, 80));
        snprintf(t, sizeof(t), "%d", g_r[i] + 1);
        text_at(g_head - 8 - text_w(t, 0, 12), g_ry[i] + (g_rh[i] - text_h(12)) / 2, 0, g_ry[i], g_head, least(g_ry[i] + g_rh[i], GRID_B), t, 0, 0, 12, all ? 0xFFFFFF : on ? C_INK : C_DIM);
        box(4, g_ry[i] + g_rh[i] - 1, g_head - 4, least(g_ry[i] + g_rh[i], GRID_B), C_LINE);
    }
    box(0, top - 1, W, top, C_EDGE);
    box(g_head - 1, GRID_Y, g_head, GRID_B, C_EDGE);
    for (int i = 0; i < 9; i++) box(g_head - 6 - i, top - 6 - 8 + i, g_head - 5, top - 5 - 8 + i, C_DIM);       /* (the corner: everything) */

    int at, len, range;
    box(GRID_R, GRID_Y, W, H - TABS_H, C_BAR);
    box(0, GRID_B, W, H - TABS_H, C_BAR);
    bar_v(&at, &len, &range);
    gfx_round_rect(GRID_R + 3, at, SB - 6, len, 3, g_drag == D_VBAR ? C_SEL : C_EDGE);
    bar_h(&at, &len, &range);
    gfx_round_rect(at, GRID_B + 3, len, SB - 6, 3, g_drag == D_HBAR ? C_SEL : C_EDGE);
}

/* ── the mouse ── */
static int edge_col(int x, int y) {                                  /* the column whose right border is here, -1 */
    if (y < GRID_Y || y >= GRID_Y + HEAD_H || x < g_head) return -1;
    for (int k = g_nc - 1; k >= 0; k--) { int d = x - (g_cx[k] + g_cw[k]); if (d >= -4 && d <= 3) return k; }
    return -1;
}
static int edge_row(int x, int y) {
    if (x >= g_head || y < GRID_Y + HEAD_H) return -1;
    for (int i = g_nr - 1; i >= 0; i--) { int d = y - (g_ry[i] + g_rh[i]); if (d >= -3 && d <= 2) return i; }
    return -1;
}
int grid_cursor(int x, int y) { return y < GRID_B && x < GRID_R && (edge_col(x, y) >= 0 || edge_row(x, y) >= 0); }

void grid_fit(int c) {
    const sheet_t* s = sheet();
    int w = 0;
    for (int r = 0; r < s->rows; r++) {
        const area_t* m = sheet_merge(s, r, c);
        if (!there(r, c) || (m && m->c0 != m->c1)) continue;
        char t[1024];
        book_show(B, B->active, r, c, t, sizeof(t));
        const style_t* st = book_style_at(B, B->active, r, c);
        for (char* p = t; p && *p; ) { char* e = strchr(p, '\n'); if (e) *e++ = 0; w = most(w, text_w(p, st->flags & ST_BOLD, points(st)) + 12); p = e; }
    }
    book_set_width(B, B->active, c, w ? least(most(w, 24), 600) : 0);
    g_gen++;
}

int grid_down(int x, int y, int shift, int twice) {
    if (y < GRID_Y || y >= H - TABS_H) return 0;
    view_t* v = view();
    int r, c, k, at, len, range, top = GRID_Y + HEAD_H, in = grid_cell_at(x, y, &r, &c);
    if (in) to_first(&r, &c);
    if (x >= GRID_R) {
        if (y < top || y >= GRID_B) return 1;
        bar_v(&at, &len, &range);
        if (y < at || y >= at + len) { grid_scroll((y < at ? -1 : 1) * most(1, g_nr - 2), 0); return 1; }
        g_drag = D_VBAR; g_dy = y - at; g_gen++;
        return 1;
    }
    if (y >= GRID_B) {
        if (x < g_head) return 1;
        bar_h(&at, &len, &range);
        if (x < at || x >= at + len) { grid_scroll(0, (x < at ? -1 : 1) * most(1, g_nc - 1)); return 1; }
        g_drag = D_HBAR; g_dx = x - at; g_gen++;
        return 1;
    }
    if (in && edit_points()) {                                       /* into the formula being typed */
        g_drag = D_POINT; g_pr = r; g_pc = c;
        edit_point(r, c, r, c);
        return 1;
    }
    if (g_edit && !edit_end(1)) return 1;
    if ((k = edge_col(x, y)) >= 0) {
        if (twice) { area_t a = chosen(); book_begin(B); if (SEL_ALL_ROWS(a) && g_c[k] >= a.c0 && g_c[k] <= a.c1) for (c = a.c0; c <= a.c1 && c < sheet()->cols; c++) grid_fit(c); else grid_fit(g_c[k]); book_end(B); return 1; }
        g_drag = D_WIDTH; g_at = g_c[k]; g_from = g_cw[k]; g_dx = x;
        book_begin(B);
        return 1;
    }
    if ((k = edge_row(x, y)) >= 0) {
        g_drag = D_HEIGHT; g_at = g_r[k]; g_from = g_rh[k]; g_dy = y;
        book_begin(B);
        return 1;
    }
    if (x < g_head && y < top) { grid_choose(v->r, v->c, v->r, v->c, 0); do_it(CMD_ALL); return 1; }
    if (y < top) { if (shift) { v->r = 0; v->r2 = ROWS_MAX - 1; v->c2 = c; g_gen++; } else grid_choose(0, c, ROWS_MAX - 1, c, 0); g_drag = D_COLS; return 1; }
    if (x < g_head) { if (shift) { v->c = 0; v->c2 = COLS_MAX - 1; v->r2 = r; g_gen++; } else grid_choose(r, 0, r, COLS_MAX - 1, 0); g_drag = D_ROWS; return 1; }
    int x0, y0, x1, y1;
    area_t a = chosen();
    if (area_rect(a, &x0, &y0, &x1, &y1) && x >= x1 - 5 && x <= x1 + 5 && y >= y1 - 5 && y <= y1 + 5 && !SEL_ALL_ROWS(a) && !SEL_ALL_COLS(a)) { g_drag = D_FILL; g_fill = a; return 1; }
    if (twice && r == v->r && c == v->c) { edit_begin(2, NULL); return 1; }
    if (shift) { v->r2 = r; v->c2 = c; g_gen++; } else grid_choose(r, c, r, c, 0);
    grid_show(r, c);
    g_drag = D_CELLS;
    return 1;
}
int  grid_busy(void) { return g_drag != D_NONE; }
void grid_drag(int x, int y) {
    view_t* v = view();
    int r, c;
    if (g_drag == D_NONE) return;
    if (g_drag == D_VBAR) {
        int at, len, range, h = GRID_B - GRID_Y - HEAD_H;
        bar_v(&at, &len, &range);
        v->top = (int)((int64_t)most(0, least(y - g_dy - GRID_Y - HEAD_H, h - len)) * most(1, range - (g_nr - frozen(0))) / most(1, h - len));
        grid_scroll(0, 0);
        return;
    }
    if (g_drag == D_HBAR) {
        int at, len, range, w = GRID_R - g_head;
        bar_h(&at, &len, &range);
        v->left = (int)((int64_t)most(0, least(x - g_dx - g_head, w - len)) * most(1, range - (g_nc - frozen(1))) / most(1, w - len));
        grid_scroll(0, 0);
        return;
    }
    if (g_drag == D_WIDTH || g_drag == D_HEIGHT) {
        area_t a = chosen();
        int px = most(g_drag == D_WIDTH ? 12 : 10, g_from + (g_drag == D_WIDTH ? x - g_dx : y - g_dy)), cols = g_drag == D_WIDTH;
        /* (one of several whole columns chosen: all of them) */
        int first = g_at, last = g_at;
        if (cols && SEL_ALL_ROWS(a) && g_at >= a.c0 && g_at <= a.c1) { first = a.c0; last = least(a.c1, most(sheet()->cols, a.c0 + 60)); }
        if (!cols && SEL_ALL_COLS(a) && g_at >= a.r0 && g_at <= a.r1) { first = a.r0; last = least(a.r1, most(sheet()->rows, a.r0 + 200)); }
        for (int i = first; i <= last; i++) if (cols) book_set_width(B, B->active, i, least(px, 1000)); else book_set_height(B, B->active, i, least(px, 250));
        grid_layout();
        g_gen++;
        return;
    }
    /* outside the cells: they scroll */
    if (y >= GRID_B) grid_scroll(1 + (y - GRID_B) / 30, 0); else if (y < GRID_Y + HEAD_H && v->top > 0 && g_drag != D_COLS) grid_scroll(-1, 0);
    if (x >= GRID_R) grid_scroll(0, 1); else if (x < g_head && v->left > 0 && g_drag != D_ROWS) grid_scroll(0, -1);
    grid_cell_at(x, y, &r, &c);
    switch (g_drag) {
    case D_CELLS: if (v->r2 != r || v->c2 != c) { v->r2 = r; v->c2 = c; g_gen++; } break;
    case D_COLS:  if (v->c2 != c) { v->c2 = c; g_gen++; } break;
    case D_ROWS:  if (v->r2 != r) { v->r2 = r; g_gen++; } break;
    case D_POINT: { const area_t* m = sheet_merge(sheet(), r, c); if (m && m->r0 == g_pr && m->c0 == g_pc) { r = g_pr; c = g_pc; } edit_point(g_pr, g_pc, r, c); break; }
    case D_FILL: {
        area_t a = chosen(), to = a;
        int down = r > a.r1 ? r - a.r1 : r < a.r0 ? a.r0 - r : 0, over = c > a.c1 ? c - a.c1 : c < a.c0 ? a.c0 - c : 0;
        if (down * ROW_H >= over * COL_W) { to.r0 = least(a.r0, r); to.r1 = most(a.r1, r); } else { to.c0 = least(a.c0, c); to.c1 = most(a.c1, c); }
        if (memcmp(&to, &g_fill, sizeof(to))) { g_fill = to; g_gen++; }
        break;
    }
    }
}
void grid_up(void) {
    int was = g_drag;
    g_drag = D_NONE;
    if (was == D_WIDTH || was == D_HEIGHT) book_end(B);
    if (was == D_FILL) {
        area_t a = chosen();
        if (memcmp(&a, &g_fill, sizeof(a))) { if (book_fill(B, a, g_fill)) say(_("Merged cells are in the way"), 1); else grid_choose(g_fill.r0, g_fill.c0, g_fill.r1, g_fill.c1, 0); }
    }
    if (was != D_NONE) g_gen++;
}
int grid_menu(int x, int y) {                                        /* what is under it becomes chosen, unless it was */
    if (y < GRID_Y || y >= GRID_B || x >= GRID_R) return 0;
    if (g_edit && !edit_end(1)) return 0;
    area_t a = chosen();
    int r, c;
    grid_cell_at(x, y, &r, &c);
    if (y < GRID_Y + HEAD_H) { if (!SEL_ALL_ROWS(a) || c < a.c0 || c > a.c1) grid_choose(0, c, ROWS_MAX - 1, c, 0); }
    else if (x < g_head) { if (!SEL_ALL_COLS(a) || r < a.r0 || r > a.r1) grid_choose(r, 0, r, COLS_MAX - 1, 0); }
    else if (r < a.r0 || r > a.r1 || c < a.c0 || c > a.c1) grid_choose(r, c, r, c, 0);
    return 1;
}
