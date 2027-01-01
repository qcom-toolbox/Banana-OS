/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Files as a printer takes them: a PDF or a JPEG as it is, texts and pictures
 * made into a PDF's pages */
#include "print.h"
#include "../office/pdf.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <wchar.h>
#ifdef __BANANA_OS__
#include <banana.h>
#include <unistd.h>
#endif

#define MOST (256u << 20)

/* (a name says its size: "iso_a4_210x297mm", "na_letter_8.5x11in") */
void paper_hmm(const char* paper, int* w, int* h) {
    const char* s = strrchr(paper, '_');
    double a, b;
    char unit[8] = "";
    *w = 21000;
    *h = 29700;
    if (!s || sscanf(s + 1, "%lfx%lf%7s", &a, &b, unit) != 3) return;
    double k = !strcmp(unit, "mm") ? 100 : !strcmp(unit, "in") ? 2540 : 0;
    if (!k || a * k < 2540 || b * k < 2540 || a * k > 254000 || b * k > 254000) return;
    *w = (int)(a * k + 0.5);
    *h = (int)(b * k + 0.5);
}
void paper_size(const char* paper, int* w, int* h) {
    paper_hmm(paper, w, h);
    *w = (*w * 96 + 1270) / 2540;
    *h = (*h * 96 + 1270) / 2540;
}

static int width(uint32_t c) {
    if (c < 0x300) return 1;
    if (c >= 0x1100 && (c <= 0x115F || (c >= 0x2E80 && c <= 0xA4CF) || (c >= 0xAC00 && c <= 0xD7A3) || (c >= 0xF900 && c <= 0xFAFF)
                        || (c >= 0xFE30 && c <= 0xFE6F) || (c >= 0xFF00 && c <= 0xFF60) || (c >= 0x1F300 && c <= 0x1FAFF) || (c >= 0x20000 && c <= 0x3FFFD))) return 2;
    return (c <= 0x36F) || (c >= 0x200B && c <= 0x200F) || (c >= 0x20D0 && c <= 0x20FF) || (c >= 0xFE00 && c <= 0xFE0F) ? 0 : 1;
}

/* a letter: its bytes, and what it is */
static int letter(const char* s, const char* e, uint32_t* c) {
    const uint8_t* u = (const uint8_t*)s;
    int n = *u < 0x80 ? 1 : *u >= 0xF0 ? 4 : *u >= 0xE0 ? 3 : 2;
    if (e - s < n) n = 1;
    *c = n == 1 ? *u : *u & (0x7Fu >> n);
    for (int i = 1; i < n; i++) *c = *c << 6 | (u[i] & 63u);
    return n;
}

/* 10 point letters, 80 to a line on A4, 12 points from line to line */
#define PX 13.3333
static void text_pages(pdf_t* p, const char* s, size_t n, int w, int h) {
    const double cell = PX * 0.6, line = 16, side = w < 760 ? 38 : 72, top = h < 900 ? 38 : 64;
    int cols = (int)((w - 2 * side + 0.5) / cell), rows = (int)((h - 2 * top) / line), row = rows, col;
    const char *e = s + n, *q = s;
    if (cols < 8) cols = 8;
    while (q < e) {
        if (row >= rows) { pdf_page(p, w, h); row = 0; }
        double foot = top + row * line + 12;
        int feed = 0;
        for (col = 0; q < e && *q != '\n'; ) {
            uint32_t c;
            int k = letter(q, e, &c);
            if (c == '\f') { feed = 1; q++; break; }
            if (c == '\t') { int to = (col / 8 + 1) * 8; if (to >= cols && q + 1 < e && q[1] != '\n') { q++; break; } col = to; q++; continue; }
            if (c == '\r') { q++; if (q < e && *q != '\n') col = 0; continue; }
            if (c == '\b') { q++; if (col) col--; continue; }        /* (man pages: a letter over itself) */
            if (c < ' ' || c == 127) { q += k; continue; }
            if (c == 0xFEFF && q == s) { q += k; continue; }
            if (col + width(c) > cols) break;
            /* as many as stand side by side: one piece (each where its column is) */
            const char* from = q;
            int at = col;
            if (c == ' ') { col++; q++; continue; }
            while (q < e) {
                uint32_t d;
                int m = letter(q, e, &d);
                if (d <= ' ' || d == 127 || col + width(d) > cols || (d >= 0x80 && from != q)) break;
                q += m;
                col += width(d);
                if (d >= 0x80) {                                     /* (with the accents that follow it) */
                    while (q < e && (m = letter(q, e, &d), d >= 0x300 && !width(d))) q += m;
                    break;
                }
            }
            pdf_text(p, PDF_MONO, PX, side + at * cell, foot, from, (int)(q - from), 0, 0);
        }
        if (q < e && *q == '\n') q++;
        row = feed ? rows : row + 1;
    }
}

/* in the middle of the page, as large as it holds; the page turned if the picture lies down */
static int picture_page(pdf_t* p, int number, int iw, int ih, int w, int h, int* turned) {
    *turned = iw > ih;
    if (*turned) { int t = w; w = h; h = t; }
    double side = 24, k = (w - 2 * side) / iw, v = (h - 2 * side) / ih;
    if (v < k) k = v;
    if (k > 4) k = 4;                                    /* (an icon is not blown up to a page) */
    pdf_page(p, w, h);
    pdf_picture(p, number, (w - iw * k) / 2, (h - ih * k) / 2, iw * k, ih * k);
    return 0;
}

static int jpeg_size(const uint8_t* d, size_t n, int* w, int* h) {
    for (size_t i = 2; i + 9 < n && d[i] == 0xFF; ) {
        int m = d[i + 1];
        size_t l = (size_t)(d[i + 2] << 8 | d[i + 3]);
        if (m == 0xFF) { i++; continue; }
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) { *h = d[i + 5] << 8 | d[i + 6]; *w = d[i + 7] << 8 | d[i + 8]; return *w > 0 && *h > 0; }
        if (l < 2) return 0;
        i += l + 2;
    }
    return 0;
}

/* any other picture, by the system's own decoders, which take a path */
static uint32_t* pixels(const uint8_t* d, size_t n, int* w, int* h, char* err, size_t cap) {
#ifdef __BANANA_OS__
    char path[] = "/tmp/lp-XXXXXX";
    int f = mkstemp(path);
    if (f < 0) { snprintf(err, cap, _("no room in /tmp")); return NULL; }
    size_t at = 0;
    while (at < n) { ssize_t k = write(f, d + at, n - at); if (k <= 0) break; at += (size_t)k; }
    close(f);
    uint32_t* px = at == n ? (uint32_t*)banana_image_load(path, w, h, err, (int)cap) : NULL;
    if (at != n) snprintf(err, cap, _("no room in /tmp"));
    unlink(path);
    return px;
#else
    (void)d; (void)n; (void)w; (void)h;
    snprintf(err, cap, _("no pictures here"));
    return NULL;
#endif
}

static uint8_t* whole(FILE* f, size_t* n) {
    size_t cap = 1 << 16, k;
    uint8_t* d = (uint8_t*)malloc(cap + 1);
    for (*n = 0; d && (k = fread(d + *n, 1, cap - *n, f)) > 0; ) {
        uint8_t* more;
        if ((*n += k) < cap) continue;
        if (cap >= MOST || !(more = (uint8_t*)realloc(d, cap * 2 + 1))) { free(d); return NULL; }
        d = more;
        cap *= 2;
    }
    if (d) d[*n] = 0;
    return d;
}

int printer_prints(const caps_t* c, int jpeg) { return (c->formats & F_PDF) || (jpeg && c->formats & F_JPEG) ? 1 : raster_can(c); }

int document_open(FILE* f, const char* name, const caps_t* c, const options_t* o, document_t* d, char* err, size_t cap) {
    uint8_t b[16] = { 0 };
    long long from;
    char why[160] = "";
    memset(d, 0, sizeof(*d));
    snprintf(d->title, sizeof(d->title), "%.199s", name);
    for (size_t l = strlen(d->title); l && (d->title[l - 1] & 0xC0) == 0x80 && l == sizeof(d->title) - 1; d->title[--l] = 0) {}
    if (fseeko(f, 0, SEEK_END) != 0 || (from = ftello(f)) < 0) {     /* a pipe: kept in a file */
        FILE* t = tmpfile();
        char k[8192];
        size_t m;
        while (t && (m = fread(k, 1, sizeof(k), f)) > 0) if (fwrite(k, 1, m, t) != m) { fclose(t); t = NULL; }
        if (!t) { snprintf(err, cap, _("%s: no room in /tmp"), name); return -1; }
        f = t;
        from = ftello(f);
    }
    d->size = from;
    d->f = f;
    rewind(f);
    if (!d->size) { snprintf(err, cap, _("%s is empty"), name); return -1; }
    size_t k = fread(b, 1, sizeof(b), f);
    rewind(f);
    int pdf = k >= 5 && !memcmp(b, "%PDF-", 5), jpeg = b[0] == 0xFF && b[1] == 0xD8 && b[2] == 0xFF, ps = b[0] == '%' && b[1] == '!';
    if (o->raw) { d->type = pdf ? "application/pdf" : jpeg ? "image/jpeg" : "application/octet-stream"; return 0; }
    d->type = "application/pdf";
    if (pdf && c->formats & F_PDF) return 0;
    if (ps && c->formats & F_PS) { d->type = "application/postscript"; return 0; }
    if (jpeg && c->formats & F_JPEG) { d->type = "image/jpeg"; return 0; }
    if (ps) { snprintf(err, cap, _("%s is PostScript, which this printer does not know"), name); return -1; }
    int can = printer_prints(c, 0);
    if (can <= 0) {
        snprintf(err, cap, can ? _("%s: this printer takes no PDF, only pictures of the pages: that needs MuPDF (apt install mupdf)")
                         : c->formats & F_JPEG ? _("%s: this printer takes JPEG pictures only, no PDF") : _("%s: this printer takes no PDF"), name);
        return -1;
    }
    if (pdf) { if (raster_make(d, c, o, why, sizeof(why)) == 0) return 0; snprintf(err, cap, "%s: %s", name, why); return -1; }
    /* a PDF of it */
    size_t n, tn = 0;
    uint8_t* all = whole(f, &n);
    char* text = NULL;
    int w, h, turned = 0, bad = 0, iw, ih;
    if (!all) { snprintf(err, cap, _("%s is too large"), name); return -1; }
    paper_size(o->paper[0] ? o->paper : c->paper, &w, &h);
    pdf_font = system_font;
    pdf_t* p = pdf_new();
    out_t out = { 0 };
    if (!p) bad = 1;
    else if (jpeg && jpeg_size(all, n, &iw, &ih)) {
        int i = pdf_jpeg(p, all, n);
        if (i) picture_page(p, i, iw, ih, w, h, &turned); else { jpeg = 0; bad = -1; }
    } else if (!memcmp(b, "\x89PNG", 4) || !memcmp(b, "GIF8", 4) || !memcmp(b, "BM", 2) || (!memcmp(b, "RIFF", 4) && !memcmp(b + 8, "WEBP", 4))) bad = -1;
    else if (memchr(all, 0, n < 8192 ? n : 8192) && memcmp(b, "\xFF\xFE", 2) && memcmp(b, "\xFE\xFF", 2)) {
        snprintf(err, cap, _("%s is neither a text, a picture nor a PDF (-o raw sends it as it is)"), name);
        bad = 2;
    } else if (!(text = as_utf8(all, n, &tn))) bad = 1;
    else {
        int land = o->landscape;
        text_pages(p, text, tn, land ? h : w, land ? w : h);
    }
    if (bad == -1) {
        uint32_t* px = pixels(all, n, &iw, &ih, err, cap);
        bad = px ? 0 : 2;
        int i = px ? pdf_pixels(p, px, iw, ih) : 0;
        if (px && !i) bad = 1;
        if (i) picture_page(p, i, iw, ih, w, h, &turned);
        free(px);
        if (bad == 2) { char t[160]; snprintf(t, sizeof(t), "%.159s", err); snprintf(err, cap, "%s: %s", name, t[0] ? t : _("the picture could not be read")); }
    }
    free(all);
    free(text);
    if (p && pdf_end(p, o->title[0] ? o->title : d->title, "Banana OS lp", (long long)time(NULL), &out) != 0 && !bad) bad = 1;
    FILE* t = bad ? NULL : tmpfile();
    if (!bad && (!t || fwrite(out.s, 1, out.n, t) != out.n || fflush(t) != 0)) { snprintf(err, cap, _("%s: no room in /tmp"), name); bad = 2; }
    free(out.s);
    if (bad == 1) snprintf(err, cap, _("%s: no memory"), name);
    if (bad) { if (t) fclose(t); return -1; }
    d->f = t;
    d->size = (long long)out.n;
    if (!(c->formats & F_PDF) && raster_make(d, c, o, why, sizeof(why)) != 0) {
        snprintf(err, cap, "%s: %s", name, why);
        fclose(t);
        d->f = f;
        return -1;
    }
    fclose(f);
    return 0;
}
