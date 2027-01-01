/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The charts of .xlsx files (DrawingML): a sheet's drawing says where each is,
 * a file of its own what is in it */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "files.h"
#include "formula.h"
#include "chart.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EMU 9525                         /* of a 1/96 inch */
#define HEAD "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
#define DOCS "http://schemas.openxmlformats.org/officeDocument/2006/relationships"
#define DRAW "http://schemas.openxmlformats.org/drawingml/2006/"

static int least(int a, int b) { return a < b ? a : b; }
static int most(int a, int b) { return a > b ? a : b; }

/* ── what is read ── */

/* the next tag in the one just opened: 1; 0 that one ended. What is not looked
 * into goes by with past() */
static int inside(xml_t* x) { int k; while ((k = xml_next(x)) != X_END) { if (k == X_OPEN) return 1; if (k == X_CLOSE) return 0; } return 0; }
static void past(xml_t* x) { int k; for (int deep = 1; deep && (k = xml_next(x)) != X_END; ) deep += k == X_OPEN ? 1 : k == X_CLOSE ? -1 : 0; }
/* all its texts, one after the other; `only`: of the tags of that name */
static void words(xml_t* x, const char* only, char* t, size_t cap) {
    out_t o = { 0 };
    int k, in = !only, deep = 1;
    put_n(&o, "", 0);
    while (deep && (k = xml_next(x)) != X_END) {
        if (k == X_OPEN) { deep++; if (only && xml_is(x, only)) in = 1; }
        else if (k == X_CLOSE) { deep--; if (only && xml_is(x, only)) in = 0; if (only && xml_is(x, "p") && o.n) put_s(&o, " "); }
        else if (in && o.n < 4000) { if (x->raw) put_n(&o, x->name, x->n); else xml_text(&o, x->name, x->n, 0); }
    }
    while (o.n && o.s[o.n - 1] == ' ') o.n--;
    if (o.n >= cap) { o.n = cap - 1; while (o.n && ((unsigned char)o.s[o.n] & 0xC0) == 0x80) o.n--; }
    memcpy(t, o.s, o.n);
    t[o.n] = 0;
    free(o.s);
}

static int colored(charts_in_t* in, xml_t* x, uint32_t* c) {         /* a solidFill's colour: 1 */
    char t[32];
    int got = 0;
    while (inside(x)) {
        if (xml_is(x, "srgbClr") && xml_attr(x, "val", t, sizeof(t))) { *c = (uint32_t)strtoul(t, NULL, 16) & 0xFFFFFF; got = 1; }
        else if (xml_is(x, "schemeClr") && xml_attr(x, "val", t, sizeof(t))) {
            static const struct { const char* n; int i; } K[] = { { "lt1", 0 }, { "bg1", 0 }, { "dk1", 1 }, { "tx1", 1 }, { "lt2", 2 }, { "bg2", 2 }, { "dk2", 3 }, { "tx2", 3 }, { "accent1", 4 }, { "accent2", 5 }, { "accent3", 6 }, { "accent4", 7 }, { "accent5", 8 }, { "accent6", 9 } };
            for (size_t i = 0; i < sizeof(K) / sizeof(*K); i++) if (!strcmp(K[i].n, t)) { *c = in->theme[K[i].i]; got = 1; }
        } else { past(x); continue; }
        double mod = 1, off = 0;
        while (inside(x)) { if (xml_is(x, "lumMod")) mod = xml_attr_num(x, "val", 100000) / 100000; else if (xml_is(x, "lumOff")) off = xml_attr_num(x, "val", 0) / 100000; past(x); }
        if (got && (mod != 1 || off > 0)) {
            uint32_t o = 0;
            for (int s = 0; s < 24; s += 8) o |= (uint32_t)fmin(255, fmax(0, (off > 0 ? (*c >> s & 255) + (255 - (*c >> s & 255)) * fmin(off, 1) : (*c >> s & 255) * mod) + 0.5)) << s;
            *c = o;
        }
    }
    return got;
}
/* a shape's look: what fills it, its line; *none: it has no line */
static void looks(charts_in_t* in, xml_t* x, uint32_t* fill, uint32_t* line, int* none) {
    while (inside(x)) {
        if (xml_is(x, "solidFill")) colored(in, x, fill);
        else if (xml_is(x, "ln")) { while (inside(x)) { if (xml_is(x, "solidFill")) colored(in, x, line); else { if (xml_is(x, "noFill")) *none = 1; past(x); } } }
        else past(x);
    }
}
static int area_of(book_t* b, const char* text, area_t* a) {         /* 'My sheet'!$A$1:$A$9 */
    char err[100];
    int at, rc = -1;
    node_t* n = formula_parse(b, 0, text, '.', err, sizeof(err), &at);
    if (n && (n->kind == N_REF || n->kind == N_AREA) && n->sheet >= 0) {
        *a = (area_t){ n->sheet, n->r0, n->c0, n->kind == N_REF ? n->r0 : n->r1, n->kind == N_REF ? n->c0 : n->c1 };
        rc = 0;
    }
    formula_free(n);
    return rc;
}
/* where a list is; text: what it says itself; *odd: it has another way to say so */
static void list(charts_in_t* in, xml_t* x, area_t* a, char* text, size_t cap, int* odd) {
    char t[600];
    while (inside(x)) {
        if (xml_is(x, "strRef") || xml_is(x, "numRef") || xml_is(x, "multiLvlStrRef")) {
            while (inside(x)) { if (xml_is(x, "f")) { words(x, NULL, t, sizeof(t)); if (area_of(in->b, t, a)) *odd = 1; } else past(x); }
        } else if (text && xml_is(x, "v")) words(x, NULL, text, cap);
        else if (text && xml_is(x, "rich")) words(x, "t", text, cap);
        else { if (xml_is(x, "strLit") || xml_is(x, "numLit")) *odd = 1; past(x); }
    }
}
static void title(charts_in_t* in, xml_t* x, char* t, size_t cap) {
    while (inside(x)) {
        if (!xml_is(x, "tx")) { past(x); continue; }
        while (inside(x)) {
            if (xml_is(x, "rich")) { words(x, "t", t, cap); continue; }
            if (!xml_is(x, "strRef")) { past(x); continue; }
            area_t a = { .sheet = -1 };
            while (inside(x)) {
                if (xml_is(x, "f")) { char f[600]; words(x, NULL, f, sizeof(f)); area_of(in->b, f, &a); }
                else if (xml_is(x, "strCache")) words(x, "v", t, cap);
                else past(x);
            }
            if (!*t && a.sheet >= 0) book_show(in->b, a.sheet, a.r0, a.c0, t, cap);
        }
    }
}
typedef struct { chart_t c; int groups, titled, axes, no_title, order[SERIES_MAX]; } rd_chart_t;

static void series(charts_in_t* in, xml_t* x, rd_chart_t* r, int kind) {
    series_t s = { .color = NO_COLOR, .kind = (uint8_t)kind };
    uint32_t fill = NO_COLOR, line = NO_COLOR;
    int odd = 0, none = 0, order = r->c.n;
    s.name.sheet = s.cats.sheet = s.vals.sheet = -1;
    while (inside(x)) {
        if (xml_is(x, "tx")) list(in, x, &s.name, s.text, sizeof(s.text), &odd);
        else if (xml_is(x, "cat") || xml_is(x, "xVal")) list(in, x, &s.cats, NULL, 0, &odd);
        else if (xml_is(x, "val") || xml_is(x, "yVal")) list(in, x, &s.vals, NULL, 0, &odd);
        else if (xml_is(x, "spPr")) looks(in, x, &fill, &line, &none);
        else { if (xml_is(x, "trendline")) in->lose(in->who, "trend lines"); else if (xml_is(x, "order")) order = xml_attr_int(x, "val", order); past(x); }
    }
    s.color = kind == CH_LINE || kind == CH_POINTS ? line : fill;
    if (kind == CH_POINTS && none) r->c.joined = 0;
    if (odd) in->lose(in->who, "a part of a chart");
    if (s.vals.sheet < 0) return;
    if (r->c.n == SERIES_MAX) { in->lose(in->who, "a part of a chart"); return; }
    int i = r->c.n++;
    for (; i && r->order[i - 1] > order; i--) { r->c.s[i] = r->c.s[i - 1]; r->order[i] = r->order[i - 1]; }
    r->c.s[i] = s;
    r->order[i] = order;
}
/* barChart, lineChart ...: 1 it is one of those drawn here */
static int group(charts_in_t* in, xml_t* x, rd_chart_t* r) {
    static const struct { const char* name; int kind; } K[] = {
        { "barChart", CH_COLUMN }, { "bar3DChart", CH_COLUMN }, { "lineChart", CH_LINE }, { "line3DChart", CH_LINE }, { "areaChart", CH_AREA }, { "area3DChart", CH_AREA },
        { "pieChart", CH_PIE }, { "pie3DChart", CH_PIE }, { "doughnutChart", CH_PIE }, { "scatterChart", CH_POINTS } };
    int kind = -1, flat = 0;
    char t[40];
    for (size_t i = 0; i < sizeof(K) / sizeof(*K); i++) if (xml_is(x, K[i].name)) { kind = K[i].kind; flat = strstr(K[i].name, "3D") != NULL; }
    if (kind < 0) return 0;
    if (flat) in->lose(in->who, "3-D charts");
    if (xml_is(x, "doughnutChart")) r->c.hole = 1;
    if (r->groups && ((kind == CH_PIE) != (r->c.kind == CH_PIE) || (kind == CH_POINTS) != (r->c.kind == CH_POINTS))) { in->lose(in->who, "a part of a chart"); past(x); return 1; }
    if (kind == CH_POINTS) r->c.joined = 1;
    while (inside(x)) {
        if (xml_is(x, "ser")) { series(in, x, r, kind); continue; }
        if (xml_is(x, "barDir")) { if (xml_attr(x, "val", t, sizeof(t)) && !strcmp(t, "bar")) kind = CH_BAR; }
        else if (xml_is(x, "grouping")) { xml_attr(x, "val", t, sizeof(t)); int k = !strcmp(t, "stacked") ? 1 : !strcmp(t, "percentStacked") ? 2 : 0; if (k > r->c.stacked) r->c.stacked = (uint8_t)k; }
        else if (xml_is(x, "scatterStyle")) { if (xml_attr(x, "val", t, sizeof(t)) && !strcmp(t, "marker")) r->c.joined = 0; }
        past(x);
    }
    if (!r->groups++ || kind == CH_COLUMN || kind == CH_BAR) r->c.kind = (uint8_t)kind;                              /* (lines over columns: a chart of columns) */
    return 1;
}
static void axis(charts_in_t* in, xml_t* x, rd_chart_t* r) {
    int numbers = xml_is(x, "valAx"), gone = 0, turned = 0, across = 0;
    double lo = NAN, hi = NAN;
    char t[120] = "", v[40];
    while (inside(x)) {
        if (xml_is(x, "scaling")) {
            while (inside(x)) {
                if (xml_is(x, "min")) lo = xml_attr_num(x, "val", NAN);
                else if (xml_is(x, "max")) hi = xml_attr_num(x, "val", NAN);
                else if (xml_is(x, "orientation")) turned = xml_attr(x, "val", v, sizeof(v)) && !strcmp(v, "maxMin");
                else if (xml_is(x, "logBase")) in->lose(in->who, "a part of a chart");
                past(x);
            }
            continue;
        }
        if (xml_is(x, "title")) { title(in, x, t, sizeof(t)); continue; }
        if (xml_is(x, "delete")) gone = xml_attr_yes(x, "val", 1);
        else if (xml_is(x, "axPos")) { xml_attr(x, "val", v, sizeof(v)); across = *v == 'b' || *v == 't'; }
        past(x);
    }
    if (r->c.kind == CH_POINTS && across) numbers = 0;
    if (!numbers) { if (*t) snprintf(r->c.cat_title, sizeof(r->c.cat_title), "%s", t); r->c.upward = !turned; return; }
    if (r->axes++ && !gone) { in->lose(in->who, "a chart's second axis"); return; }
    if (r->axes > 1) return;
    snprintf(r->c.num_title, sizeof(r->c.num_title), "%s", t);
    r->c.lo = lo; r->c.hi = hi;
}
static int chart_read(charts_in_t* in, const char* path, chart_t* c) {
    size_t n;
    char *s = zip_take(in->z, path, &n), t[16];
    rd_chart_t r = { 0 };
    int known = 0, other = 0, k;
    if (!s) return -1;
    xml_t x = xml(s, n);
    r.c.lo = r.c.hi = NAN;
    while ((k = xml_next(&x)) != X_END) {
        if (k != X_OPEN) continue;
        if (!xml_is(&x, "chart")) continue;
        while (inside(&x)) {
            if (xml_is(&x, "title")) title(in, &x, r.c.title, sizeof(r.c.title)), r.titled = 1;
            else if (xml_is(&x, "autoTitleDeleted")) { r.no_title = xml_attr_yes(&x, "val", 1); past(&x); }
            else if (xml_is(&x, "legend")) {
                r.c.legend = LEG_RIGHT;
                while (inside(&x)) { if (xml_is(&x, "legendPos") && xml_attr(&x, "val", t, sizeof(t))) r.c.legend = *t == 'b' ? LEG_BOTTOM : *t == 'l' ? LEG_LEFT : !strcmp(t, "t") ? LEG_TOP : LEG_RIGHT; past(&x); }
            } else if (xml_is(&x, "plotArea")) {
                while (inside(&x)) {
                    if (xml_is(&x, "valAx") || xml_is(&x, "catAx") || xml_is(&x, "dateAx")) { axis(in, &x, &r); continue; }
                    const char* at = x.name;
                    size_t l = x.n;
                    if (group(in, &x, &r)) { known++; continue; }
                    if (l > 5 && !memcmp(at + l - 5, "Chart", 5)) other = 1;
                    past(&x);
                }
            } else past(&x);
        }
        break;
    }
    free(s);
    if (!known || !r.c.n) return -1;
    if (other) in->lose(in->who, "a part of a chart");
    /* (a title asked for, without words: its only series' name) */
    if (!*r.c.title && !r.no_title && (r.c.n == 1 || (r.titled && r.c.kind == CH_PIE))) { if (r.c.s[0].name.sheet >= 0) book_show(in->b, r.c.s[0].name.sheet, r.c.s[0].name.r0, r.c.s[0].name.c0, r.c.title, sizeof(r.c.title)); else snprintf(r.c.title, sizeof(r.c.title), "%s", r.c.s[0].text); }
    for (int i = 0; i < r.c.n; i++) if (r.c.kind == CH_BAR && r.c.s[i].kind == CH_COLUMN) r.c.s[i].kind = CH_BAR;
    for (int i = 0; i < r.c.n; i++) if (r.c.s[i].color == chart_hue(i, 0)) r.c.s[i].color = NO_COLOR;
    if (r.c.kind != CH_BAR) r.c.upward = 0;
    *c = r.c;
    return 0;
}

typedef struct { int col, row; long long dx, dy; } corner_t;
static void corner(xml_t* x, corner_t* c) {
    char t[40];
    while (inside(x)) {
        int which = xml_is(x, "col") ? 0 : xml_is(x, "colOff") ? 1 : xml_is(x, "row") ? 2 : xml_is(x, "rowOff") ? 3 : -1;
        if (which < 0) { past(x); continue; }
        words(x, NULL, t, sizeof(t));
        long long v = strtoll(t, NULL, 10);
        v = v < 0 ? 0 : v > 2000000000LL ? 2000000000LL : v;
        if (which == 0) c->col = (int)(v < COLS_MAX ? v : COLS_MAX - 1); else if (which == 1) c->dx = v; else if (which == 2) c->row = (int)(v < ROWS_MAX ? v : ROWS_MAX - 1); else c->dy = v;
    }
}
/* what the drawing at `path` has goes onto sheet s */
void charts_read(charts_in_t* in, int s, const char* path) {
    size_t n, rn = 0;
    char *d = zip_take(in->z, path, &n), rel[600], id[64], where[256];
    if (!d) { in->lose(in->who, "charts"); return; }
    rels_of(path, rel, sizeof(rel));
    char* rels = zip_take(in->z, rel, &rn);
    sheet_t* sh = in->b->sheet[s];
    xml_t x = xml(d, n);
    int k, top = 0;
    while ((k = xml_next(&x)) != X_END) {                            /* (the drawing itself) */
        if (k != X_OPEN) continue;
        if (!top) { top = 1; continue; }
        int two = xml_is(&x, "twoCellAnchor"), one = xml_is(&x, "oneCellAnchor");
        if (!two && !one && !xml_is(&x, "absoluteAnchor")) { past(&x); continue; }
        corner_t from = { 0 }, to = { 0 };
        double w = 0, h = 0;
        *id = 0;
        while (inside(&x)) {
            if (xml_is(&x, "from")) { corner(&x, &from); continue; }
            if (xml_is(&x, "to")) { corner(&x, &to); continue; }
            if (xml_is(&x, "pos")) { from.dx = (long long)fmin(2e9, fmax(0, xml_attr_num(&x, "x", 0))); from.dy = (long long)fmin(2e9, fmax(0, xml_attr_num(&x, "y", 0))); }
            if (xml_is(&x, "ext")) { w = xml_attr_num(&x, "cx", 0) / EMU; h = xml_attr_num(&x, "cy", 0) / EMU; }
            if (xml_is(&x, "pic")) in->lose(in->who, "pictures");
            else if (xml_is(&x, "sp") || xml_is(&x, "cxnSp") || xml_is(&x, "grpSp")) in->lose(in->who, "shapes");
            else if (xml_is(&x, "AlternateContent")) in->lose(in->who, "charts");
            else if (xml_is(&x, "graphicFrame")) {
                for (int deep = 1; deep && (k = xml_next(&x)) != X_END; ) { if (k == X_OPEN) { deep++; if (xml_is(&x, "chart")) xml_attr(&x, "id", id, sizeof(id)); } else if (k == X_CLOSE) deep--; }
                if (!*id) in->lose(in->who, "shapes");
                continue;
            }
            past(&x);
        }
        if (!*id) continue;
        chart_t c;
        if (!rels || !rel_target(rels, rn, id, NULL, path, where, sizeof(where)) || chart_read(in, where, &c)) { in->lose(in->who, "charts"); continue; }
        c.row = from.row; c.col = from.col;
        c.dx = (int)(from.dx / EMU); c.dy = (int)(from.dy / EMU);
        for (int cw; c.col < COLS_MAX - 1 && c.dx >= (cw = col_width(sh, c.col)) && (!two || c.col < to.col); c.col++) c.dx -= cw;
        for (int rh; c.row < ROWS_MAX - 1 && c.dy >= (rh = row_height(sh, c.row)) && (!two || c.row < to.row); c.row++) c.dy -= rh;
        if (two) {
            w = to.dx / (double)EMU - c.dx; h = to.dy / (double)EMU - c.dy;
            for (int i = c.col; i < to.col && w < 5000; i++) w += col_width(sh, i);
            for (int i = c.row; i < to.row && h < 5000; i++) h += row_height(sh, i);
        }
        c.w = (int)fmin(4000, fmax(CHART_LEAST_W, w));
        c.h = (int)fmin(4000, fmax(CHART_LEAST_H, h));
        if (sheet_add_chart(sh, &c) < 0) in->lose(in->who, "charts");
    }
    free(rels);
    free(d);
}

/* ── what is written ── */

static void put_area(out_t* o, const book_t* b, const area_t* a) {
    char t[16];
    put_s(o, "<c:f>'");
    for (const char* s = b->sheet[a->sheet]->name; *s; s++) { char one[2] = { *s, 0 }; if (*s == '\'') put_s(o, "'"); put_esc(o, one); }
    col_name(a->c0, t); put_f(o, "'!$%s$%d", t, a->r0 + 1);
    if (a->r0 != a->r1 || a->c0 != a->c1) { col_name(a->c1, t); put_f(o, ":$%s$%d", t, a->r1 + 1); }
    put_s(o, "</c:f>");
}
/* the cells, and what they have now: for programs that only look */
static void put_list(out_t* o, book_t* b, const char* tag, const area_t* a, int numbers) {
    const sheet_t* s = b->sheet[a->sheet];
    int rows = least(a->r1, s->rows - 1) - a->r0 + 1, cols = least(a->c1, s->cols - 1) - a->c0 + 1, n = 0;
    char t[400];
    put_f(o, "<c:%s><c:%s>", tag, numbers ? "numRef" : "strRef");
    put_area(o, b, a);
    put_s(o, numbers ? "<c:numCache>" : "<c:strCache>");
    if (numbers) { put_s(o, "<c:formatCode>"); const char* f = book_style_at(b, a->sheet, a->r0, a->c0)->fmt; put_esc(o, *f ? f : "General"); put_s(o, "</c:formatCode>"); }
    if (rows < 0 || cols < 0) rows = cols = 0;
    put_f(o, "<c:ptCount val=\"%lld\"/>", (long long)rows * cols);
    for (int r = a->r0; r < a->r0 + rows && n < 20000; r++) for (int c = a->c0; c < a->c0 + cols && n < 20000; c++, n++) {
        if (!sheet_at(s, r, c)) continue;
        book_calc(b, a->sheet, r, c);
        const cell_t* e = sheet_at(s, r, c);
        if (numbers) { if (e->type != V_NUM || !isfinite(e->num)) continue; num_out(e->num, t, sizeof(t)); } else { book_show(b, a->sheet, r, c, t, sizeof(t)); if (!*t) continue; }
        put_f(o, "<c:pt idx=\"%d\"><c:v>", n);
        put_esc(o, t);
        put_s(o, "</c:v></c:pt>");
    }
    put_f(o, "</c:%s></c:%s></c:%s>", numbers ? "numCache" : "strCache", numbers ? "numRef" : "strRef", tag);
}
static int all_numbers(book_t* b, const area_t* a) {
    const sheet_t* s = b->sheet[a->sheet];
    int any = 0;
    for (int r = a->r0; r <= a->r1 && r < s->rows; r++) for (int c = a->c0; c <= a->c1 && c < s->cols; c++) {
        if (!sheet_at(s, r, c)) continue;
        book_calc(b, a->sheet, r, c);
        const cell_t* e = sheet_at(s, r, c);
        if (e->type == V_NUM) any = 1; else if (e->type != V_EMPTY) return 0;
    }
    return any;
}
static void put_title(out_t* o, const char* t, int px) {
    if (!*t) return;
    put_f(o, "<c:title><c:tx><c:rich><a:bodyPr/><a:lstStyle/><a:p><a:pPr><a:defRPr sz=\"%d\" b=\"%d\"/></a:pPr><a:r><a:rPr lang=\"en-US\" sz=\"%d\" b=\"%d\"/><a:t>", px, px > 1000, px, px > 1000);
    put_esc(o, t);
    put_s(o, "</a:t></a:r></a:p></c:rich></c:tx><c:overlay val=\"0\"/></c:title>");
}
static void put_series(out_t* o, book_t* b, const chart_t* c, int i) {
    const series_t* s = &c->s[i];
    uint32_t color = s->color == NO_COLOR ? chart_hue(i, 0) : s->color & 0xFFFFFF;
    int k = s->kind;
    put_f(o, "<c:ser><c:idx val=\"%d\"/><c:order val=\"%d\"/>", i, i);
    if (s->name.sheet >= 0) put_list(o, b, "tx", &s->name, 0);
    else if (*s->text) { put_s(o, "<c:tx><c:v>"); put_esc(o, s->text); put_s(o, "</c:v></c:tx>"); }
    if (k == CH_LINE) put_f(o, "<c:spPr><a:ln w=\"19050\" cap=\"rnd\"><a:solidFill><a:srgbClr val=\"%06X\"/></a:solidFill><a:round/></a:ln></c:spPr><c:marker><c:symbol val=\"none\"/></c:marker>", color);
    else if (k == CH_POINTS) {
        if (c->joined) put_f(o, "<c:spPr><a:ln w=\"19050\" cap=\"rnd\"><a:solidFill><a:srgbClr val=\"%06X\"/></a:solidFill><a:round/></a:ln></c:spPr>", color); else put_s(o, "<c:spPr><a:ln w=\"19050\"><a:noFill/></a:ln></c:spPr>");
        put_f(o, "<c:marker><c:symbol val=\"circle\"/><c:size val=\"6\"/><c:spPr><a:solidFill><a:srgbClr val=\"%06X\"/></a:solidFill></c:spPr></c:marker>", color);
    } else if (k != CH_PIE) put_f(o, "<c:spPr><a:solidFill><a:srgbClr val=\"%06X\"/></a:solidFill></c:spPr>", color);
    if (k == CH_COLUMN || k == CH_BAR) put_s(o, "<c:invertIfNegative val=\"0\"/>");
    if (k == CH_PIE) {                                               /* (each slice its colour, as here) */
        const sheet_t* t = b->sheet[s->vals.sheet];
        int n = (least(s->vals.r1, t->rows - 1) - s->vals.r0 + 1) * (least(s->vals.c1, t->cols - 1) - s->vals.c0 + 1);
        for (int j = 0; j < n && j < 64; j++) put_f(o, "<c:dPt><c:idx val=\"%d\"/><c:bubble3D val=\"0\"/><c:spPr><a:solidFill><a:srgbClr val=\"%06X\"/></a:solidFill></c:spPr></c:dPt>", j, chart_hue(j, 0));
    }
    if (s->cats.sheet >= 0) put_list(o, b, k == CH_POINTS ? "xVal" : "cat", &s->cats, all_numbers(b, &s->cats));
    put_list(o, b, k == CH_POINTS ? "yVal" : "val", &s->vals, 1);
    if (k == CH_LINE || k == CH_POINTS) put_s(o, "<c:smooth val=\"0\"/>");
    put_s(o, "</c:ser>");
}
void chart_write(out_t* o, book_t* b, const chart_t* c) {
    static const char* const HOW[] = { "standard", "stacked", "percentStacked" };
    static const char* const LEG[] = { "", "b", "r", "t", "l" };
    int lies = c->kind == CH_BAR;
    put_s(o, HEAD "<c:chartSpace xmlns:c=\"" DRAW "chart\" xmlns:a=\"" DRAW "main\" xmlns:r=\"" DOCS "\"><c:roundedCorners val=\"0\"/><c:chart>");
    put_title(o, c->title, 1400);
    put_f(o, "<c:autoTitleDeleted val=\"%d\"/><c:plotArea><c:layout/>", !*c->title);
    /* (columns first: what comes later lies over them) */
    for (int pass = 0; pass < 4; pass++) {
        static const int ORDER[4] = { CH_COLUMN, CH_AREA, CH_LINE, -1 };
        int k = ORDER[pass], n = 0;
        for (int i = 0; i < c->n; i++) {
            int is = c->s[i].kind == CH_BAR ? CH_COLUMN : c->s[i].kind;
            if (k < 0 ? is != CH_PIE && is != CH_POINTS : is != k) continue;
            if (!n++) {
                if (k == CH_COLUMN) put_f(o, "<c:barChart><c:barDir val=\"%s\"/><c:grouping val=\"%s\"/><c:varyColors val=\"0\"/>", lies ? "bar" : "col", c->stacked ? HOW[c->stacked] : "clustered");
                else if (k == CH_AREA || k == CH_LINE) put_f(o, "<c:%s><c:grouping val=\"%s\"/><c:varyColors val=\"0\"/>", k == CH_AREA ? "areaChart" : "lineChart", HOW[c->stacked]);
                else if (is == CH_PIE) put_f(o, "<c:%s><c:varyColors val=\"1\"/>", c->hole ? "doughnutChart" : "pieChart");
                else put_s(o, "<c:scatterChart><c:scatterStyle val=\"lineMarker\"/><c:varyColors val=\"0\"/>");
            }
            put_series(o, b, c, i);
        }
        if (!n) continue;
        if (k == CH_COLUMN) put_f(o, "<c:gapWidth val=\"60\"/>%s<c:axId val=\"1001\"/><c:axId val=\"1002\"/></c:barChart>", c->stacked ? "<c:overlap val=\"100\"/>" : "");
        else if (k == CH_AREA) put_s(o, "<c:axId val=\"1001\"/><c:axId val=\"1002\"/></c:areaChart>");
        else if (k == CH_LINE) put_s(o, "<c:marker val=\"1\"/><c:axId val=\"1001\"/><c:axId val=\"1002\"/></c:lineChart>");
        else if (c->kind == CH_POINTS) put_s(o, "<c:axId val=\"1001\"/><c:axId val=\"1002\"/></c:scatterChart>");
        else put_s(o, c->hole ? "<c:firstSliceAng val=\"0\"/><c:holeSize val=\"58\"/></c:doughnutChart>" : "<c:firstSliceAng val=\"0\"/></c:pieChart>");
    }
    if (c->kind != CH_PIE) {
        static const char GRID[] = "<c:majorGridlines><c:spPr><a:ln w=\"9525\"><a:solidFill><a:srgbClr val=\"E2E2E2\"/></a:solidFill></a:ln></c:spPr></c:majorGridlines>";
        int pts = c->kind == CH_POINTS, turned = lies && !c->upward;
        char t[40];
        put_f(o, "<c:%s><c:axId val=\"1001\"/><c:scaling><c:orientation val=\"%s\"/></c:scaling><c:delete val=\"0\"/><c:axPos val=\"%s\"/>", pts ? "valAx" : "catAx", turned ? "maxMin" : "minMax", lies ? "l" : "b");
        if (pts) put_s(o, GRID);
        put_title(o, c->cat_title, 1000);
        put_f(o, "<c:numFmt formatCode=\"General\" sourceLinked=\"1\"/><c:majorTickMark val=\"none\"/><c:minorTickMark val=\"none\"/><c:tickLblPos val=\"low\"/><c:crossAx val=\"1002\"/><c:crosses val=\"autoZero\"/>%s",
              pts ? "<c:crossBetween val=\"midCat\"/></c:valAx>" : "<c:auto val=\"1\"/><c:lblAlgn val=\"ctr\"/><c:lblOffset val=\"100\"/><c:noMultiLvlLbl val=\"0\"/></c:catAx>");
        put_s(o, "<c:valAx><c:axId val=\"1002\"/><c:scaling><c:orientation val=\"minMax\"/>");
        if (isfinite(c->hi)) { num_out(c->hi, t, sizeof(t)); put_f(o, "<c:max val=\"%s\"/>", t); }
        if (isfinite(c->lo)) { num_out(c->lo, t, sizeof(t)); put_f(o, "<c:min val=\"%s\"/>", t); }
        put_f(o, "</c:scaling><c:delete val=\"0\"/><c:axPos val=\"%s\"/>%s", lies ? "b" : "l", GRID);
        put_title(o, c->num_title, 1000);
        int areas = 1;
        for (int i = 0; i < c->n; i++) areas &= c->s[i].kind == CH_AREA;
        put_f(o, "<c:numFmt formatCode=\"%s\" sourceLinked=\"%d\"/><c:majorTickMark val=\"none\"/><c:minorTickMark val=\"none\"/><c:tickLblPos val=\"nextTo\"/><c:crossAx val=\"1001\"/><c:crosses val=\"%s\"/><c:crossBetween val=\"%s\"/></c:valAx>",
              c->stacked == 2 ? "0%" : "General", c->stacked != 2, turned ? "max" : "autoZero", pts || areas ? "midCat" : "between");
    }
    put_s(o, "</c:plotArea>");
    if (c->legend) put_f(o, "<c:legend><c:legendPos val=\"%s\"/><c:overlay val=\"0\"/></c:legend>", LEG[c->legend > LEG_LEFT ? LEG_RIGHT : c->legend]);
    put_s(o, "<c:plotVisOnly val=\"1\"/><c:dispBlanksAs val=\"gap\"/></c:chart></c:chartSpace>");
}
/* where a sheet's charts are; their files are rId1 and on */
void drawing_write(out_t* o, const sheet_t* s) {
    put_s(o, HEAD "<xdr:wsDr xmlns:xdr=\"" DRAW "spreadsheetDrawing\" xmlns:a=\"" DRAW "main\">");
    for (int i = 0; i < s->ncharts; i++) {
        const chart_t* c = &s->charts[i];
        int col = c->col, row = c->row, x = c->dx + c->w, y = c->dy + c->h;
        for (int w; col < COLS_MAX - 1 && x >= (w = col_width(s, col)); col++) x -= w;
        for (int h; row < ROWS_MAX - 1 && y >= (h = row_height(s, row)); row++) y -= h;
        put_f(o, "<xdr:twoCellAnchor editAs=\"oneCell\"><xdr:from><xdr:col>%d</xdr:col><xdr:colOff>%d</xdr:colOff><xdr:row>%d</xdr:row><xdr:rowOff>%d</xdr:rowOff></xdr:from>", c->col, c->dx * EMU, c->row, c->dy * EMU);
        put_f(o, "<xdr:to><xdr:col>%d</xdr:col><xdr:colOff>%d</xdr:colOff><xdr:row>%d</xdr:row><xdr:rowOff>%d</xdr:rowOff></xdr:to>", col, most(0, least(x, 200000)) * EMU, row, most(0, least(y, 200000)) * EMU);
        put_f(o, "<xdr:graphicFrame macro=\"\"><xdr:nvGraphicFramePr><xdr:cNvPr id=\"%d\" name=\"Chart %d\"/><xdr:cNvGraphicFramePr/></xdr:nvGraphicFramePr><xdr:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"0\" cy=\"0\"/></xdr:xfrm>", i + 2, i + 1);
        put_f(o, "<a:graphic><a:graphicData uri=\"" DRAW "chart\"><c:chart xmlns:c=\"" DRAW "chart\" xmlns:r=\"" DOCS "\" r:id=\"rId%d\"/></a:graphicData></a:graphic></xdr:graphicFrame><xdr:clientData/></xdr:twoCellAnchor>", i + 1);
    }
    put_s(o, "</xdr:wsDr>");
}
