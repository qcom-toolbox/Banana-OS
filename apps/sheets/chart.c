/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Charts: what one shows of the cells, and where all of it goes */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "chart.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define POINTS_MAX 20000
#define PAD   12
#define BAR   24.0                       /* the widest a bar gets */
#define ROUND 4.0                        /* its free end's corners */
#define GAP   2.0                        /* paper between what touches */
#define T_PX  15                         /* the title's letters, and the others' */
#define L_PX  12

static const char* same(const char* s) { return s; }
const char* (*chart_word)(const char* s) = same;

static int least(int a, int b) { return a < b ? a : b; }
static int most(int a, int b) { return a > b ? a : b; }
static uint32_t mix(uint32_t a, uint32_t b, double t) {              /* t 0: a .. 1: b */
    uint32_t o = 0;
    for (int s = 0; s < 24; s += 8) o |= (uint32_t)((a >> s & 255) * (1 - t) + (b >> s & 255) * t + 0.5) << s;
    return o;
}
static int light(uint32_t c) { return (int)(((c >> 16 & 255) * 77 + (c >> 8 & 255) * 151 + (c & 255) * 28) >> 8); }

/* eight that stay apart for everybody, in this order; each again darker, then
 * lighter, where there are more series */
uint32_t chart_hue(int i, int dark) {
    static const uint32_t LIGHT[8] = { 0x257DE0, 0xF47230, 0x00B894, 0xF2A600, 0xEE7FAC, 0x008A17, 0x6A4CE2, 0xEC4647 };
    static const uint32_t DARK[8]  = { 0x338CED, 0xE76624, 0x00A888, 0xD28E05, 0xE24D8B, 0x0AAC23, 0x9887EF, 0xEB6263 };
    uint32_t c = (dark ? DARK : LIGHT)[i & 7];
    int turn = i / 8 % 3;
    return turn == 1 ? mix(c, 0, 0.38) : turn == 2 ? mix(c, 0xFFFFFF, 0.5) : c;
}

/* ── of the cells ── */

static int bounds(const book_t* b, const area_t* a, int* rows, int* cols) {            /* how many there are, as far as the sheet has something */
    if (a->sheet < 0 || a->sheet >= b->nsheets) return 0;
    const sheet_t* s = b->sheet[a->sheet];
    *rows = least(a->r1, s->rows - 1) - a->r0 + 1;
    *cols = least(a->c1, s->cols - 1) - a->c0 + 1;
    if (*rows < 1 || *cols < 1) return 0;
    long long n = (long long)*rows * *cols;
    return n > POINTS_MAX ? POINTS_MAX : (int)n;
}
static int number(book_t* b, int s, int r, int c, double* v) {
    if (!sheet_at(b->sheet[s], r, c)) return 0;
    book_calc(b, s, r, c);
    const cell_t* e = sheet_at(b->sheet[s], r, c);
    if (!e || e->type != V_NUM || !(fabs(e->num) < 1e290)) return 0;
    *v = e->num;
    return 1;
}
static void nth(const area_t* a, int cols, int i, int* r, int* c) { *r = a->r0 + i / cols; *c = a->c0 + i % cols; }
/* what the cells r0..r1, c0..c1 say, one after the other */
static void said(book_t* b, int s, int r0, int c0, int r1, int c1, char* t, size_t cap) {
    size_t n = 0;
    *t = 0;
    for (int r = r0; r <= r1; r++) for (int c = c0; c <= c1 && n + 2 < cap; c++) {
        char u[200];
        if (!sheet_at(b->sheet[s], r, c)) continue;
        book_show(b, s, r, c, u, sizeof(u));
        for (char* p = u; *p; p++) if (*p == '\n' || *p == '\t') *p = ' ';
        if (!*u) continue;
        n += (size_t)snprintf(t + n, cap - n, "%s%s", n ? " " : "", u);
        if (n >= cap) n = cap - 1;
    }
    while (n && ((unsigned char)t[n - 1] & 0xC0) == 0x80 && n == cap - 1) t[--n] = 0;                                /* (not half a letter) */
    if (n == cap - 1 && ((unsigned char)t[n - 1] & 0x80)) t[--n] = 0;
}

/* ── a table ── */

/* may these n cells be the names of what is beside or under them: texts,
 * dates, years one after the other */
static int labels(book_t* b, int s, int r, int c, int dr, int dc, int n) {
    double v, was = 0;
    int any = 0, years = 0;
    for (int i = 0; i < n && i < 2000; i++, r += dr, c += dc) {
        if (number(b, s, r, c, &v)) {
            any = 1;
            if (fmt_is_date(book_style_at(b, s, r, c)->fmt)) continue;
            if (v != floor(v) || v < 1900 || v > 2100 || (years && v != was + 1)) return 0;
            was = v;
            years = 1;
            continue;
        }
        const cell_t* e = sheet_at(b->sheet[s], r, c);
        if (e && e->type == V_STR && *e->str) any = 1;
    }
    return any;
}
static int some(book_t* b, const area_t* a) {
    double v;
    for (int r = a->r0; r <= a->r1; r++) for (int c = a->c0; c <= a->c1; c++) if (number(b, a->sheet, r, c, &v)) return 1;
    return 0;
}
int chart_of(book_t* b, area_t a, int kind, int across, chart_t* o) {
    int s = a.sheet, head = 0, side = 0;
    memset(o, 0, sizeof(*o));
    o->kind = (uint8_t)kind;
    o->lo = o->hi = NAN;
    o->w = 480; o->h = 300;
    if (s < 0 || s >= b->nsheets) return -1;
    a.r1 = least(a.r1, b->sheet[s]->rows - 1);
    a.c1 = least(a.c1, b->sheet[s]->cols - 1);
    int nr = a.r1 - a.r0 + 1, nc = a.c1 - a.c0 + 1;
    if (nr < 1 || nc < 1) return -1;
    if (nr > 1) head = nc > 1 ? labels(b, s, a.r0, a.c0 + 1, 0, 1, nc - 1) : labels(b, s, a.r0, a.c0, 0, 1, 1) && !number(b, s, a.r0, a.c0, &(double){ 0 });
    if (nc > 1) side = kind == CH_POINTS ? across != 1 && nr - head >= nc - 1 : labels(b, s, a.r0 + head, a.c0, 1, 0, nr - head);
    int rows = across == 1 || (across < 0 && nc - side > nr - head);
    if (kind == CH_POINTS && rows && nr > 1 && !head) head = 1;      /* (its first row: how far across) */
    for (int i = 0; i < (rows ? nr - head : nc - side) && o->n < SERIES_MAX; i++) {
        series_t q = { .color = NO_COLOR, .kind = (uint8_t)kind };
        q.name.sheet = q.cats.sheet = -1;
        q.vals = rows ? (area_t){ s, a.r0 + head + i, a.c0 + side, a.r0 + head + i, a.c1 } : (area_t){ s, a.r0 + head, a.c0 + side + i, a.r1, a.c0 + side + i };
        if (!some(b, &q.vals)) continue;
        if (rows ? side : head) q.name = rows ? (area_t){ s, a.r0 + head + i, a.c0, a.r0 + head + i, a.c0 } : (area_t){ s, a.r0, a.c0 + side + i, a.r0, a.c0 + side + i };
        if (rows ? head : side) q.cats = rows ? (area_t){ s, a.r0, a.c0 + side, a.r0, a.c1 } : (area_t){ s, a.r0 + head, a.c0, a.r1, a.c0 };
        o->s[o->n++] = q;
    }
    if (!o->n) return -1;
    o->legend = kind == CH_PIE ? LEG_RIGHT : o->n > 1 ? LEG_BOTTOM : LEG_NONE;
    if (o->n == 1 || kind == CH_PIE) { const area_t* t = &o->s[0].name; if (t->sheet >= 0) said(b, s, t->r0, t->c0, t->r1, t->c1, o->title, sizeof(o->title)); }
    return 0;
}
static void with(area_t* all, const area_t* a, int* bad) {
    if (a->sheet < 0) return;
    if (all->sheet < 0) { *all = *a; return; }
    if (all->sheet != a->sheet) { *bad = 1; return; }
    all->r0 = least(all->r0, a->r0); all->c0 = least(all->c0, a->c0);
    all->r1 = most(all->r1, a->r1); all->c1 = most(all->c1, a->c1);
}
int chart_cells(const chart_t* c, area_t* all) {
    int bad = 0;
    all->sheet = -1;
    for (int i = 0; i < c->n; i++) { with(all, &c->s[i].name, &bad); with(all, &c->s[i].cats, &bad); with(all, &c->s[i].vals, &bad); }
    return all->sheet < 0 || bad ? -1 : 0;
}
int chart_across(const chart_t* c) { return c->n && c->s[0].vals.r0 == c->s[0].vals.r1 && c->s[0].vals.c0 != c->s[0].vals.c1; }

/* ── on paper ── */

typedef struct {
    book_t* b; const chart_t* c; pen_t* p; hit_t* hit;               /* hit: nothing is drawn */
    int     w, h, ns, np;
    double  *v, *x;                      /* ns x np numbers, NAN where there is none; x: of points, how far across */
    double  lo, hi, step;                /* the numbers' axis */
    char    fmt[48];
    double  x0, y0, x1, y1, left;        /* the plot; where what is beside it begins */
    int     flat;                        /* bars lie: the numbers go to the right */
    int     brief;                       /* the axis's numbers as 5E+11: there is no room for them */
} draw_t;

static double num(const draw_t* d, int s, int i) { return d->v[(size_t)s * (size_t)d->np + (size_t)i]; }
static void box(draw_t* d, double x0, double y0, double x1, double y1, uint32_t c) {
    double q[8] = { x0, y0, x1, y0, x1, y1, x0, y1 };
    if (!d->hit && x1 > x0 && y1 > y0) d->p->shape(d->p, q, 4, c);
}
static int wide(const draw_t* d, const char* s, int bold, int px) { return d->p->width(bold, px, s, (int)strlen(s)); }
/* s, cut with ... where there is less room */
static int fit(const draw_t* d, const char* s, int bold, int px, double room, char* t, size_t cap) {
    snprintf(t, cap, "%s", s);
    int w = wide(d, t, bold, px);
    for (size_t n = strlen(t); w > room && n; w = wide(d, t, bold, px)) {
        do n--; while (n && ((unsigned char)t[n] & 0xC0) == 0x80);
        if (n + 4 > cap) n = cap - 4;
        while (n && ((unsigned char)t[n] & 0xC0) == 0x80) n--;
        strcpy(t + n, n ? "\xE2\x80\xA6" : "");
    }
    return w;
}
static void text(draw_t* d, double x, double foot, const char* s, int bold, int px, uint32_t c) { if (!d->hit && *s) d->p->text(d->p, x, foot, s, bold, px, c); }

static uint32_t hue(const draw_t* d, int i) {
    uint32_t c = i < d->ns && d->c->kind != CH_PIE ? d->c->s[i].color : NO_COLOR;
    if (c == NO_COLOR) return chart_hue(i, d->p->dark);
    int k = light(c) - light(d->p->paper);
    return k > -36 && k < 36 ? mix(c, d->p->ink, 0.45) : c;          /* (made for another paper) */
}
static void series_name(const draw_t* d, int i, char* t, size_t cap) {
    const series_t* s = &d->c->s[i];
    int rows, cols;
    *t = 0;
    if (bounds(d->b, &s->name, &rows, &cols)) said(d->b, s->name.sheet, s->name.r0, s->name.c0, s->name.r0 + least(rows, 8) - 1, s->name.c0 + least(cols, 8) - 1, t, cap);
    if (!*t) snprintf(t, cap, "%s", s->text);
    if (!*t) snprintf(t, cap, "%s %d", chart_word("Series"), i + 1);
}
static const area_t* cats(const draw_t* d, int* n, int* rows, int* cols) {
    for (int i = 0; i < d->c->n; i++) if ((*n = bounds(d->b, &d->c->s[i].cats, rows, cols))) return &d->c->s[i].cats;
    return NULL;
}
static void cat_name(const draw_t* d, int i, char* t, size_t cap) {
    int n, rows, cols, r, c;
    const area_t* a = cats(d, &n, &rows, &cols);
    *t = 0;
    if (!a) { snprintf(t, cap, "%d", i + 1); return; }
    if (rows > 1 && cols > 1) {                                      /* (names of names: each with all of its own) */
        int down = !chart_across(d->c);
        if (i < (down ? rows : cols)) { if (down) said(d->b, a->sheet, a->r0 + i, a->c0, a->r0 + i, a->c0 + least(cols, 8) - 1, t, cap); else said(d->b, a->sheet, a->r0, a->c0 + i, a->r0 + least(rows, 8) - 1, a->c0 + i, t, cap); }
        return;
    }
    if (i >= n) return;
    nth(a, cols, i, &r, &c);
    said(d->b, a->sheet, r, c, r, c, t, cap);
}
static void value_text(const draw_t* d, int s, int i, char* t, size_t cap) {          /* as its cell has it */
    const area_t* a = &d->c->s[s].vals;
    int rows, cols, r, c, n = bounds(d->b, a, &rows, &cols);
    *t = 0;
    if (i >= n) return;
    nth(a, cols, i, &r, &c);
    said(d->b, a->sheet, r, c, r, c, t, cap);
}

static int gather(draw_t* d) {                                       /* -1: there is no number */
    const chart_t* c = d->c;
    int rows, cols, r, k, any = 0, n;
    double v;
    d->ns = c->n;
    for (int s = 0; s < c->n; s++) d->np = most(d->np, bounds(d->b, &c->s[s].vals, &rows, &cols));
    if (!d->np) return -1;
    if (c->kind != CH_PIE && c->kind != CH_POINTS && cats(d, &n, &rows, &cols) && (rows == 1 || cols == 1)) d->np = most(d->np, n);     /* (numbers still to come have their place) */
    d->v = malloc((size_t)d->ns * (size_t)d->np * 2 * sizeof(double));
    if (!d->v) return -1;
    d->x = d->v + (size_t)d->ns * (size_t)d->np;
    for (int s = 0; s < d->ns; s++) {
        const area_t *a = &c->s[s].vals, *x = &c->s[s].cats;
        int have = bounds(d->b, a, &rows, &cols), xr = 0, xc = 0, xs = c->kind == CH_POINTS ? bounds(d->b, x, &xr, &xc) : 0, numbers = 0;
        for (int i = 0; i < xs && !numbers; i++) { nth(x, xc, i, &r, &k); numbers = number(d->b, x->sheet, r, k, &v); }
        for (int i = 0; i < d->np; i++) {
            size_t at = (size_t)s * (size_t)d->np + (size_t)i;
            d->v[at] = NAN;
            d->x[at] = i + 1;
            if (i < have) {
                nth(a, cols, i, &r, &k);
                if (number(d->b, a->sheet, r, k, &v)) {
                    if (!any++) snprintf(d->fmt, sizeof(d->fmt), "%s", book_style_at(d->b, a->sheet, r, k)->fmt);
                    d->v[at] = v;
                }
            }
            if (numbers) { d->x[at] = NAN; if (i < xs) { nth(x, xc, i, &r, &k); if (number(d->b, x->sheet, r, k, &v)) d->x[at] = v; } }
        }
    }
    return any ? 0 : -1;
}

/* the axis: from and to round numbers, as far apart as there is room for */
static void scale(draw_t* d, double lo, double hi, int ticks, double from, double to) {
    if (!(lo <= hi)) { lo = 0; hi = 1; }
    if (from >= to) from = to = NAN;
    if (isfinite(from)) lo = from;
    if (isfinite(to)) hi = to;
    if (lo >= hi) { if (isfinite(from)) hi = lo + fmax(1, fabs(lo)); else if (isfinite(to)) lo = hi - fmax(1, fabs(hi)); else if (lo > 0) lo = 0; else if (hi < 0) hi = 0; else hi = 1; }
    double raw = (hi - lo) / most(1, ticks), ten = pow(10, floor(log10(raw))), f = raw / ten;
    d->step = (f <= 1.0001 ? 1 : f <= 2.0001 ? 2 : f <= 2.5001 ? 2.5 : f <= 5.0001 ? 5 : 10) * ten;
    d->lo = isfinite(from) ? from : floor(lo / d->step + 1e-9) * d->step;
    d->hi = isfinite(to) ? to : ceil(hi / d->step - 1e-9) * d->step;
    if (!(d->step > 0) || !isfinite(d->step)) d->step = d->hi - d->lo;
}
static int tick(const draw_t* d, int i, double* v) {                 /* the i-th: 0 there are no more */
    *v = (ceil(d->lo / d->step - 1e-9) + i) * d->step;
    if (fabs(*v) < d->step * 1e-9) *v = 0;
    return i < 60 && *v <= d->hi + d->step * 1e-6;
}
static char b_decimal(const draw_t* d) { return d->b->decimal == ',' ? ',' : '.'; }
static void tick_text(const draw_t* d, double v, const char* fmt, char* t, size_t cap) {
    char u[40];
    snprintf(u, sizeof(u), "%.12g", v);                              /* (0.3, not 0.30000000000000004) */
    v = strtod(u, NULL);
    double far = fmax(fabs(d->lo), fabs(d->hi));
    if (d->brief) {
        int part = strchr(fmt, '%') != NULL;
        snprintf(u, sizeof(u), "%.2E", part ? v * 100 : v);
        char *e = strchr(u, 'E'), *z = e;
        while (z > u && (z[-1] == '0' || z[-1] == '.')) if (*--z == '.') break;
        int ten = atoi(e + 1);
        for (char* p = u; p < z; p++) if (*p == '.') *p = b_decimal(d);
        if (v == 0) snprintf(t, cap, "0%s", part ? "%" : ""); else snprintf(t, cap, "%.*sE%+d%s", (int)(z - u), u, ten, part ? "%" : "");
        return;
    }
    if (*fmt && strcmp(fmt, "@")) { uint32_t c; num_format(fmt, v, d->b->decimal, t, cap, &c); }
    else if (far >= 10000 && far < 1e15 && d->step >= 1) { uint32_t c; num_format("#,##0", v, d->b->decimal, t, cap, &c); }
    else num_general(v, d->b->decimal, t, cap);
}
/* how wide the axis's numbers are; with more than `room` they get short */
static int tick_room(draw_t* d, const char* fmt, double room) {
    char t[200];
    double v;
    int widest = 0;
    for (d->brief = 0; ; d->brief = 1) {
        widest = 0;
        for (int k = 0; tick(d, k, &v); k++) { tick_text(d, v, fmt, t, sizeof(t)); widest = most(widest, wide(d, t, 0, L_PX)); }
        if (widest <= room || d->brief) return least(widest, (int)room);
    }
}
static double at(const draw_t* d, double v) {                        /* where a number is: down, or to the right */
    double t = (v - d->lo) / (d->hi - d->lo);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return d->flat ? d->x0 + t * (d->x1 - d->x0) : d->y1 - t * (d->y1 - d->y0);
}

/* ── what is around the plot ── */

static int heading(draw_t* d, int y) {                               /* the title, on two lines at most: where the rest begins */
    const char* s = d->c->title;
    char t[200];
    for (int i = 0; i < 2 && *s; i++) {
        int n = (int)strlen(s), cut = n;
        if (!i && wide(d, s, 1, T_PX) > d->w - 2 * PAD) {
            cut = 0;
            for (int k = 1; k < n; k++) if (s[k] == ' ' && d->p->width(1, T_PX, s, k) <= d->w - 2 * PAD) cut = k;
            if (!cut) cut = n;
        }
        char one[200];
        snprintf(one, sizeof(one), "%.*s", cut, s);
        fit(d, one, 1, T_PX, d->w - 2 * PAD, t, sizeof(t));
        text(d, PAD, y + 13, t, 1, T_PX, d->p->ink);
        y += 19;
        s += cut;
        while (*s == ' ') s++;
    }
    return y + (*d->c->title ? 6 : 0);
}
static void key(draw_t* d, int i, double x, double y) {              /* a series' colour beside its name */
    double q[4] = { x, y + 5, x + 12, y + 5 };
    int k = d->c->kind == CH_PIE ? CH_PIE : d->c->s[i].kind;
    if (k == CH_LINE) { if (!d->hit) d->p->line(d->p, q, 2, 2, hue(d, i)); }
    else box(d, x, y, x + 10, y + 10, hue(d, i));
}
static void entry(const draw_t* d, int i, char* t, size_t cap) { if (d->c->kind == CH_PIE) cat_name(d, i, t, cap); else series_name(d, i, t, cap); }
/* beside x0..x1, y0..y1, which get smaller */
static void legend(draw_t* d, double* x0, double* y0, double* x1, double* y1) {
    int n = d->c->kind == CH_PIE ? d->np : d->ns, where = d->c->legend;
    char t[160], u[160];
    if (!where || n < 1) return;
    if (where == LEG_RIGHT || where == LEG_LEFT) {
        int most_w = 0, show = least(n, (int)((*y1 - *y0) / 18)), room = (int)((*x1 - *x0) * 0.4) - 18;
        if (show < 1 || room < 20) return;
        for (int i = 0; i < show; i++) { entry(d, i, t, sizeof(t)); if (i == show - 1 && show < n) snprintf(t, sizeof(t), "\xE2\x80\xA6 (%d)", n - show + 1); most_w = most(most_w, fit(d, t, 0, L_PX, room, u, sizeof(u))); }
        double x = where == LEG_RIGHT ? *x1 - most_w - 18 : *x0, y = *y0 + (*y1 - *y0 - show * 18) / 2;
        for (int i = 0; i < show; i++, y += 18) {
            entry(d, i, t, sizeof(t));
            if (i == show - 1 && show < n) snprintf(t, sizeof(t), "\xE2\x80\xA6 (%d)", n - show + 1); else key(d, i, x, y + 4);
            fit(d, t, 0, L_PX, room, u, sizeof(u));
            text(d, x + 18, y + 13, u, 0, L_PX, d->p->ink);
        }
        if (where == LEG_RIGHT) *x1 -= most_w + 34; else *x0 += most_w + 34;
        return;
    }
    int lines = 1, lines_max = most(1, (int)((*y1 - *y0) / 3 / 18)), shown = 0;
    double x = *x0, room = *x1 - *x0;
    for (; shown < n; shown++) {
        entry(d, shown, t, sizeof(t));
        int w = fit(d, t, 0, L_PX, room - 18, u, sizeof(u)) + 34;
        if (x > *x0 && x + w - 16 > *x1) { if (lines == lines_max) break; lines++; x = *x0; }
        x += w;
    }
    double y = where == LEG_TOP ? *y0 : *y1 - lines * 18;
    if (where == LEG_TOP) *y0 += lines * 18 + 8; else *y1 -= lines * 18 + 8;
    x = *x0;
    for (int i = 0; i < shown; i++) {
        entry(d, i, t, sizeof(t));
        int w = fit(d, t, 0, L_PX, room - 18, u, sizeof(u)) + 34;
        if (x > *x0 && x + w - 16 > *x1) { y += 18; x = *x0; }
        key(d, i, x, y + 4);
        text(d, x + 18, y + 13, u, 0, L_PX, d->p->ink);
        x += w;
    }
}

/* ── columns, bars, lines, areas ── */

static void put(const draw_t* d, double* q, int* n, double a, double v) { q[*n * 2] = d->flat ? v : a; q[*n * 2 + 1] = d->flat ? a : v; ++*n; }
/* a bar over a0..a1, from `from` to `to`, where its corners are round if it is the last */
static void bar(draw_t* d, double a0, double a1, double from, double to, int last, uint32_t c) {
    double q[40], r = fmin(ROUND, fmin((a1 - a0) / 2, fabs(to - from))), way = to < from ? -1 : 1;
    int n = 0;
    if (d->hit || a1 <= a0 || from == to) return;
    if (!last || r < 1) r = 0;
    put(d, q, &n, a0, from);
    for (int i = 0; i <= 6 && r > 0; i++) { double t = i * M_PI / 12; put(d, q, &n, a0 + r - r * cos(t), to - way * (r - r * sin(t))); }
    if (r <= 0) put(d, q, &n, a0, to), put(d, q, &n, a1, to);
    for (int i = 0; i <= 6 && r > 0; i++) { double t = i * M_PI / 12; put(d, q, &n, a1 - r + r * sin(t), to - way * (r - r * cos(t))); }
    put(d, q, &n, a1, from);
    d->p->shape(d->p, q, n, c);
}
static void dot(draw_t* d, double x, double y, double r, uint32_t c) {
    double q[48];
    for (int i = 0; i < 24; i++) { q[i * 2] = x + r * cos(i * M_PI / 12); q[i * 2 + 1] = y + r * sin(i * M_PI / 12); }
    if (!d->hit) d->p->shape(d->p, q, 24, c);
}
static void marker(draw_t* d, double x, double y, uint32_t c) { dot(d, x, y, 6, d->p->paper); dot(d, x, y, 4, c); }

/* many points in one pixel: the first, the lowest, the highest and the last of them do */
static int thinned(double* q, int n, int flat) {
    int o = 0;
    for (int i = 0; i < n; ) {
        int z = i, lo = i, hi = i;
        double a = floor(q[i * 2 + flat]);
        for (; z < n && floor(q[z * 2 + flat]) == a; z++) { if (q[z * 2 + !flat] < q[lo * 2 + !flat]) lo = z; if (q[z * 2 + !flat] > q[hi * 2 + !flat]) hi = z; }
        int take[4] = { i, least(lo, hi), most(lo, hi), z - 1 };
        double t[8];
        int m = 0;
        for (int k = 0; k < 4; k++) if (!k || take[k] != take[k - 1]) { t[m * 2] = q[take[k] * 2]; t[m * 2 + 1] = q[take[k] * 2 + 1]; m++; }
        memcpy(q + o * 2, t, (size_t)m * 2 * sizeof(double));
        o += m;
        i = z;
    }
    return o;
}

static void category_axis(draw_t* d, double band, int ends, int two) {        /* the names under (beside) the plot */
    char t[200], u[200];
    if (d->flat) {
        int every = most(1, (int)ceil(15 / band));
        for (int i = 0; i < d->np; i += every) {
            double y = d->c->upward ? d->y1 - (i + 0.5) * band : d->y0 + (i + 0.5) * band;
            cat_name(d, i, t, sizeof(t));
            int w = fit(d, t, 0, L_PX, d->x0 - d->left - 8, u, sizeof(u));
            text(d, d->x0 - 8 - w, y + 4, u, 0, L_PX, d->p->dim);
        }
        return;
    }
    /* on one line if they fit; else on two, when there are few; else some of them */
    int widest = 0, look = most(1, d->np / 400);
    for (int i = 0; i < d->np; i += look) { cat_name(d, i, t, sizeof(t)); widest = most(widest, wide(d, t, 0, L_PX)); }
    int every = two ? 1 : most(1, (int)ceil((least(widest, 110) + 10) / band));
    double end = -1e9;
    for (int i = 0; i < d->np; i += every) {
        double x = ends ? d->x0 + (d->np > 1 ? i * band : (d->x1 - d->x0) / 2) : d->x0 + (i + 0.5) * band, room = every * band - 6;
        if (ends) room = fmin(room, d->x1 + 16 - d->left); else room = fmin(room, 2 * fmin(x - d->left + 6, d->x1 + 10 - x));               /* (what is beside the plot stays free) */
        cat_name(d, i, t, sizeof(t));
        char* rest = NULL;
        if (two && wide(d, t, 0, L_PX) > room) { for (char* p = t; *p; p++) if (*p == ' ' && d->p->width(0, L_PX, t, (int)(p - t)) <= room) rest = p; if (rest) *rest++ = 0; }
        for (int line = 0; line < 2; line++) {
            const char* s = line ? rest : t;
            if (!s) break;
            int w = fit(d, s, 0, L_PX, room, u, sizeof(u));
            double left = x - w / 2.0;
            if (ends) { left = fmin(fmax(left, d->left - 6), d->x1 + 10 - w); if (left < end + 6) break; end = left + w; }
            text(d, left, d->y1 + 17 + line * 14, u, 0, L_PX, d->p->dim);
        }
    }
}
static int two_lines(const draw_t* d, double band) {
    char t[200];
    if (band < 44 || d->np > 100) return 0;
    for (int i = 0; i < d->np; i++) { cat_name(d, i, t, sizeof(t)); if (wide(d, t, 0, L_PX) > band - 6 && strchr(t, ' ')) return 1; }
    return 0;
}

/* the sum of the series before s that it lies on, and with it: of point i */
static void stacked(const draw_t* d, int s, int i, double* from, double* to) {
    double v = num(d, s, i), base = 0, all = 0;
    int k = d->c->s[s].kind, bars = k == CH_COLUMN || k == CH_BAR;
    for (int j = 0; j < d->ns; j++) {
        double w = num(d, j, i);
        if (d->c->s[j].kind != k || isnan(w)) continue;
        all += fabs(w);
        if (j < s && (!bars || (w < 0) == (v < 0))) base += w;
    }
    if (d->c->stacked == 2) { base = all ? base / all : 0; v = all ? v / all : 0; }
    *from = base;
    *to = base + v;
}
static void span(const draw_t* d, int s, int i, double* from, double* to) {
    if (d->c->stacked) stacked(d, s, i, from, to); else { *from = 0; *to = num(d, s, i); }
}

static void plot(draw_t* d) {
    const chart_t* c = d->c;
    int bars = 0, lines = 0, areas = 0, labelled = 0, twice;
    double lo = INFINITY, hi = -INFINITY, a, z, v;
    char t[200];
    for (int s = 0; s < d->ns; s++) { int k = c->s[s].kind; bars += k == CH_COLUMN || k == CH_BAR; lines += k == CH_LINE; areas += k == CH_AREA; }
    for (int s = 0; s < d->ns; s++) for (int i = 0; i < d->np; i++) {
        if (isnan(num(d, s, i))) continue;
        span(d, s, i, &a, &z);
        if (c->stacked) { lo = fmin(lo, a); hi = fmax(hi, a); }
        lo = fmin(lo, z); hi = fmax(hi, z);
    }
    if (bars || areas || (lo > 0 && lo < hi * 5 / 6)) { lo = fmin(lo, 0); hi = fmax(hi, 0); }
    const char* fmt = c->stacked == 2 ? "0%" : d->fmt;
    /* the numbers' names say how wide they are, and that how many there is room for */
    double x0 = d->left = d->x0, y0 = d->y0, x1 = d->x1, y1 = d->y1;
    const char *over = d->flat ? c->cat_title : c->num_title, *under = d->flat ? c->num_title : c->cat_title;
    if (y1 - y0 < 70) over = under = "";
    if (*over) { char u[120]; fit(d, over, 0, L_PX, x1 - x0, u, sizeof(u)); text(d, x0, y0 + 11, u, 0, L_PX, d->p->dim); y0 += 20; }
    if (*under) y1 -= 18;
    if (d->flat) {
        int names = 0;
        for (int i = 0; i < d->np; i += most(1, d->np / 400)) { cat_name(d, i, t, sizeof(t)); names = most(names, wide(d, t, 0, L_PX)); }
        d->x0 = x0 + least(names, (int)((x1 - x0) * 0.35)) + 8;
        d->y0 = y0; d->y1 = y1 - 20; d->x1 = x1 - 14;
        scale(d, lo, hi, most(2, (int)((d->x1 - d->x0) / 70)), c->lo, c->hi);
        for (int n = (int)((d->x1 - d->x0) / 70); n > 1; n--) {      /* (long numbers: fewer) */
            int k = 0, widest = tick_room(d, fmt, (d->x1 - d->x0) / 2);
            while (tick(d, k, &v)) k++;
            if (k < 2 || (widest + 12) * (k - 1) <= d->x1 - d->x0) break;
            scale(d, lo, hi, n - 1, c->lo, c->hi);
        }
    } else {
        d->y0 = y0 + 6; d->y1 = y1 - 22;
        scale(d, lo, hi, most(2, (int)((d->y1 - d->y0) / 42)), c->lo, c->hi);
        d->x0 = x0 + tick_room(d, fmt, (x1 - x0) * 0.28) + 8;
        d->x1 = x1;
    }
    int ends = areas == d->ns;                                       /* (areas alone go from one side to the other) */
    double len = d->flat ? d->y1 - d->y0 : d->x1 - d->x0, band = len / (ends ? most(1, d->np - 1) : d->np);
    if (len < 8 || (d->flat ? d->x1 - d->x0 : d->y1 - d->y0) < 8) return;
    twice = !d->flat && !ends && two_lines(d, band);
    if (twice) d->y1 -= 14;
    if (*under) { char u[120]; int w = fit(d, under, 0, L_PX, d->x1 - d->x0, u, sizeof(u)); text(d, (d->x0 + d->x1 - w) / 2, y1 + 14, u, 0, L_PX, d->p->dim); }

    /* few bars of one series: each says its number */
    double group = c->stacked ? 1 : bars, gap = GAP, thick = group ? fmin(BAR, (band * 0.76 - gap * (group - 1)) / group) : 0;
    if (thick < 4 && group) { gap = 0; thick = fmin(BAR, band * 0.86 / group); }
    if (d->ns == 1 && bars == 1 && d->np <= 12 && !c->stacked) {
        labelled = 1;
        for (int i = 0; i < d->np; i++) { value_text(d, 0, i, t, sizeof(t)); if (wide(d, t, 0, L_PX) > (d->flat ? 60 : band - 4)) labelled = 0; }
        if (labelled && d->flat && hi > 0) d->x1 -= 40;
        if (labelled && !d->flat && at(d, hi) - d->y0 < 16) d->y0 += 12;
    }

    for (int s = 0; s < d->ns; s++) {                                /* areas under the lines of the paper */
        if (c->s[s].kind != CH_AREA || d->hit || d->np < 2) continue;
        double* q = malloc((size_t)d->np * 4 * sizeof(double));
        if (!q) return;
        int n = 0;
        for (int i = 0; i < d->np; i++) { double x = ends ? d->x0 + i * band : d->x0 + (i + 0.5) * band; span(d, s, i, &a, &z); q[n * 2] = x; q[n++ * 2 + 1] = at(d, isnan(z) ? a : z); }
        for (int i = d->np; i-- > 0; ) { double x = ends ? d->x0 + i * band : d->x0 + (i + 0.5) * band; span(d, s, i, &a, &z); q[n * 2] = x; q[n++ * 2 + 1] = at(d, a); }
        d->p->shape(d->p, q, n, mix(d->p->paper, hue(d, s), c->stacked ? 0.38 : 0.14));
        free(q);
    }
    double said_to = d->flat ? -1e9 : 1e9;
    for (int k = 0; tick(d, k, &v); k++) {
        double e = floor(at(d, v));
        char u[200];
        tick_text(d, v, fmt, t, sizeof(t));
        int w = fit(d, t, 0, L_PX, d->flat ? (d->x1 - d->x0) / 2 : d->x0 - x0 - 8, u, sizeof(u));
        uint32_t ink = v == 0 ? mix(d->p->grid, d->p->dim, 0.6) : d->p->grid;
        if (d->flat) { double left = fmin(fmax(e - w / 2.0, 4), d->w - 4 - w); box(d, e, d->y0, e + 1, d->y1, ink); if (left < said_to + 8) continue; said_to = left + w; text(d, left, d->y1 + 16, u, 0, L_PX, d->p->dim); }
        else { box(d, d->x0, e, d->x1, e + 1, ink); if (e > said_to - 13) continue; said_to = e; text(d, d->x0 - 8 - w, e + 5, u, 0, L_PX, d->p->dim); }
    }
    category_axis(d, band, ends, twice);

    double zero = at(d, 0);
    for (int i = 0; i < d->np && bars; i++) {
        double mid = d->flat ? c->upward ? d->y1 - (i + 0.5) * band : d->y0 + (i + 0.5) * band : d->x0 + (i + 0.5) * band, left = mid - (thick * group + gap * (group - 1)) / 2;
        int k = 0;
        for (int s = 0; s < d->ns; s++) {
            if (c->s[s].kind != CH_COLUMN && c->s[s].kind != CH_BAR) continue;
            double b0 = c->stacked ? left : left + k++ * (thick + gap);
            if (isnan(num(d, s, i)) || num(d, s, i) == 0) continue;
            span(d, s, i, &a, &z);
            double from = at(d, a), to = at(d, z), way = to < from ? -1 : 1;
            int last = 1;
            if (c->stacked) {
                for (int j = s + 1; j < d->ns; j++) if ((c->s[j].kind == CH_COLUMN || c->s[j].kind == CH_BAR) && num(d, j, i) * num(d, s, i) > 0) last = 0;
                if (a != 0 && fabs(to - from) > 2 * GAP) from += way * GAP;
            }
            bar(d, b0, b0 + thick, from, to, last, hue(d, s));
            if (!labelled) continue;
            value_text(d, s, i, t, sizeof(t));
            int w = wide(d, t, 0, L_PX);
            if (d->flat) text(d, way > 0 ? to + 5 : to - 5 - w < d->x0 ? zero + 5 : to - 5 - w, mid + 4, t, 0, L_PX, d->p->ink);
            else text(d, mid - w / 2.0, way < 0 ? to - 5 : fmin(to + 13, d->y1 - 2), t, 0, L_PX, d->p->ink);
        }
    }
    for (int s = 0; s < d->ns && !d->hit; s++) {
        if (c->s[s].kind != CH_LINE && c->s[s].kind != CH_AREA) continue;
        double *q = malloc((size_t)d->np * 2 * sizeof(double)), ex = 0, ey = 0;
        if (!q) return;
        for (int i = 0; i < d->np; ) {
            int n = 0;
            for (; i < d->np && !isnan(num(d, s, i)); i++, n++) {
                span(d, s, i, &a, &z);
                q[n * 2] = ends ? d->x0 + i * band : d->x0 + (i + 0.5) * band;
                q[n * 2 + 1] = at(d, z);
            }
            if (n) { ex = q[n * 2 - 2]; ey = q[n * 2 - 1]; }
            if (n == 1) marker(d, ex, ey, hue(d, s));
            else if (n) d->p->line(d->p, q, band < 0.5 ? thinned(q, n, 0) : n, 2, hue(d, s));
            while (i < d->np && isnan(num(d, s, i))) i++;
        }
        if (c->s[s].kind == CH_LINE && d->np > 1 && ex > 0) marker(d, ex, ey, hue(d, s));
        free(q);
    }
    if (d->hit) {
        double m = d->flat ? d->hit->y : d->hit->x, from = d->flat ? d->y0 : d->x0, other = d->flat ? d->hit->x : d->hit->y;
        if (m < from - 4 || m > from + len + 4 || other < (d->flat ? d->x0 : d->y0) - 6 || other > (d->flat ? d->x1 : d->y1) + 6) return;
        int i = (int)floor((m - from) / band + (ends ? 0.5 : 0));
        if (d->flat && c->upward) i = d->np - 1 - i;
        i = most(0, least(i, d->np - 1));
        cat_name(d, i, d->hit->head, sizeof(d->hit->head));
        for (int s = 0; s < d->ns && d->hit->n < 8; s++) {
            char name[100], is[60];
            if (isnan(num(d, s, i))) continue;
            series_name(d, s, name, sizeof(name));
            value_text(d, s, i, is, sizeof(is));
            d->hit->hue[d->hit->n] = hue(d, s);
            snprintf(d->hit->line[d->hit->n++], sizeof(d->hit->line[0]), "%s: %s", name, is);
        }
    }
    (void)lines;
}

/* ── points: a number for each of two axes ── */

static void points(draw_t* d) {
    const chart_t* c = d->c;
    double lo = INFINITY, hi = -INFINITY, xl = INFINITY, xh = -INFINITY, v, xlo, xhi, xstep;
    char t[200], xf[48] = "";
    int widest = 0, n, rows, cols;
    for (int i = 0; i < d->ns * d->np; i++) if (!isnan(d->v[i]) && !isnan(d->x[i])) { lo = fmin(lo, d->v[i]); hi = fmax(hi, d->v[i]); xl = fmin(xl, d->x[i]); xh = fmax(xh, d->x[i]); }
    if (!(lo <= hi)) return;
    const area_t* a = cats(d, &n, &rows, &cols);
    for (int i = 0; a && i < n && !*xf; i++) { int r, k; nth(a, cols, i, &r, &k); if (number(d->b, a->sheet, r, k, &v)) { snprintf(xf, sizeof(xf), "%s", book_style_at(d->b, a->sheet, r, k)->fmt); break; } }
    if (lo > 0 && lo < hi * 5 / 6) lo = 0;
    if (xl > 0 && xl < xh * 5 / 6) xl = 0;
    int named = d->y1 - d->y0 >= 70;
    if (named && *c->num_title) { char u[120]; fit(d, c->num_title, 0, L_PX, d->x1 - d->x0, u, sizeof(u)); text(d, d->x0, d->y0 + 11, u, 0, L_PX, d->p->dim); d->y0 += 20; }
    double foot = d->y1;
    if (named && *c->cat_title) d->y1 -= 18;
    d->y0 += 6; d->y1 -= 22; d->x1 -= 14;
    /* across first (the same scale() for both: kept apart) */
    scale(d, xl, xh, most(2, (int)((d->x1 - d->x0) / 80)), NAN, NAN);
    xlo = d->lo; xhi = d->hi; xstep = d->step;
    draw_t across = *d;
    scale(d, lo, hi, most(2, (int)((d->y1 - d->y0) / 42)), c->lo, c->hi);
    widest = tick_room(d, d->fmt, (d->x1 - d->x0) * 0.28);
    d->x0 += widest + 8;
    if (d->x1 - d->x0 < 8 || d->y1 - d->y0 < 8) return;
    double end = 1e9;
    for (int k = 0; tick(d, k, &v); k++) {
        double e = floor(at(d, v));
        char u[200];
        tick_text(d, v, d->fmt, t, sizeof(t));
        box(d, d->x0, e, d->x1, e + 1, v == 0 ? mix(d->p->grid, d->p->dim, 0.6) : d->p->grid);
        if (e > end - 13) continue;
        end = e;
        int w = fit(d, t, 0, L_PX, widest, u, sizeof(u));
        text(d, d->x0 - 8 - w, e + 5, u, 0, L_PX, d->p->dim);
    }
    end = -1e9;
    across.lo = xlo; across.hi = xhi; across.step = xstep;
    tick_room(&across, xf, (d->x1 - d->x0) / 3);
    for (int k = 0; tick(&across, k, &v); k++) {
        double x = d->x0 + (v - xlo) / (xhi - xlo) * (d->x1 - d->x0);
        tick_text(&across, v, xf, t, sizeof(t));
        int w = wide(d, t, 0, L_PX);
        box(d, floor(x), d->y0, floor(x) + 1, d->y1, v == xlo ? mix(d->p->grid, d->p->dim, 0.6) : d->p->grid);
        double left = fmin(x - w / 2.0, d->w - 4 - w);
        if (left < end + 8 || left < 4) continue;
        text(d, left, d->y1 + 17, t, 0, L_PX, d->p->dim);
        end = left + w;
    }
    if (named && *c->cat_title) { char u[120]; int w = fit(d, c->cat_title, 0, L_PX, d->x1 - d->x0, u, sizeof(u)); text(d, (d->x0 + d->x1 - w) / 2, foot - 4, u, 0, L_PX, d->p->dim); }
    double near = 20 * 20;
    int hs = -1, hi_ = 0;
    for (int s = 0; s < d->ns; s++) {
        double* q = malloc((size_t)d->np * 2 * sizeof(double));
        if (!q) return;
        n = 0;
        for (int i = 0; i < d->np; i++) {
            double y = num(d, s, i), x = d->x[(size_t)s * (size_t)d->np + (size_t)i];
            if (isnan(x) || isnan(y)) continue;
            q[n * 2] = d->x0 + (x - xlo) / (xhi - xlo) * (d->x1 - d->x0);
            q[n * 2 + 1] = at(d, y);
            if (d->hit) { double dx = q[n * 2] - d->hit->x, dy = q[n * 2 + 1] - d->hit->y; if (dx * dx + dy * dy < near) { near = dx * dx + dy * dy; hs = s; hi_ = i; } }
            n++;
        }
        if (c->joined && n > 1 && !d->hit) d->p->line(d->p, q, n, 2, hue(d, s));
        for (int i = 0; i < n && (!c->joined || n < 60); i++) { if (n < 400) marker(d, q[i * 2], q[i * 2 + 1], hue(d, s)); else dot(d, q[i * 2], q[i * 2 + 1], 2.5, hue(d, s)); }
        free(q);
    }
    if (hs < 0) return;
    char x[80], y[80];
    tick_text(&across, d->x[(size_t)hs * (size_t)d->np + (size_t)hi_], xf, x, sizeof(x));
    value_text(d, hs, hi_, y, sizeof(y));
    series_name(d, hs, d->hit->head, sizeof(d->hit->head));
    d->hit->hue[0] = hue(d, hs);
    snprintf(d->hit->line[0], sizeof(d->hit->line[0]), "%s ; %s", x, y);
    d->hit->n = 1;
}

/* ── parts of a whole ── */

static void pie(draw_t* d) {
    double all = 0, turn = -M_PI / 2, r = fmin(d->x1 - d->x0, d->y1 - d->y0) / 2, x = (d->x0 + d->x1) / 2, y = (d->y0 + d->y1) / 2, in = d->c->hole ? r * 0.58 : 0;
    int shown = 0;
    for (int i = 0; i < d->np; i++) if (!isnan(num(d, 0, i))) { all += fabs(num(d, 0, i)); shown += num(d, 0, i) != 0; }
    if (!(all > 0) || !isfinite(all) || r < 6) return;
    double* q = malloc(((size_t)(r * 7) + 16) * 4 * sizeof(double));
    if (!q) return;
    for (int i = 0; i < d->np; i++) {
        double v = num(d, 0, i);
        if (isnan(v) || v == 0) continue;
        double sweep = fabs(v) / all * 2 * M_PI;
        int steps = most(1, (int)ceil(sweep * r / 2)), n = 0;
        if (d->hit) {
            double dx = d->hit->x - x, dy = d->hit->y - y, a = atan2(dy, dx), far = sqrt(dx * dx + dy * dy);
            if (a < -M_PI / 2) a += 2 * M_PI;
            if (far <= r && far >= in && a >= turn && a < turn + sweep) {
                char is[60], of[20];
                uint32_t c;
                cat_name(d, i, d->hit->head, sizeof(d->hit->head));
                value_text(d, 0, i, is, sizeof(is));
                num_format("0.0%", fabs(v) / all, d->b->decimal, of, sizeof(of), &c);
                d->hit->hue[0] = hue(d, i);
                snprintf(d->hit->line[0], sizeof(d->hit->line[0]), "%s (%s)", is, of);
                d->hit->n = 1;
            }
            turn += sweep;
            continue;
        }
        for (int k = 0; k <= steps; k++, n++) { double a = turn + sweep * k / steps; q[n * 2] = x + r * cos(a); q[n * 2 + 1] = y + r * sin(a); }
        if (in > 0) for (int k = steps; k >= 0; k--, n++) { double a = turn + sweep * k / steps; q[n * 2] = x + in * cos(a); q[n * 2 + 1] = y + in * sin(a); }
        else if (shown > 1) { q[n * 2] = x; q[n++ * 2 + 1] = y; }
        d->p->shape(d->p, q, n, hue(d, i));
        turn += sweep;
    }
    turn = -M_PI / 2;
    for (int i = 0; i < d->np && shown > 1 && !d->hit; i++) {        /* paper between them */
        double v = num(d, 0, i);
        if (isnan(v) || v == 0) continue;
        double l[4] = { x + in * cos(turn), y + in * sin(turn), x + (r + 1) * cos(turn), y + (r + 1) * sin(turn) };
        d->p->line(d->p, l, 2, GAP, d->p->paper);
        turn += fabs(v) / all * 2 * M_PI;
    }
    turn = -M_PI / 2;
    for (int i = 0; i < d->np && !d->hit; i++) {                     /* how much of it, where there is room */
        double v = num(d, 0, i), share, mid, far = in > 0 ? (r + in) / 2 : r * 0.68;
        char t[20];
        uint32_t c = hue(d, i), none;
        if (isnan(v) || v == 0) continue;
        share = fabs(v) / all;
        mid = turn + share * M_PI;
        turn += share * 2 * M_PI;
        num_format("0%", share, d->b->decimal, t, sizeof(t), &none);
        int w = wide(d, t, 0, L_PX);
        if (share * 2 * M_PI * far < w + 8 || (in > 0 && r - in < w + 8)) continue;
        text(d, x + far * cos(mid) - w / 2.0, y + far * sin(mid) + 4, t, 0, L_PX, light(c) > 150 ? 0x191919 : 0xFFFFFF);
    }
    free(q);
}

static void whole(book_t* b, const chart_t* c, int w, int h, pen_t* p, hit_t* hit) {
    draw_t d = { .b = b, .c = c, .p = p, .hit = hit, .w = w, .h = h, .flat = c->kind == CH_BAR };
    box(&d, 0, 0, w, h, p->paper);
    int none = gather(&d), y = heading(&d, PAD);
    d.x0 = PAD; d.y0 = y; d.x1 = w - PAD; d.y1 = h - PAD;
    if (none) {
        char t[160];
        int l = fit(&d, chart_word("No numbers to show"), 0, L_PX, w - 2 * PAD, t, sizeof(t));
        text(&d, (w - l) / 2.0, (y + h) / 2.0, t, 0, L_PX, p->dim);
    } else {
        legend(&d, &d.x0, &d.y0, &d.x1, &d.y1);
        if (c->kind == CH_PIE) pie(&d); else if (c->kind == CH_POINTS) points(&d); else plot(&d);
    }
    free(d.v);
}
void chart_draw(book_t* b, const chart_t* c, int w, int h, pen_t* p) { whole(b, c, w, h, p, NULL); }
int  chart_hit(book_t* b, const chart_t* c, int w, int h, pen_t* p, hit_t* hit) { hit->n = 0; *hit->head = 0; whole(b, c, w, h, p, hit); return hit->n > 0; }
