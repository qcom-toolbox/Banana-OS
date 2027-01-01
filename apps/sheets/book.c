/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Sheets' workbook: its cells and all that changes them, with undo (book.h) */
#include "formula.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void* grown(void* p, size_t n) {
    p = realloc(p, n);
    if (!p) { fputs("sheets: out of memory\n", stderr); exit(1); }
    return p;
}
static int least(int a, int b) { return a < b ? a : b; }
static int most(int a, int b) { return a > b ? a : b; }

/* ── what can be taken back ── */

enum { R_CELL, R_STYLE, R_WIDTH, R_HEIGHT, R_COLSTYLE, R_NAME, R_SHEETS, R_MERGES, R_CHARTS };
typedef struct {
    uint8_t kind, was;                                               /* was: there was a cell */
    int sheet, row, col;
    union {
        cell_t cell;
        int v;
        char* name;
        struct { sheet_t** s; int n, active; } all;
        struct { area_t* m; int n; } merges;
        struct { chart_t* c; int n; } charts;
    };
} rec_t;
struct undo {
    undo_t* next;
    rec_t*  r;
    int     n, cap, id;
    area_t  where;
    size_t  bytes;
};
#define UNDO_MOST 200
#define UNDO_BYTES (64u << 20)

/* ── cells ── */

void cell_empty(cell_t* c) {
    if (c->type == V_STR) free(c->str);
    formula_free(c->f);
    c->type = V_EMPTY;
    c->err = 0;
    c->num = 0;
    c->str = NULL;
    c->f = NULL;
    c->done = 0;
}
static cell_t cell_dup(const cell_t* c) {
    cell_t d = *c;
    if (c->type == V_STR) d.str = need_str(c->str, strlen(c->str));
    d.f = formula_copy(c->f);
    d.busy = 0;
    return d;
}
static row_t* row_at(const sheet_t* s, int row) {
    if (row < 0 || row >= ROWS_MAX) return NULL;
    row_t* b = s->block[row / ROW_BLOCK];
    return b ? &b[row % ROW_BLOCK] : NULL;
}
static uint32_t col_in(const row_t* r, int col) {                    /* where it is, or would be */
    uint32_t lo = 0, hi = r->n;
    if (hi && r->c[hi - 1].col < col) return hi;
    while (lo < hi) { uint32_t m = (lo + hi) / 2; if (r->c[m].col < col) lo = m + 1; else hi = m; }
    return lo;
}
cell_t* sheet_at(const sheet_t* s, int row, int col) {
    row_t* r = row_at(s, row);
    if (!r) return NULL;
    uint32_t i = col_in(r, col);
    return i < r->n && r->c[i].col == col ? &r->c[i] : NULL;
}
cell_t* sheet_make(sheet_t* s, int row, int col) {
    if (row < 0 || col < 0 || row >= ROWS_MAX || col >= COLS_MAX) return NULL;
    if (!s->block[row / ROW_BLOCK]) s->block[row / ROW_BLOCK] = (row_t*)need(ROW_BLOCK * sizeof(row_t));
    row_t* r = &s->block[row / ROW_BLOCK][row % ROW_BLOCK];
    uint32_t i = col_in(r, col);
    if (i < r->n && r->c[i].col == col) return &r->c[i];
    if (r->n == r->cap) { r->cap = r->cap ? r->cap * 2 : 4; r->c = (cell_t*)grown(r->c, r->cap * sizeof(cell_t)); }
    memmove(&r->c[i + 1], &r->c[i], (r->n - i) * sizeof(cell_t));
    r->n++;
    memset(&r->c[i], 0, sizeof(cell_t));
    r->c[i].col = (uint16_t)col;
    if (s->colstyle) r->c[i].style = s->colstyle[col];
    if (row >= s->rows) s->rows = row + 1;
    if (col >= s->cols) s->cols = col + 1;
    return &r->c[i];
}
static void sheet_drop(sheet_t* s, int row, int col) {
    row_t* r = row_at(s, row);
    uint32_t i = r ? col_in(r, col) : 0;
    if (!r || i >= r->n || r->c[i].col != col) return;
    cell_empty(&r->c[i]);
    memmove(&r->c[i], &r->c[i + 1], (r->n - i - 1) * sizeof(cell_t));
    r->n--;
}
static void row_free(row_t* r) {
    for (uint32_t i = 0; i < r->n; i++) cell_empty(&r->c[i]);
    free(r->c);
    memset(r, 0, sizeof(*r));
}
static void sheet_free(sheet_t* s) {
    for (int i = 0; i < ROWS_MAX / ROW_BLOCK; i++) if (s->block[i]) {
        for (int k = 0; k < ROW_BLOCK; k++) row_free(&s->block[i][k]);
        free(s->block[i]);
    }
    free(s->widths);
    free(s->heights);
    free(s->colstyle);
    free(s->merges);
    free(s->charts);
    free(s);
}
static sheet_t* sheet_new(const char* name) {
    sheet_t* s = (sheet_t*)need(sizeof(sheet_t));
    snprintf(s->name, sizeof(s->name), "%s", name);
    return s;
}
static area_t* merges_copy(const sheet_t* s) {
    if (!s->nmerges) return NULL;
    area_t* m = (area_t*)need((size_t)s->nmerges * sizeof(area_t));
    memcpy(m, s->merges, (size_t)s->nmerges * sizeof(area_t));
    return m;
}
static chart_t* charts_copy(const sheet_t* s) {
    if (!s->ncharts) return NULL;
    chart_t* c = (chart_t*)need((size_t)s->ncharts * sizeof(chart_t));
    memcpy(c, s->charts, (size_t)s->ncharts * sizeof(chart_t));
    return c;
}
static sheet_t* sheet_copy(const sheet_t* s) {
    sheet_t* c = (sheet_t*)need(sizeof(sheet_t));
    memcpy(c, s, sizeof(*s));
    for (int i = 0; i < ROWS_MAX / ROW_BLOCK; i++) if (s->block[i]) {
        c->block[i] = (row_t*)need(ROW_BLOCK * sizeof(row_t));
        for (int k = 0; k < ROW_BLOCK; k++) {
            const row_t* r = &s->block[i][k];
            row_t* q = &c->block[i][k];
            if (!r->n) continue;
            q->n = q->cap = r->n;
            q->c = (cell_t*)need(r->n * sizeof(cell_t));
            for (uint32_t j = 0; j < r->n; j++) q->c[j] = cell_dup(&r->c[j]);
        }
    }
    if (s->widths) { c->widths = (uint16_t*)need(COLS_MAX * 2); memcpy(c->widths, s->widths, COLS_MAX * 2); }
    if (s->colstyle) { c->colstyle = (uint16_t*)need(COLS_MAX * 2); memcpy(c->colstyle, s->colstyle, COLS_MAX * 2); }
    if (s->heights) { c->heights = (uint8_t*)need(ROWS_MAX); memcpy(c->heights, s->heights, ROWS_MAX); }
    c->merges = merges_copy(s);
    c->charts = charts_copy(s);
    return c;
}
static size_t sheet_size(const sheet_t* s) {
    size_t n = sizeof(*s) + (s->heights ? ROWS_MAX : 0) + (s->widths ? COLS_MAX * 2 : 0) + (size_t)s->ncharts * sizeof(chart_t);
    for (int i = 0; i < ROWS_MAX / ROW_BLOCK; i++) if (s->block[i]) for (int k = 0; k < ROW_BLOCK; k++) n += sizeof(row_t) + s->block[i][k].cap * sizeof(cell_t) * 2;
    return n;
}

/* ── the book ── */

static const style_t PLAIN = { "", NO_COLOR, NO_COLOR, 0, 0, 0, 0 };

static book_t* bare(void) {
    book_t* b = (book_t*)need(sizeof(book_t));
    b->styles = (style_t*)need(16 * sizeof(style_t));
    b->styles_cap = 16;
    b->nstyles = 1;
    b->styles[0] = PLAIN;
    b->now = 1;
    b->decimal = '.';
    b->seed = 0x9E3779B97F4A7C15ull;
    return b;
}
book_t* book_new(void) {
    book_t* b = bare();
    b->sheet[0] = sheet_new("Sheet1");
    b->nsheets = 1;
    return b;
}
static void undo_free(undo_t* u) {
    while (u) {
        undo_t* next = u->next;
        for (int i = 0; i < u->n; i++) {
            if (u->r[i].kind == R_CELL) cell_empty(&u->r[i].cell);
            if (u->r[i].kind == R_NAME) free(u->r[i].name);
            if (u->r[i].kind == R_MERGES) free(u->r[i].merges.m);
            if (u->r[i].kind == R_CHARTS) free(u->r[i].charts.c);
            if (u->r[i].kind == R_SHEETS) { for (int k = 0; k < u->r[i].all.n; k++) sheet_free(u->r[i].all.s[k]); free(u->r[i].all.s); }
        }
        free(u->r);
        free(u);
        u = next;
    }
}
void book_free(book_t* b) {
    if (!b) return;
    for (int i = 0; i < b->nsheets; i++) sheet_free(b->sheet[i]);
    undo_free(b->undo);
    undo_free(b->redo);
    undo_free(b->group);
    free(b->styles);
    free(b);
}
void book_changed(book_t* b) { if (!++b->now) b->now = 1; }
double book_rand(book_t* b) {                                        /* (splitmix64) */
    uint64_t z = b->seed += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return (double)((z ^ (z >> 31)) >> 11) / 9007199254740992.0;
}

/* ── undo ── */

static int top(const book_t* b) { return b->undo ? b->undo->id : 0; }
static void dirt(book_t* b) { b->dirty = b->other || top(b) != b->saved; }
void book_saved(book_t* b) { b->saved = top(b); b->other = b->dirty = 0; }
void book_touched(book_t* b) { b->other = b->dirty = 1; }
void book_begin(book_t* b) {
    if (b->depth++ || b->quiet) return;
    b->group = (undo_t*)need(sizeof(undo_t));
    b->group->where.sheet = -1;
}
void book_end(book_t* b) {
    if (--b->depth) return;
    book_changed(b);
    if (!b->group) { book_touched(b); return; }
    undo_t* g = b->group;
    b->group = NULL;
    if (!g->n) { undo_free(g); book_touched(b); return; }
    g->id = ++b->ids;
    undo_free(b->redo);
    b->redo = NULL;
    g->next = b->undo;
    b->undo = g;
    int n = 0;
    size_t bytes = 0;
    for (undo_t* u = b->undo; u; u = u->next) {
        bytes += u->bytes + (size_t)u->cap * sizeof(rec_t);
        if (++n >= UNDO_MOST || (bytes > UNDO_BYTES && u->next && u->next->next)) { if (u->next && !b->saved) b->saved = -1; undo_free(u->next); u->next = NULL; }
    }
    dirt(b);
}
static rec_t* keep(book_t* b, int kind, int s, int row, int col) {   /* NULL: nothing is kept */
    undo_t* g = b->group;
    if (!g) return NULL;
    if (g->n == g->cap) { g->cap = g->cap ? g->cap * 2 : 8; g->r = (rec_t*)grown(g->r, (size_t)g->cap * sizeof(rec_t)); }
    rec_t* r = &g->r[g->n++];
    memset(r, 0, sizeof(*r));
    r->kind = (uint8_t)kind;
    r->sheet = s;
    r->row = row;
    r->col = col;
    if (kind == R_SHEETS || kind == R_NAME) return r;
    if (kind == R_CHARTS) { if (g->where.sheet < 0) g->where = (area_t){ s, -1, -1, -1, -1 }; return r; }
    if (g->where.sheet != s || g->where.r0 < 0) g->where = (area_t){ s, row, col, row, col };
    else {
        g->where.r0 = least(g->where.r0, row); g->where.r1 = most(g->where.r1, row);
        g->where.c0 = least(g->where.c0, col); g->where.c1 = most(g->where.c1, col);
    }
    return r;
}
static void keep_sheets(book_t* b) {
    rec_t* r = keep(b, R_SHEETS, b->active, 0, 0);
    if (!r) return;
    r->all.s = (sheet_t**)need((size_t)b->nsheets * sizeof(sheet_t*));
    r->all.n = b->nsheets;
    r->all.active = b->active;
    for (int i = 0; i < b->nsheets; i++) { r->all.s[i] = sheet_copy(b->sheet[i]); b->group->bytes += sheet_size(b->sheet[i]); }
    if (b->group->where.sheet < 0) b->group->where = (area_t){ -1, 0, 0, 0, 0 };
}
/* a cell about to hold something else: empty now, as it looked */
static cell_t* change(book_t* b, int s, int row, int col) {
    int was = sheet_at(b->sheet[s], row, col) != NULL;
    cell_t* c = sheet_make(b->sheet[s], row, col);
    if (!c) return NULL;
    rec_t* r = keep(b, R_CELL, s, row, col);
    if (r) {
        r->was = (uint8_t)was;
        r->cell = *c;
        c->type = V_EMPTY;
        c->str = NULL;
        c->f = NULL;
        if (r->cell.str) b->group->bytes += strlen(r->cell.str);
    }
    uint16_t style = c->style;
    cell_empty(c);
    c->style = style;
    return c;
}
static void swap_int(int* a, int* b) { int t = *a; *a = *b; *b = t; }
static void apply(book_t* b, rec_t* r) {                             /* what was, for what is - and that for the way back */
    if (r->kind == R_SHEETS) {
        sheet_t* now[SHEETS_MAX];
        int n = b->nsheets;
        memcpy(now, b->sheet, sizeof(now));
        memcpy(b->sheet, r->all.s, (size_t)r->all.n * sizeof(sheet_t*));
        b->nsheets = r->all.n;
        r->all.s = (sheet_t**)grown(r->all.s, (size_t)n * sizeof(sheet_t*));
        memcpy(r->all.s, now, (size_t)n * sizeof(sheet_t*));
        r->all.n = n;
        swap_int(&b->active, &r->all.active);
        return;
    }
    sheet_t* s = b->sheet[r->sheet];
    if (r->kind == R_MERGES) {
        area_t* m = s->merges;
        s->merges = r->merges.m;
        r->merges.m = m;
        swap_int(&s->nmerges, &r->merges.n);
        return;
    }
    if (r->kind == R_CHARTS) {
        chart_t* c = s->charts;
        s->charts = r->charts.c;
        r->charts.c = c;
        swap_int(&s->ncharts, &r->charts.n);
        return;
    }
    int is = r->kind == R_CELL || r->kind == R_STYLE ? sheet_at(s, r->row, r->col) != NULL : 1;
    if (r->kind == R_CELL) {
        cell_t* c = sheet_make(s, r->row, r->col);
        cell_t t = *c;
        *c = r->cell;
        c->col = t.col;
        c->busy = 0;
        c->done = 0;
        r->cell = t;
    } else if (r->kind == R_STYLE) {
        cell_t* c = sheet_make(s, r->row, r->col);
        int t = c->style;
        c->style = (uint16_t)r->v;
        r->v = t;
    } else if (r->kind == R_NAME) {
        char t[SHEET_NAME];
        memcpy(t, s->name, sizeof(t));
        snprintf(s->name, sizeof(s->name), "%s", r->name);
        free(r->name);
        r->name = need_str(t, strlen(t));
    } else {
        int t = 0;
        if (r->kind == R_WIDTH) { if (!s->widths) s->widths = (uint16_t*)need(COLS_MAX * 2); t = s->widths[r->col]; s->widths[r->col] = (uint16_t)r->v; }
        if (r->kind == R_HEIGHT) { if (!s->heights) s->heights = (uint8_t*)need(ROWS_MAX); t = s->heights[r->row]; s->heights[r->row] = (uint8_t)r->v; }
        if (r->kind == R_COLSTYLE) { if (!s->colstyle) s->colstyle = (uint16_t*)need(COLS_MAX * 2); t = s->colstyle[r->col]; s->colstyle[r->col] = (uint16_t)r->v; }
        r->v = t;
    }
    if (!r->was && (r->kind == R_CELL || r->kind == R_STYLE)) sheet_drop(s, r->row, r->col);
    r->was = (uint8_t)is;
}
static int back(book_t* b, undo_t** from, undo_t** to, area_t* where) {
    undo_t* u = *from;
    if (!u || b->depth) return 0;
    *from = u->next;
    for (int i = u->n - 1; i >= 0; i--) apply(b, &u->r[i]);
    for (int i = 0, j = u->n - 1; i < j; i++, j--) { rec_t t = u->r[i]; u->r[i] = u->r[j]; u->r[j] = t; }
    u->next = *to;
    *to = u;
    book_changed(b);
    dirt(b);
    if (where) *where = u->where;
    if (u->where.sheet >= 0 && u->where.sheet < b->nsheets) b->active = u->where.sheet;
    return 1;
}
int book_undo(book_t* b, area_t* where) { return back(b, &b->undo, &b->redo, where); }
int book_redo(book_t* b, area_t* where) { return back(b, &b->redo, &b->undo, where); }

/* ── cells made one ── */

static int meet(const area_t* m, const area_t* a) { return m->r0 <= a->r1 && m->r1 >= a->r0 && m->c0 <= a->c1 && m->c1 >= a->c0; }
const area_t* sheet_merge(const sheet_t* s, int row, int col) {
    for (int i = 0; i < s->nmerges; i++) { const area_t* m = &s->merges[i]; if (row >= m->r0 && row <= m->r1 && col >= m->c0 && col <= m->c1) return m; }
    return NULL;
}
area_t sheet_widen(const sheet_t* s, area_t a) {
    for (int i = 0; i < s->nmerges; i++) {
        const area_t* m = &s->merges[i];
        if (!meet(m, &a) || (m->r0 >= a.r0 && m->r1 <= a.r1 && m->c0 >= a.c0 && m->c1 <= a.c1)) continue;
        a.r0 = least(a.r0, m->r0); a.r1 = most(a.r1, m->r1);
        a.c0 = least(a.c0, m->c0); a.c1 = most(a.c1, m->c1);
        i = -1;                                                      /* (it may cut others now) */
    }
    return a;
}
static void keep_merges(book_t* b, area_t a) {
    rec_t* r = keep(b, R_MERGES, a.sheet, a.r0, a.c0);
    if (!r) return;
    r->merges.m = merges_copy(b->sheet[a.sheet]);
    r->merges.n = b->sheet[a.sheet]->nmerges;
    area_t* w = &b->group->where;
    w->r1 = most(w->r1, a.r1); w->c1 = most(w->c1, a.c1);
    b->group->bytes += (size_t)r->merges.n * sizeof(area_t);
}
static void add_merge(sheet_t* s, area_t a) {
    if (s->nmerges >= MERGES_MAX || (a.r0 == a.r1 && a.c0 == a.c1)) return;
    s->merges = (area_t*)grown(s->merges, (size_t)(s->nmerges + 1) * sizeof(area_t));
    s->merges[s->nmerges++] = a;
    s->rows = most(s->rows, a.r1 + 1);
    s->cols = most(s->cols, a.c1 + 1);
}
void sheet_add_merge(sheet_t* s, area_t a) {
    if (a.r0 < 0 || a.c0 < 0 || a.r1 < a.r0 || a.c1 < a.c0 || a.r1 >= ROWS_MAX || a.c1 >= COLS_MAX) return;
    for (int i = 0; i < s->nmerges; i++) if (meet(&s->merges[i], &a)) return;
    add_merge(s, a);
}
void book_unmerge(book_t* b, area_t a) {
    sheet_t* s = b->sheet[a.sheet];
    int n = 0;
    for (int i = 0; i < s->nmerges; i++) n += meet(&s->merges[i], &a);
    if (!n) return;
    book_begin(b);
    keep_merges(b, a);
    for (int i = n = 0; i < s->nmerges; i++) if (!meet(&s->merges[i], &a)) s->merges[n++] = s->merges[i];
    s->nmerges = n;
    book_end(b);
}
int book_merge(book_t* b, area_t a) {
    sheet_t* s = b->sheet[a.sheet];
    int had = 0, gone = 0;
    if (a.r0 == a.r1 && a.c0 == a.c1) return 0;
    book_begin(b);
    book_unmerge(b, a);
    keep_merges(b, a);
    for (int r = a.r0; r <= a.r1 && r < s->rows; r++) for (int c = a.c0; c <= a.c1 && c < s->cols; c++) {
        const cell_t* q = sheet_at(s, r, c);
        if (!q || (q->type == V_EMPTY && !q->f)) continue;
        if (had++) gone = 1;
        if (r == a.r0 && c == a.c0) continue;
        if (had == 1) {                                              /* the first one that has something: it goes up there */
            cell_t d = cell_dup(q), *o = change(b, a.sheet, a.r0, a.c0);
            o->type = d.type; o->err = d.err; o->num = d.num; o->str = d.str; o->f = d.f;
        }
        change(b, a.sheet, r, c);
    }
    add_merge(s, a);
    book_end(b);
    return gone;
}
/* n rows (or columns) came (n > 0) or went (n < 0) at `at` */
static void merges_follow(sheet_t* s, int columns, int at, int n) {
    int k = 0, last = columns ? COLS_MAX - 1 : ROWS_MAX - 1;
    for (int i = 0; i < s->nmerges; i++) {
        area_t m = s->merges[i];
        int *lo = columns ? &m.c0 : &m.r0, *hi = columns ? &m.c1 : &m.r1;
        if (n > 0) { if (*lo >= at) *lo += n; if (*hi >= at) *hi += n; }
        else {
            int end = at - n;                                        /* (past the last that went) */
            if (*lo >= at && *hi < end) continue;
            *lo = *lo >= end ? *lo + n : least(*lo, at);
            *hi = *hi >= end ? *hi + n : least(*hi, at - 1);
        }
        if (*lo > last) continue;
        *hi = least(*hi, last);
        if (m.r0 != m.r1 || m.c0 != m.c1) s->merges[k++] = m;
    }
    s->nmerges = k;
}

/* ── charts ── */

static void keep_charts(book_t* b, int s) {
    rec_t* r = keep(b, R_CHARTS, s, -1, -1);
    if (!r) return;
    r->charts.c = charts_copy(b->sheet[s]);
    r->charts.n = b->sheet[s]->ncharts;
    b->group->bytes += (size_t)r->charts.n * sizeof(chart_t);
}
int sheet_add_chart(sheet_t* s, const chart_t* c) {
    if (s->ncharts == CHARTS_MAX) return -1;
    s->charts = (chart_t*)grown(s->charts, (size_t)(s->ncharts + 1) * sizeof(chart_t));
    s->charts[s->ncharts] = *c;
    return s->ncharts++;
}
int book_add_chart(book_t* b, int s, const chart_t* c) {
    if (b->sheet[s]->ncharts == CHARTS_MAX) return -1;
    book_begin(b);
    keep_charts(b, s);
    int i = sheet_add_chart(b->sheet[s], c);
    book_end(b);
    return i;
}
void book_set_chart(book_t* b, int s, int i, const chart_t* c) {
    sheet_t* t = b->sheet[s];
    if (i < 0 || i >= t->ncharts) return;
    book_begin(b);
    keep_charts(b, s);
    t->charts[i] = *c;
    book_end(b);
}
void book_remove_chart(book_t* b, int s, int i) {
    sheet_t* t = b->sheet[s];
    if (i < 0 || i >= t->ncharts) return;
    book_begin(b);
    keep_charts(b, s);
    memmove(&t->charts[i], &t->charts[i + 1], (size_t)(t->ncharts - i - 1) * sizeof(chart_t));
    t->ncharts--;
    book_end(b);
}
static int line_follows(int* lo, int* hi, int at, int n, int last) { /* 0: none of them is left */
    if (!*lo && *hi == last) return 1;                               /* (all of them) */
    if (n > 0) { if (*lo >= at) *lo += n; if (*hi >= at && *hi < last) *hi += n; }
    else {
        int end = at - n;
        if (*lo >= at && *hi < end) return 0;
        *lo = *lo >= end ? *lo + n : least(*lo, at);
        *hi = *hi >= end ? *hi + n : least(*hi, at - 1);
    }
    *hi = least(*hi, last);
    return *lo <= last;
}
static void area_follows(area_t* a, int s, int columns, int at, int n) {
    if (a->sheet == s && !line_follows(columns ? &a->c0 : &a->r0, columns ? &a->c1 : &a->r1, at, n, columns ? COLS_MAX - 1 : ROWS_MAX - 1)) a->sheet = -1;
}
/* a series whose numbers are gone is gone too */
static void series_left(chart_t* c) {
    int k = 0;
    for (int i = 0; i < c->n; i++) if (c->s[i].vals.sheet >= 0) { if (k != i) c->s[k] = c->s[i]; k++; }
    c->n = k;
}
/* n rows (or columns) came (n > 0) or went (n < 0) at `at` of sheet s */
static void charts_follow(book_t* b, int s, int columns, int at, int n) {
    for (int i = 0; i < b->nsheets; i++) for (int k = 0; k < b->sheet[i]->ncharts; k++) {
        chart_t* c = &b->sheet[i]->charts[k];
        for (int j = 0; j < c->n; j++) { area_follows(&c->s[j].name, s, columns, at, n); area_follows(&c->s[j].cats, s, columns, at, n); area_follows(&c->s[j].vals, s, columns, at, n); }
        series_left(c);
        if (i != s) continue;
        int *p = columns ? &c->col : &c->row, *d = columns ? &c->dx : &c->dy, last = columns ? COLS_MAX - 1 : ROWS_MAX - 1;
        if (n > 0) { if (*p >= at) *p = least(*p + n, last); }
        else if (*p >= at - n) *p += n;
        else if (*p >= at) { *p = at; *d = 0; }
    }
}
/* sheet `from` was removed (to -1) or moved; or one came at `to` (from -1) */
static void area_sheets(area_t* a, int from, int to) {
    if (a->sheet < 0) return;
    if (a->sheet == from) { a->sheet = to; return; }
    if (from >= 0 && a->sheet > from) a->sheet--;
    if (to >= 0 && a->sheet >= to) a->sheet++;
}
static void charts_sheets(book_t* b, int from, int to) {
    for (int i = 0; i < b->nsheets; i++) for (int k = 0; k < b->sheet[i]->ncharts; k++) {
        chart_t* c = &b->sheet[i]->charts[k];
        for (int j = 0; j < c->n; j++) { area_sheets(&c->s[j].name, from, to); area_sheets(&c->s[j].cats, from, to); area_sheets(&c->s[j].vals, from, to); }
        series_left(c);
    }
}
/* the cells of `from` went to sheet s, drow and dcol away */
static int area_went(area_t* a, area_t from, int s, int drow, int dcol) {
    if (a->sheet != from.sheet || a->r0 < from.r0 || a->r1 > from.r1 || a->c0 < from.c0 || a->c1 > from.c1) return 0;
    *a = (area_t){ s, a->r0 + drow, a->c0 + dcol, a->r1 + drow, a->c1 + dcol };
    return 1;
}
static void charts_went(book_t* b, area_t from, int s, int drow, int dcol) {
    for (int i = 0; i < b->nsheets; i++) for (int k = 0, kept = 0; k < b->sheet[i]->ncharts; k++) {
        chart_t c = b->sheet[i]->charts[k];
        int did = 0;
        for (int j = 0; j < c.n; j++) did |= area_went(&c.s[j].name, from, s, drow, dcol) | area_went(&c.s[j].cats, from, s, drow, dcol) | area_went(&c.s[j].vals, from, s, drow, dcol);
        if (!did) continue;
        if (!kept++) keep_charts(b, i);
        b->sheet[i]->charts[k] = c;
    }
}

/* ── sheets ── */

int book_find_sheet(const book_t* b, const char* name, size_t n) {
    char t[SHEET_NAME * 2];
    if (n >= sizeof(t)) return -1;
    memcpy(t, name, n);
    t[n] = 0;
    for (int i = 0; i < b->nsheets; i++) if (!text_cmp(b->sheet[i]->name, t)) return i;
    return -1;
}
static int fit_name(const char* name, char* out) {                   /* no []:*?/\ and not too long; 0: nothing is left */
    size_t n = 0;
    for (const char* p = name; *p && n < SHEET_NAME - 1; p++) if (!strchr("[]:*?/\\", *p) && (unsigned char)*p >= 32 && (n || (*p != ' ' && *p != '\''))) out[n++] = *p;
    while (n && ((out[n - 1] & 0xC0) == 0x80 || (out[n - 1] & 0x80))) {     /* (not half a letter at the end) */
        size_t k = n - 1;
        while (k && (out[k] & 0xC0) == 0x80) k--;
        unsigned char c = (unsigned char)out[k];
        size_t l = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
        if (k + l == n) break;
        n = k;
    }
    while (n && (out[n - 1] == ' ' || out[n - 1] == '\'')) n--;
    out[n] = 0;
    return n > 0;
}
static int sheets_all(book_t* b, void (*f)(node_t*, int, int), int from, int to) {
    for (int i = 0; i < b->nsheets; i++) for (int r = 0; r < b->sheet[i]->rows; r++) {
        row_t* w = row_at(b->sheet[i], r);
        if (!w) { r |= ROW_BLOCK - 1; continue; }
        for (uint32_t k = 0; k < w->n; k++) if (w->c[k].f) f(w->c[k].f, from, to);
    }
    return 0;
}
static void put_in(node_t* n, int at, int unused) {                  /* a sheet came at `at` */
    (void)unused;
    if ((n->kind == N_REF || n->kind == N_AREA) && n->sheet >= at) n->sheet++;
    for (int i = 0; i < n->n; i++) put_in(n->a[i], at, 0);
}
int book_add_sheet(book_t* b, const char* name, int at) {
    if (b->nsheets == SHEETS_MAX) return -1;
    char t[SHEET_NAME], u[SHEET_NAME + 16];
    if (!name || !fit_name(name, t)) for (int i = b->nsheets + 1; ; i++) { snprintf(t, sizeof(t), "Sheet%d", i); if (book_find_sheet(b, t, strlen(t)) < 0) break; }
    snprintf(u, sizeof(u), "%s", t);
    for (int i = 2; book_find_sheet(b, u, strlen(u)) >= 0; i++) { t[24] = 0; char v[SHEET_NAME]; fit_name(t, v); snprintf(u, sizeof(u), "%s (%d)", v, i); }
    if (at < 0 || at > b->nsheets) at = b->nsheets;
    book_begin(b);
    keep_sheets(b);
    memmove(&b->sheet[at + 1], &b->sheet[at], (size_t)(b->nsheets - at) * sizeof(b->sheet[0]));
    b->sheet[at] = sheet_new(u);
    b->nsheets++;
    if (at < b->nsheets - 1) { sheets_all(b, put_in, at, 0); charts_sheets(b, -1, at); }
    if (!b->quiet) b->active = at;
    book_end(b);
    return at;
}
int book_remove_sheet(book_t* b, int s) {
    if (b->nsheets < 2 || s < 0 || s >= b->nsheets) return -1;
    book_begin(b);
    keep_sheets(b);
    sheet_free(b->sheet[s]);
    memmove(&b->sheet[s], &b->sheet[s + 1], (size_t)(b->nsheets - s - 1) * sizeof(b->sheet[0]));
    b->nsheets--;
    sheets_all(b, formula_sheets, s, -1);
    charts_sheets(b, s, -1);
    if (b->active > s || b->active == b->nsheets) b->active--;
    book_end(b);
    return 0;
}
int book_move_sheet(book_t* b, int s, int to) {
    if (s < 0 || to < 0 || s >= b->nsheets || to >= b->nsheets) return -1;
    if (s == to) return 0;
    book_begin(b);
    keep_sheets(b);
    sheet_t* m = b->sheet[s];
    memmove(&b->sheet[s], &b->sheet[s + 1], (size_t)(b->nsheets - s - 1) * sizeof(b->sheet[0]));
    memmove(&b->sheet[to + 1], &b->sheet[to], (size_t)(b->nsheets - 1 - to) * sizeof(b->sheet[0]));
    b->sheet[to] = m;
    sheets_all(b, formula_sheets, s, to);
    charts_sheets(b, s, to);
    b->active = to;
    book_end(b);
    return 0;
}
int book_rename_sheet(book_t* b, int s, const char* name) {
    char t[SHEET_NAME];
    if (!fit_name(name, t)) return -1;
    int is = book_find_sheet(b, t, strlen(t));
    if (is >= 0 && is != s) return -1;
    book_begin(b);
    rec_t* r = keep(b, R_NAME, s, 0, 0);
    if (r) r->name = need_str(b->sheet[s]->name, strlen(b->sheet[s]->name));
    memcpy(b->sheet[s]->name, t, sizeof(t));
    book_end(b);
    return 0;
}

/* ── styles ── */

static int same_style(const style_t* a, const style_t* b) {
    return !strcmp(a->fmt, b->fmt) && a->color == b->color && a->fill == b->fill && a->flags == b->flags && a->align == b->align && a->border == b->border && a->size == b->size;
}
int book_style(book_t* b, const style_t* st) {
    for (int i = b->nstyles - 1; i >= 0; i--) if (same_style(&b->styles[i], st)) return i;
    if (b->nstyles == 65535) return 0;
    if (b->nstyles == b->styles_cap) { b->styles_cap *= 2; b->styles = (style_t*)grown(b->styles, (size_t)b->styles_cap * sizeof(style_t)); }
    b->styles[b->nstyles] = *st;
    return b->nstyles++;
}
static int style_no(const sheet_t* s, int row, int col) {
    const cell_t* c = sheet_at(s, row, col);
    return c ? c->style : s->colstyle ? s->colstyle[col] : 0;
}
const style_t* book_style_at(const book_t* b, int s, int row, int col) { int n = style_no(b->sheet[s], row, col); return &b->styles[n < b->nstyles ? n : 0]; }
void book_set_style(book_t* b, int s, int row, int col, int style) {
    if (style_no(b->sheet[s], row, col) == style) return;
    book_begin(b);
    int was = sheet_at(b->sheet[s], row, col) != NULL;
    cell_t* c = sheet_make(b->sheet[s], row, col);
    if (c) {
        rec_t* r = keep(b, R_STYLE, s, row, col);
        if (r) { r->v = c->style; r->was = (uint8_t)was; }
        c->style = (uint16_t)style;
    }
    book_end(b);
}
static style_t restyled(style_t t, int what, uint32_t v, const char* fmt) {
    switch (what) {
    case SF_FLAG_ON: t.flags |= (uint8_t)v; break;
    case SF_FLAG_OFF: t.flags &= (uint8_t)~v; break;
    case SF_ALIGN: t.align = (uint8_t)v; break;
    case SF_COLOR: t.color = v; break;
    case SF_FILL: t.fill = v; break;
    case SF_BORDER: t.border = (uint8_t)v; break;
    case SF_SIZE: t.size = (uint8_t)v; break;
    case SF_FMT: snprintf(t.fmt, sizeof(t.fmt), "%s", fmt); break;
    case SF_PLAIN: t = PLAIN; break;
    }
    return t;
}
void book_restyle(book_t* b, area_t a, int what, uint32_t v, const char* fmt) {
    sheet_t* s = b->sheet[a.sheet];
    book_begin(b);
    int whole = a.r0 == 0 && a.r1 == ROWS_MAX - 1;
    if (whole) for (int c = a.c0; c <= a.c1; c++) {                  /* the columns themselves: also what is written there later */
        if (!s->colstyle) s->colstyle = (uint16_t*)need(COLS_MAX * 2);
        rec_t* r = keep(b, R_COLSTYLE, a.sheet, 0, c);
        if (r) r->v = s->colstyle[c];
        style_t t = restyled(b->styles[s->colstyle[c]], what, v, fmt);
        s->colstyle[c] = (uint16_t)book_style(b, &t);
    }
    if (a.c0 == 0 && a.c1 == COLS_MAX - 1) a.c1 = most(s->cols, 26) - 1;
    for (int r = a.r0; r <= (whole ? s->rows - 1 : a.r1); r++) {
        row_t* w = row_at(s, r);
        if (whole && (!w || !w->n)) continue;
        for (int c = a.c0; c <= a.c1; c++) {
            if (whole && !sheet_at(s, r, c)) continue;
            style_t t = restyled(*book_style_at(b, a.sheet, r, c), what, v, fmt);
            book_set_style(b, a.sheet, r, c, book_style(b, &t));
        }
    }
    book_end(b);
}
int col_width(const sheet_t* s, int col) { return s->widths && s->widths[col] ? s->widths[col] : COL_W; }
int row_height(const sheet_t* s, int row) { return s->heights && s->heights[row] ? s->heights[row] : ROW_H; }
void book_set_width(book_t* b, int s, int col, int px) {
    sheet_t* t = b->sheet[s];
    px = px < 8 ? 8 : px > 1200 ? 1200 : px;
    if (px == col_width(t, col)) return;
    book_begin(b);
    if (!t->widths) t->widths = (uint16_t*)need(COLS_MAX * 2);
    rec_t* r = keep(b, R_WIDTH, s, 0, col);
    if (r) r->v = t->widths[col];
    t->widths[col] = (uint16_t)px;
    book_end(b);
}
void book_set_height(book_t* b, int s, int row, int px) {
    sheet_t* t = b->sheet[s];
    px = px < 8 ? 8 : px > 250 ? 250 : px;
    if (px == row_height(t, row)) return;
    book_begin(b);
    if (!t->heights) t->heights = (uint8_t*)need(ROWS_MAX);
    rec_t* r = keep(b, R_HEIGHT, s, row, 0);
    if (r) r->v = t->heights[row];
    t->heights[row] = (uint8_t)px;
    book_end(b);
}

/* ── what cells hold ── */

#define SET(...) do { book_begin(b); cell_t* c = change(b, s, row, col); if (c) { __VA_ARGS__; } book_end(b); } while (0)
void book_set_num(book_t* b, int s, int row, int col, double v)      { SET(c->type = isfinite(v) ? V_NUM : V_ERR; c->err = E_NUM; c->num = v); }
void book_set_bool(book_t* b, int s, int row, int col, int v)        { SET(c->type = V_BOOL; c->num = v != 0); }
void book_set_err(book_t* b, int s, int row, int col, int err)       { SET(c->type = V_ERR; c->err = (uint8_t)err); }
void book_set_str(book_t* b, int s, int row, int col, const char* v) { SET(c->type = V_STR; c->str = need_str(v, strlen(v))); }
int book_set_formula(book_t* b, int s, int row, int col, const char* text) {
    node_t* f = formula_parse(b, s, text, '.', NULL, 0, NULL);
    if (!f) {
        char* t = (char*)need(strlen(text) + 2);
        t[0] = '=';
        strcpy(t + 1, text);
        book_set_str(b, s, row, col, t);
        free(t);
        return -1;
    }
    SET(c->f = f);
    return 0;
}

int book_type(book_t* b, int s, int row, int col, const char* text, char* err, size_t cap, int* at) {
    char fmt[48];
    double v;
    const style_t* st = book_style_at(b, s, row, col);
    if (!*text) { if (sheet_at(b->sheet[s], row, col)) book_clear(b, (area_t){ s, row, col, row, col }, 0); return 0; }
    if (*text == '\'') { book_set_str(b, s, row, col, text + 1); return 0; }
    if (*text == '=' && text[1]) {
        node_t* f = formula_parse(b, s, text + 1, b->decimal, err, cap, at);
        if (!f) { if (at) ++*at; return -1; }
        snprintf(fmt, sizeof(fmt), "%s", *st->fmt ? "" : formula_format(b, s, f));
        book_begin(b);
        cell_t* c = change(b, s, row, col);
        if (c) c->f = f; else formula_free(f);
        if (*fmt) { style_t t = *book_style_at(b, s, row, col); strcpy(t.fmt, fmt); book_set_style(b, s, row, col, book_style(b, &t)); }
        book_end(b);
        return 0;
    }
    if (!strcmp(st->fmt, "@")) { book_set_str(b, s, row, col, text); return 0; }     /* (a cell for texts) */
    if (num_parse(text, b->decimal, &v, fmt, sizeof(fmt))) {
        if (!*fmt && strchr(st->fmt, '%')) v /= 100;                 /* (5 in a cell of percents: 5%) */
        int look = *fmt && (!*st->fmt || (fmt_is_date(fmt) && !fmt_is_date(st->fmt)));
        book_begin(b);
        if (look) { style_t t = *st; strcpy(t.fmt, fmt); book_set_style(b, s, row, col, book_style(b, &t)); }
        book_set_num(b, s, row, col, v);
        book_end(b);
        return 0;
    }
    static const char* const T[] = { "TRUE", "VRAI", "FALSE", "FAUX" };
    for (int i = 0; i < 4; i++) if (!strcasecmp(text, T[i])) { book_set_bool(b, s, row, col, i < 2); return 0; }
    int e = err_of(text, strlen(text));
    if (e) book_set_err(b, s, row, col, e);
    else book_set_str(b, s, row, col, text);
    return 0;
}

void book_clear(book_t* b, area_t a, int styles_too) {
    sheet_t* s = b->sheet[a.sheet];
    book_begin(b);
    if (styles_too) book_unmerge(b, a);
    for (int r = a.r0; r <= a.r1 && r < s->rows; r++) {
        row_t* w = row_at(s, r);
        if (!w) { r |= ROW_BLOCK - 1; continue; }
        for (uint32_t i = col_in(w, a.c0); i < w->n && w->c[i].col <= a.c1; i++) {
            cell_t* c = &w->c[i];
            int col = c->col;
            if (c->type != V_EMPTY || c->f) change(b, a.sheet, r, col);
            if (styles_too) book_set_style(b, a.sheet, r, col, 0);
        }
    }
    book_end(b);
}

void book_calc(book_t* b, int s, int row, int col) {
    cell_t* c = sheet_at(b->sheet[s], row, col);
    if (c && c->f && c->done != b->now) formula_run(b, s, row, col, c);
}
void book_show(book_t* b, int s, int row, int col, char* out, size_t cap) {
    if (cap) *out = 0;
    book_calc(b, s, row, col);
    const cell_t* c = sheet_at(b->sheet[s], row, col);
    if (!c || !cap) return;
    const char* f = book_style_at(b, s, row, col)->fmt;
    switch (c->type) {
    case V_NUM: num_format(f, c->num, b->decimal, out, cap, NULL); break;
    case V_STR: if (*f && strchr(f, '@')) str_format(f, c->str, out, cap); else snprintf(out, cap, "%s", c->str); break;
    case V_BOOL: snprintf(out, cap, "%s", c->num ? "TRUE" : "FALSE"); break;
    case V_ERR: snprintf(out, cap, "%s", err_name(c->err)); break;
    }
}
char* book_edit_text(book_t* b, int s, int row, int col) {
    const cell_t* c = sheet_at(b->sheet[s], row, col);
    char t[64] = "", f[48];
    double v;
    if (!c) return need_str("", 0);
    if (c->f) {
        char *x = formula_text(b, s, c->f, b->decimal), *r = (char*)need(strlen(x) + 2);
        r[0] = '=';
        strcpy(r + 1, x);
        free(x);
        return r;
    }
    const char* fmt = book_style_at(b, s, row, col)->fmt;
    switch (c->type) {
    case V_NUM:
        if (fmt_is_date(fmt) && c->num >= 0 && c->num < 2958466) {
            double sec = c->num * 86400;
            int has_s = fabs(sec / 60 - floor(sec / 60 + 0.5)) > 1e-6, day = c->num >= 1, time = c->num != floor(c->num);
            num_format(!day ? (has_s ? "hh:mm:ss" : "hh:mm") : !time ? "yyyy-mm-dd" : has_s ? "yyyy-mm-dd hh:mm:ss" : "yyyy-mm-dd hh:mm", c->num, b->decimal, t, sizeof(t), NULL);
        } else if (strchr(fmt, '%')) { num_general(strtod((snprintf(t, sizeof(t), "%.15g", c->num * 100), t), NULL), b->decimal, t, sizeof(t) - 1); strcat(t, "%"); }
        else num_general(c->num, b->decimal, t, sizeof(t));
        return need_str(t, strlen(t));
    case V_BOOL: return need_str(c->num ? "TRUE" : "FALSE", c->num ? 4 : 5);
    case V_ERR: return need_str(err_name(c->err), strlen(err_name(c->err)));
    case V_STR: {
        int quote = *c->str == '\'' || (*c->str == '=' && c->str[1]) || !*c->str || err_of(c->str, strlen(c->str)) || !strcasecmp(c->str, "true") || !strcasecmp(c->str, "false") ||
                    !strcasecmp(c->str, "vrai") || !strcasecmp(c->str, "faux") || (strcmp(fmt, "@") && num_parse(c->str, b->decimal, &v, f, sizeof(f)));
        char* r = (char*)need(strlen(c->str) + 2);
        if (quote) *r = '\'';
        strcpy(r + quote, c->str);
        return r;
    }
    }
    return need_str("", 0);
}

/* ── rows and columns ── */

static void follow_all(book_t* b, int s, int columns, int at, int n) {
    for (int i = 0; i < b->nsheets; i++) for (int r = 0; r < b->sheet[i]->rows; r++) {
        row_t* w = row_at(b->sheet[i], r);
        if (!w) { r |= ROW_BLOCK - 1; continue; }
        for (uint32_t k = 0; k < w->n; k++) if (w->c[k].f) formula_follow(w->c[k].f, i, s, columns, at, n);
    }
}
static row_t* row_make(sheet_t* s, int row) {
    if (!s->block[row / ROW_BLOCK]) s->block[row / ROW_BLOCK] = (row_t*)need(ROW_BLOCK * sizeof(row_t));
    return &s->block[row / ROW_BLOCK][row % ROW_BLOCK];
}
static int in_row(const row_t* r) { for (uint32_t i = 0; r && i < r->n; i++) if (r->c[i].type != V_EMPTY || r->c[i].f) return 1; return 0; }
int book_insert_rows(book_t* b, int s, int at, int n) {
    sheet_t* t = b->sheet[s];
    if (n < 1 || at < 0 || at + n > ROWS_MAX) return -1;
    for (int r = ROWS_MAX - n; r < t->rows; r++) if (in_row(row_at(t, r))) return -1;
    book_begin(b);
    keep_sheets(b);
    for (int r = t->rows - 1; r >= at; r--) {
        row_t* w = row_at(t, r);
        if (!w || !w->n) continue;
        if (r + n < ROWS_MAX) { *row_make(t, r + n) = *w; memset(w, 0, sizeof(*w)); } else row_free(w);
    }
    if (at < t->rows) t->rows = least(t->rows + n, ROWS_MAX);
    if (t->heights) { memmove(t->heights + at + n, t->heights + at, (size_t)(ROWS_MAX - at - n)); memset(t->heights + at, 0, (size_t)n); }
    follow_all(b, s, 0, at, n);
    merges_follow(t, 0, at, n);
    charts_follow(b, s, 0, at, n);
    if (at) {                                                        /* they look as the row above does */
        for (int c = 0; c < t->cols; c++) {
            int st = style_no(t, at - 1, c);
            if (st != (t->colstyle ? t->colstyle[c] : 0)) for (int i = 0; i < n; i++) sheet_make(t, at + i, c)->style = (uint16_t)st;
        }
    }
    if (b->group) b->group->where = (area_t){ s, at, 0, at + n - 1, COLS_MAX - 1 };
    book_end(b);
    return 0;
}
int book_delete_rows(book_t* b, int s, int at, int n) {
    sheet_t* t = b->sheet[s];
    if (n < 1 || at < 0 || at + n > ROWS_MAX) return -1;
    book_begin(b);
    keep_sheets(b);
    for (int r = at; r < t->rows; r++) {
        row_t* w = row_at(t, r);
        if (w && w->n) {
            if (r < at + n) row_free(w);
            else { row_t* d = row_make(t, r - n); row_free(d); *d = *w; memset(w, 0, sizeof(*w)); }
        }
    }
    if (t->rows > at) t->rows = most(at, t->rows - n);
    if (t->heights) { memmove(t->heights + at, t->heights + at + n, (size_t)(ROWS_MAX - at - n)); memset(t->heights + ROWS_MAX - n, 0, (size_t)n); }
    follow_all(b, s, 0, at, -n);
    merges_follow(t, 0, at, -n);
    charts_follow(b, s, 0, at, -n);
    if (b->group) b->group->where = (area_t){ s, at, 0, at + n - 1, COLS_MAX - 1 };
    book_end(b);
    return 0;
}
int book_insert_cols(book_t* b, int s, int at, int n) {
    sheet_t* t = b->sheet[s];
    if (n < 1 || at < 0 || at + n > COLS_MAX) return -1;
    if (t->cols > COLS_MAX - n) return -1;
    book_begin(b);
    keep_sheets(b);
    for (int r = 0; r < t->rows; r++) {
        row_t* w = row_at(t, r);
        if (!w) { r |= ROW_BLOCK - 1; continue; }
        for (uint32_t i = col_in(w, at); i < w->n; i++) w->c[i].col = (uint16_t)(w->c[i].col + n);
    }
    if (at < t->cols) t->cols += n;
    uint16_t* v[2] = { t->widths, t->colstyle };
    for (int i = 0; i < 2; i++) if (v[i]) {
        memmove(v[i] + at + n, v[i] + at, (size_t)(COLS_MAX - at - n) * 2);
        for (int k = 0; k < n; k++) v[i][at + k] = at ? v[i][at - 1] : 0;
    }
    follow_all(b, s, 1, at, n);
    merges_follow(t, 1, at, n);
    charts_follow(b, s, 1, at, n);
    if (at) for (int r = 0; r < t->rows; r++) {
        int st = style_no(t, r, at - 1);
        if (st != (t->colstyle ? t->colstyle[at] : 0)) for (int i = 0; i < n; i++) sheet_make(t, r, at + i)->style = (uint16_t)st;
    }
    if (b->group) b->group->where = (area_t){ s, 0, at, ROWS_MAX - 1, at + n - 1 };
    book_end(b);
    return 0;
}
int book_delete_cols(book_t* b, int s, int at, int n) {
    sheet_t* t = b->sheet[s];
    if (n < 1 || at < 0 || at + n > COLS_MAX) return -1;
    book_begin(b);
    keep_sheets(b);
    for (int r = 0; r < t->rows; r++) {
        row_t* w = row_at(t, r);
        if (!w) { r |= ROW_BLOCK - 1; continue; }
        if (!w->n) continue;
        uint32_t i = col_in(w, at), e = col_in(w, at + n);
        for (uint32_t k = i; k < e; k++) cell_empty(&w->c[k]);
        memmove(&w->c[i], &w->c[e], (w->n - e) * sizeof(cell_t));
        w->n -= e - i;
        for (; i < w->n; i++) w->c[i].col = (uint16_t)(w->c[i].col - n);
    }
    if (t->cols > at) t->cols = most(at, t->cols - n);
    uint16_t* v[2] = { t->widths, t->colstyle };
    for (int i = 0; i < 2; i++) if (v[i]) { memmove(v[i] + at, v[i] + at + n, (size_t)(COLS_MAX - at - n) * 2); memset(v[i] + COLS_MAX - n, 0, (size_t)n * 2); }
    follow_all(b, s, 1, at, -n);
    merges_follow(t, 1, at, -n);
    charts_follow(b, s, 1, at, -n);
    if (b->group) b->group->where = (area_t){ s, 0, at, ROWS_MAX - 1, at + n - 1 };
    book_end(b);
    return 0;
}

/* ── copied ── */

book_t* book_clip(const book_t* b, area_t a) {
    book_t* c = bare();
    c->decimal = b->decimal;
    c->styles = (style_t*)grown(c->styles, (size_t)b->styles_cap * sizeof(style_t));
    memcpy(c->styles, b->styles, (size_t)b->nstyles * sizeof(style_t));
    c->styles_cap = b->styles_cap;
    c->nstyles = b->nstyles;
    c->nsheets = b->nsheets;
    c->active = a.sheet;
    c->quiet = 1;
    for (int i = 0; i < b->nsheets; i++) c->sheet[i] = sheet_new(b->sheet[i]->name);
    const sheet_t* s = b->sheet[a.sheet];
    sheet_t* t = c->sheet[a.sheet];
    if (s->colstyle) { t->colstyle = (uint16_t*)need(COLS_MAX * 2); memcpy(t->colstyle, s->colstyle, COLS_MAX * 2); }
    for (int r = a.r0; r <= a.r1 && r < s->rows; r++) {
        const row_t* w = row_at(s, r);
        if (!w) { r |= ROW_BLOCK - 1; continue; }
        for (uint32_t i = col_in(w, a.c0); i < w->n && w->c[i].col <= a.c1; i++) *sheet_make(t, r, w->c[i].col) = cell_dup(&w->c[i]);
    }
    for (int i = 0; i < s->nmerges; i++) if (meet(&s->merges[i], &a)) add_merge(t, s->merges[i]);
    return c;
}

/* the merged cells of `from`, which are all in it, there too: dr and dc away */
static void merges_over(book_t* b, const sheet_t* f, area_t from, int s, int dr, int dc) {
    for (int i = 0, kept = 0; i < f->nmerges; i++) {
        area_t m = f->merges[i];
        if (m.r0 < from.r0 || m.c0 < from.c0 || m.r1 > from.r1 || m.c1 > from.c1) continue;
        m = (area_t){ s, m.r0 + dr, m.c0 + dc, m.r1 + dr, m.c1 + dc };
        if (m.r1 >= ROWS_MAX || m.c1 >= COLS_MAX) continue;
        if (!kept++) keep_merges(b, (area_t){ s, from.r0 + dr, from.c0 + dc, least(from.r1 + dr, ROWS_MAX - 1), least(from.c1 + dc, COLS_MAX - 1) });
        add_merge(b->sheet[s], m);
    }
}
void book_paste(book_t* b, const book_t* src, area_t from, area_t to, int cut) {
    int h = from.r1 - from.r0 + 1, w = from.c1 - from.c0 + 1, th = to.r1 - to.r0 + 1, tw = to.c1 - to.c0 + 1;
    int down = th >= h && th % h == 0 ? th / h : 1, over = tw >= w && tw % w == 0 ? tw / w : 1;
    if (cut) down = over = 1;
    const sheet_t* f = src->sheet[from.sheet];
    int used_h = least(h, most(1, f->rows - from.r0)), used_w = least(w, most(1, f->cols - from.c0));
    if (h == ROWS_MAX) down = 1;
    if (w == COLS_MAX) over = 1;
    book_begin(b);
    if (cut) {
        int dr = to.r0 - from.r0, dc = to.c0 - from.c0;
        book_clear(b, from, 1);
        for (int i = 0; i < b->nsheets; i++) for (int r = 0; r < b->sheet[i]->rows; r++) {
            row_t* q = row_at(b->sheet[i], r);
            if (!q) { r |= ROW_BLOCK - 1; continue; }
            for (uint32_t k = 0; k < q->n; k++) if (q->c[k].f) {
                node_t* g = formula_copy(q->c[k].f);
                if (formula_moved(g, i, from, to.sheet, dr, dc)) change(b, i, r, q->c[k].col)->f = g; else formula_free(g);
            }
        }
        charts_went(b, from, to.sheet, dr, dc);
    }
    for (int y = 0; y < down; y++) for (int x = 0; x < over; x++) {
        int r0 = to.r0 + y * h, c0 = to.c0 + x * w, dr = r0 - from.r0, dc = c0 - from.c0;
        area_t under = { to.sheet, r0, c0, least(r0 + h, ROWS_MAX) - 1, least(c0 + w, COLS_MAX) - 1 };
        const area_t* in = h == 1 && w == 1 ? sheet_merge(b->sheet[to.sheet], r0, c0) : NULL;
        if (in && (in->r0 != r0 || in->c0 != c0)) continue;          /* (one cell into merged ones: they stay so) */
        if (!in) book_clear(b, under, 1);
        else change(b, to.sheet, r0, c0);
        for (int r = 0; r < used_h && r0 + r < ROWS_MAX; r++) for (int c = 0; c < used_w && c0 + c < COLS_MAX; c++) {
            const cell_t* q = sheet_at(f, from.r0 + r, from.c0 + c);
            int st = style_no(f, from.r0 + r, from.c0 + c);
            if (st) st = book_style(b, &src->styles[st]);
            if (q && (q->type != V_EMPTY || q->f)) {
                cell_t d = cell_dup(q), *o = change(b, to.sheet, r0 + r, c0 + c);
                if (d.f && !cut) formula_shift(d.f, dr, dc);
                if (d.f && cut) {
                    formula_moved(d.f, from.sheet, from, to.sheet, dr, dc);
                    if (from.sheet != to.sheet) formula_home(d.f, from.sheet, to.sheet);
                }
                o->type = d.type; o->err = d.err; o->num = d.num; o->str = d.str; o->f = d.f;
            }
            book_set_style(b, to.sheet, r0 + r, c0 + c, st);
        }
        merges_over(b, f, from, to.sheet, dr, dc);
    }
    book_end(b);
}

/* ── a pattern gone on with ── */

/* "Item 9": the 9; where it starts, or -1 */
static int tail_number(const char* s, double* v) {
    size_t n = strlen(s), i = n;
    while (i && isdigit((unsigned char)s[i - 1])) i--;
    if (i == n || n - i > 15 || i == 0) return -1;
    *v = strtod(s + i, NULL);
    return (int)i;
}
static void fill_line(book_t* b, int s, const int (*src)[2], int n, const int (*dst)[2], int m, int backwards) {
    /* src in its order, dst away from it (backwards: from its first, the other way) */
    cell_t* v = (cell_t*)need((size_t)n * sizeof(cell_t));
    int* st = (int*)need((size_t)n * sizeof(int));
    int nums = 0, others = 0, dates = 0;
    for (int i = 0; i < n; i++) {
        const cell_t* c = sheet_at(b->sheet[s], src[i][0], src[i][1]);
        if (c) v[i] = cell_dup(c);
        st[i] = style_no(b->sheet[s], src[i][0], src[i][1]);
        if (v[i].type == V_NUM && !v[i].f) { nums++; dates += fmt_is_date(b->styles[st[i]].fmt); }
        else others++;
    }
    double first = 0, step = 0;
    int series = nums == n && (n > 1 || dates);
    if (series) {                                                    /* the straight line through them */
        double sx = 0, sy = 0, sxy = 0, sxx = 0;
        for (int i = 0; i < n; i++) { sx += i; sy += v[i].num; }
        for (int i = 0; i < n; i++) { sxy += (i - sx / n) * (v[i].num - sy / n); sxx += (i - sx / n) * (i - sx / n); }
        step = n > 1 ? sxy / sxx : v[0].num < 1 ? 1.0 / 24 : 1;
        first = sy / n - step * sx / n;
        int even = 1;
        for (int i = 1; i < n; i++) if (fabs(v[i].num - v[i - 1].num - (v[1].num - v[0].num)) > 1e-9 * (fabs(v[i].num) + 1)) even = 0;
        if (even && n > 1) { step = v[1].num - v[0].num; first = v[0].num; }
    }
    int list = -1, at0 = 0, lstep = 1;                               /* Mon Tue Wed */
    if (others == n && !v[0].f && v[0].type == V_STR && num_name(v[0].str, &list, &at0)) {
        int l2, k;
        if (n > 1) {
            if (v[1].f || v[1].type != V_STR || !num_name(v[1].str, &l2, &k) || l2 != list) list = -1;
            else lstep = k - at0;
        }
        for (int i = 0; i < n && list >= 0; i++) {
            int len = list < 2 ? 7 : 12;
            if (v[i].f || v[i].type != V_STR || !num_name(v[i].str, &l2, &k) || l2 != list || ((at0 + i * lstep) % len + len) % len != k) list = -1;
        }
    } else list = -1;
    for (int j = 0; j < m; j++) {
        int i = backwards ? n - 1 - j % n : j % n, turn = j / n + 1;
        long pos = backwards ? -(long)j - 1 : (long)n + j;
        int r = dst[j][0], c = dst[j][1];
        cell_t* o = change(b, s, r, c);
        double t;
        int k;
        if (series) { o->type = V_NUM; char u[40]; snprintf(u, sizeof(u), "%.13g", first + step * (double)pos); o->num = strtod(u, NULL); }
        else if (list >= 0) {
            int len = list < 2 ? 7 : 12;
            const char* w = num_name_at(list, (int)(((at0 + pos * lstep) % len + len) % len));
            o->type = V_STR;
            o->str = need_str(w, strlen(w));
        } else if (v[i].f) { o->f = formula_copy(v[i].f); formula_shift(o->f, r - src[i][0], c - src[i][1]); }
        else if (v[i].type == V_STR && (k = tail_number(v[i].str, &t)) >= 0) {
            char u[40];
            double q = t + (backwards ? -1 : 1) * turn * (n > 1 ? n : 1);
            /* (A1 A2 -> A3 A4: each goes on by as many as there are) */
            if (q < 0) q = -q;
            int width = 0;
            for (const char* z = v[i].str + k; *z == '0' && z[1]; z++) width = (int)strlen(v[i].str + k);
            snprintf(u, sizeof(u), "%0*.0f", width, q);
            o->type = V_STR;
            o->str = (char*)need((size_t)k + strlen(u) + 1);
            memcpy(o->str, v[i].str, (size_t)k);
            strcpy(o->str + k, u);
        } else {
            cell_t d = cell_dup(&v[i]);
            o->type = d.type; o->err = d.err; o->num = d.num; o->str = d.str;
        }
        book_set_style(b, s, r, c, st[i]);
    }
    for (int i = 0; i < n; i++) cell_empty(&v[i]);
    free(v);
    free(st);
}
int book_fill(book_t* b, area_t from, area_t to) {                   /* -1: merged cells are in the way */
    int rows = from.r1 - from.r0 + 1, cols = from.c1 - from.c0 + 1;
    int vertical = to.r1 > from.r1 || to.r0 < from.r0, backwards = vertical ? to.r0 < from.r0 : to.c0 < from.c0;
    int n = vertical ? rows : cols, m = vertical ? (backwards ? from.r0 - to.r0 : to.r1 - from.r1) : (backwards ? from.c0 - to.c0 : to.c1 - from.c1);
    if (m < 1 || n > 1000000 || m > ROWS_MAX) return 0;
    const sheet_t* in = b->sheet[from.sheet];
    for (int i = 0; i < in->nmerges; i++) if (meet(&in->merges[i], &to)) return -1;
    int (*src)[2] = (int(*)[2])need((size_t)n * sizeof(*src)), (*dst)[2] = (int(*)[2])need((size_t)m * sizeof(*dst));
    book_begin(b);
    for (int k = 0; k < (vertical ? cols : rows); k++) {
        for (int i = 0; i < n; i++) { src[i][0] = from.r0 + (vertical ? i : k); src[i][1] = from.c0 + (vertical ? k : i); }
        for (int j = 0; j < m; j++) {
            int d = backwards ? -1 - j : n + j;
            dst[j][0] = from.r0 + (vertical ? d : k);
            dst[j][1] = from.c0 + (vertical ? k : d);
        }
        fill_line(b, from.sheet, (const int(*)[2])src, n, (const int(*)[2])dst, m, backwards);
    }
    book_end(b);
    free(src);
    free(dst);
    return 0;
}

/* ── sorted, found ── */

typedef struct { cell_t key; int row; } line_t;
static int by_key(const cell_t* a, const cell_t* b, int down) {
    int ea = a->type == V_EMPTY, eb = b->type == V_EMPTY;
    if (ea || eb) return ea - eb;                                    /* (empty ones last, both ways) */
    int ra = a->type == V_ERR ? 9 : a->type, rb = b->type == V_ERR ? 9 : b->type, k;
    if (ra != rb) k = ra - rb;
    else if (a->type == V_STR) k = text_cmp(a->str, b->str);
    else k = a->num < b->num ? -1 : a->num > b->num;
    return down ? -k : k;
}
static void merge(line_t* v, line_t* t, int n, int down) {
    if (n < 2) return;
    int m = n / 2;
    merge(v, t, m, down);
    merge(v + m, t, n - m, down);
    memcpy(t, v, (size_t)m * sizeof(*v));
    for (int i = 0, j = m, k = 0; i < m; k++) {
        if (j < n && by_key(&v[j].key, &t[i].key, down) < 0) v[k] = v[j++]; else v[k] = t[i++];
    }
}
int book_sort(book_t* b, area_t a, int key_col, int down, int header) {
    sheet_t* s = b->sheet[a.sheet];
    if (a.r1 >= s->rows) a.r1 = s->rows - 1;
    if (a.c1 >= s->cols) a.c1 = s->cols - 1;
    a.r0 += header != 0;
    for (int i = 0; i < s->nmerges; i++) if (meet(&s->merges[i], &a)) return -1;
    int n = a.r1 - a.r0 + 1, w = a.c1 - a.c0 + 1;
    if (n < 2 || w < 1) return 0;
    line_t *v = (line_t*)need((size_t)n * sizeof(*v)), *t = (line_t*)need((size_t)n * sizeof(*t));
    for (int i = 0; i < n; i++) {
        book_calc(b, a.sheet, a.r0 + i, key_col);
        const cell_t* c = sheet_at(s, a.r0 + i, key_col);
        v[i].row = a.r0 + i;
        if (c) { v[i].key = *c; if (c->type == V_STR) v[i].key.str = need_str(c->str, strlen(c->str)); }
    }
    merge(v, t, n, down);
    book_t* old = book_clip(b, a);
    book_begin(b);
    for (int i = 0; i < n; i++) {
        if (v[i].key.type == V_STR) free(v[i].key.str);
        if (v[i].row != a.r0 + i) book_paste(b, old, (area_t){ a.sheet, v[i].row, a.c0, v[i].row, a.c1 }, (area_t){ a.sheet, a.r0 + i, a.c0, a.r0 + i, a.c0 }, 0);
    }
    book_end(b);
    book_free(old);
    free(v);
    free(t);
    return 0;
}

static int has(const char* text, const char* what, int whole) {
    if (whole) return !text_cmp(text, what);
    size_t n = strlen(what);
    for (; *text; text++) {
        if ((*text & 0xC0) == 0x80) continue;
        char t[512];
        size_t k = n < sizeof(t) - 1 ? n : sizeof(t) - 1;
        if (strlen(text) < k) return 0;
        memcpy(t, text, k);
        t[k] = 0;
        if (!text_cmp(t, what)) return 1;
    }
    return 0;
}
int book_find(book_t* b, int s, const char* what, int whole, int* row, int* col) {
    sheet_t* t = b->sheet[s];
    if (!*what || !t->rows) return 0;
    int r = *row, c = *col + 1;
    if (r >= t->rows) { r = 0; c = 0; }
    for (int k = 0; k <= t->rows; k++, r = r + 1 < t->rows ? r + 1 : 0, c = 0) {
        for (int i = 0; ; i++) {
            const row_t* w = row_at(t, r);
            if (!w) break;
            uint32_t at = col_in(w, c);
            if (at >= w->n) break;
            c = w->c[at].col;
            char shown[1024];
            book_show(b, s, r, c, shown, sizeof(shown));
            int yes = has(shown, what, whole);
            if (!yes) { char* e = book_edit_text(b, s, r, c); yes = has(e, what, whole); free(e); }
            if (yes) { *row = r; *col = c; return 1; }
            c++;
        }
    }
    return 0;
}
