/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Lines and pages (layout.h) */
#include "layout.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int  (*lay_width)(int face, int px, const char* s, int n);
void (*lay_face)(int face, int px, int* above, int* line);

static int least(int a, int b) { return a < b ? a : b; }
static int most(int a, int b) { return a > b ? a : b; }
static void* grown(void* p, size_t n) { p = realloc(p, n ? n : 1); if (!p) { fputs("writer: no memory\n", stderr); abort(); } return p; }
#define GROW(v, n, cap, more) do { if ((n) + (more) > (cap)) { (cap) = ((n) + (more)) * 2 + 16; (v) = grown((v), (size_t)(cap) * sizeof(*(v))); } } while (0)

void lay_free(lay_t* l) { if (l) { free(l->l); free(l); } }

style_t lay_style(const doc_t* d, const para_t* p) {
    style_t s = d->st[p->s.style < PS_STYLES ? p->s.style : PS_NORMAL];
    if (p->s.align) s.align = p->s.align;
    if (p->s.line) s.line = p->s.line;
    s.indent = (uint8_t)least(s.indent + p->s.indent, 40);
    if (p->s.table && p->s.style == PS_NORMAL) { s.before = s.after = 0; if (!p->s.line) s.line = 20; }
    return s;
}
int lay_left(const doc_t* d, const para_t* p) { return lay_style(d, p).indent * 19 + (p->s.list ? 32 * (p->s.level + 1) : 0); }
int lay_px(const doc_t* d, const para_t* p, const look_t* l, int* face) {
    style_t s = lay_style(d, p);
    int f = l ? doc_flags(d, p, l) : s.flags, z = l && l->size ? l->size : s.size;
    if (face) *face = (f & TF_MONO ? FACE_MONO : FACE_SANS) + (f & TF_BOLD ? 1 : 0);
    z = (z * 2 + 1) / 3;
    if (f & (TF_SUPER | TF_SUB)) z = (z * 2 + 1) / 3;
    return least(most(z, 4), 200);
}
static int letter_len(const char* s, int left) { int c = (unsigned char)*s, n = c < 0xC0 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4; return n > left ? 1 : n; }
static uint32_t letter(const char* s, int n) {
    const uint8_t* u = (const uint8_t*)s;
    return n == 1 ? *u : n == 2 ? (u[0] & 31u) << 6 | (u[1] & 63u) : n == 3 ? (u[0] & 15u) << 12 | (u[1] & 63u) << 6 | (u[2] & 63u) : (u[0] & 7u) << 18 | (u[1] & 63u) << 12 | (u[2] & 63u) << 6 | (u[3] & 63u);
}
#define IS_END(p, o) ((o) >= 3 && !memcmp((p)->t + (o) - 3, LINE_END, 3))          /* a line that is ended there */
static int any_break(uint32_t c) { return (c >= 0x2E80 && c < 0xA4D0) || (c >= 0xAC00 && c < 0xD7B0) || (c >= 0xF900 && c < 0xFB00) || (c >= 0x20000 && c < 0x30000); }      /* (Chinese, Japanese, Korean: between any two) */
#define TAB 48
static int tab_to(int x) { return (x / TAB + 1) * TAB; }
static void image_size(const doc_t* d, int image, int width, int* w, int* h) {
    const image_t* m = &d->image[image - 1];
    *w = most(m->w, 1); *h = most(m->h, 1);
    if (*w > width) { *h = most(1, (int)((long)*h * width / *w)); *w = width; }
}

/* the width of bytes a..b of run l, from x on (tabs) */
static int span(const doc_t* d, const para_t* p, const look_t* l, int a, int b, int x, int width) {
    int face, px = lay_px(d, p, l, &face), w = 0;
    if (l->image) { int iw, ih; image_size(d, l->image, width, &iw, &ih); return iw * ((b - a) / 3); }
    if (IS_END(p, b) && b - 3 >= a) b -= 3;
    for (int i = a; i < b; ) {
        const char* t = (const char*)memchr(p->t + i, '\t', (size_t)(b - i));
        int e = t ? (int)(t - p->t) : b;
        if (e > i) w += lay_width(face, px, p->t + i, e - i);
        if (t) w = tab_to(x + w) - x;
        i = e + (t != NULL);
    }
    return w;
}

/* a paragraph's lines, in a column `width` wide */
static void lay_para(const doc_t* d, para_t* p, int width, uint32_t key) {
    if (p->lay && p->lay->width == width && p->lay->key == key) return;
    lay_free(p->lay);
    lay_t* y = (lay_t*)memset(grown(NULL, sizeof(lay_t)), 0, sizeof(lay_t));
    p->lay = y;
    y->width = width;
    y->key = key;
    style_t st = lay_style(d, p);
    int room = most(width - lay_left(d, p), 30), cap = 0, at = 0, run = 0;
    do {
        int x = 0, i = at, good = -1, good_x = 0, k = run, ended = 0;
        /* letters, as long as they fit; good: after the last place to break */
        while (i < p->n) {
            while (k < p->nr - 1 && i >= p->r[k].end) k++;
            const look_t* l = &p->r[k].look;
            int n = letter_len(p->t + i, p->r[k].end - i);
            uint32_t c = letter(p->t + i, n);
            /* (a word at a time, where there is one) */
            if (c == 0x2028) { i += n; ended = 1; break; }
            if (!l->image && c != ' ' && c != '\t' && !any_break(c)) {
                int e = i;
                while (e < p->r[k].end && p->t[e] != ' ' && p->t[e] != '\t' && p->t[e] != '-' && (unsigned char)p->t[e] < 0xE2) e++;
                if (e > i) { int w = span(d, p, l, i, e, x, room); if (x + w <= room) { x += w; i = e; continue; } }
            }
            int w = span(d, p, l, i, i + n, x, room);
            if (c == ' ') { x += w; i += n; good = i; good_x = x - w; continue; }            /* (spaces may hang over the end) */
            /* (one that is longer than a line: as many letters as fit, measured together) */
            if (!l->image && c != '\t' && good <= at && !any_break(c)) {
                int a = most(at, k ? p->r[k - 1].end : 0), b = i, x0 = a < i ? x - span(d, p, l, a, i, 0, room) : x;
                while (b < p->r[k].end && p->t[b] != ' ' && p->t[b] != '\t' && (b == i || x0 + span(d, p, l, a, b + letter_len(p->t + b, p->r[k].end - b), 0, room) <= room)) b += letter_len(p->t + b, p->r[k].end - b);
                if (b > i + n) { x = x0 + span(d, p, l, a, b, 0, room); i = b; continue; }
            }
            if (x + w > room && i > at) break;
            x += w;
            i += n;
            if (c == '\t' || c == '-' || any_break(c) || l->image) { good = i; good_x = x; }
        }
        int to = i;
        if (ended) {}
        else if (i < p->n && good > at) { to = good; x = good_x; }
        else if (i < p->n) good_x = x;
        /* (as it is drawn: a run at a time, without the spaces at its end) */
        int e = ended ? to - 3 : to, n;
        while (e > at && p->t[e - 1] == ' ') e--;
        frag_t f[256];
        line_t q = { .from = at, .to = e };
        n = e > at ? lay_frags(d, p, &q, f, 256) : 0;
        x = n ? f[n - 1].x + f[n - 1].w : 0;
        GROW(y->l, y->n, cap, 1);
        line_t* l = &y->l[y->n++];
        *l = (line_t){ .from = at, .to = to, .y = y->h, .w = x };
        /* as tall as the tallest in it */
        int up = 0, down = 0, text = 0;
        for (int q = run, a = at; ; a = p->r[q++].end) {
            while (q < p->nr - 1 && p->r[q].end <= a) q++;
            const look_t* o = &p->r[q].look;
            int face, px = lay_px(d, p, o, &face), above, line;
            if (o->image && to > at) { int iw, ih; image_size(d, o->image, room, &iw, &ih); up = most(up, ih); down = most(down, 3); }
            else {
                if (doc_flags(d, p, o) & (TF_SUPER | TF_SUB)) px = (px * 3 + 1) / 2;
                lay_face(face, px, &above, &line);
                up = most(up, above); down = most(down, line - above); text = most(text, line);
            }
            if (q == p->nr - 1 || p->r[q].end >= to) break;
        }
        int more = most(text, 1) * ((st.line ? st.line : 20) - 20) / 20;      /* (between the lines: of the letters', not of a picture's height) */
        l->h = most(up + down + more, 1);
        l->base = up + more / 2;
        int left = room - x;
        if (left > 0) {
            if (st.align == PA_CENTER) l->x = left / 2;
            else if (st.align == PA_RIGHT) l->x = left;
            else if (st.align == PA_JUSTIFY && to < p->n && !ended && !memchr(p->t + at, '\t', (size_t)(to - at))) {
                for (int c = at; c < e; c++) l->gaps += p->t[c] == ' ';
                if (l->gaps) { n = lay_frags(d, p, l, f, 256); while (n > 1 && f[n - 1].from >= e) n--; l->room = most(room - f[n - 1].x - f[n - 1].w, 0); }       /* (word by word) */
            }
        }
        y->h += l->h;
        at = to;
        while (run < p->nr - 1 && p->r[run].end <= at) run++;
    } while (at < p->n || (at && IS_END(p, at) && y->l[y->n - 1].to > y->l[y->n - 1].from));
}

int lay_frags(const doc_t* d, const para_t* p, const line_t* l, frag_t* f, int max) {
    int n = 0, x = l->x, gap = 0, room = most(p->lay->width - lay_left(d, p), 30), end = l->to;
    if (l->gaps) while (end > l->from && p->t[end - 1] == ' ') end--;
    for (int k = 0, a = l->from; a < l->to && n < max; ) {
        while (k < p->nr - 1 && p->r[k].end <= a) k++;
        const look_t* o = &p->r[k].look;
        int e = least(p->r[k].end, l->to);
        if (e == l->to && IS_END(p, e)) { if (a >= e - 3) break; e -= 3; }
        if (o->image) e = least(e, a + 3);
        else {
            const char* t = (const char*)memchr(p->t + a, '\t', (size_t)(e - a));
            if (t) e = t == p->t + a ? a + 1 : (int)(t - p->t);
            else if (l->gaps) { const char* s = (const char*)memchr(p->t + a, ' ', (size_t)(e - a)); if (s) e = (int)(s - p->t) + 1; if (a < end) e = least(e, end); }
        }
        frag_t* g = &f[n++];
        *g = (frag_t){ .from = a, .to = e, .x = x, .look = *o };
        g->px = lay_px(d, p, o, &g->face);
        if (doc_flags(d, p, o) & TF_SUPER) g->up = g->px / 2;
        if (doc_flags(d, p, o) & TF_SUB) g->up = -g->px / 4;
        g->w = span(d, p, o, a, e, x - l->x, room);
        if (l->gaps && e <= end && p->t[e - 1] == ' ' && !o->image) { g->w += (int)((long)l->room * (gap + 1) / l->gaps - (long)l->room * gap / l->gaps); gap++; }
        x += g->w;
        a = e;
    }
    return n;
}

/* ── lists ── */

static void numbers(view_t* v, const doc_t* d) {
    static struct { int at[LEVELS]; } *c;
    static int cap;
    if (d->nums + 1 > cap) { cap = (d->nums + 1) * 2 + 16; c = grown(c, (size_t)cap * sizeof(*c)); }
    memset(c, 0, (size_t)(d->nums + 1) * sizeof(*c));
    for (int i = 0; i < d->n; i++) {
        const shape_t* s = &d->p[i]->s;
        v->num[i] = 0;
        if (!s->list || s->num > d->nums) continue;
        int* a = c[s->num].at;
        v->num[i] = ++a[s->level];
        for (int k = s->level + 1; k < LEVELS; k++) a[k] = 0;
    }
}
static void roman(int n, int big, char* t, size_t cap) {
    static const struct { int v; const char* s; } R[] = { { 1000, "m" }, { 900, "cm" }, { 500, "d" }, { 400, "cd" }, { 100, "c" }, { 90, "xc" }, { 50, "l" }, { 40, "xl" }, { 10, "x" }, { 9, "ix" }, { 5, "v" }, { 4, "iv" }, { 1, "i" } };
    size_t k = 0;
    *t = 0;
    for (int i = 0; i < 13; i++) while (n >= R[i].v && k + 4 < cap) { for (const char* s = R[i].s; *s; s++) t[k++] = (char)(big ? *s - 32 : *s); t[k] = 0; n -= R[i].v; }
}
void lay_label(const doc_t* d, const view_t* v, int p, char* t, size_t cap) {
    const shape_t* s = &d->p[p]->s;
    int n = v->num[p], k = s->list;
    char a[24] = "";
    *t = 0;
    if (!k || cap < 2) return;
    if (k == PL_BULLET) { snprintf(t, cap, "%s", s->level % 3 == 0 ? "\xE2\x80\xA2" : s->level % 3 == 1 ? "\xE2\x97\xA6" : "\xE2\x96\xAA"); return; }
    if (k == PL_ROMAN || k == PL_UROMAN) roman(n, k == PL_UROMAN, a, sizeof(a));
    else if (k == PL_LETTER || k == PL_ULETTER) { int m = (n - 1) % 26, r = least((n - 1) / 26 + 1, 20); memset(a, (k == PL_LETTER ? 'a' : 'A') + most(m, 0), (size_t)r); a[r] = 0; }
    else snprintf(a, sizeof(a), "%d", n);
    snprintf(t, cap, "%s.", a);
}

/* ── pages ── */

static void new_page(view_t* v, const doc_t* d) { GROW(v->page, v->pages, v->pcap, 1); v->page[v->pages++] = d->page_h; }
static void slot(view_t* v, slot_t s) { GROW(v->s, v->ns, v->scap, 1); v->s[v->ns++] = s; }
static uint32_t key_of(const doc_t* d) {                             /* what the lines depend on besides the paragraph */
    uint32_t h = 2166136261u;
    const uint8_t* b = (const uint8_t*)d->st;
    for (size_t i = 0; i < sizeof(d->st); i++) h = (h ^ b[i]) * 16777619u;
    return h | 1;
}
static int is_title(const para_t* p) { return p->s.style == PS_TITLE || (p->s.style >= PS_H1 && p->s.style <= PS_H4); }
static int pt20(int v) { return (v + 7) / 15; }                      /* 1/20 pt in 1/96 inch */

static int table(view_t* v, const doc_t* d, int i, int* y, uint32_t key) {                       /* from paragraph i on: the first after it */
    int t = d->p[i]->s.table, bottom = d->page_h - d->bottom;
    const table_t* T = &d->table[t - 1];
    while (i < d->n && d->p[i]->s.table == t) {
        int row = d->p[i]->s.row, h = 0, first = v->ns;
        int x = d->left, cy = 0, col = -1;
        for (; i < d->n && d->p[i]->s.table == t && d->p[i]->s.row == row; i++) {
            para_t* p = d->p[i];
            if (p->s.col != col) { col = p->s.col; cy = CELL_Y; x = d->left; for (int c = 0; c < col; c++) x += T->w[c]; }
            int w = T->w[col];
            lay_para(d, p, most(w - 2 * CELL_X, 20), key);
            style_t st = lay_style(d, p);
            if (cy > CELL_Y) cy += pt20(st.before);
            v->first[i] = v->ns;
            slot(v, (slot_t){ i, 0, p->lay->n, 0, x + CELL_X, cy, x, x + w });
            cy += p->lay->h;
            h = most(h, cy + CELL_Y);
            cy += pt20(st.after);
        }
        if (*y + h > bottom && *y > d->top) { new_page(v, d); *y = d->top; }
        if (*y + h > bottom) v->page[v->pages - 1] = *y + h + d->bottom;                 /* (taller than a page: that one is longer) */
        for (int k = first; k < v->ns; k++) { v->s[k].page = v->pages - 1; v->s[k].y += *y; }
        GROW(v->r, v->nr, v->rcap, 1);
        v->r[v->nr++] = (row_t){ v->pages - 1, d->left, *y, h, t, row };
        *y += h;
    }
    *y += 4;
    return i;
}
void lay_doc(view_t* v, const doc_t* d) {
    if (v->of == d && v->now == d->now) return;
    v->of = d;
    v->now = d->now;
    v->ns = v->nr = v->pages = 0;
    if (d->n > v->ncap) { v->ncap = d->n * 2; v->num = grown(v->num, (size_t)v->ncap * sizeof(int)); v->first = grown(v->first, (size_t)v->ncap * sizeof(int)); }
    numbers(v, d);
    uint32_t key = key_of(d);
    int width = most(d->page_w - d->left - d->right, 60), bottom = most(d->page_h - d->bottom, d->top + 40), y = d->top, gap = 0;
    new_page(v, d);
    for (int i = 0; i < d->n; ) {
        para_t* p = d->p[i];
        if (p->s.table) { y += gap; gap = 0; i = table(v, d, i, &y, key); continue; }
        lay_para(d, p, width, key);
        style_t st = lay_style(d, p);
        int fresh = y == d->top && !gap;
        if (p->s.new_page && !(v->pages == 1 && fresh && !i)) { new_page(v, d); y = d->top; fresh = 1; gap = 0; }
        if (!fresh) y += gap + pt20(st.before);
        /* a title does not stay alone at the end of a page */
        if (!fresh && is_title(p) && y + p->lay->h + 44 > bottom) { new_page(v, d); y = d->top; }
        v->first[i] = v->ns;
        for (int a = 0; a < p->lay->n; ) {
            int b = a, h = 0;
            while (b < p->lay->n && y + h + p->lay->l[b].h <= bottom) h += p->lay->l[b++].h;
            if (b == a && y == d->top) { h = p->lay->l[b++].h; v->page[v->pages - 1] = most(v->page[v->pages - 1], y + h + d->bottom); }
            if (b > a) slot(v, (slot_t){ i, a, b, v->pages - 1, d->left, y, 0, d->page_w });
            y += h;
            a = b;
            if (a < p->lay->n) { new_page(v, d); y = d->top; }
        }
        gap = pt20(st.after);
        if (p->s.list && i + 1 < d->n && d->p[i + 1]->s.list && d->p[i + 1]->s.num == p->s.num) gap = least(gap, 2);         /* (close together in a list) */
        i++;
    }
}
void lay_end(view_t* v) { free(v->s); free(v->r); free(v->page); free(v->num); free(v->first); memset(v, 0, sizeof(*v)); }

/* ── the cursor ── */

static int line_y(const slot_t* s, const para_t* p, int l) { return s->y + p->lay->l[l].y - p->lay->l[s->l0].y; }
static int x_of(const doc_t* d, const para_t* p, const line_t* l, int o) {
    frag_t f[256];
    int n = lay_frags(d, p, l, f, 256), x = l->x;
    for (int i = 0; i < n; i++) {
        if (o <= f[i].from) return f[i].x;
        if (o < f[i].to && !f[i].look.image) return f[i].x + span(d, p, &f[i].look, f[i].from, o, 0, 1 << 20);
        x = f[i].x + f[i].w;
    }
    return x;
}
spot_t lay_find(const view_t* v, const doc_t* d, pos_t at, int end) {
    const para_t* p = d->p[at.p];
    int k = v->first[at.p], l = 0;
    for (l = 0; l < p->lay->n - 1 && (at.o > p->lay->l[l].to || (at.o == p->lay->l[l].to && !end)); l++) {}
    while (k + 1 < v->ns && v->s[k + 1].p == at.p && l >= v->s[k].l1) k++;
    const slot_t* s = &v->s[k];
    const line_t* q = &p->lay->l[l];
    return (spot_t){ s->page, s->x + lay_left(d, p) + x_of(d, p, q, at.o), line_y(s, p, l), q->h, k, l };
}
/* the letter's edge nearest to x on a line */
static pos_t on_line(const doc_t* d, const slot_t* s, int l, int x, int* end) {
    const para_t* p = d->p[s->p];
    const line_t* q = &p->lay->l[l];
    frag_t f[256];
    int n = lay_frags(d, p, q, f, 256), o = q->from;
    x -= s->x + lay_left(d, p);
    for (int i = 0; i < n; i++) {
        if (x >= f[i].x + f[i].w) { o = f[i].to; continue; }
        o = f[i].from;
        if (f[i].look.image || p->t[o] == '\t') { if (x > f[i].x + f[i].w / 2) o = f[i].to; break; }
        for (int was = f[i].x; o < f[i].to; ) {
            int e = o + letter_len(p->t + o, f[i].to - o), now = f[i].x + span(d, p, &f[i].look, f[i].from, e, 0, 1 << 20);
            if (x < (was + now) / 2) break;
            was = now;
            o = e;
        }
        break;
    }
    /* (the end of a line that goes on: before its last space) */
    if (o == q->to && l + 1 < p->lay->n && o > q->from && p->t[o - 1] == ' ') o--;
    if (o == q->to && l + 1 < p->lay->n && IS_END(p, o)) o -= 3;
    if (end) *end = o == q->to && l + 1 < p->lay->n;
    return (pos_t){ s->p, o };
}
pos_t lay_hit(const view_t* v, const doc_t* d, int page, int x, int y, int* end) {
    int best = -1, line = 0;
    long long far = 1LL << 60;
    for (int k = 0; k < v->ns; k++) {
        const slot_t* s = &v->s[k];
        if (s->page != page) continue;
        const para_t* p = d->p[s->p];
        int bottom = line_y(s, p, s->l1 - 1) + p->lay->l[s->l1 - 1].h;
        long long dy = y < s->y ? s->y - y : y >= bottom ? y - bottom + 1 : 0, dx = p->s.table ? (x < s->cx0 ? s->cx0 - x : x >= s->cx1 ? x - s->cx1 + 1 : 0) : 0, m = dy * 4096 + dx;
        /* (in a row of a table, the cell under the mouse: not the one whose text is nearest) */
        if (p->s.table && dy) for (int r = 0; r < v->nr; r++) if (v->r[r].page == page && v->r[r].table == p->s.table && v->r[r].row == p->s.row && y >= v->r[r].y && y < v->r[r].y + v->r[r].h) m = dx * 4096 + dy;
        if (m < far) { far = m; best = k; for (line = s->l0; line < s->l1 - 1 && y >= line_y(s, p, line + 1); line++) {} }
    }
    if (best < 0) return (pos_t){ 0, 0 };
    return on_line(d, &v->s[best], line, x, end);
}
pos_t lay_updown(const view_t* v, const doc_t* d, pos_t at, int is_end, int x, int dir, int* end) {
    spot_t c = lay_find(v, d, at, is_end);
    int best = -1, line = 0, side = 1 << 30;
    long near = 0x7FFFFFFF;
    if (end) *end = is_end;
    for (int k = 0; k < v->ns; k++) {
        const slot_t* s = &v->s[k];
        if (s->page < c.page - 1 || s->page > c.page + 1) continue;
        const para_t* p = d->p[s->p];
        for (int l = s->l0; l < s->l1; l++) {
            int y = line_y(s, p, l), h = p->lay->l[l].h;
            long off = dir > 0 ? (s->page - c.page) * 100000L + y - (c.y + c.h) : (c.page - s->page) * 100000L + c.y - (y + h);
            if (off < -2 || (k == c.slot && l == c.line)) continue;
            int dx = p->s.table ? (x < s->cx0 ? s->cx0 - x : x >= s->cx1 ? x - s->cx1 + 1 : 0) : 0;
            /* (the nearest line; of several cells beside each other, the one at x) */
            long m = off + (dx ? 30 : 0);
            if (dx && d->p[at.p]->s.table == p->s.table && d->p[at.p]->s.row == p->s.row) continue;
            if (m < near || (m < near + 30 && dx < side)) { near = m < near ? m : near; side = dx; best = k; line = l; }
        }
    }
    if (best < 0) return at;
    return on_line(d, &v->s[best], line, x, end);
}
pos_t lay_edge(const view_t* v, const doc_t* d, pos_t at, int is_end, int right, int* end) {
    spot_t c = lay_find(v, d, at, is_end);
    const para_t* p = d->p[at.p];
    const line_t* l = &p->lay->l[c.line];
    int o = right ? l->to : l->from, on = right && c.line + 1 < p->lay->n;
    if (on && o > l->from && p->t[o - 1] == ' ') { o--; on = 0; }
    else if (on && IS_END(p, o)) { o -= 3; on = 0; }
    if (end) *end = on;
    return (pos_t){ at.p, o };
}
