/* SPDX-License-Identifier: GPL-3.0-or-later */
/* charts: what one is made of, how it follows its cells, .xlsx there and back
 * and as Excel writes them, and what is drawn: all of it inside, no text on
 * another */
#include "../../apps/sheets/chart.h"

static chart_t* one(void) { return &B->sheet[S]->charts[0]; }
static int over(const area_t* a, const char* from, const char* to) { area_t w = area(from, to); return a->sheet == S && a->r0 == w.r0 && a->c0 == w.c0 && a->r1 == w.r1 && a->c1 == w.c1; }
static int nowhere(const area_t* a) { return a->sheet == -1; }
static void table(void) {                                            /* A1:C5: months, two columns of numbers */
    fresh();
    put("A1", "Month"); put("B1", "Sold"); put("C1", "Bought");
    put("A2", "January"); put("A3", "February"); put("A4", "March"); put("A5", "April");
    put("B2", "12"); put("B3", "19"); put("B4", "3"); put("B5", "5"); put("C2", "7"); put("C3", "=B3-8"); put("C4", "-4"); put("C5", "2.5");
}
static chart_t of(const char* from, const char* to, int kind, int across) { chart_t c; ok(!chart_of(B, area(from, to), kind, across, &c), "a chart of it"); return c; }

/* ── a pen that looks at what it is asked for ── */
typedef struct { pen_t p; double w, h; int shapes, lines, texts, bad; struct { double x0, y0, x1, y1; char t[60]; } at[600]; } look_t;
static void within(look_t* k, const double* q, int n, const char* what) {
    for (int i = 0; i < n; i++) if (!isfinite(q[i * 2]) || !isfinite(q[i * 2 + 1]) || q[i * 2] < -1 || q[i * 2 + 1] < -1 || q[i * 2] > k->w + 1 || q[i * 2 + 1] > k->h + 1) { if (k->bad++ < 2) printf("     a %s at %g %g of %g x %g\n", what, q[i * 2], q[i * 2 + 1], k->w, k->h); return; }
}
static void look_shape(pen_t* p, const double* q, int n, uint32_t c) { look_t* k = (look_t*)p; (void)c; k->shapes++; if (n < 3) k->bad++; within(k, q, n, "shape"); }
static void look_line(pen_t* p, const double* q, int n, double wide, uint32_t c) { look_t* k = (look_t*)p; (void)c; (void)wide; k->lines++; if (n < 2) k->bad++; within(k, q, n, "line"); }
static int look_width(int bold, int px, const char* s, int n) { int l = 0; for (int i = 0; i < n; i++) l += ((unsigned char)s[i] & 0xC0) != 0x80; return (l * px * (bold ? 62 : 55) + 50) / 100; }
static void look_text(pen_t* p, double x, double foot, const char* s, int bold, int px, uint32_t c) {
    look_t* k = (look_t*)p;
    double x1 = x + look_width(bold, px, s, (int)strlen(s)), y0 = foot - px * 0.7;
    double q[4] = { x, y0, x1, foot };
    (void)c;
    within(k, q, 2, s);
    for (int i = 0; i < k->texts; i++) if (x < k->at[i].x1 && x1 > k->at[i].x0 && y0 < k->at[i].y1 && foot > k->at[i].y0) { if (!k->bad++) printf("     \"%s\" is over \"%s\" (%g x %g)\n", s, k->at[i].t, k->w, k->h); break; }
    if (k->texts == 600) return;
    k->at[k->texts].x0 = x; k->at[k->texts].y0 = y0; k->at[k->texts].x1 = x1; k->at[k->texts].y1 = foot;
    snprintf(k->at[k->texts++].t, sizeof(k->at[0].t), "%s", s);
}
static look_t g_look;
static look_t* drawn(const chart_t* c, int w, int h) {
    memset(&g_look, 0, sizeof(g_look));
    g_look.p = (pen_t){ look_shape, look_line, look_text, look_width, 0xFFFFFF, 0x191919, 0x5C5C5C, 0xE2E2E2, 0 };
    g_look.w = w; g_look.h = h;
    chart_draw(B, c, w, h, &g_look.p);
    return &g_look;
}
static int says(const look_t* k, const char* t) { int n = 0; for (int i = 0; i < k->texts; i++) n += !strcmp(k->at[i].t, t); return n; }

static uint32_t g_dice = 1;
static int dice(int n) { g_dice = g_dice * 1103515245u + 12345u; return (int)((g_dice >> 16 & 0x7FFF) % (unsigned)n); }

static void charts(void) {
    /* of a table: its first row and column name things, or not */
    table();
    chart_t c = of("A1", "C5", CH_COLUMN, -1);
    ok(c.n == 2 && over(&c.s[0].name, "B1", "B1") && over(&c.s[0].cats, "A2", "A5") && over(&c.s[0].vals, "B2", "B5") && over(&c.s[1].vals, "C2", "C5") && c.legend == LEG_BOTTOM && !*c.title, "columns are its series");
    area_t all; ok(!chart_cells(&c, &all) && over(&all, "A1", "C5") && !chart_across(&c), "all it is made of");
    c = of("A1", "C5", CH_LINE, 1); ok(c.n == 4 && over(&c.s[3].name, "A5", "A5") && over(&c.s[3].cats, "B1", "C1") && over(&c.s[3].vals, "B5", "C5") && chart_across(&c), "rows are");
    c = of("A1", "B5", CH_PIE, -1); ok(c.n == 1 && !strcmp(c.title, "Sold") && c.legend == LEG_RIGHT && over(&c.s[0].cats, "A2", "A5"), "a pie");
    c = of("B2", "C5", CH_COLUMN, -1); ok(c.n == 2 && nowhere(&c.s[0].name) && nowhere(&c.s[0].cats) && over(&c.s[1].vals, "C2", "C5"), "numbers alone");
    c = of("B1", "B5", CH_COLUMN, -1); ok(c.n == 1 && over(&c.s[0].name, "B1", "B1") && over(&c.s[0].vals, "B2", "B5") && c.legend == LEG_NONE, "a column with its name");
    c = of("B1", "C5", CH_POINTS, -1); ok(c.n == 1 && over(&c.s[0].cats, "B2", "B5") && over(&c.s[0].vals, "C2", "C5") && !strcmp(c.title, "Bought"), "points: the first column says how far across");
    put("E1", "Year"); put("F1", "n"); put("E2", "2024"); put("E3", "2025"); put("E4", "2026"); put("F2", "1"); put("F3", "2"); put("F4", "4");
    c = of("E1", "F4", CH_LINE, -1); ok(c.n == 1 && over(&c.s[0].cats, "E2", "E4") && over(&c.s[0].vals, "F2", "F4"), "years are names");
    put("H1", "x"); put("I1", "y"); chart_t none; ok(chart_of(B, area("H1", "I1"), CH_COLUMN, -1, &none) == -1 && chart_of(B, area("M50", "N60"), CH_COLUMN, -1, &none) == -1, "no numbers, no chart");

    /* made, changed, taken back */
    c = of("A1", "C5", CH_COLUMN, -1); c.row = 6; c.col = 1; c.dx = 5;
    area_t w;
    book_saved(B);
    ok(book_add_chart(B, S, &c) == 0 && B->sheet[S]->ncharts == 1 && B->dirty, "added");
    c.kind = CH_BAR; book_set_chart(B, S, 0, &c); ok(one()->kind == CH_BAR, "changed");
    ok(book_undo(B, &w) && one()->kind == CH_COLUMN && w.sheet == S && w.r0 == -1, "undone: no cell was"); ok(book_undo(B, &w) && !B->sheet[S]->ncharts && !B->dirty, "not there yet");
    ok(book_redo(B, NULL) && B->sheet[S]->ncharts == 1 && book_redo(B, NULL) && one()->kind == CH_BAR, "redone");
    book_remove_chart(B, S, 0); ok(!B->sheet[S]->ncharts, "removed"); ok(book_undo(B, NULL) && B->sheet[S]->ncharts == 1, "back");

    /* rows and columns */
    book_insert_rows(B, S, 2, 3); ok(one()->row == 9 && over(&one()->s[0].vals, "B2", "B8") && over(&one()->s[1].name, "C1", "C1"), "rows come in it"); book_undo(B, NULL); ok(one()->row == 6 && over(&one()->s[0].vals, "B2", "B5"), "undone");
    book_delete_rows(B, S, 0, 3); ok(nowhere(&one()->s[0].name) && over(&one()->s[0].vals, "B1", "B2") && one()->row == 3, "rows go"); book_undo(B, NULL);
    book_delete_cols(B, S, 1, 1); ok(one()->n == 1 && over(&one()->s[0].vals, "B2", "B5") && one()->col == 1 && !one()->dx, "a column goes: its series too"); book_undo(B, NULL); ok(one()->n == 2 && one()->dx == 5, "and is back");
    book_insert_cols(B, S, 0, 2); ok(over(&one()->s[0].cats, "C2", "C5") && one()->col == 3, "columns come before it"); book_undo(B, NULL);
    /* cells cut and pasted take it with them */
    { book_t* k = book_clip(B, area("A1", "C5")); book_paste(B, k, area("A1", "C5"), area("K11", "K11"), 1); ok(over(&one()->s[1].vals, "M12", "M15") && over(&one()->s[1].cats, "K12", "K15"), "cells cut and pasted"); book_undo(B, NULL); ok(over(&one()->s[1].vals, "C2", "C5"), "undone"); book_free(k); }
    /* sheets */
    int two = book_add_sheet(B, "It's <2>", 0); ok(two == 0 && !B->sheet[0]->ncharts && B->sheet[1]->charts[0].s[0].vals.sheet == 1, "a sheet before it"); S = 1; ok(over(&one()->s[0].vals, "B2", "B5"), "the same cells");
    c = *one(); S = 0; c.row = 0; c.col = 0; book_add_chart(B, 0, &c); ok(book_move_sheet(B, 1, 0) == 0 && B->sheet[1]->charts[0].s[0].vals.sheet == 0 && B->sheet[0]->charts[0].s[0].vals.sheet == 0, "sheets change places");
    book_remove_sheet(B, 0); ok(B->sheet[0]->ncharts == 1 && !B->sheet[0]->charts[0].n, "the sheet it speaks of goes"); ok(!says(drawn(&B->sheet[0]->charts[0], 400, 300), "Sold") && says(&g_look, "No numbers to show"), "it says so"); book_undo(B, NULL);
    ok(B->sheet[1]->charts[0].n == 2, "both back");

    /* .xlsx, there and back: every kind, every way */
    S = 0;
    while (B->sheet[0]->ncharts) book_remove_chart(B, 0, 0);
    while (B->sheet[1]->ncharts) book_remove_chart(B, 1, 0);
    book_set_width(B, 0, 4, 31); book_set_height(B, 0, 9, 55);
    for (int k = 0; k < CH_KINDS; k++) for (int j = 0; j < 3; j++) {
        c = of("A1", "C5", k, j == 2);
        c.row = 2 + k * 7 + j; c.col = j * 3; c.dx = 3 * j; c.dy = 2 * j; c.w = 300 + 17 * j; c.h = 200 + 31 * k;
        c.stacked = (uint8_t)(k < CH_PIE ? j : 0); c.legend = (uint8_t)((k + j) % 5); c.hole = k == CH_PIE && j == 1; c.joined = k == CH_POINTS && j; c.upward = k == CH_BAR && j == 1;
        snprintf(c.title, sizeof(c.title), j ? "A <b>title</b> & \"more\" \xC3\xA9 %d" : "", k);
        if (k != CH_PIE) { snprintf(c.num_title, sizeof(c.num_title), j == 1 ? "CHF" : ""); snprintf(c.cat_title, sizeof(c.cat_title), j ? "Months" : ""); }
        if (j == 1 && k != CH_PIE) { c.lo = -10; c.hi = 62.5; c.s[1].color = 0x102030; }
        if (j == 1) { c.s[1].name.sheet = -1; snprintf(c.s[1].text, sizeof(c.s[1].text), "its own name"); }
        if (k == CH_COLUMN && j == 2) c.s[1].kind = CH_LINE;
        for (int i = 0; i < c.n; i++) { area_t* a[3] = { &c.s[i].name, &c.s[i].cats, &c.s[i].vals }; for (int q = 0; q < 3; q++) if (a[q]->sheet < 0) *a[q] = (area_t){ .sheet = -1 }; }
        ok(book_add_chart(B, j & 1, &c) >= 0, "added");
    }
    chart_t* was[2]; int n[2];
    for (int s = 0; s < 2; s++) { n[s] = B->sheet[s]->ncharts; was[s] = (chart_t*)malloc((size_t)n[s] * sizeof(chart_t)); memcpy(was[s], B->sheet[s]->charts, (size_t)n[s] * sizeof(chart_t)); }
    save("charts.xlsx"); load("charts.xlsx");
    ok(!*B->lost && B->sheet[0]->ncharts == n[0] && B->sheet[1]->ncharts == n[1], "all of them are in the file");
    for (int s = 0; s < 2; s++) { for (int i = 0; i < n[s] && i < B->sheet[s]->ncharts; i++) {
        chart_t *a = &was[s][i], *b = &B->sheet[s]->charts[i];
        for (int q = 0; q < SERIES_MAX; q++) { area_t* p[6] = { &a->s[q].name, &b->s[q].name, &a->s[q].cats, &b->s[q].cats, &a->s[q].vals, &b->s[q].vals }; for (int z = 0; z < 6; z++) if (p[z]->sheet < 0) *p[z] = (area_t){ .sheet = -1 }; }
        char t[100]; snprintf(t, sizeof(t), "chart %d of sheet %d is the same", i, s);
        int same = a->row == b->row && a->col == b->col && a->dx == b->dx && a->dy == b->dy && a->w == b->w && a->h == b->h && a->kind == b->kind && a->stacked == b->stacked && a->legend == b->legend && a->hole == b->hole && a->joined == b->joined && a->upward == b->upward &&
            !strcmp(a->title, b->title) && !strcmp(a->cat_title, b->cat_title) && !strcmp(a->num_title, b->num_title) && (isnan(a->lo) ? isnan(b->lo) : a->lo == b->lo) && (isnan(a->hi) ? isnan(b->hi) : a->hi == b->hi) && a->n == b->n;
        for (int q = 0; same && q < a->n; q++) { series_t *x = NULL; for (int z = 0; z < b->n; z++) if (!memcmp(&a->s[q].vals, &b->s[z].vals, sizeof(area_t))) x = &b->s[z]; same = x && !memcmp(&a->s[q].name, &x->name, sizeof(area_t)) && !memcmp(&a->s[q].cats, &x->cats, sizeof(area_t)) && !strcmp(a->s[q].text, x->text) && a->s[q].color == x->color && a->s[q].kind == x->kind; }
        ok(same, t);
        if (!same) printf("     %d,%d+%d,%d %dx%d kind %d/%d leg %d/%d \"%s\"/\"%s\" \"%s\"/\"%s\" \"%s\"/\"%s\" %g/%g %g/%g stacked %d/%d hole %d/%d joined %d/%d up %d/%d n %d/%d; %d,%d+%d,%d %dx%d\n", a->row, a->col, a->dx, a->dy, a->w, a->h, a->kind, b->kind, a->legend, b->legend, a->title, b->title, a->cat_title, b->cat_title, a->num_title, b->num_title, a->lo, b->lo, a->hi, b->hi, a->stacked, b->stacked, a->hole, b->hole, a->joined, b->joined, a->upward, b->upward, a->n, b->n, b->row, b->col, b->dx, b->dy, b->w, b->h);
    } free(was[s]); }

    /* as Excel writes them */
    load("excel.xlsx");
    ok(B->sheet[0]->ncharts == 2 && strstr(B->lost, "pictures") && strstr(B->lost, "a chart's second axis") && strstr(B->lost, "trend lines") && !strstr(B->lost, "3-D"), B->lost);
    c = B->sheet[0]->charts[0];
    ok(c.kind == CH_COLUMN && c.n == 3 && !strcmp(c.title, "Sales & more of 2026") && c.legend == LEG_TOP && !strcmp(c.num_title, "CHF") && !strcmp(c.cat_title, "Who") && c.hi == 100 && isnan(c.lo) && !c.stacked, "its first chart");
    ok(c.row == 5 && c.col == 1 && c.dx == 10 && c.dy == 2 && c.w == COL_W * 3 - 10 + 20 && c.h == row_height(B->sheet[0], 5) * 10 - 2 + 4, "where it is");
    ok(over(&c.s[0].vals, "B1", "B3") && over(&c.s[0].cats, "A1", "A3") && nowhere(&c.s[0].name) && !strcmp(c.s[0].text, "First") && c.s[0].color == 0x4472C4 && over(&c.s[1].name, "A1", "A1") && c.s[1].color == 0x8FAADC && c.s[2].kind == CH_LINE && c.s[2].color == 0xFF0000 && c.s[2].vals.sheet == 1, "its series");
    c = B->sheet[0]->charts[1]; ok(c.kind == CH_PIE && c.hole && !strcmp(c.title, "from a cell") && c.w == 300 && c.h == 200 && c.col == 6 && c.legend == LEG_NONE, "its second");

    /* damaged ones (tools/test_sheets.py bends them): drawn, and written again, whatever they became */
    int read = 0, shown = 0;
    for (int i = 0; ; i++) {
        char name[40], err[200];
        book_t* b;
        snprintf(name, sizeof(name), "bent-%d.xlsx", i);
        FILE* f = fopen(file(name), "rb"); if (!f) break; fclose(f);
        if (!book_load(&b, file(name), err, sizeof(err))) {
            book_t* mine = B;
            read++;
            B = b;
            for (int s = 0; s < b->nsheets; s++) for (int q = 0; q < b->sheet[s]->ncharts; q++) {
                const chart_t* h = &b->sheet[s]->charts[q];
                if (h->w < CHART_LEAST_W || h->h < CHART_LEAST_H || h->w > 4000 || h->h > 4000 || h->n < 0 || h->n > SERIES_MAX || h->row < 0 || h->row >= ROWS_MAX || h->col < 0 || h->col >= COLS_MAX) { ok(0, name); break; }
                drawn(h, h->w, h->h);
                shown++;
            }
            B = mine;
            if (book_save(b, file("bent.xlsx"), err, sizeof(err))) ok(0, name);
        }
        book_free(b);
    }
    ok(read > 50 && shown > 50, "damaged charts do no harm");
    printf("damaged files: %d read, %d charts drawn\n", read, shown);

    /* drawn */
    table();
    c = of("A1", "C5", CH_COLUMN, -1); look_t* k = drawn(&c, 480, 300);
    ok(!k->bad && says(k, "January") == 1 && says(k, "April") == 1 && says(k, "Sold") == 1 && says(k, "Bought") == 1 && says(k, "0") == 1 && says(k, "20") == 1 && says(k, "-5") == 1, "columns: months, numbers, who is who");
    c = of("A1", "B5", CH_BAR, -1); k = drawn(&c, 480, 300); ok(!k->bad && says(k, "19") == 1 && says(k, "3") == 1 && says(k, "February") == 1, "few bars say their number");
    c = of("A1", "B5", CH_PIE, -1); k = drawn(&c, 480, 300); ok(!k->bad && says(k, "49%") == 1 && says(k, "31%") == 1 && says(k, "January") == 1, "a pie says how much of it");
    c = of("A1", "C5", CH_AREA, -1); c.stacked = 2; k = drawn(&c, 480, 300); ok(!k->bad && says(k, "100%") == 1, "parts of the whole");
    { hit_t h = { .x = 120, .y = 150 }; c = of("A1", "C5", CH_COLUMN, -1); ok(chart_hit(B, &c, 480, 300, &g_look.p, &h) && !strcmp(h.head, "January") && h.n == 2 && !strcmp(h.line[0], "Sold: 12") && !strcmp(h.line[1], "Bought: 7"), h.head);
      h = (hit_t){ .x = 2, .y = 2 }; ok(!chart_hit(B, &c, 480, 300, &g_look.p, &h), "nothing in its corner");
      c = of("A1", "B5", CH_PIE, -1); h = (hit_t){ .x = 260, .y = 120 }; ok(chart_hit(B, &c, 480, 300, &g_look.p, &h) && !strcmp(h.head, "January") && !strcmp(h.line[0], "12 (30.8%)"), h.line[0]); }

    /* any table, any size: inside, and no text on another */
    int bad_ones = 0;
    for (int turn = 0; turn < 1500; turn++) {
        static const double SIZES[] = { 1, 1e-7, 30, 1e6, 3e11, 1e200, 1e307 };
        static const char* const NAMES[] = { "A", "Genève", "a very long name that has no end at all", "Q3 2026", "Winterthur Nord", "東京都" };
        fresh();
        g_dice = (uint32_t)turn * 7919u + 3;
        int rows = turn % 9 == 8 ? 300 : 1 + dice(20), cols = 1 + dice(turn % 7 ? 4 : 30), neg = dice(3), names = dice(4);
        double size = SIZES[dice(7)];
        for (int r = 0; r <= rows; r++) for (int q = 0; q <= cols; q++) {
            if (!r && q && names & 1) book_type(B, S, 0, q, NAMES[dice(6)], (char[100]){ 0 }, 100, &(int){ 0 });
            else if (!q && r && names & 2) book_type(B, S, r, 0, NAMES[dice(6)], (char[100]){ 0 }, 100, &(int){ 0 });
            else if (r && q && dice(12)) book_set_num(B, S, r, q, (dice(1000) - (neg ? neg * 300 : 0)) * size / 1000);
        }
        if (dice(3) == 0) book_restyle(B, (area_t){ S, 0, 0, rows, cols }, SF_FMT, 0, dice(2) ? "#,##0.00" : "0%");
        if (chart_of(B, (area_t){ S, names & 1 ? 0 : 1, names & 2 ? 0 : 1, rows, cols }, turn % CH_KINDS, dice(3) - 1, &c)) continue;
        c.stacked = (uint8_t)dice(3); c.legend = (uint8_t)dice(5); c.hole = (uint8_t)dice(2); c.joined = (uint8_t)dice(2); c.upward = (uint8_t)dice(2);
        if (dice(2)) snprintf(c.title, sizeof(c.title), "%s and %s", NAMES[dice(6)], NAMES[dice(6)]); else *c.title = 0;
        if (dice(2)) snprintf(c.num_title, sizeof(c.num_title), "%s", NAMES[dice(6)]);
        if (dice(2)) snprintf(c.cat_title, sizeof(c.cat_title), "%s", NAMES[dice(6)]);
        if (dice(8) == 0) { c.lo = (dice(100) - 50) * size / 50; if (dice(2)) c.hi = (dice(100) - 50) * size / 50; }
        for (int i = 0; i < c.n && turn % 5 == 4 && c.kind < CH_PIE; i++) c.s[i].kind = (uint8_t)(c.kind == CH_BAR ? CH_BAR : dice(2) ? CH_LINE : c.kind);
        int wide = dice(4) ? 200 + dice(600) : CHART_LEAST_W + dice(80), high = dice(4) ? 150 + dice(400) : CHART_LEAST_H + dice(60);
        look_t* l = drawn(&c, wide, high);
        hit_t h = { .x = dice(wide), .y = dice(high) };
        chart_hit(B, &c, wide, high, &g_look.p, &h);
        if (l->bad && bad_ones++ < 8) printf("     turn %d: kind %d, %d x %d cells of %g, legend %d, stacked %d, bars for %d\n", turn, c.kind, rows, cols, size, c.legend, c.stacked, c.n);
    }
    ok(!bad_ones, "1500 charts: all inside, no text on another");
    if (bad_ones) printf("     %d of them\n", bad_ones);
}
