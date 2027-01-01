/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A document as a PDF: what page.c shows at 100%, on paper */
#include "files.h"
#include "layout.h"
#include "../office/pdf.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

uint32_t* picture_read(const uint8_t* d, size_t n, int w, int h);

static int least(int a, int b) { return a < b ? a : b; }
static int most(int a, int b) { return a > b ? a : b; }

/* (each word begins where it does on the screen) */
static void words(pdf_t* p, const char* t, int n, int face, int px, int x, int foot, int italic, uint32_t c) {
    for (int i = 0, s; i < n; ) {
        for (s = i; i < n && t[i] != ' '; i++) {}
        for (; i < n && t[i] == ' '; i++) {}
        pdf_text(p, face, px, x + lay_width(face, px, t, s), foot, t + s, i - s, italic, c);
    }
}
/* its number in the PDF, -1 none: each file is there once */
static int picture(pdf_t* p, const doc_t* d, int image, int* in) {
    int k = d->image[image - 1].of ? d->image[image - 1].of : image, w, h, n = 0;
    const image_t* m = &d->image[k - 1];
    if (in[k - 1]) return in[k - 1];
    const char* kind = image_kind(m->d, m->n, &w, &h);
    if (kind && !strcmp(kind, "jpg")) n = pdf_jpeg(p, m->d, m->n);
    if (kind && !n && w > 0 && h > 0) {
        int big = most(w, h);
        if (big > 3000) { w = most(1, (int)((long long)w * 3000 / big)); h = most(1, (int)((long long)h * 3000 / big)); }
        uint32_t* px = picture_read(m->d, m->n, w, h);
        if (px) n = pdf_pixels(p, px, w, h);
        free(px);
    }
    return in[k - 1] = n ? n : -1;
}
static void slot(pdf_t* p, const doc_t* d, const view_t* v, const slot_t* s, int* in) {
    static frag_t f[256];
    const para_t* q = d->p[s->p];
    style_t st = lay_style(d, q);
    int left = s->x + lay_left(d, q), top = q->lay->l[s->l0].y;
    if (q->s.style == PS_QUOTE && s->l1 > s->l0) { const line_t* e = &q->lay->l[s->l1 - 1]; pdf_box(p, left - 12, s->y, 3, e->y + e->h - top, 0xC4CAD4); }
    if (q->s.style >= PS_H1 && q->s.style <= PS_H4 && !s->l0 && q->n) pdf_mark(p, q->s.style - PS_H1, s->y, q->t, q->n);
    for (int k = s->l0; k < s->l1; k++) {
        const line_t* l = &q->lay->l[k];
        int y = s->y + l->y - top, foot = y + l->base, n = lay_frags(d, q, l, f, 256);
        if (!k && q->s.list) {
            char t[40];
            look_t o = q->r[0].look;
            int face, px = lay_px(d, q, &o, &face), w;
            lay_label(d, v, s->p, t, sizeof(t));
            if (q->s.list == PL_BULLET) face = FACE_SANS;
            w = lay_width(face, px, t, (int)strlen(t));
            pdf_text(p, face, px, least(most(left - 24, 0), left - 4 - w), foot, t, (int)strlen(t), 0, o.color != NO_COLOR ? o.color : st.color != NO_COLOR ? st.color : 0);
        }
        for (int i = 0; i < n; i++) {
            const look_t* o = &f[i].look;
            int x = left + f[i].x, w = f[i].w, flags = doc_flags(d, q, o), ft = foot - f[i].up, thick = most(1, f[i].px / 14);
            if (o->image) {
                const image_t* m = &d->image[o->image - 1];
                int h = most(1, (int)((long)m->h * w / most(m->w, 1)));
                pdf_picture(p, picture(p, d, o->image, in), x, foot - h, w, h);
            }
            if (o->link && o->link <= d->nlink) pdf_link(p, x, y, w, l->h, d->link[o->link - 1]);
            if (o->image) continue;
            uint32_t c = o->color != NO_COLOR ? o->color : o->link ? 0x1F5FBF : st.color != NO_COLOR ? st.color : 0;
            if (o->mark != NO_COLOR) pdf_box(p, x, y, w, l->h, o->mark);
            if (q->t[f[i].from] != '\t') words(p, q->t + f[i].from, f[i].to - f[i].from, f[i].face, f[i].px, x, ft, flags & TF_ITALIC, c);
            if (flags & TF_UNDERLINE || o->link) pdf_box(p, x, ft + 1 + thick, w, thick, c);
            if (flags & TF_STRIKE) pdf_box(p, x, ft - f[i].px * 3 / 10, w, thick, c);
        }
    }
}
static void row(pdf_t* p, const doc_t* d, const row_t* r) {
    const table_t* t = &d->table[r->table - 1];
    int all = 0, x = r->x;
    if (!t->lines) return;
    for (int i = 0; i < t->cols; i++) all += t->w[i];
    pdf_box(p, x, r->y, all + 1, 1, 0x8A94A4);
    pdf_box(p, x, r->y + r->h, all + 1, 1, 0x8A94A4);
    for (int i = 0; i <= t->cols; x += i < t->cols ? t->w[i] : 0, i++) pdf_box(p, x, r->y, 1, r->h + 1, 0x8A94A4);
}

int doc_pdf(const doc_t* d, const char* path, char* err, size_t cap) {
    view_t v = { 0 };
    out_t o = { 0 };
    char title[200] = "";
    int* in = calloc((size_t)d->nimage + 1, sizeof(int));
    *err = 0;
    if (!in) { snprintf(err, cap, "No memory"); return -1; }
    pdf_t* p = pdf_new();
    lay_doc(&v, d);
    for (int i = 0, s = 0, r = 0; i < v.pages; i++) {
        pdf_page(p, d->page_w, v.page[i]);
        for (; s < v.ns && v.s[s].page <= i; s++) slot(p, d, &v, &v.s[s], in);
        for (; r < v.nr && v.r[r].page <= i; r++) row(p, d, &v.r[r]);
    }
    lay_end(&v);
    free(in);
    /* (its title, or its file's name) */
    for (int i = 0; i < d->n && !*title; i++) if (d->p[i]->s.style == PS_TITLE) { snprintf(title, sizeof(title), "%.*s", least(d->p[i]->n, 190), d->p[i]->t); title[doc_clean(title, (int)strlen(title))] = 0; }
    if (!*title) { const char* b = strrchr(path, '/'); snprintf(title, sizeof(title), "%s", b ? b + 1 : path); char* dot = strrchr(title, '.'); if (dot && dot != title) *dot = 0; }
    int rc = pdf_end(p, title, "Banana OS Writer", (long long)time(NULL), &o);
    if (rc) snprintf(err, cap, "No memory"); else rc = file_write(path, o.s, o.n, err, cap);
    free(o.s);
    return rc ? -1 : 0;
}
