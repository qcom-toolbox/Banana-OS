/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The document and what is done to it (doc.h) */
#include "doc.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

void lay_free(struct lay* l);            /* layout.c */

static int least(int a, int b) { return a < b ? a : b; }
static int most(int a, int b) { return a > b ? a : b; }
static void* grown(void* p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) { fputs("writer: no memory\n", stderr); abort(); }
    return p;
}
static void* need(size_t n) { return memset(grown(NULL, n), 0, n); }
#define GROW(v, n, cap, more) do { if ((n) + (more) > (cap)) { (cap) = ((n) + (more)) * 2 + 8; (v) = grown((v), (size_t)(cap) * sizeof(*(v))); } } while (0)

const char* const STYLE_NAME[PS_STYLES] = { "Normal", "Title", "Subtitle", "Heading 1", "Heading 2", "Heading 3", "Heading 4", "Quote", "Code" };
static const style_t STYLES[PS_STYLES] = {
    [PS_NORMAL]   = { 22, 0, NO_COLOR, 0, 160, 22, PA_LEFT, 0 },
    [PS_TITLE]    = { 52, TF_BOLD, NO_COLOR, 0, 120, 20, PA_LEFT, 0 },
    [PS_SUBTITLE] = { 28, 0, 0x5A6472, 0, 240, 20, PA_LEFT, 0 },
    [PS_H1]       = { 36, TF_BOLD, 0x1F4E8C, 360, 120, 20, PA_LEFT, 0 },
    [PS_H2]       = { 30, TF_BOLD, 0x1F4E8C, 280, 100, 20, PA_LEFT, 0 },
    [PS_H3]       = { 25, TF_BOLD, 0x1F4E8C, 220, 80, 20, PA_LEFT, 0 },
    [PS_H4]       = { 22, TF_BOLD | TF_ITALIC, 0x1F4E8C, 180, 60, 20, PA_LEFT, 0 },
    [PS_QUOTE]    = { 22, TF_ITALIC, 0x4A5462, 120, 160, 22, PA_LEFT, 2 },
    [PS_CODE]     = { 20, TF_MONO, NO_COLOR, 0, 0, 20, PA_LEFT, 1 },
};
style_t doc_style(int style) { return STYLES[style]; }

int same_look(const look_t* a, const look_t* b) {
    return a->flags == b->flags && a->size == b->size && a->color == b->color && a->mark == b->mark && a->link == b->link && a->image == b->image;
}
static const look_t PLAIN = { 0, 0, NO_COLOR, NO_COLOR, 0, 0 };
int doc_flags(const doc_t* d, const para_t* p, const look_t* l) {
    int f = d->st[p->s.style < PS_STYLES ? p->s.style : PS_NORMAL].flags;
    if (l->flags & TF_NO_BOLD) f &= ~TF_BOLD;
    if (l->flags & TF_NO_ITALIC) f &= ~TF_ITALIC;
    return f | (l->flags & ~(TF_NO_BOLD | TF_NO_ITALIC));
}
int doc_clean(char* s, int n) {
    int m = 0;
    for (int i = 0; i < n; ) {
        const uint8_t* u = (const uint8_t*)s + i;
        int k = *u < 0x80 ? 1 : *u >= 0xC2 && *u < 0xE0 ? 2 : *u >= 0xE0 && *u < 0xF0 ? 3 : *u >= 0xF0 && *u < 0xF5 ? 4 : 0, good = k && i + k <= n;
        for (int j = 1; good && j < k; j++) good = (u[j] & 0xC0) == 0x80;
        if (!good) { i++; continue; }
        if (*u == '\r') { s[m++] = '\n'; i += i + 1 < n && u[1] == '\n' ? 2 : 1; continue; }
        if ((*u < 32 && *u != '\n' && *u != '\t') || *u == 127 || (k == 3 && (!memcmp(u, "\xEF\xBF\xBC", 3) || !memcmp(u, "\xEF\xBB\xBF", 3)))) { i += k; continue; }
        memmove(s + m, u, (size_t)k);
        m += k;
        i += k;
    }
    return m;
}
int pos_cmp(pos_t a, pos_t b) { return a.p != b.p ? (a.p < b.p ? -1 : 1) : a.o != b.o ? (a.o < b.o ? -1 : 1) : 0; }

/* ── paragraphs ── */

void build_add(build_t* b, const char* s, int n, look_t l) {
    if (n <= 0) return;
    GROW(b->t, b->n, b->cap, n);
    memcpy(b->t + b->n, s, (size_t)n);
    b->n += n;
    if (b->nr && same_look(&b->r[b->nr - 1].look, &l)) { b->r[b->nr - 1].end = b->n; return; }
    GROW(b->r, b->nr, b->rcap, 1);
    b->r[b->nr++] = (run_t){ b->n, l };
}
/* bytes a..b of p */
static void build_part(build_t* b, const para_t* p, int from, int to) {
    for (int i = 0, at = 0; i < p->nr; at = p->r[i++].end) {
        int x = most(at, from), y = least(p->r[i].end, to);
        if (y > x) build_add(b, p->t + x, y - x, p->r[i].look);
    }
}
para_t* build_done(build_t* b, shape_t s, look_t empty) {
    para_t* p = (para_t*)need(sizeof(para_t) + (size_t)b->n + 1);
    p->refs = 1;
    p->s = s;
    p->n = b->n;
    if (b->n) memcpy(p->t, b->t, (size_t)b->n);
    if (!b->nr) { GROW(b->r, 0, b->rcap, 1); empty.image = 0; b->r[b->nr++] = (run_t){ 0, empty }; }
    p->nr = b->nr;
    p->r = (run_t*)need((size_t)b->nr * sizeof(run_t));
    memcpy(p->r, b->r, (size_t)b->nr * sizeof(run_t));
    free(b->t);
    free(b->r);
    memset(b, 0, sizeof(*b));
    return p;
}
static void drop(para_t* p) {
    if (!p || --p->refs) return;
    lay_free(p->lay);
    free(p->r);
    free(p);
}
static look_t first_look(const para_t* p) { return p->r[0].look; }
static para_t* part(const para_t* p, int from, int to) {
    build_t b = { 0 };
    build_part(&b, p, from, to);
    return build_done(&b, p->s, doc_look_of(p, from ? from - 1 : 0));
}
look_t doc_look_of(const para_t* p, int o) {
    for (int i = 0; i < p->nr; i++) if (o < p->r[i].end) return p->r[i].look;
    return p->r[p->nr - 1].look;
}
look_t doc_look(const doc_t* d, pos_t at) {
    const para_t* p = d->p[at.p];
    look_t l = doc_look_of(p, at.o ? at.o - 1 : 0);
    if (l.link && at.o && (at.o == p->n || doc_look_of(p, at.o).link != l.link)) l.link = 0;       /* (at its end: not a part of it) */
    l.image = 0;
    return l;
}

/* ── the document ── */

doc_t* doc_new(void) {
    doc_t* d = (doc_t*)need(sizeof(doc_t));
    memcpy(d->st, STYLES, sizeof(STYLES));
    strcpy(d->font, "Arial");
    d->page_w = 794; d->page_h = 1123;                               /* (A4) */
    d->left = d->right = d->top = d->bottom = 94;
    build_t b = { 0 };
    doc_append(d, build_done(&b, (shape_t){ 0 }, PLAIN));
    d->now = 1;
    return d;
}
static void undo_free(undo_t* u);
void doc_free(doc_t* d) {
    if (!d) return;
    for (int i = 0; i < d->n; i++) drop(d->p[i]);
    free(d->p);
    undo_free(d->undo); undo_free(d->redo); undo_free(d->group);
    for (int i = 0; i < d->nimage; i++) if (!d->image[i].of) free(d->image[i].d);
    for (int i = 0; i < d->nlink; i++) free(d->link[i]);
    free(d->image); free(d->link); free(d->table);
    free(d);
}
void doc_clear(doc_t* d) { while (d->n) drop(d->p[--d->n]); }
void doc_forget(doc_t* d) { undo_free(d->undo); undo_free(d->redo); d->undo = d->redo = NULL; d->other |= d->dirty; d->saved = 0; }
void doc_append(doc_t* d, para_t* p) { GROW(d->p, d->n, d->cap, 1); d->p[d->n++] = p; }
int doc_add_table(doc_t* d, int cols, const uint16_t* w, int lines) {
    if (d->ntable >= 65000) return 0;
    d->table = (table_t*)grown(d->table, (size_t)(d->ntable + 1) * sizeof(table_t));
    table_t* t = &d->table[d->ntable++];
    memset(t, 0, sizeof(*t));
    t->cols = least(most(cols, 1), 63);
    t->lines = lines != 0;
    for (int i = 0; i < t->cols; i++) t->w[i] = w[i];
    return d->ntable;
}
int doc_add_image(doc_t* d, const void* data, size_t n, const char* kind, int w, int h) {
    if (d->nimage >= 65000) return 0;
    d->image = (image_t*)grown(d->image, (size_t)(d->nimage + 1) * sizeof(image_t));
    image_t* m = &d->image[d->nimage++];
    memset(m, 0, sizeof(*m));
    m->d = (uint8_t*)grown(NULL, n);
    memcpy(m->d, data, n);
    m->n = n;
    snprintf(m->kind, sizeof(m->kind), "%s", kind);
    m->w = w; m->h = h;
    return d->nimage;
}
int doc_add_link(doc_t* d, const char* to) {
    for (int i = 0; i < d->nlink; i++) if (!strcmp(d->link[i], to)) return i + 1;
    if (d->nlink >= 65000) return 0;
    d->link = (char**)grown(d->link, (size_t)(d->nlink + 1) * sizeof(char*));
    size_t n = strlen(to) + 1;
    d->link[d->nlink] = (char*)grown(NULL, n);
    memcpy(d->link[d->nlink++], to, n);
    return d->nlink;
}
pos_t doc_last(const doc_t* d) { return (pos_t){ d->n - 1, d->p[d->n - 1]->n }; }

/* ── undo ── */

typedef struct { int at, n_new, n_old; para_t** old; } op_t;
struct undo { undo_t* next; op_t* op; int n, cap; pos_t before, after; int typed, id; };
#define UNDO_MOST 500

static void undo_free(undo_t* u) {
    while (u) {
        undo_t* next = u->next;
        for (int i = 0; i < u->n; i++) { for (int k = 0; k < u->op[i].n_old; k++) drop(u->op[i].old[k]); free(u->op[i].old); }
        free(u->op);
        free(u);
        u = next;
    }
}
static int top(const doc_t* d) { return d->undo ? d->undo->id : 0; }
static void changed(doc_t* d) { d->now++; d->dirty = d->other || top(d) != d->saved; }
void doc_saved(doc_t* d) { d->saved = top(d); d->other = d->dirty = 0; if (d->undo) d->undo->typed = 0; }
void doc_touched(doc_t* d) { d->other = 1; changed(d); }
void doc_begin(doc_t* d, pos_t at) {
    if (d->depth++) return;
    d->group = (undo_t*)need(sizeof(undo_t));
    d->group->before = at;
}
void doc_end(doc_t* d, pos_t at) {
    if (--d->depth) return;
    undo_t* g = d->group;
    d->group = NULL;
    if (!g->n) { undo_free(g); return; }
    g->after = at;
    g->id = ++d->ids;
    undo_free(d->redo);
    d->redo = NULL;
    g->next = d->undo;
    d->undo = g;
    int n = 0;
    for (undo_t* u = g; u; u = u->next) if (++n == UNDO_MOST && u->next) { undo_free(u->next); u->next = NULL; if (!d->saved) d->saved = -1; }
    changed(d);
}
/* n paragraphs from `at` on give way to the m of v (which are ours now) */
static para_t** swap_in(doc_t* d, int at, int n, para_t** v, int m) {
    para_t** old = (para_t**)grown(NULL, (size_t)n * sizeof(para_t*));
    if (n) memcpy(old, d->p + at, (size_t)n * sizeof(para_t*));
    GROW(d->p, d->n, d->cap, m);
    memmove(d->p + at + m, d->p + at + n, (size_t)(d->n - at - n) * sizeof(para_t*));
    if (m) memcpy(d->p + at, v, (size_t)m * sizeof(para_t*));
    d->n += m - n;
    return old;
}
static void put(doc_t* d, int at, int n, para_t** v, int m) {
    undo_t* g = d->group;
    para_t** old = swap_in(d, at, n, v, m);
    GROW(g->op, g->n, g->cap, 1);
    g->op[g->n++] = (op_t){ at, m, n, old };
}
static void put1(doc_t* d, int at, para_t* p) { put(d, at, 1, &p, 1); }
static int back(doc_t* d, undo_t** from, undo_t** to, pos_t* at, int redo) {
    undo_t* u = *from;
    if (!u || d->depth) return 0;
    *from = u->next;
    for (int i = 0; i < u->n; i++) {
        op_t* o = &u->op[redo ? i : u->n - 1 - i];
        para_t** now = swap_in(d, o->at, o->n_new, o->old, o->n_old);
        free(o->old);
        o->old = now;
        int t = o->n_new; o->n_new = o->n_old; o->n_old = t;
    }
    u->typed = 0;
    u->next = *to;
    *to = u;
    changed(d);
    if (at) *at = redo ? u->after : u->before;
    return 1;
}
int doc_undo(doc_t* d, pos_t* at) { return back(d, &d->undo, &d->redo, at, 0); }
int doc_redo(doc_t* d, pos_t* at) { return back(d, &d->redo, &d->undo, at, 1); }

/* ── text in and out ── */

pos_t doc_type(doc_t* d, pos_t at, const char* s, int n, look_t l) {
    const para_t* p = d->p[at.p];
    if (n <= 0) return at;
    build_t b = { 0 };
    if (!memchr(s, '\n', (size_t)n)) {
        build_part(&b, p, 0, at.o);
        build_add(&b, s, n, l);
        build_part(&b, p, at.o, p->n);
        para_t* q = build_done(&b, p->s, l);
        pos_t to = { at.p, at.o + n };
        undo_t* u = d->undo;
        /* typed on from the last: one undo for a word */
        if (!d->depth && u && u->typed && !d->redo && !pos_cmp(u->after, at) && u->n == 1 && u->op[0].at == at.p && u->op[0].n_new == 1 && !(at.o && p->t[at.o - 1] == ' ' && *s != ' ')) {
            drop(d->p[at.p]);
            d->p[at.p] = q;
            u->after = to;
            u->id = ++d->ids;
            changed(d);
            return to;
        }
        doc_begin(d, at);
        put1(d, at.p, q);
        d->group->typed = d->depth == 1;
        doc_end(d, to);
        return to;
    }
    para_t** v = NULL;
    int m = 0, cap = 0, tail = p->n - at.o;
    shape_t shape = p->s;
    build_part(&b, p, 0, at.o);
    for (const char* e = s + n; ; ) {
        const char* q = (const char*)memchr(s, '\n', (size_t)(e - s));
        const char* end = q ? q : e;
        build_add(&b, s, (int)(end - s) - (q && end > s && end[-1] == '\r'), l);
        if (!q) break;
        GROW(v, m, cap, 1);
        v[m++] = build_done(&b, shape, l);
        shape.new_page = 0;
        s = q + 1;
    }
    build_part(&b, p, at.o, p->n);
    GROW(v, m, cap, 1);
    v[m++] = build_done(&b, shape, l);
    pos_t to = { at.p + m - 1, v[m - 1]->n - tail };
    doc_begin(d, at);
    put(d, at.p, 1, v, m);
    doc_end(d, to);
    free(v);
    return to;
}
pos_t doc_enter(doc_t* d, pos_t at) {
    const para_t* p = d->p[at.p];
    shape_t s = p->s;
    if (!p->n && s.list) {                                           /* an empty one of a list: out of it, a level at a time */
        doc_begin(d, at);
        if (s.level) doc_set_shape(d, at.p, at.p, S_LEVEL, -1); else doc_set_shape(d, at.p, at.p, S_LIST, PL_NONE);
        doc_end(d, at);
        return at;
    }
    int title = s.style != PS_NORMAL && s.style != PS_CODE && s.style != PS_QUOTE;
    look_t l = doc_look(d, at);
    para_t* v[2] = { part(p, 0, at.o), part(p, at.o, p->n) };
    v[1]->s.new_page = 0;
    if (!v[1]->n) {
        if (title) { v[1]->s.style = PS_NORMAL; v[1]->s.align = PA_AUTO; l = PLAIN; }
        v[1]->r[0].look = l;
    }
    if (!at.o && title && p->n) { v[0]->s.style = PS_NORMAL; }        /* (at a title's start: it moves down) */
    pos_t to = { at.p + 1, 0 };
    doc_begin(d, at);
    put(d, at.p, 1, v, 2);
    doc_end(d, to);
    return to;
}
static int same_cell(const para_t* a, const para_t* b) { return a->s.table == b->s.table && (!a->s.table || (a->s.row == b->s.row && a->s.col == b->s.col)); }
static para_t* joined(const para_t* a, int to, const para_t* b, int from) {
    build_t t = { 0 };
    build_part(&t, a, 0, to);
    build_part(&t, b, from, b->n);
    return build_done(&t, to || a->s.table || !b->n ? a->s : b->s, to ? doc_look_of(a, to - 1) : from < b->n || b->n ? doc_look_of(b, from) : first_look(a));
}
pos_t doc_erase(doc_t* d, pos_t a, pos_t b) {
    if (pos_cmp(a, b) > 0) { pos_t t = a; a = b; b = t; }
    if (!pos_cmp(a, b)) return a;
    const para_t *p = d->p[a.p], *q = d->p[b.p];
    doc_begin(d, a);
    if (same_cell(p, q)) { para_t* j = joined(p, a.o, q, b.o); put(d, a.p, b.p - a.p + 1, &j, 1); }
    else {
        /* over the cells of a table: they stay, empty */
        para_t** v = NULL;
        int m = 0, cap = 0;
        for (int i = a.p; i <= b.p; i++) {
            const para_t* c = d->p[i];
            int keep_to = i == a.p ? a.o : 0, keep_from = i == b.p ? b.o : c->n;
            int whole = i != a.p && i != b.p;
            if (c->s.table && m && same_cell(v[m - 1], c)) {          /* (its second paragraph, and on: into the first) */
                para_t* j = joined(v[m - 1], v[m - 1]->n, c, keep_from);
                drop(v[m - 1]);
                v[m - 1] = j;
                continue;
            }
            if (whole && !c->s.table) continue;
            if (whole && c->s.table) {                                /* a table that is all in it goes */
                int first, last;
                doc_rows(d, i, &first, &last);
                if (first > a.p && last < b.p) { i = last; continue; }
            }
            build_t t = { 0 };
            build_part(&t, c, 0, keep_to);
            build_part(&t, c, keep_from, c->n);
            GROW(v, m, cap, 1);
            v[m++] = build_done(&t, c->s, doc_look_of(c, keep_to ? keep_to - 1 : 0));
        }
        put(d, a.p, b.p - a.p + 1, v, m);
        free(v);
    }
    doc_tidy(d);
    doc_end(d, a);
    return a;
}

/* ── looks ── */

void doc_relook(look_t* l, int what, uint32_t v, int style) {
    if (what == L_FLAG_ON || what == L_FLAG_OFF) {
        int no = (v & TF_BOLD ? TF_NO_BOLD : 0) | (v & TF_ITALIC ? TF_NO_ITALIC : 0);
        l->flags &= (uint16_t)~no;
        if (what == L_FLAG_OFF) l->flags |= (uint16_t)((v & style & TF_BOLD ? TF_NO_BOLD : 0) | (v & style & TF_ITALIC ? TF_NO_ITALIC : 0));
    }
    switch (what) {
    case L_FLAG_ON:  l->flags |= (uint16_t)v; if (v == TF_SUPER) l->flags &= (uint16_t)~TF_SUB; if (v == TF_SUB) l->flags &= (uint16_t)~TF_SUPER; break;
    case L_FLAG_OFF: l->flags &= (uint16_t)~v; break;
    case L_SIZE:     l->size = (uint16_t)v; break;
    case L_COLOR:    l->color = v; break;
    case L_MARK:     l->mark = v; break;
    case L_LINK:     l->link = (uint16_t)v; break;
    case L_IMAGE:    l->image = (uint16_t)v; break;
    case L_PLAIN:    { uint16_t k = l->link, i = l->image; *l = PLAIN; l->link = k; l->image = i; break; }
    }
}
void doc_set_look(doc_t* d, pos_t a, pos_t b, int what, uint32_t v) {
    if (pos_cmp(a, b) > 0) { pos_t t = a; a = b; b = t; }
    doc_begin(d, a);
    for (int i = a.p; i <= b.p; i++) {
        const para_t* p = d->p[i];
        int from = i == a.p ? a.o : 0, to = i == b.p ? b.o : p->n;
        if (p->n && from >= to) continue;
        build_t t = { 0 };
        build_part(&t, p, 0, from);
        for (int k = 0, at = 0; k < p->nr; at = p->r[k++].end) {
            int x = most(at, from), y = least(p->r[k].end, to);
            look_t l = p->r[k].look;
            doc_relook(&l, what, v, d->st[p->s.style].flags);
            if (y > x) build_add(&t, p->t + x, y - x, l);
        }
        build_part(&t, p, to, p->n);
        look_t e = first_look(p);
        doc_relook(&e, what, v, d->st[p->s.style].flags);
        put1(d, i, build_done(&t, p->s, e));
    }
    doc_end(d, b);
}
void doc_set_shape(doc_t* d, int from, int to, int what, int v) {
    if (from > to) { int t = from; from = to; to = t; }
    int num = 0;
    if (what == S_LIST && v) {                                       /* goes on with the list above it, or is a new one */
        if (from && d->p[from - 1]->s.list == v && same_cell(d->p[from - 1], d->p[from])) num = d->p[from - 1]->s.num;
        else num = d->nums < 65000 ? ++d->nums : d->nums;
    }
    doc_begin(d, (pos_t){ from, 0 });
    for (int i = from; i <= to; i++) {
        const para_t* p = d->p[i];
        shape_t s = p->s;
        switch (what) {
        case S_STYLE:  s.style = (uint8_t)v; if (v != PS_NORMAL) s.list = PL_NONE; break;
        case S_ALIGN:  s.align = (uint8_t)v; break;
        case S_LIST:   s.list = (uint8_t)v; s.num = (uint16_t)num; if (!v) s.level = 0; else if (s.style != PS_NORMAL) s.style = PS_NORMAL; break;
        case S_LEVEL:  if (s.list) s.level = (uint8_t)least(most(s.level + v, 0), LEVELS - 1); else s.indent = (uint8_t)least(most(s.indent + 2 * v, 0), 24); break;
        case S_PAGE:   s.new_page = (uint8_t)v; break;
        case S_LINE:   s.line = (uint8_t)v; break;
        case S_INDENT: s.indent = (uint8_t)least(most(s.indent + v, 0), 24); break;
        }
        if (!memcmp(&s, &p->s, sizeof(s))) continue;
        build_t t = { 0 };
        for (int k = 0, x = 0; k < p->nr; x = p->r[k++].end) {
            look_t l = p->r[k].look;
            if (what == S_STYLE) l.size = 0;                         /* (a title has its own) */
            build_add(&t, p->t + x, p->r[k].end - x, l);
        }
        look_t e = first_look(p);
        if (what == S_STYLE) e.size = 0;
        put1(d, i, build_done(&t, s, e));
    }
    doc_end(d, (pos_t){ to, d->p[to]->n });
}

/* ── what must hold ── */

void doc_tidy(doc_t* d) {
    for (int i = 0; i <= d->n; i++) {
        int before = i ? d->p[i - 1]->s.table : 0, here = i < d->n ? d->p[i]->s.table : 0;
        int lacks = (i == d->n && (!d->n || before)) || (before && here && (before != here || d->p[i]->s.row < d->p[i - 1]->s.row));
        if (!lacks) continue;
        build_t b = { 0 };
        para_t* p = build_done(&b, (shape_t){ 0 }, PLAIN);
        if (d->depth) put(d, i, 0, &p, 1); else { doc_append(d, p); memmove(d->p + i + 1, d->p + i, (size_t)(d->n - 1 - i) * sizeof(para_t*)); d->p[i] = p; }
    }
}

/* ── copied ── */

doc_t* doc_clip(const doc_t* d, pos_t a, pos_t b) {
    if (pos_cmp(a, b) > 0) { pos_t t = a; a = b; b = t; }
    doc_t* c = doc_new();
    drop(c->p[--c->n]);
    memcpy(c->st, d->st, sizeof(c->st));
    for (int i = 0; i < d->ntable; i++) doc_add_table(c, d->table[i].cols, d->table[i].w, d->table[i].lines);
    uint8_t* used = (uint8_t*)need((size_t)d->nimage + 1);           /* (only those in it: the others' places stay empty) */
    for (int i = a.p; i <= b.p; i++) for (int k = 0; k < d->p[i]->nr; k++) used[d->p[i]->r[k].look.image] = 1;
    for (int i = 0; i < d->nimage; i++) doc_add_image(c, d->image[i].d, used[i + 1] ? d->image[i].n : 0, d->image[i].kind, d->image[i].w, d->image[i].h);
    free(used);
    for (int i = 0; i < d->nlink; i++) { c->link = (char**)grown(c->link, (size_t)(i + 1) * sizeof(char*)); size_t n = strlen(d->link[i]) + 1; c->link[i] = (char*)grown(NULL, n); memcpy(c->link[i], d->link[i], n); c->nlink = i + 1; }
    int whole = !d->p[a.p]->s.table || !same_cell(d->p[a.p], d->p[b.p]);
    for (int i = a.p; i <= b.p; i++) {
        para_t* p = part(d->p[i], i == a.p ? a.o : 0, i == b.p ? b.o : d->p[i]->n);
        if (!whole) p->s.table = p->s.row = p->s.col = 0;            /* (of one cell: its text) */
        doc_append(c, p);
    }
    /* cells of one table: its rows, from 0 on; of a part of one: text */
    if (whole) for (int i = 0; i < c->n; i++) {
        int first, last, t = c->p[i]->s.table;
        if (!t) continue;
        for (first = i; first && c->p[first - 1]->s.table == t; first--) {}
        for (last = i; last + 1 < c->n && c->p[last + 1]->s.table == t; last++) {}
        int r0 = c->p[first]->s.row, full = !c->p[first]->s.col && c->p[last]->s.col == c->table[t - 1].cols - 1;
        for (int k = first; k <= last; k++) if (full) c->p[k]->s.row = (uint16_t)(c->p[k]->s.row - r0); else c->p[k]->s.table = c->p[k]->s.row = c->p[k]->s.col = 0;
        i = last;
    }
    return c;
}
pos_t doc_paste(doc_t* d, pos_t at, const doc_t* what) {
    const para_t* p = d->p[at.p];
    int n = what->n, *table = (int*)need((size_t)(what->ntable + 1) * sizeof(int)), *image = (int*)need((size_t)(what->nimage + 1) * sizeof(int)), *link = (int*)need((size_t)(what->nlink + 1) * sizeof(int)), *num = (int*)need((size_t)65536 * sizeof(int));
    para_t** v = (para_t**)need((size_t)(n + 2) * sizeof(para_t*));
    int m = 0, in_table = p->s.table;
    for (int i = 0; i < n; i++) {
        const para_t* q = what->p[i];
        build_t b = { 0 };
        shape_t s = q->s;
        int t = s.table;
        if (in_table) { s.table = p->s.table; s.row = p->s.row; s.col = p->s.col; }               /* (no table in a table) */
        else if (t) { if (!table[t]) table[t] = doc_add_table(d, what->table[t - 1].cols, what->table[t - 1].w, what->table[t - 1].lines); s.table = (uint16_t)table[t]; }
        if (s.list) { if (!num[s.num]) num[s.num] = d->nums < 65000 ? ++d->nums : d->nums; s.num = (uint16_t)num[s.num]; }
        int plain = !t || in_table;
        if (!i && plain) { build_part(&b, p, 0, at.o); if (at.o || n == 1) { s = p->s; } }
        for (int k = 0, x = 0; k < q->nr; x = q->r[k++].end) {
            look_t l = q->r[k].look;
            if (l.image) { const image_t* g = &what->image[l.image - 1]; if (!image[l.image]) image[l.image] = doc_add_image(d, g->d, g->n, g->kind, g->w, g->h); l.image = (uint16_t)image[l.image]; }
            if (l.link) { if (!link[l.link]) link[l.link] = doc_add_link(d, what->link[l.link - 1]); l.link = (uint16_t)link[l.link]; }
            build_add(&b, q->t + x, q->r[k].end - x, l);
        }
        if (!i && !plain && at.o) v[m++] = part(p, 0, at.o);          /* (a table: after what was before) */
        v[m++] = build_done(&b, s, doc_look(d, at));
    }
    /* and what was after it */
    pos_t to = { at.p + m - 1, v[m - 1]->n };
    if (v[m - 1]->s.table == p->s.table && same_cell(v[m - 1], p)) {
        para_t* j = joined(v[m - 1], v[m - 1]->n, p, at.o);
        drop(v[m - 1]);
        v[m - 1] = j;
    } else { v[m++] = part(p, at.o, p->n); to = (pos_t){ at.p + m - 1, 0 }; }
    doc_begin(d, at);
    put(d, at.p, 1, v, m);
    doc_tidy(d);
    doc_end(d, to);
    free(v); free(table); free(image); free(link); free(num);
    return to;
}
char* doc_text(const doc_t* d, pos_t a, pos_t b, size_t* n) {
    if (pos_cmp(a, b) > 0) { pos_t t = a; a = b; b = t; }
    build_t t = { 0 };
    for (int i = a.p; i <= b.p; i++) {
        const para_t* p = d->p[i];
        int from = i == a.p ? a.o : 0, to = i == b.p ? b.o : p->n;
        for (int k = from; k < to; k++) {                            /* (without the places of images) */
            if (to - k >= 3 && !memcmp(p->t + k, "\xEF\xBF\xBC", 3)) { k += 2; continue; }
            if (to - k >= 3 && !memcmp(p->t + k, LINE_END, 3)) { build_add(&t, "\n", 1, PLAIN); k += 2; continue; }
            build_add(&t, p->t + k, 1, PLAIN);
        }
        if (i < b.p) build_add(&t, p->s.table && d->p[i + 1]->s.table == p->s.table && d->p[i + 1]->s.row == p->s.row && d->p[i + 1]->s.col != p->s.col ? "\t" : "\n", 1, PLAIN);
    }
    free(t.r);
    if (n) *n = (size_t)t.n;
    GROW(t.t, t.n, t.cap, 1);
    t.t[t.n] = 0;
    return t.t;
}
pos_t doc_image(doc_t* d, pos_t at, int image) {
    look_t l = doc_look(d, at);
    l.image = (uint16_t)image;
    doc_begin(d, at);
    pos_t to = doc_type(d, at, "\xEF\xBF\xBC", 3, l);
    doc_end(d, to);
    return to;
}
void doc_resize(doc_t* d, pos_t at, int w, int h) {
    look_t l = doc_look_of(d->p[at.p], at.o);
    if (!l.image || d->nimage >= 65000) return;
    d->image = (image_t*)grown(d->image, (size_t)(d->nimage + 1) * sizeof(image_t));
    image_t* m = &d->image[d->nimage++];
    *m = d->image[l.image - 1];
    if (!m->of) m->of = l.image;
    m->w = w; m->h = h;
    doc_set_look(d, at, (pos_t){ at.p, at.o + 3 }, L_IMAGE, (uint32_t)d->nimage);
}

/* ── tables ── */

int doc_rows(const doc_t* d, int p, int* first, int* last) {
    int t = d->p[p]->s.table, a = p, b = p;
    if (!t) return 0;
    while (a && d->p[a - 1]->s.table == t) a--;
    while (b + 1 < d->n && d->p[b + 1]->s.table == t) b++;
    if (first) *first = a;
    if (last) *last = b;
    return d->p[b]->s.row + 1;
}
static para_t* cell(int table, int row, int col, look_t l) {
    build_t b = { 0 };
    shape_t s = { .table = (uint16_t)table, .row = (uint16_t)row, .col = (uint16_t)col };
    return build_done(&b, s, l);
}
pos_t doc_new_table(doc_t* d, pos_t at, int rows, int cols, int width) {
    const para_t* p = d->p[at.p];
    if (p->s.table || rows < 1 || cols < 1 || cols > 63) return at;
    uint16_t w[63];
    for (int i = 0; i < cols; i++) w[i] = (uint16_t)(width / cols);
    int t = doc_add_table(d, cols, w, 1), m = 0;
    if (!t) return at;
    para_t** v = (para_t**)need((size_t)(rows * cols + 2) * sizeof(para_t*));
    if (at.o) v[m++] = part(p, 0, at.o);
    pos_t to = { at.p + m, 0 };
    for (int r = 0; r < rows; r++) for (int c = 0; c < cols; c++) v[m++] = cell(t, r, c, PLAIN);
    v[m++] = part(p, at.o, p->n);
    doc_begin(d, at);
    put(d, at.p, 1, v, m);
    doc_tidy(d);
    doc_end(d, to);
    free(v);
    return to;
}
pos_t doc_edit_table(doc_t* d, pos_t at, int what) {
    int first, last, rows = doc_rows(d, at.p, &first, &last), t = d->p[at.p]->s.table, row = d->p[at.p]->s.row, col = d->p[at.p]->s.col;
    if (!rows) return at;
    table_t T = d->table[t - 1];
    int cols = T.cols, go_row = row, go_col = col;
    if (what == T_DEL_TABLE || (what == T_DEL_ROW && rows == 1) || (what == T_DEL_COL && cols == 1)) {
        doc_begin(d, at);
        put(d, first, last - first + 1, NULL, 0);
        doc_tidy(d);
        pos_t to = { least(first, d->n - 1), 0 };
        doc_end(d, to);
        return to;
    }
    if ((what == T_COL_LEFT || what == T_COL_RIGHT) && cols == 63) return at;
    /* made again, with another number: undo finds the old one as it was */
    int add_row = what == T_ROW_ABOVE ? row : what == T_ROW_BELOW ? row + 1 : -1, add_col = what == T_COL_LEFT ? col : what == T_COL_RIGHT ? col + 1 : -1;
    uint16_t w[64];
    int n = 0, sum = 0, was = 0;
    for (int i = 0; i < cols; i++) was += T.w[i];
    for (int i = 0; i <= cols; i++) {
        if (i == add_col) w[n++] = T.w[col];
        if (i < cols && !(what == T_DEL_COL && i == col)) w[n++] = T.w[i];
    }
    for (int i = 0; i < n; i++) sum += w[i];
    if (sum) for (int i = 0; i < n; i++) w[i] = (uint16_t)((long)w[i] * was / sum);                /* (as wide as it was) */
    int nt = doc_add_table(d, n, w, what == T_LINES ? !T.lines : T.lines);
    if (!nt) return at;
    para_t** v = NULL;
    int m = 0, cap = 0, i = first;
    look_t l = doc_look_of(d->p[at.p], 0);
    l.image = l.link = 0;
    for (int r = 0, out = 0; r <= rows; r++) {
        if (r == add_row) { for (int c = 0; c < n; c++) { GROW(v, m, cap, 1); v[m++] = cell(nt, out, c, l); } out++; }
        if (r == rows) break;
        int gone = what == T_DEL_ROW && r == row;
        for (int c = 0, oc = 0; c <= cols; c++) {
            if (c == add_col && !gone) { GROW(v, m, cap, 1); v[m++] = cell(nt, out, oc++, l); }
            if (c == cols) break;
            int skip = gone || (what == T_DEL_COL && c == col);
            for (; i <= last && d->p[i]->s.row == r && d->p[i]->s.col == c; i++) {
                if (skip) continue;
                GROW(v, m, cap, 1);
                v[m] = part(d->p[i], 0, d->p[i]->n);
                v[m]->s.table = (uint16_t)nt; v[m]->s.row = (uint16_t)out; v[m]->s.col = (uint16_t)oc;
                m++;
            }
            oc += !skip;
        }
        out += !gone;
    }
    if (add_row >= 0) go_row = add_row;
    if (add_col >= 0) go_col = add_col;
    if (what == T_DEL_ROW) go_row = least(row, rows - 2);
    if (what == T_DEL_COL) go_col = least(col, cols - 2);
    pos_t to = { first, 0 };
    for (int k = 0; k < m; k++) if (v[k]->s.row == go_row && v[k]->s.col == go_col) { to.p = first + k; break; }
    if (what == T_LINES) to = at;
    doc_begin(d, at);
    put(d, first, last - first + 1, v, m);
    doc_end(d, to);
    free(v);
    return to;
}

/* ── going through it ── */

static uint32_t letter(const para_t* p, int o, int* len) {
    const uint8_t* s = (const uint8_t*)p->t + o;
    int n = *s < 0x80 ? 1 : *s < 0xE0 ? 2 : *s < 0xF0 ? 3 : 4;
    if (o + n > p->n) n = 1;
    if (len) *len = n;
    return n == 1 ? *s : n == 2 ? (s[0] & 31u) << 6 | (s[1] & 63u) : n == 3 ? (s[0] & 15u) << 12 | (s[1] & 63u) << 6 | (s[2] & 63u) : (s[0] & 7u) << 18 | (s[1] & 63u) << 12 | (s[2] & 63u) << 6 | (s[3] & 63u);
}
static int is_mark(uint32_t c) { return (c >= 0x300 && c < 0x370) || (c >= 0xFE00 && c < 0xFE10) || c == 0x200D || (c >= 0x1F3FB && c < 0x1F400); }      /* (goes with the letter before it) */
static int next_at(const para_t* p, int o) { int n; if (o >= p->n) return p->n; letter(p, o, &n); o += n; while (o < p->n && is_mark(letter(p, o, &n))) o += n; return o; }
static int prev_at(const para_t* p, int o) { do { if (o <= 0) return 0; do o--; while (o > 0 && ((uint8_t)p->t[o] & 0xC0) == 0x80); } while (is_mark(letter(p, o, NULL))); return o; }
static int kind(uint32_t c) { return c == ' ' || c == '\t' || c == 0xA0 || c == 0x2028 ? 0 : c == '_' || c == '\'' || c == 0x2019 || iswalnum((wint_t)c) || (c >= 0x80 && !iswpunct((wint_t)c)) ? 2 : 1; }
pos_t doc_step(const doc_t* d, pos_t at, int by, int words) {
    const para_t* p = d->p[at.p];
    if (by > 0) {
        if (at.o >= p->n) return at.p + 1 < d->n ? (pos_t){ at.p + 1, 0 } : at;
        int k = kind(letter(p, at.o, NULL));
        at.o = next_at(p, at.o);
        if (words) { while (k && at.o < p->n && kind(letter(p, at.o, NULL)) == k) at.o = next_at(p, at.o); while (at.o < p->n && !kind(letter(p, at.o, NULL))) at.o = next_at(p, at.o); }
        return at;
    }
    if (!at.o) return at.p ? (pos_t){ at.p - 1, d->p[at.p - 1]->n } : at;
    at.o = prev_at(p, at.o);
    if (words) {
        while (at.o && !kind(letter(p, at.o, NULL))) at.o = prev_at(p, at.o);
        int k = kind(letter(p, at.o, NULL));
        while (at.o) { int o = prev_at(p, at.o); if (kind(letter(p, o, NULL)) != k) break; at.o = o; }
    }
    return at;
}
void doc_word(const doc_t* d, pos_t at, pos_t* a, pos_t* b) {
    const para_t* p = d->p[at.p];
    *a = *b = at;
    if (!p->n) return;
    int o = at.o >= p->n ? prev_at(p, p->n) : at.o, k = kind(letter(p, o, NULL));
    a->o = o;
    b->o = next_at(p, o);
    while (a->o) { int q = prev_at(p, a->o); if (kind(letter(p, q, NULL)) != k) break; a->o = q; }
    while (b->o < p->n && kind(letter(p, b->o, NULL)) == k) b->o = next_at(p, b->o);
}
static int folded(const char* s, const char* e, const char** next) {                              /* a letter, small */
    const uint8_t* u = (const uint8_t*)s;
    int n = *u < 0x80 ? 1 : *u < 0xE0 ? 2 : *u < 0xF0 ? 3 : 4;
    if (s + n > e) n = 1;
    uint32_t c = n == 1 ? *u : n == 2 ? (u[0] & 31u) << 6 | (u[1] & 63u) : n == 3 ? (u[0] & 15u) << 12 | (u[1] & 63u) << 6 | (u[2] & 63u) : (u[0] & 7u) << 18 | (u[1] & 63u) << 12 | (u[2] & 63u) << 6 | (u[3] & 63u);
    *next = s + n;
    return (int)towlower((wint_t)c);
}
int doc_find(const doc_t* d, pos_t from, const char* what, pos_t* a, pos_t* b) {
    const char* we = what + strlen(what);
    if (!*what) return 0;
    for (int i = 0; i <= d->n; i++) {
        int k = (from.p + i) % d->n;
        const para_t* p = d->p[k];
        for (int o = i ? 0 : from.o; o < p->n; o = next_at(p, o)) {
            const char *s = p->t + o, *e = p->t + p->n, *w = what;
            while (w < we && s < e) { const char *ns, *nw; if (folded(s, e, &ns) != folded(w, we, &nw)) break; s = ns; w = nw; }
            if (w == we) { *a = (pos_t){ k, o }; *b = (pos_t){ k, (int)(s - p->t) }; return 1; }
        }
    }
    return 0;
}
void doc_count(const doc_t* d, int* words, int* letters) {
    *words = *letters = 0;
    for (int i = 0; i < d->n; i++) {
        const para_t* p = d->p[i];
        int in = 0;
        for (int o = 0, n; o < p->n; o += n) {
            int k = kind(letter(p, o, &n));
            ++*letters;
            if (k == 2 && !in) ++*words;
            in = k == 2 || (in && k == 1);                           /* ("don't", "3.5": one) */
        }
    }
}
