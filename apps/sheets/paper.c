/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A workbook as a PDF: every sheet that has something, on A4. A sheet that is
 * too wide lies on its side, then gets smaller, then goes on beside; frozen
 * rows and columns are on each of its pages */
#include "files.h"
#include "chart.h"
#include "../office/pdf.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int  (*paper_width)(int bold, int px, const char* s, int n);
void (*paper_tall)(int px, int* above, int* line);

#define MARGIN    56                     /* 1/96 inch */
#define A4_W      794
#define A4_H      1123
#define PAGES_MAX 3000
#define WHITE     0xFFFFFFu

static int least(int a, int b) { return a < b ? a : b; }
static int most(int a, int b) { return a > b ? a : b; }

typedef struct {                         /* the sheet that is being put on paper */
    pdf_t* p; book_t* b; const sheet_t* s; int n;
    int rows, cols, fr, fc;              /* how far it has something; those on each page */
    long long *x, *y;                    /* where each column, each row begins */
    double z;                            /* its size: 1 as on the screen */
    int r0, r1, c0, c1;                  /* what is on this page, beside the frozen ones */
    int w, h;                            /* all on this page */
} paper_t;

static int X(const paper_t* q, int c) { return (int)(c < q->fc ? q->x[c] : q->x[q->fc] + q->x[c] - q->x[q->c0]); }
static int Y(const paper_t* q, int r) { return (int)(r < q->fr ? q->y[r] : q->y[q->fr] + q->y[r] - q->y[q->r0]); }
static void paint(const paper_t* q, int x0, int y0, int x1, int y1, uint32_t c) {
    x1 = least(x1, q->w + 1); y1 = least(y1, q->h + 1);
    pdf_box(q->p, MARGIN + x0 * q->z, MARGIN + y0 * q->z, (x1 - x0) * q->z, (y1 - y0) * q->z, c);
}
static void text(const paper_t* q, int x, int foot, const char* s, const style_t* st, int px, uint32_t ink) {
    int n = (int)strlen(s), t = most(1, px / 14);
    pdf_text(q->p, st->flags & ST_BOLD ? PDF_BOLD : PDF_SANS, px * q->z, MARGIN + x * q->z, MARGIN + foot * q->z, s, n, st->flags & ST_ITALIC, ink);
    if (!(st->flags & (ST_UNDERLINE | ST_STRIKE))) return;
    int w = paper_width(st->flags & ST_BOLD, px, s, n);
    if (st->flags & ST_UNDERLINE) paint(q, x, foot + 2, x + w, foot + 2 + t, ink);
    if (st->flags & ST_STRIKE) paint(q, x, foot - px * 3 / 10, x + w, foot - px * 3 / 10 + t, ink);
}

static int light(uint32_t c) { return (int)(((c >> 16 & 255) * 77 + (c >> 8 & 255) * 151 + (c & 255) * 28) >> 8); }
static uint32_t ink_on(uint32_t paper, uint32_t ink) {
    if (ink == NO_COLOR) return light(paper) > 140 ? 0 : WHITE;
    int d = light(ink) - light(paper), to = light(paper) > 128 ? 0 : 255;
    if (d <= -60 || d >= 60) return ink;
    uint32_t c = 0;                                                  /* (made for another paper) */
    for (int s = 0; s < 24; s += 8) c |= (uint32_t)(((int)(ink >> s & 255) * 115 + to * 140) / 255) << s;
    return c;
}
static int width(const char* s, int bold, int px) { return paper_width(bold, px, s, (int)strlen(s)); }
static int there(const paper_t* q, int r, int c) { const cell_t* e = sheet_at(q->s, r, c); return e && (e->type != V_EMPTY || e->f); }
static int taken(const paper_t* q, int r, int c) { return there(q, r, c) || sheet_merge(q->s, r, c); }

/* the next line of s, at most w wide: its bytes; *skip: with what ends it */
static int line_of(const char* s, int w, int bold, int px, int* skip) {
    int end = (int)strcspn(s, "\n"), n = 0, at = 0;
    if (paper_width(bold, px, s, end) <= w) { *skip = end + (s[end] == '\n'); return end; }
    while (n < end) {
        int k = n + 1;
        while (k < end && ((unsigned char)s[k] & 0xC0) == 0x80) k++;
        if (n && paper_width(bold, px, s, k) > w) break;
        if (s[n] == ' ') at = n;
        n = k;
    }
    if (at && s[n] != ' ') n = at;
    *skip = n + (s[n] == ' ');
    return n;
}
/* x, y, w, h: the cell, on this page; left..right: as far as its text may go */
static void cell(const paper_t* q, int r, int c, int x, int y, int w, int h, int left, int right, int top) {
    char t[4096];
    if (!there(q, r, c)) return;
    book_show(q->b, q->n, r, c, t, sizeof(t));                       /* (its formula is worked out by this) */
    const cell_t* e = sheet_at(q->s, r, c);
    if (!*t || !e) return;
    const style_t* st = book_style_at(q->b, q->n, r, c);
    int bold = st->flags & ST_BOLD, px = st->size ? least(63, (st->size * 13 + 5) / 11) : 13, num = e->type == V_NUM, x0 = x, x1 = x + w, up, lh;
    uint32_t ink = st->color;
    if (num && strchr(st->fmt, '[')) { char u[64]; uint32_t asked = NO_COLOR; num_format(st->fmt, e->num, q->b->decimal, u, sizeof(u), &asked); if (asked != NO_COLOR) ink = asked; }
    ink = ink_on(st->fill != NO_COLOR ? st->fill : WHITE, ink);
    int al = st->align ? st->align : num ? AL_RIGHT : e->type == V_STR ? AL_LEFT : AL_CENTER;
    paper_tall(px, &up, &lh);
    const area_t* m = sheet_merge(q->s, r, c);
    if ((st->flags & ST_WRAP) && !num) {
        int n = 0, skip;
        for (const char* s = t; *s; s += skip) { line_of(s, w - 8, bold, px, &skip); n++; }
        int ly = n * lh >= h ? y + 1 : y + h - n * lh - 2;
        pdf_clip(q->p, MARGIN + most(x, left) * q->z, MARGIN + most(y, top) * q->z, (least(x + w, right) - most(x, left)) * q->z, (y + h - most(y, top)) * q->z);
        for (const char* s = t; *s && ly < y + h; s += skip, ly += lh) {
            char l[4096];
            int k = line_of(s, w - 8, bold, px, &skip);
            snprintf(l, sizeof(l), "%.*s", k, s);
            k = width(l, bold, px);
            text(q, al == AL_RIGHT ? x + w - 4 - k : al == AL_CENTER ? x + (w - k) / 2 : x + 4, ly + up, l, st, px, ink);
        }
        pdf_unclip(q->p);
        return;
    }
    for (char* p = t; *p; p++) if (*p == '\n') *p = ' ';
    int tw = width(t, bold, px);
    if (tw > w - 6) {
        if (num) {
            int fits = 0;
            if (!*st->fmt) for (int d = 10; d > 0 && !fits; d--) {
                snprintf(t, sizeof(t), "%.*g", d, e->num);
                double back = strtod(t, NULL);
                for (char* p = t; *p; p++) if (*p == '.') *p = q->b->decimal;
                fits = width(t, bold, px) <= w - 6 && (back != 0 || e->num == 0);
            }
            if (!fits) { size_t n = 0; do t[n++] = '#', t[n] = 0; while (n < 60 && width(t, 0, px) < w - 14); }
            tw = width(t, bold, px);
        } else if (e->type == V_STR && !m) {                         /* over the empty ones beside it */
            if (al != AL_RIGHT) for (int k = c + 1; x1 < right && k < COLS_MAX && x1 < x + tw + 8 && !taken(q, r, k); k++) x1 += col_width(q->s, k);
            if (al != AL_LEFT) for (int k = c - 1; x0 > left && k >= 0 && x0 > x + w - tw - 8 && !taken(q, r, k); k--) x0 -= col_width(q->s, k);
        }
    }
    int tx = al == AL_RIGHT ? x + w - 4 - tw : al == AL_CENTER ? x + (w - tw) / 2 : x + 4, ty = y + h - lh - most(0, (least(h, ROW_H) - lh) / 2);
    if (m && m->r1 > m->r0) ty = y + most(0, h - lh) / 2;
    x0 = most(x0, left);
    x1 = least(x1, right);
    if (x1 <= x0) return;
    int cut = tx < x0 || tx + tw > x1 || ty < most(y, top) || ty + lh > y + h;
    if (cut) pdf_clip(q->p, MARGIN + x0 * q->z, MARGIN + most(y, top) * q->z, (x1 - x0) * q->z, (y + h - most(y, top)) * q->z);
    text(q, tx, ty + up, t, st, px, ink);
    if (cut) pdf_unclip(q->p);
}
static void edges(const paper_t* q, int b, int x0, int y0, int x1, int y1) {
    if (b & BD_LEFT) paint(q, x0 - 1, y0 - 1, x0, y1, 0);
    if (b & BD_TOP) paint(q, x0 - 1, y0 - 1, x1, y0, 0);
    if (b & BD_RIGHT) paint(q, x1 - 1, y0 - 1, x1, y1, 0);
    if (b & BD_BOTTOM) paint(q, x0 - 1, y1 - 1, x1, y1, 0);
}

static void page(paper_t* q) {
    const sheet_t* s = q->s;
    int fx = (int)q->x[q->fc], fy = (int)q->y[q->fr], wide = q->w + 1;
    for (int pass = 0; pass < 3; pass++) for (int r = q->fr ? 0 : q->r0; r < q->r1; r = r + 1 == q->fr ? q->r0 : r + 1) {
        int y = Y(q, r), h = row_height(s, r);
        /* (a text that begins on the page beside this one) */
        if (pass == 1 && q->c0 > q->fc && !taken(q, r, q->c0)) for (int c = q->c0 - 1; c >= q->fc && c > q->c0 - 24; c--) if (taken(q, r, c)) {
            const cell_t* e = sheet_at(s, r, c);
            if (!sheet_merge(s, r, c) && e && e->type == V_STR) cell(q, r, c, X(q, c), y, col_width(s, c), h, fx, wide, 0);
            break;
        }
        for (int c = q->fc ? 0 : q->c0; c < q->c1; c = c + 1 == q->fc ? q->c0 : c + 1) {
            if (s->nmerges && sheet_merge(s, r, c)) continue;
            int x = X(q, c), w = col_width(s, c);
            if (pass == 1) { cell(q, r, c, x, y, w, h, c < q->fc ? 0 : fx, c < q->fc && q->c0 > q->fc ? fx : wide, 0); continue; }
            const style_t* st = book_style_at(q->b, q->n, r, c);
            if (!pass && st->fill != NO_COLOR) paint(q, x, y, x + w, y + h, st->fill);
            if (pass == 2 && st->border) edges(q, st->border, x, y, x + w, y + h);
        }
    }
    for (int i = 0; i < s->nmerges; i++) {
        const area_t* m = &s->merges[i];
        int in_r = m->r0 < q->fr || (m->r0 < q->r1 && m->r1 >= q->r0), in_c = m->c0 < q->fc || (m->c0 < q->c1 && m->c1 >= q->c0);
        if (!in_r || !in_c) continue;
        int x = X(q, m->c0), y = Y(q, m->r0), w = (int)(q->x[least(m->c1 + 1, q->cols)] - q->x[m->c0]), h = (int)(q->y[least(m->r1 + 1, q->rows)] - q->y[m->r0]);
        int x0 = m->c0 < q->fc ? x : most(x, fx), y0 = m->r0 < q->fr ? y : most(y, fy), x1 = least(x + w, q->w), y1 = least(y + h, q->h);
        if (x1 <= x0 || y1 <= y0) continue;
        const style_t *st = book_style_at(q->b, q->n, m->r0, m->c0), *far = book_style_at(q->b, q->n, m->r1, m->c1);
        if (st->fill != NO_COLOR) paint(q, x0, y0, x1, y1, st->fill);
        pdf_clip(q->p, MARGIN + x0 * q->z, MARGIN + y0 * q->z, (x1 - x0) * q->z, (y1 - y0) * q->z);
        cell(q, m->r0, m->c0, x, y, w, h, x, x + w, y);
        pdf_unclip(q->p);
        int bd = st->border | (far->border & (BD_RIGHT | BD_BOTTOM));
        edges(q, bd & ((x0 == x ? BD_LEFT : 0) | (y0 == y ? BD_TOP : 0) | (x1 == x + w ? BD_RIGHT : 0) | (y1 == y + h ? BD_BOTTOM : 0)), x0, y0, x1, y1);
    }
}

/* ── charts ── */
typedef struct { pen_t pen; const paper_t* q; double x, y; } paper_pen_t;            /* x, y: the chart's corner on the page */
static double* there_on(const paper_pen_t* k, const double* xy, int n, double few[128]) {
    double* o = n > 64 ? malloc((size_t)n * 2 * sizeof(double)) : few;
    for (int i = 0; o && i < n; i++) { o[i * 2] = MARGIN + (k->x + xy[i * 2]) * k->q->z; o[i * 2 + 1] = MARGIN + (k->y + xy[i * 2 + 1]) * k->q->z; }
    return o;
}
static void k_shape(pen_t* p, const double* xy, int n, uint32_t c) {
    const paper_pen_t* k = (const paper_pen_t*)p;
    double few[128], *o = there_on(k, xy, n, few);
    if (o) pdf_shape(k->q->p, o, n, c);
    if (o != few) free(o);
}
static void k_line(pen_t* p, const double* xy, int n, double wide, uint32_t c) {
    const paper_pen_t* k = (const paper_pen_t*)p;
    double few[128], *o = there_on(k, xy, n, few);
    if (o) pdf_line(k->q->p, o, n, wide * k->q->z, c);
    if (o != few) free(o);
}
static void k_text(pen_t* p, double x, double foot, const char* s, int bold, int px, uint32_t c) {
    const paper_pen_t* k = (const paper_pen_t*)p;
    pdf_text(k->q->p, bold ? PDF_BOLD : PDF_SANS, px * k->q->z, MARGIN + (k->x + x) * k->q->z, MARGIN + (k->y + foot) * k->q->z, s, (int)strlen(s), 0, c);
}
static void charts(const paper_t* q) {
    int fx = (int)q->x[q->fc], fy = (int)q->y[q->fr];
    for (int i = 0; i < q->s->ncharts; i++) {
        const chart_t* c = &q->s->charts[i];
        if (c->row >= q->rows || c->col >= q->cols) continue;
        int x = X(q, c->col) + c->dx, y = Y(q, c->row) + c->dy;
        if (x >= q->w || y >= q->h) continue;
        int x0 = most(x, c->col < q->fc ? 0 : fx), y0 = most(y, c->row < q->fr ? 0 : fy), x1 = least(x + c->w, q->w + 1), y1 = least(y + c->h, q->h + 1);
        if (x1 <= x0 || y1 <= y0) continue;
        paper_pen_t k = { { k_shape, k_line, k_text, paper_width, WHITE, 0x191919, 0x5C5C5C, 0xE2E2E2, 0 }, q, x, y };
        pdf_clip(q->p, MARGIN + x0 * q->z, MARGIN + y0 * q->z, (x1 - x0) * q->z, (y1 - y0) * q->z);
        chart_draw(q->b, c, c->w, c->h, &k.pen);
        pdf_unclip(q->p);
    }
}
/* as far as the charts go: n more rows (or columns) at most */
static int reach(const sheet_t* s, int columns, int at, int px) {
    for (px = most(px, 1); px > 0 && at < (columns ? COLS_MAX : ROWS_MAX); at++) px -= columns ? col_width(s, at) : row_height(s, at);
    return at;
}
/* a page that ends at `end` would cut a chart in two: it ends above it (or beside it), if that is not its beginning */
static int uncut(const paper_t* q, int columns, int from, int end, double room) {
    const long long* at = columns ? q->x : q->y;
    for (int again = 1; again; ) {
        again = 0;
        for (int i = 0; i < q->s->ncharts; i++) {
            const chart_t* c = &q->s->charts[i];
            int a = columns ? c->col : c->row, d = columns ? c->dx : c->dy, l = columns ? c->w : c->h;
            if (a <= from || a >= end || at[a] + d + l <= at[end] + 1 || d + l > room) continue;
            end = a;
            again = 1;
        }
    }
    return end;
}

/* how far it has something to be seen */
static void extent(paper_t* q) {
    const sheet_t* s = q->s;
    q->rows = q->cols = 0;
    for (int r = 0; r < s->rows; r++) {
        const row_t* b = s->block[r / ROW_BLOCK];
        if (!b) { r |= ROW_BLOCK - 1; continue; }
        const row_t* w = &b[r % ROW_BLOCK];
        for (uint32_t i = w->n; i-- > 0; ) {
            const cell_t* e = &w->c[i];
            const style_t* st = &q->b->styles[e->style];
            if (e->type == V_EMPTY && !e->f && st->fill == NO_COLOR && !st->border) continue;
            q->rows = r + 1;
            q->cols = most(q->cols, e->col + 1);
            break;
        }
    }
    for (int i = 0; i < s->nmerges; i++) if (taken(q, s->merges[i].r0, s->merges[i].c0) && there(q, s->merges[i].r0, s->merges[i].c0)) { q->rows = most(q->rows, s->merges[i].r1 + 1); q->cols = most(q->cols, s->merges[i].c1 + 1); }
    /* ... and the texts that go over its last columns */
    int far = q->cols;
    for (int r = 0; r < q->rows; r++) {
        const row_t* b = s->block[r / ROW_BLOCK];
        if (!b) { r |= ROW_BLOCK - 1; continue; }
        const row_t* w = &b[r % ROW_BLOCK];
        uint32_t i = w->n;
        while (i && w->c[i - 1].type == V_EMPTY && !w->c[i - 1].f) i--;
        if (!i || w->c[i - 1].type != V_STR || sheet_merge(s, r, w->c[i - 1].col)) continue;
        const cell_t* e = &w->c[i - 1];
        const style_t* st = &q->b->styles[e->style];
        if ((st->flags & ST_WRAP) || st->align > AL_LEFT || !e->str) continue;
        int need = width(e->str, st->flags & ST_BOLD, st->size ? least(63, (st->size * 13 + 5) / 11) : 13) + 8, c = e->col;
        for (; need > 0 && c < COLS_MAX && c < e->col + 40; c++) need -= col_width(s, c);
        far = most(far, c);
    }
    q->cols = far;
    for (int i = 0; i < s->ncharts; i++) {
        const chart_t* c = &s->charts[i];
        q->rows = most(q->rows, reach(s, 0, c->row, c->dy + c->h));
        q->cols = most(q->cols, reach(s, 1, c->col, c->dx + c->w));
    }
}
/* as many from `at` as there is room for, one at least */
static int fits(const long long* at, int from, int end, double room) { int n = from + 1; while (n < end && at[n + 1] - at[from] <= room) n++; return n; }

static int sheet_out(paper_t* q, int* pages) {
    const sheet_t* s = q->s;
    int w = A4_W, h = A4_H;
    extent(q);
    if (!q->rows || !q->cols) return 0;
    q->x = calloc((size_t)q->cols + 1, sizeof(*q->x));
    q->y = calloc((size_t)q->rows + 1, sizeof(*q->y));
    if (!q->x || !q->y) return -1;
    for (int c = 0; c < q->cols; c++) q->x[c + 1] = q->x[c] + col_width(s, c);
    for (int r = 0; r < q->rows; r++) q->y[r + 1] = q->y[r] + row_height(s, r);
    long long all = q->x[q->cols];
    if (all > A4_W - 2 * MARGIN) { w = A4_H; h = A4_W; }
    double rw = w - 2 * MARGIN, rh = h - 2 * MARGIN;
    q->z = all > rw ? rw / (double)all : 1;
    if (q->z < 0.5) q->z = 0.7;                                      /* (too small to be read: several pages beside each other) */
    rw = rw / q->z + 0.5; rh = rh / q->z;
    q->fc = all <= rw ? 0 : least(s->frozen_cols, q->cols - 1);
    q->fr = least(s->frozen_rows, q->rows - 1);
    if (q->fc < 0 || q->x[q->fc] > rw / 2) q->fc = 0;
    if (q->fr < 0 || q->y[q->fr] > rh / 2) q->fr = 0;
    for (q->c0 = q->fc; q->c0 < q->cols; q->c0 = q->c1) {
        q->c1 = uncut(q, 1, q->c0, fits(q->x, q->c0, q->cols, rw - (double)q->x[q->fc]), rw - (double)q->x[q->fc]);
        for (q->r0 = q->fr; q->r0 < q->rows; q->r0 = q->r1) {
            q->r1 = uncut(q, 0, q->r0, fits(q->y, q->r0, q->rows, rh - (double)q->y[q->fr]), rh - (double)q->y[q->fr]);
            if (++*pages > PAGES_MAX) return -2;
            q->w = X(q, q->c0) + (int)(q->x[q->c1] - q->x[q->c0]);
            q->h = Y(q, q->r0) + (int)(q->y[q->r1] - q->y[q->r0]);
            pdf_page(q->p, w, h);
            if (q->r0 == q->fr && q->c0 == q->fc) pdf_mark(q->p, 0, 0, s->name, (int)strlen(s->name));
            page(q);
            charts(q);
        }
    }
    return 0;
}

int book_pdf(book_t* b, const char* path, char* err, size_t cap) {
    char title[200];
    const char* f = strrchr(path, '/');
    out_t o = { 0 };
    int rc = 0, pages = 0;
    *err = 0;
    pdf_t* p = pdf_new();
    for (int i = 0; i < b->nsheets && !rc; i++) {
        paper_t q = { .p = p, .b = b, .s = b->sheet[i], .n = i };
        rc = sheet_out(&q, &pages);
        free(q.x);
        free(q.y);
    }
    snprintf(title, sizeof(title), "%s", f ? f + 1 : path);
    char* dot = strrchr(title, '.');
    if (dot && dot != title) *dot = 0;
    if (pdf_end(p, title, "Banana OS Sheets", (long long)time(NULL), &o) && !rc) rc = -1;
    if (rc == -2) snprintf(err, cap, "It would have more than 3000 pages.");
    else if (rc) snprintf(err, cap, "No memory");
    else rc = file_write(path, o.s, o.n, err, cap);
    free(o.s);
    return rc ? -1 : 0;
}
