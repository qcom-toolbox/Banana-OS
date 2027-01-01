/* SPDX-License-Identifier: GPL-3.0-or-later */
/* PDF files (pdf.h): PDF 1.5, everything compressed, with the letters that are
 * used of each font in the file - so it looks the same everywhere - and what
 * they mean, so its text can be searched and copied */
#include "pdf.h"
#include "ttf.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

uint8_t* (*pdf_font)(int face, size_t* n);
uint8_t* deflate_compress(const uint8_t* in, uint32_t len, uint32_t* out_len);           /* (kernel/deflate.c) */
void     kfree(void* p);

typedef struct { int tried; uint8_t* d; ttf_t t; uint8_t* used; uint32_t* means; int obj; } font_t;
typedef struct { out_t what, links; int w, h; } page_t;
typedef struct { int obj, w, h, comps, flate; uint8_t* d; size_t n; } pic_t;
typedef struct { int level, page; double y; char* title; } mark_t;
struct pdf {
    font_t f[PDF_FACES];
    page_t* pg; int npg, cpg;
    pic_t* pic; int npic, cpic;
    mark_t* m; int nm, cm;
    long long color;                     /* set last on this page; -1 none */
    out_t* o;                            /* the file, while it is written */
    size_t* at; int nobj, cobj;
};

static void* grown(void* p, size_t n) { p = realloc(p, n ? n : 1); if (!p) { fputs("no memory\n", stderr); abort(); } return p; }
#define MORE(v, n, cap) do { if ((n) >= (cap)) { (cap) = (n) * 2 + 16; (v) = grown((v), (size_t)(cap) * sizeof(*(v))); } } while (0)

pdf_t* pdf_new(void) { pdf_t* p = memset(grown(NULL, sizeof(pdf_t)), 0, sizeof(pdf_t)); p->color = -1; return p; }

/* a number with at most three places, with a point whatever the language, and a space */
static void num(out_t* o, double v) {
    char t[40];
    long long k = llround(fabs(v) * 1000);
    int n = snprintf(t, sizeof(t), "%s%lld.%03lld", v < 0 && k ? "-" : "", k / 1000, k % 1000);
    while (t[n - 1] == '0') n--;
    if (t[n - 1] == '.') n--;
    t[n++] = ' ';
    put_n(o, t, (size_t)n);
}

/* ── pages ── */

void pdf_page(pdf_t* p, int w, int h) {
    MORE(p->pg, p->npg, p->cpg);
    page_t* g = &p->pg[p->npg++];
    memset(g, 0, sizeof(*g));
    g->w = w;
    g->h = h;
    p->color = -1;
    put_s(&g->what, "0.75 0 0 -0.75 0 ");                            /* (1/96 inch, downwards) */
    num(&g->what, h * 0.75);
    put_s(&g->what, "cm\n");
}
static out_t* on(pdf_t* p) { if (!p->npg) pdf_page(p, 794, 1123); return &p->pg[p->npg - 1].what; }
static void paint(pdf_t* p, out_t* o, uint32_t c) {
    c &= 0xFFFFFF;
    if (p->color == (long long)c) return;
    p->color = c;
    for (int s = 16; s >= 0; s -= 8) num(o, (c >> s & 255) / 255.0);
    put_s(o, "rg\n");
}
void pdf_box(pdf_t* p, double x, double y, double w, double h, uint32_t color) {
    out_t* o = on(p);
    if (w <= 0 || h <= 0) return;
    paint(p, o, color);
    num(o, x); num(o, y); num(o, w); num(o, h);
    put_s(o, "re f\n");
}
static void path(out_t* o, const double* q, int n) {
    for (int i = 0; i < n; i++) { num(o, q[i * 2]); num(o, q[i * 2 + 1]); put_s(o, i ? "l\n" : "m\n"); }
}
void pdf_shape(pdf_t* p, const double* q, int n, uint32_t color) {
    out_t* o = on(p);
    if (n < 3) return;
    paint(p, o, color);
    path(o, q, n);
    put_s(o, "h f*\n");
}
void pdf_line(pdf_t* p, const double* q, int n, double wide, uint32_t color) {
    out_t* o = on(p);
    if (n < 2 || wide <= 0) return;
    put_s(o, "q 1 J 1 j ");
    num(o, wide); put_s(o, "w ");
    num(o, (color >> 16 & 255) / 255.0); num(o, (color >> 8 & 255) / 255.0); num(o, (color & 255) / 255.0); put_s(o, "RG\n");
    path(o, q, n);
    put_s(o, "S Q\n");
}
void pdf_picture(pdf_t* p, int picture, double x, double y, double w, double h) {
    out_t* o = on(p);
    if (picture < 1 || picture > p->npic) return;
    put_s(o, "q ");
    num(o, w); put_s(o, "0 0 "); num(o, -h); num(o, x); num(o, y + h);
    put_f(o, "cm /I%d Do Q\n", picture);
}

void pdf_clip(pdf_t* p, double x, double y, double w, double h) {
    out_t* o = on(p);
    put_s(o, "q ");
    num(o, x); num(o, y); num(o, w > 0 ? w : 0); num(o, h > 0 ? h : 0);
    put_s(o, "re W n\n");
}
void pdf_unclip(pdf_t* p) { put_s(on(p), "Q\n"); p->color = -1; }

/* text in a file's own strings: as it is if it is ASCII, UTF-16 otherwise */
static uint32_t letter(const char** s, const char* e) {
    const uint8_t* u = (const uint8_t*)*s;
    int n = *u < 0x80 ? 1 : *u < 0xC2 ? 0 : *u < 0xE0 ? 2 : *u < 0xF0 ? 3 : *u < 0xF5 ? 4 : 0;
    uint32_t c = n == 1 ? *u : n ? *u & (0x7Fu >> n) : 0xFFFD;
    if (!n || e - *s < n) { ++*s; return 0xFFFD; }
    for (int i = 1; i < n; i++) { if ((u[i] & 0xC0) != 0x80) { ++*s; return 0xFFFD; } c = c << 6 | (u[i] & 63u); }
    *s += n;
    return c > 0x10FFFF || (c >= 0xD800 && c < 0xE000) ? 0xFFFD : c;
}
static void utf16(out_t* o, uint32_t c) { if (c < 0x10000) put_f(o, "%04X", c); else put_f(o, "%04X%04X", 0xD800 + ((c - 0x10000) >> 10), 0xDC00 + ((c - 0x10000) & 0x3FF)); }
static void string(out_t* o, const char* s, size_t n) {
    size_t i = 0;
    while (i < n && s[i] >= ' ' && s[i] < 127) i++;
    if (i == n) {
        put_s(o, "(");
        for (i = 0; i < n; i++) { if (strchr("()\\", s[i])) put_s(o, "\\"); put_n(o, s + i, 1); }
        put_s(o, ")");
        return;
    }
    put_s(o, "<FEFF");
    for (const char* q = s; q < s + n; ) { uint32_t c = letter(&q, s + n); if (c != 0xFFFC) utf16(o, c == 0x2028 ? 0x20 : c); }
    put_s(o, ">");
}
void pdf_link(pdf_t* p, double x, double y, double w, double h, const char* to) {
    on(p);
    page_t* g = &p->pg[p->npg - 1];
    out_t* o = &g->links;
    put_s(o, "<</Type/Annot/Subtype/Link/Border[0 0 0]/Rect[");
    num(o, x * 0.75); num(o, (g->h - y - h) * 0.75); num(o, (x + w) * 0.75); num(o, (g->h - y) * 0.75);
    put_s(o, "]/A<</S/URI/URI(");
    for (const uint8_t* u = (const uint8_t*)to; *u; u++) {           /* (an address is ASCII: other letters as %XX) */
        if (*u <= ' ' || *u > 126) put_f(o, "%%%02X", *u); else { if (strchr("()\\", *u)) put_s(o, "\\"); put_n(o, u, 1); }
    }
    put_s(o, ")>>>>");
}
void pdf_mark(pdf_t* p, int level, double y, const char* title, int n) {
    on(p);
    MORE(p->m, p->nm, p->cm);
    char* t = grown(NULL, (size_t)n + 1);
    int k = 0;
    for (int i = 0; i < n; i++) t[k++] = (unsigned char)title[i] < ' ' ? ' ' : title[i];
    t[k] = 0;
    p->m[p->nm++] = (mark_t){ level, p->npg - 1, y, t };
}

/* ── letters ── */

static font_t* font(pdf_t* p, int face) {
    font_t* f = &p->f[face];
    if (!f->tried) {
        size_t n = 0;
        f->tried = 1;
        f->d = pdf_font ? pdf_font(face, &n) : NULL;
        if (f->d && (n > 0x7FFFFFFF || ttf_init(&f->t, f->d, (uint32_t)n) || f->t.nglyphs < 1 || f->t.upem < 1)) { free(f->d); f->d = NULL; }
        if (f->d) {
            f->used = memset(grown(NULL, 65536), 0, 65536);
            f->means = memset(grown(NULL, 65536 * sizeof(uint32_t)), 0, 65536 * sizeof(uint32_t));
        }
    }
    return f->d ? f : NULL;
}
static int seen(uint32_t c) { return c >= ' ' && c != 0x7F && c != 0xFFFC && !(c >= 0x200B && c <= 0x200F) && !(c >= 0x2028 && c <= 0x202E) && !(c >= 0xFE00 && c <= 0xFE0F) && c != 0xFEFF; }
/* the font that has letter c: the one wanted, else the first of all that has it, as on the screen (gui/font.c pick) */
static font_t* who_has(pdf_t* p, int face, uint32_t c, int* g) {
    font_t* f = font(p, face);
    if (!f && face) f = font(p, face & 1 ? face - 1 : 0);
    if (!f) f = font(p, 0);
    *g = f ? ttf_glyph(&f->t, c) : 0;
    if (*g || c < 0x80) return f;
    for (int i = PDF_MONO_BOLD + 1; i < PDF_FACES; i++) {
        font_t* o = font(p, i);
        int k = o ? ttf_glyph(&o->t, c) : 0;
        if (k) { *g = k; return o; }
        if (!o) break;                                               /* (there are no more) */
    }
    return f;
}
void pdf_text(pdf_t* p, int face, double px, double x, double foot, const char* s, int n, int italic, uint32_t color) {
    out_t* o = on(p);
    const char* e = s + n;
    if (face < 0 || face > PDF_MONO_BOLD) face = 0;
    font_t* now = NULL;
    int before = 0, open = 0;
    while (s < e) {
        uint32_t c = letter(&s, e);
        int g;
        if (!seen(c)) continue;
        font_t* f = who_has(p, face, c, &g);
        if (!f || g > 65535) continue;
        int kern = now == f && before && g ? ttf_kern(&f->t, before, g) : 0;
        if (f != now) {
            if (now) put_s(o, ">]TJ ET\n");
            paint(p, o, color);
            put_f(o, "BT /F%d ", (int)(f - p->f));
            num(o, px);
            put_s(o, italic ? "Tf 1 0 0.25 -1 " : "Tf 1 0 0 -1 ");
            num(o, x); num(o, foot);
            put_s(o, "Tm [<");
            now = f;
            open = 1;
        }
        if (kern) { put_s(o, ">"); num(o, -kern * 1000.0 / f->t.upem); put_s(o, "<"); }
        put_f(o, "%04X", (unsigned)g);
        f->used[g] = 1;
        if (g && !f->means[g]) f->means[g] = c;
        x += px * (ttf_advance(&f->t, g) + kern) / f->t.upem;
        before = g;
    }
    if (open) put_s(o, ">]TJ ET\n");
}

/* ── pictures ── */

static uint32_t be16(const uint8_t* d) { return (uint32_t)d[0] << 8 | d[1]; }
static uint32_t be32(const uint8_t* d) { return be16(d) << 16 | be16(d + 2); }
static int picture(pdf_t* p, pic_t q) { MORE(p->pic, p->npic, p->cpic); p->pic[p->npic++] = q; return p->npic; }
int pdf_jpeg(pdf_t* p, const uint8_t* d, size_t n) {
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8) return 0;
    for (size_t i = 2; i + 10 <= n && d[i] == 0xFF; ) {
        int m = d[i + 1];
        if (m == 0xFF) { i++; continue; }
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            int comps = d[i + 9], h = (int)be16(d + i + 5), w = (int)be16(d + i + 7);
            if (m > 0xC2 || d[i + 4] != 8 || (comps != 1 && comps != 3) || !w || !h) return 0;        /* (the kinds every reader knows) */
            return picture(p, (pic_t){ .w = w, .h = h, .comps = comps, .n = n, .d = memcpy(grown(NULL, n), d, n) });
        }
        i += 2 + be16(d + i + 2);
    }
    return 0;
}
static uint8_t* zlib(const uint8_t* d, size_t n, size_t* to) {
    uint32_t k = 0, a = 1, b = 0;
    uint8_t* c = n <= 0xF0000000u ? deflate_compress(d, (uint32_t)n, &k) : NULL;
    if (!c) return NULL;
    uint8_t* o = grown(NULL, (size_t)k + 6);
    o[0] = 0x78; o[1] = 0x9C;
    memcpy(o + 2, c, k);
    kfree(c);
    for (size_t i = 0; i < n; ) { for (size_t e = n - i > 5000 ? i + 5000 : n; i < e; i++) { a += d[i]; b += a; } a %= 65521; b %= 65521; }
    b = b << 16 | a;
    for (int i = 0; i < 4; i++) o[2 + k + (size_t)i] = (uint8_t)(b >> (24 - 8 * i));
    *to = (size_t)k + 6;
    return o;
}
/* rows as PNG has them: each pixel against the one on its left or above, whatever is the smallest */
int pdf_pixels(pdf_t* p, const uint32_t* px, int w, int h) {
    int grey = 1, c;
    for (size_t i = 0; grey && i < (size_t)w * (size_t)h; i++) grey = (px[i] >> 16 & 255) == (px[i] & 255) && (px[i] >> 8 & 255) == (px[i] & 255);
    c = grey ? 1 : 3;
    size_t row = (size_t)w * (size_t)c, n = (row + 1) * (size_t)h, k;
    uint8_t *raw = grown(NULL, row * 2), *t = grown(NULL, n), *a = raw, *b = raw + row;
    memset(raw, 0, row * 2);
    for (int y = 0; y < h; y++) {
        uint8_t *q = t + (row + 1) * (size_t)y, *swap = a;
        for (int x = 0; x < w; x++) { uint32_t v = px[(size_t)y * (size_t)w + (size_t)x]; if (grey) b[x] = (uint8_t)v; else { b[3 * x] = (uint8_t)(v >> 16); b[3 * x + 1] = (uint8_t)(v >> 8); b[3 * x + 2] = (uint8_t)v; } }
        unsigned long long s[3] = { 0, 0, 0 };
        for (size_t i = 0; i < row; i++) {
            int l = (int8_t)(b[i] - (i >= (size_t)c ? b[i - (size_t)c] : 0)), u = (int8_t)(b[i] - a[i]), z = (int8_t)b[i];
            s[0] += (unsigned)abs(z); s[1] += (unsigned)abs(l); s[2] += (unsigned)abs(u);
        }
        int kind = s[1] <= s[2] ? (s[1] < s[0] ? 1 : 0) : s[2] < s[0] ? 2 : 0;
        q[0] = (uint8_t)kind;
        for (size_t i = 0; i < row; i++) q[1 + i] = (uint8_t)(b[i] - (kind == 1 ? (i >= (size_t)c ? b[i - (size_t)c] : 0) : kind == 2 ? a[i] : 0));
        a = b;
        b = swap;
    }
    free(raw);
    uint8_t* z = zlib(t, n, &k);
    free(t);
    return z ? picture(p, (pic_t){ .w = w, .h = h, .comps = c, .flate = 1, .d = z, .n = k }) : 0;
}

/* ── a font with only the letters that are used ──
 * Each keeps its number; the others are empty. Without hints: nobody needs
 * them for print, and they are half of it */

static uint32_t find(const ttf_t* f, const char* tag, uint32_t* len) {
    *len = 0;
    for (uint32_t i = 0, n = be16(f->d + 4); i < n && 12 + 16 * i + 16 <= f->len; i++) {
        const uint8_t* r = f->d + 12 + 16 * i;
        if (memcmp(r, tag, 4)) continue;
        uint32_t o = be32(r + 8), l = be32(r + 12);
        if (o > f->len || l > f->len - o) return 0;
        *len = l;
        return o;
    }
    return 0;
}
static uint32_t outline(const ttf_t* f, int g, uint32_t* len) {
    uint32_t loca, glyf, ll, gl, a, b;
    *len = 0;
    if (!(loca = find(f, "loca", &ll)) || !(glyf = find(f, "glyf", &gl)) || g < 0 || g >= f->nglyphs) return 0;
    uint32_t w = f->loca_long ? 4 : 2, i = (uint32_t)g;
    if ((i + 2) * w > ll) return 0;
    a = w == 4 ? be32(f->d + loca + i * 4) : be16(f->d + loca + i * 2) * 2;
    b = w == 4 ? be32(f->d + loca + i * 4 + 4) : be16(f->d + loca + i * 2 + 2) * 2;
    if (b <= a || b > gl || b - a < 10) return 0;
    *len = b - a;
    return glyf + a;
}
/* letters made of others (an e and its accent) need those */
static void parts(const ttf_t* f, uint8_t* used, int g, int depth) {
    uint32_t len, o = outline(f, g, &len);
    if (depth > 8 || len < 14 || !(be16(f->d + o) & 0x8000)) return;
    for (uint32_t i = 10; i + 4 <= len; ) {
        uint32_t flags = be16(f->d + o + i), k = be16(f->d + o + i + 2);
        if (k < (uint32_t)f->nglyphs && !used[k]) { used[k] = 2; parts(f, used, (int)k, depth + 1); }
        i += 4 + (flags & 1 ? 4 : 2) + (flags & 8 ? 2 : flags & 0x40 ? 4 : flags & 0x80 ? 8 : 0);
        if (!(flags & 0x20)) break;
    }
}
static void b16(out_t* o, uint32_t v) { uint8_t b[2] = { (uint8_t)(v >> 8), (uint8_t)v }; put_n(o, b, 2); }
static void b32(out_t* o, uint32_t v) { b16(o, v >> 16); b16(o, v); }
static void w32(char* s, uint32_t v) { for (int i = 0; i < 4; i++) s[i] = (char)(v >> (24 - 8 * i)); }
static uint32_t sum(const char* s, size_t n) { uint32_t v = 0; for (size_t i = 0; i < n; i++) v += (uint32_t)(uint8_t)s[i] << (24 - 8 * (i & 3)); return v; }
static void subset(font_t* f, out_t* file) {
    static const char* const T[] = { "glyf", "head", "hhea", "hmtx", "loca", "maxp" };
    const ttf_t* t = &f->t;
    out_t glyf = { 0 }, loca = { 0 }, body = { 0 };
    uint32_t at[6], len[6], head = 0;
    for (int g = 0; g < t->nglyphs && g < 65536; g++) if (f->used[g] == 1) parts(t, f->used, g, 0);
    f->used[0] = 1;
    for (int g = 0; g < t->nglyphs; g++) {
        uint32_t n, o = g < 65536 && f->used[g] ? outline(t, g, &n) : 0;
        b32(&loca, (uint32_t)glyf.n);
        if (!o) continue;
        int contours = (int16_t)be16(t->d + o);
        uint32_t hints = 10 + 2 * (uint32_t)(contours > 0 ? contours : 0);
        if (contours > 0 && hints + 2 <= n && hints + 2 + be16(t->d + o + hints) <= n) {       /* (its hints are left out) */
            put_n(&glyf, t->d + o, hints);
            b16(&glyf, 0);
            hints += 2 + be16(t->d + o + hints);
            put_n(&glyf, t->d + o + hints, n - hints);
        } else put_n(&glyf, t->d + o, n);
        while (glyf.n & 3) put_n(&glyf, "", 1);
    }
    b32(&loca, (uint32_t)glyf.n);
    for (int i = 0; i < 6; i++) {
        uint32_t n = 0, o = 0;
        const void* s = i == 0 ? glyf.s : i == 4 ? loca.s : NULL;
        if (s || !i) n = (uint32_t)(i ? loca.n : glyf.n); else { o = find(t, T[i], &n); s = t->d + o; }
        at[i] = (uint32_t)body.n;
        len[i] = n;
        if (n) put_n(&body, s, n);
        while (body.n & 3) put_n(&body, "", 1);
        if (i == 1 && n >= 54) { head = at[i]; w32(body.s + head + 8, 0); body.s[head + 50] = 0; body.s[head + 51] = 1; }      /* (loca is long) */
        if (i == 5 && n >= 32) memset(body.s + at[i] + 14, 0, 2), memset(body.s + at[i] + 20, 0, 2), memset(body.s + at[i] + 26, 0, 2);      /* (no hints, no program for them) */
    }
    b32(file, 0x00010000); b16(file, 6); b16(file, 64); b16(file, 2); b16(file, 32);
    for (int i = 0; i < 6; i++) { put_n(file, T[i], 4); b32(file, sum(body.s + at[i], (len[i] + 3) & ~3u)); b32(file, 12 + 96 + at[i]); b32(file, len[i]); }
    put_n(file, body.s, body.n);
    if (len[1] >= 54) w32(file->s + 108 + head + 8, 0xB1B0AFBAu - sum(file->s, file->n));
    free(glyf.s); free(loca.s); free(body.s);
}

/* ── the file ── */

static int object(pdf_t* p) { MORE(p->at, p->nobj, p->cobj); p->at[p->nobj++] = 0; return p->nobj; }
static void begin(pdf_t* p, int obj) { p->at[obj - 1] = p->o->n; put_f(p->o, "%d 0 obj\n", obj); }
static void end(pdf_t* p) { put_s(p->o, "\nendobj\n"); }
/* with more in its dictionary; compressed here, unless it is already */
static int stream(pdf_t* p, int obj, const char* more, const void* d, size_t n, int ready) {
    size_t k = n;
    uint8_t* z = ready ? NULL : zlib(d, n, &k);
    if (!ready && !z) return -1;
    begin(p, obj);
    put_f(p->o, "<<%s%s/Length %zu>>stream\n", more, ready ? "" : "/Filter/FlateDecode", k);
    put_n(p->o, z ? z : d, k);
    put_s(p->o, "\nendstream");
    end(p);
    free(z);
    return 0;
}
/* its own name, as PDF wants it, with six letters before: it is not whole */
static void font_name(const ttf_t* f, int which, char* t, size_t cap) {
    uint32_t len, o = find(f, "name", &len);
    size_t k = (size_t)snprintf(t, cap, "BANAN%c+", 'A' + which), from = k;
    if (len >= 6) for (uint32_t i = 0, n = be16(f->d + o + 2), s = be16(f->d + o + 4); i < n && 6 + 12 * i + 12 <= len; i++) {
        const uint8_t* r = f->d + o + 6 + 12 * i;
        uint32_t l = be16(r + 8), a = s + be16(r + 10);
        if (be16(r + 6) != 6 || a > len || l > len - a) continue;
        for (uint32_t j = 0; j < l && k + 1 < cap; j++) { char c = (char)f->d[o + a + j]; if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-') t[k++] = c; }
        if (k > from) break;
    }
    if (k == from) k += (size_t)snprintf(t + k, cap - k, "Font%d", which);
    t[k] = 0;
}
static int font_write(pdf_t* p, font_t* f, int which) {
    int cid = object(p), about = object(p), file = object(p), means = object(p), rc;
    const ttf_t* t = &f->t;
    char name[80], more[48];
    out_t o = { 0 };
    uint32_t hl, h = find(t, "head", &hl);
    font_name(t, which, name, sizeof(name));
    subset(f, &o);
    snprintf(more, sizeof(more), "/Length1 %zu", o.n);
    rc = stream(p, file, more, o.s, o.n, 0);
    o.n = 0;
    put_s(&o, "/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n/CIDSystemInfo <</Registry(Adobe)/Ordering(UCS)/Supplement 0>> def\n/CMapName /Adobe-Identity-UCS def\n/CMapType 2 def\n"
              "1 begincodespacerange\n<0000> <FFFF>\nendcodespacerange\n");
    int all = 0, i = 0;
    for (int g = 0; g < 65536; g++) all += f->means[g] != 0;
    for (int g = 0; g < 65536; g++) {
        if (!f->means[g]) continue;
        if (i % 100 == 0) put_f(&o, "%s%d beginbfchar\n", i ? "endbfchar\n" : "", all - i < 100 ? all - i : 100);
        put_f(&o, "<%04X> <", (unsigned)g);
        utf16(&o, f->means[g]);
        put_s(&o, ">\n");
        i++;
    }
    put_f(&o, "%sendcmap\nCMapName currentdict /CMap defineresource pop\nend\nend\n", i ? "endbfchar\n" : "");
    rc |= stream(p, means, "", o.s, o.n, 0);
    free(o.s);
    begin(p, f->obj);
    put_f(p->o, "<</Type/Font/Subtype/Type0/BaseFont/%s/Encoding/Identity-H/DescendantFonts[%d 0 R]/ToUnicode %d 0 R>>", name, cid, means);
    end(p);
    begin(p, cid);
    put_f(p->o, "<</Type/Font/Subtype/CIDFontType2/BaseFont/%s/CIDSystemInfo<</Registry(Adobe)/Ordering(Identity)/Supplement 0>>/FontDescriptor %d 0 R/CIDToGIDMap/Identity/DW 0/W[", name, about);
    for (int g = 0, k; g < 65536; g = k) {
        for (k = g; k < 65536 && f->used[k] == 1; k++) { if (k == g) put_f(p->o, "%d[", g); num(p->o, ttf_advance(t, k) * 1000.0 / t->upem); }
        if (k == g) k++; else put_s(p->o, "]");
    }
    put_s(p->o, "]>>");
    end(p);
    begin(p, about);
    put_f(p->o, "<</Type/FontDescriptor/FontName/%s/Flags 4/ItalicAngle 0/StemV 80/FontBBox[", name);
    for (int k = 0; k < 4; k++) num(p->o, hl >= 54 ? (int16_t)be16(t->d + h + 36 + 2 * k) * 1000.0 / t->upem : k < 2 ? 0 : 1000);
    put_s(p->o, "]/Ascent "); num(p->o, t->ascent * 1000.0 / t->upem);
    put_s(p->o, "/Descent "); num(p->o, t->descent * 1000.0 / t->upem);
    put_s(p->o, "/CapHeight 700/FontFile2 ");
    put_f(p->o, "%d 0 R>>", file);
    end(p);
    return rc;
}
/* the headings: each has the next of its level, and those below it */
static int marks(pdf_t* p, const int* page) {
    if (!p->nm) return 0;
    int root = object(p), first = p->nobj + 1, n = p->nm, last = 0, tops = 0;
    for (int i = 0; i < n; i++) object(p);
    int *up = grown(NULL, (size_t)n * sizeof(int));
    for (int i = 0; i < n; i++) {
        up[i] = -1;
        for (int k = i - 1; k >= 0; k--) if (p->m[k].level < p->m[i].level) { up[i] = k; break; }
        if (up[i] < 0) { last = i; tops++; }
    }
    begin(p, root);
    put_f(p->o, "<</Type/Outlines/First %d 0 R/Last %d 0 R/Count %d>>", first, first + last, tops);
    end(p);
    for (int i = 0; i < n; i++) {
        int prev = -1, next = -1, a = -1, z = -1, kids = 0;
        for (int k = i - 1; k >= 0 && k > up[i]; k--) if (up[k] == up[i]) { prev = k; break; }
        for (int k = i + 1; k < n; k++) { if (up[k] == up[i]) { next = k; break; } if (up[k] < up[i]) break; }
        for (int k = i + 1; k < n && up[k] >= i; k++) if (up[k] == i) { if (a < 0) a = k; z = k; kids++; }
        begin(p, first + i);
        put_s(p->o, "<</Title");
        string(p->o, p->m[i].title, strlen(p->m[i].title));
        put_f(p->o, "/Parent %d 0 R/Dest[%d 0 R/XYZ null ", up[i] < 0 ? root : first + up[i], page[p->m[i].page]);
        num(p->o, (p->pg[p->m[i].page].h - p->m[i].y) * 0.75);
        put_s(p->o, "null]");
        if (prev >= 0) put_f(p->o, "/Prev %d 0 R", first + prev);
        if (next >= 0) put_f(p->o, "/Next %d 0 R", first + next);
        if (kids) put_f(p->o, "/First %d 0 R/Last %d 0 R/Count %d", first + a, first + z, -kids);
        put_s(p->o, ">>");
        end(p);
    }
    free(up);
    return root;
}

int pdf_end(pdf_t* p, const char* title, const char* program, long long when, out_t* o) {
    int rc = 0;
    on(p);
    p->o = o;
    put_s(o, "%PDF-1.5\n%\xE2\xE3\xCF\xD3\n");
    size_t start;
    int cat = object(p), tree = object(p), info = object(p), res = object(p), *page = grown(NULL, (size_t)p->npg * sizeof(int));
    for (int i = 0; i < PDF_FACES; i++) if (p->f[i].d && memchr(p->f[i].used, 1, 65536)) p->f[i].obj = object(p);
    for (int i = 0; i < p->npic; i++) p->pic[i].obj = object(p);
    for (int i = 0; i < p->npg; i++) page[i] = object(p);
    for (int i = 0; i < p->npg; i++) {
        page_t* g = &p->pg[i];
        int what = object(p);
        begin(p, page[i]);
        put_f(o, "<</Type/Page/Parent %d 0 R/Resources %d 0 R/MediaBox[0 0 ", tree, res);
        num(o, g->w * 0.75); num(o, g->h * 0.75);
        put_f(o, "]/Contents %d 0 R", what);
        if (g->links.n) { put_s(o, "/Annots["); put_n(o, g->links.s, g->links.n); put_s(o, "]"); }
        put_s(o, ">>");
        end(p);
        rc |= stream(p, what, "", g->what.s, g->what.n, 0);
    }
    for (int i = 0; i < p->npic; i++) {
        pic_t* q = &p->pic[i];
        char more[240];
        int k = snprintf(more, sizeof(more), "/Type/XObject/Subtype/Image/Width %d/Height %d/BitsPerComponent 8/ColorSpace/%s/Filter/%s", q->w, q->h, q->comps == 1 ? "DeviceGray" : "DeviceRGB", q->flate ? "FlateDecode" : "DCTDecode");
        if (q->flate) snprintf(more + k, sizeof(more) - (size_t)k, "/DecodeParms<</Predictor 15/Colors %d/Columns %d>>", q->comps, q->w);
        rc |= stream(p, q->obj, more, q->d, q->n, 1);
    }
    for (int i = 0; i < PDF_FACES; i++) if (p->f[i].obj) rc |= font_write(p, &p->f[i], i);
    int list = marks(p, page);
    begin(p, res);
    put_s(o, "<</Font<<");
    for (int i = 0; i < PDF_FACES; i++) if (p->f[i].obj) put_f(o, "/F%d %d 0 R", i, p->f[i].obj);
    put_s(o, ">>/XObject<<");
    for (int i = 0; i < p->npic; i++) put_f(o, "/I%d %d 0 R", i + 1, p->pic[i].obj);
    put_s(o, ">>>>");
    end(p);
    begin(p, tree);
    put_f(o, "<</Type/Pages/Count %d/Kids[", p->npg);
    for (int i = 0; i < p->npg; i++) put_f(o, "%d 0 R ", page[i]);
    put_s(o, "]>>");
    end(p);
    begin(p, cat);
    put_f(o, "<</Type/Catalog/Pages %d 0 R", tree);
    if (list) put_f(o, "/Outlines %d 0 R", list);
    if (title && *title) put_s(o, "/ViewerPreferences<</DisplayDocTitle true>>");
    put_s(o, ">>");
    end(p);
    begin(p, info);
    put_s(o, "<</Producer");
    string(o, program, strlen(program));
    if (title && *title) { put_s(o, "/Title"); string(o, title, strlen(title)); }
    if (when) {
        time_t w = (time_t)when;
        struct tm t;
        if (gmtime_r(&w, &t)) put_f(o, "/CreationDate(D:%04d%02d%02d%02d%02d%02dZ)", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
    }
    put_s(o, ">>");
    end(p);
    start = o->n;
    put_f(o, "xref\n0 %d\n0000000000 65535 f \n", p->nobj + 1);
    for (int i = 0; i < p->nobj; i++) put_f(o, "%010zu 00000 n \n", p->at[i]);
    put_f(o, "trailer\n<</Size %d/Root %d 0 R/Info %d 0 R>>\nstartxref\n%zu\n%%%%EOF\n", p->nobj + 1, cat, info, start);
    for (int i = 0; i < PDF_FACES; i++) { free(p->f[i].d); free(p->f[i].used); free(p->f[i].means); }
    for (int i = 0; i < p->npg; i++) { free(p->pg[i].what.s); free(p->pg[i].links.s); }
    for (int i = 0; i < p->npic; i++) free(p->pic[i].d);
    for (int i = 0; i < p->nm; i++) free(p->m[i].title);
    free(page); free(p->pg); free(p->pic); free(p->m); free(p->at); free(p);
    return rc ? -1 : 0;
}
