/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Files of the office programs (Sheets, Writer): bytes put together, the ZIP
 * that .xlsx and .docx files are, and the XML in them */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "pack.h"
#include "../repod/inflate.h"
#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

/* kernel/deflate.c: kfree() what it gives */
uint8_t* deflate_compress(const uint8_t* in, uint32_t len, uint32_t* out_len);
void     kfree(void* p);

/* ── bytes put together ── */

void put_n(out_t* o, const void* s, size_t n) {
    if (o->n + n + 1 > o->cap) {
        o->cap = (o->n + n + 1) * 2;
        char* p = (char*)realloc(o->s, o->cap);
        if (!p) { fputs("no memory\n", stderr); abort(); }
        o->s = p;
    }
    if (n) memcpy(o->s + o->n, s, n);
    o->s[o->n += n] = 0;
}
void put_s(out_t* o, const char* s) { put_n(o, s, strlen(s)); }

/* numbers in files have a point, whatever the language is */
double num_in(const char* s) {
    char t[64];
    size_t n = 0;
    char dot = *localeconv()->decimal_point;
    for (; *s && n < sizeof(t) - 1; s++) t[n++] = *s == '.' ? dot : *s;
    t[n] = 0;
    return strtod(t, NULL);
}
void num_out(double v, char* t, size_t cap) {                        /* (as short as it is when read again the same) */
    for (int digits = 15; digits <= 17; digits++) {
        snprintf(t, cap, "%.*g", digits, v);
        if (strtod(t, NULL) == v) break;
    }
    for (; *t; t++) if (!strchr("0123456789+-eE", *t)) *t = '.';
}

/* ── ZIP ── */

static uint32_t rd16(const uint8_t* p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t rd32(const uint8_t* p) { return rd16(p) | rd16(p + 2) << 16; }
static uint32_t crc(const uint8_t* p, size_t n) {
    static uint32_t t[256];
    if (!t[1]) for (uint32_t i = 0; i < 256; i++) { uint32_t c = i; for (int k = 0; k < 8; k++) c = c & 1 ? c >> 1 ^ 0xEDB88320u : c >> 1; t[i] = c; }
    uint32_t c = ~0u;
    while (n--) c = t[(c ^ *p++) & 255] ^ c >> 8;
    return ~c;
}

int zip_open(zip_t* z, const uint8_t* d, size_t n) {
    memset(z, 0, sizeof(*z));
    if (n < 22) return -1;
    size_t at = n - 22, least = n > 65557 ? n - 65557 : 0;
    while (rd32(d + at) != 0x06054B50u) if (at-- == least) return -1;
    z->d = d;
    z->n = n;
    z->files = (int)rd16(d + at + 10);
    z->dir = rd32(d + at + 16);
    return z->dir <= at ? 0 : -1;
}
/* the next file in it: 1, its name and where its entry is; 0 no more. *at from 0 */
int zip_next(const zip_t* z, size_t* at, char* name, size_t cap, size_t* entry) {
    size_t p = *at ? *at : z->dir;
    if (p + 46 > z->n || rd32(z->d + p) != 0x02014B50u) return 0;
    size_t len = rd16(z->d + p + 28), next = p + 46 + len + rd16(z->d + p + 30) + rd16(z->d + p + 32);
    if (next > z->n) return 0;
    snprintf(name, cap, "%.*s", (int)len, (const char*)z->d + p + 46);
    *entry = p;
    *at = next;
    return 1;
}
typedef struct { const uint8_t* p; size_t left; uint8_t* b; size_t at, size; } unzip_t;
static int unzip_in(void* ctx, uint8_t* to, int cap) {
    unzip_t* u = (unzip_t*)ctx;
    size_t n = u->left < (size_t)cap ? u->left : (size_t)cap;
    memcpy(to, u->p, n);
    u->p += n;
    u->left -= n;
    return (int)n;
}
static int unzip_out(void* ctx, const uint8_t* d, uint32_t n) {
    unzip_t* u = (unzip_t*)ctx;
    if (n > u->size - u->at) return -1;                              /* (more than it said) */
    memcpy(u->b + u->at, d, n);
    u->at += n;
    return 0;
}
char* zip_take(const zip_t* z, const char* want, size_t* n) {         /* malloc'd, with a 0 after it; NULL: not there, or damaged */
    char name[256];
    size_t at = 0, e;
    while (*want == '/') want++;
    while (zip_next(z, &at, name, sizeof(name), &e)) {
        for (char* p = name; *p; p++) if (*p == '\\') *p = '/';
        if (strcasecmp(name, want)) continue;
        const uint8_t* c = z->d + e;
        uint32_t how = rd16(c + 10), packed = rd32(c + 20), size = rd32(c + 24), sum = rd32(c + 16), off = rd32(c + 42);
        if ((rd16(c + 8) & 1) || off + 30ull > z->n || rd32(z->d + off) != 0x04034B50u || size > FILE_MOST) return NULL;
        uint64_t start = off + 30ull + rd16(z->d + off + 26) + rd16(z->d + off + 28);
        if (start + packed > z->n) return NULL;
        uint8_t* b = NULL;
        size_t got = 0;
        if (how == 0) {
            if (packed != size || !(b = (uint8_t*)malloc((size_t)size + 1))) return NULL;
            memcpy(b, z->d + start, got = size);
        } else if (how == 8) {
            unzip_t u = { z->d + start, packed, NULL, 0, size };
            if (!(u.b = b = (uint8_t*)malloc((size_t)size + 1))) return NULL;
            if (inflate_raw(unzip_in, unzip_out, &u) || (got = u.at) != size) { free(b); return NULL; }
        } else return NULL;
        if (crc(b, got) != sum) { free(b); return NULL; }
        b[got] = 0;
        *n = got;
        return (char*)b;
    }
    return NULL;
}

static void w16(out_t* o, uint32_t v) { uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) }; put_n(o, b, 2); }
static void w32(out_t* o, uint32_t v) { w16(o, v & 0xFFFF); w16(o, v >> 16); }
int zip_put(zipw_t* z, const char* name, const out_t* what) {
    uint8_t* c = NULL;
    uint32_t cn = 0;
    const uint8_t* d = (const uint8_t*)(what->s ? what->s : "");
    if (what->n > 0xF0000000u || !(c = deflate_compress(d, (uint32_t)what->n, &cn))) return -1;
    uint32_t sum = crc(d, what->n), at = (uint32_t)z->o.n;
    for (int central = 0; central < 2; central++) {
        out_t* o = central ? &z->dir : &z->o;
        w32(o, central ? 0x02014B50u : 0x04034B50u);
        if (central) w16(o, 20);
        w16(o, 20); w16(o, 0x0800); w16(o, 8); w16(o, 0); w16(o, 0x21);                /* (UTF-8 names; deflate; 1980-01-01) */
        w32(o, sum); w32(o, cn); w32(o, (uint32_t)what->n);
        w16(o, (uint32_t)strlen(name)); w16(o, 0);
        if (central) { w16(o, 0); w16(o, 0); w16(o, 0); w32(o, 0); w32(o, at); }
        put_s(o, name);
        if (!central) put_n(o, c, cn);
    }
    z->files++;
    kfree(c);
    return 0;
}
void zip_end(zipw_t* z) {
    uint32_t at = (uint32_t)z->o.n, n = (uint32_t)z->dir.n;
    put_n(&z->o, z->dir.s, n);
    w32(&z->o, 0x06054B50u); w16(&z->o, 0); w16(&z->o, 0); w16(&z->o, (uint32_t)z->files); w16(&z->o, (uint32_t)z->files);
    w32(&z->o, n); w32(&z->o, at); w16(&z->o, 0);
    free(z->dir.s);
}

static void put_utf8(out_t* o, uint32_t c) {
    char b[4];
    int n = 0;
    if (c < 0x80) b[n++] = (char)c;
    else if (c < 0x800) { b[n++] = (char)(0xC0 | c >> 6); b[n++] = (char)(0x80 | (c & 63)); }
    else if (c < 0x10000) { b[n++] = (char)(0xE0 | c >> 12); b[n++] = (char)(0x80 | (c >> 6 & 63)); b[n++] = (char)(0x80 | (c & 63)); }
    else { b[n++] = (char)(0xF0 | c >> 18); b[n++] = (char)(0x80 | (c >> 12 & 63)); b[n++] = (char)(0x80 | (c >> 6 & 63)); b[n++] = (char)(0x80 | (c & 63)); }
    put_n(o, b, (size_t)n);
}
void put_char(out_t* o, uint32_t c) { if (c && c < 0x110000 && (c < 0xD800 || c > 0xDFFF)) put_utf8(o, c); }

/* ── XML, piece by piece ── */

xml_t xml(const char* s, size_t n) { xml_t x = { .p = s, .e = s + n }; return x; }

int xml_next(xml_t* x) {
    if (x->pending) { x->pending = 0; return X_CLOSE; }
    for (;;) {
        if (x->p >= x->e) return X_END;
        const char* p = x->p;
        size_t left = (size_t)(x->e - p);
        x->raw = 0;
        if (*p != '<') {
            const char* q = (const char*)memchr(p, '<', left);
            x->name = p;
            x->p = q ? q : x->e;
            x->n = (size_t)(x->p - p);
            return X_TEXT;
        }
        const char* skip = NULL;
        if (left > 4 && !memcmp(p, "<!--", 4)) skip = "-->";
        else if (left > 9 && !memcmp(p, "<![CDATA[", 9)) {
            const char* q = (const char*)memmem(p, left, "]]>", 3);
            x->name = p + 9;
            x->n = (size_t)((q ? q : x->e) - p) - 9;
            x->p = q ? q + 3 : x->e;
            x->raw = 1;
            return X_TEXT;
        } else if (left > 2 && (p[1] == '?' || p[1] == '!')) skip = ">";
        if (skip) {
            const char* q = (const char*)memmem(p, left, skip, strlen(skip));
            x->p = q ? q + strlen(skip) : x->e;
            continue;
        }
        int close = left > 1 && p[1] == '/';
        const char* s = p + 1 + close;
        const char* q = s;
        char in = 0;
        for (; q < x->e && (in || *q != '>'); q++) if (in ? *q == in : *q == '"' || *q == '\'') in = in ? 0 : *q;
        if (q >= x->e) { x->p = x->e; return X_END; }
        x->p = q + 1;
        x->empty = !close && q > s && q[-1] == '/';
        if (x->empty) q--;
        const char* n = s;
        while (n < q && !strchr(" \t\r\n", *n)) { if (*n == ':') s = n + 1; n++; }
        x->name = s;
        x->n = (size_t)(n - s);
        x->at = n;
        x->an = (size_t)(q - n);
        x->pending = x->empty;
        return close ? X_CLOSE : X_OPEN;
    }
}
int xml_is(const xml_t* x, const char* name) { return strlen(name) == x->n && !memcmp(x->name, name, x->n); }

/* &lt; and the like; esc: _x000D_ too (as Excel writes what XML cannot say) */
void xml_text(out_t* o, const char* s, size_t n, int esc) {
    const char* e = s + n;
    while (s < e) {
        if (*s == '&') {
            const char* q = (const char*)memchr(s, ';', (size_t)(e - s) < 12 ? (size_t)(e - s) : 12);
            if (q) {
                static const struct { const char* n; char c; } K[] = { { "&lt", '<' }, { "&gt", '>' }, { "&amp", '&' }, { "&quot", '"' }, { "&apos", '\'' } };
                int done = 0;
                if (s[1] == '#') { put_char(o, (uint32_t)(s[2] == 'x' || s[2] == 'X' ? strtoul(s + 3, NULL, 16) : strtoul(s + 2, NULL, 10))); done = 1; }
                for (int i = 0; i < 5 && !done; i++) if (strlen(K[i].n) == (size_t)(q - s) && !memcmp(K[i].n, s, (size_t)(q - s))) { put_n(o, &K[i].c, 1); done = 1; }
                if (done) { s = q + 1; continue; }
            }
        } else if (esc && *s == '_' && e - s >= 7 && s[1] == 'x' && s[6] == '_' && strspn(s + 2, "0123456789abcdefABCDEF") == 4) {
            char h[5] = { s[2], s[3], s[4], s[5], 0 };
            uint32_t c = (uint32_t)strtoul(h, NULL, 16);
            if (c != 13) put_char(o, c);
            s += 7;
            continue;
        }
        put_n(o, s++, 1);
    }
}
int xml_attr(const xml_t* x, const char* want, char* t, size_t cap) {
    const char* p = x->at;
    const char* e = p + x->an;
    size_t w = strlen(want);
    *t = 0;
    while (p < e) {
        while (p < e && strchr(" \t\r\n", *p)) p++;
        const char* s = p;
        const char* n = p;
        while (p < e && *p != '=') { if (*p == ':') n = p + 1; p++; }
        const char* ne = p;
        while (ne > n && strchr(" \t\r\n", ne[-1])) ne--;
        while (p < e && *p != '"' && *p != '\'') p++;
        if (p >= e) return 0;
        const char* v = p + 1;
        p = (const char*)memchr(v, *p, (size_t)(e - v));
        if (!p) return 0;
        if ((size_t)(ne - n) == w && !memcmp(n, want, w) && !(n - s == 6 && !memcmp(s, "xmlns:", 6))) {
            out_t o = { 0 };
            xml_text(&o, v, (size_t)(p - v), 0);
            snprintf(t, cap, "%s", o.s ? o.s : "");
            free(o.s);
            return 1;
        }
        p++;
    }
    return 0;
}
static int within(double v) { return v >= 1e9 ? 1000000000 : v > -1e9 ? (int)v : -1000000000; }  /* (so that what is added to it still fits) */
int xml_attr_int(const xml_t* x, const char* want, int none) { char t[24]; return xml_attr(x, want, t, sizeof(t)) ? within((double)strtoll(t, NULL, 10)) : none; }
int xml_attr_round(const xml_t* x, const char* want, double scale) { return within(xml_attr_num(x, want, 0) * scale + 0.5); }
double xml_attr_num(const xml_t* x, const char* want, double none) { char t[40]; return xml_attr(x, want, t, sizeof(t)) ? num_in(t) : none; }
int xml_attr_yes(const xml_t* x, const char* want, int none) { char t[8]; return xml_attr(x, want, t, sizeof(t)) ? *t == '1' || *t == 't' || *t == 'o' : none; }

/* ── XML written ── */

void put_esc(out_t* o, const char* s) {
    for (; *s; s++) {
        uint8_t c = (uint8_t)*s;
        if (c == '<') put_s(o, "&lt;"); else if (c == '>') put_s(o, "&gt;"); else if (c == '&') put_s(o, "&amp;"); else if (c == '"') put_s(o, "&quot;");
        else if (c < 32 && c != '\n' && c != '\t') { char t[12]; snprintf(t, sizeof(t), "_x%04X_", c); put_s(o, t); }
        else if (c == '_' && s[1] == 'x' && strspn(s + 2, "0123456789abcdefABCDEF") >= 4 && s[6] == '_') put_s(o, "_x005F_");
        else put_n(o, s, 1);
    }
}
void put_f(out_t* o, const char* f, ...) {
    char t[512];
    va_list a;
    va_start(a, f);
    vsnprintf(t, sizeof(t), f, a);
    va_end(a);
    put_s(o, t);
}

/* ── files ── */

/* the length of the character at s, 0: not UTF-8 */
static int utf8_len(const uint8_t* s, size_t n) {
    if (*s < 0x80) return 1;
    int k = *s >= 0xC2 && *s < 0xE0 ? 2 : (*s & 0xF0) == 0xE0 ? 3 : *s >= 0xF0 && *s < 0xF5 ? 4 : 0;
    if (!k || (size_t)k > n) return 0;
    for (int i = 1; i < k; i++) if ((s[i] & 0xC0) != 0x80) return 0;
    return k;
}

/* any text as UTF-8, without its mark: malloc'd */
char* as_utf8(const uint8_t* d, size_t n, size_t* len) {
    static const uint16_t W[32] = { 0x20AC, 0x81, 0x201A, 0x192, 0x201E, 0x2026, 0x2020, 0x2021, 0x2C6, 0x2030, 0x160, 0x2039, 0x152, 0x8D, 0x17D, 0x8F,
                                    0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x2DC, 0x2122, 0x161, 0x203A, 0x153, 0x9D, 0x17E, 0x178 };
    out_t o = { 0 };
    put_n(&o, "", 0);
    if (n >= 2 && ((d[0] == 0xFF && d[1] == 0xFE) || (d[0] == 0xFE && d[1] == 0xFF))) {      /* UTF-16 */
        int big = d[0] == 0xFE;
        for (size_t i = 2; i + 1 < n; i += 2) {
            uint32_t c = big ? (uint32_t)d[i] << 8 | d[i + 1] : d[i] | (uint32_t)d[i + 1] << 8;
            if (c >= 0xD800 && c < 0xDC00 && i + 3 < n) {
                uint32_t l = big ? (uint32_t)d[i + 2] << 8 | d[i + 3] : d[i + 2] | (uint32_t)d[i + 3] << 8;
                if (l >= 0xDC00 && l < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (l - 0xDC00); i += 2; }
            }
            put_char(&o, c);
        }
    } else {
        if (n >= 3 && !memcmp(d, "\xEF\xBB\xBF", 3)) { d += 3; n -= 3; }
        int fine = 1;
        for (size_t i = 0; i < n && fine; ) { int k = utf8_len(d + i, n - i); fine = k; i += (size_t)k; }
        if (fine) put_n(&o, d, n);
        else for (size_t i = 0; i < n; i++) put_char(&o, d[i] >= 0x80 && d[i] < 0xA0 ? W[d[i] - 0x80] : d[i]);     /* (Windows-1252) */
    }
    *len = o.n;
    return o.s;
}
uint8_t* file_read(const char* path, size_t* len, char* err, size_t cap) {
    *err = 0;
    struct stat st;
    FILE* f = fopen(path, "rb");
    if (!f || fstat(fileno(f), &st)) { snprintf(err, cap, "%s", strerror(errno)); if (f) fclose(f); return NULL; }
    if (S_ISDIR(st.st_mode)) { snprintf(err, cap, "%s", strerror(EISDIR)); fclose(f); return NULL; }
    if ((uint64_t)st.st_size > FILE_MOST) { snprintf(err, cap, "The file is too big."); fclose(f); return NULL; }
    size_t n = (size_t)st.st_size;
    uint8_t* d = (uint8_t*)malloc(n + 1);
    if (!d || fread(d, 1, n, f) != n) { snprintf(err, cap, "%s", d ? "The file could not be read." : strerror(ENOMEM)); free(d); fclose(f); return NULL; }
    fclose(f);
    d[n] = 0;
    *len = n;
    return d;
}
/* beside it first: a full disk, or no power, leaves the old one */
int file_write(const char* path, const void* d, size_t n, char* err, size_t cap) {
    char real[PATH_MAX], tmp[PATH_MAX + 16];
    *err = 0;
    if (!realpath(path, real)) snprintf(real, sizeof(real), "%s", path);
    snprintf(tmp, sizeof(tmp), "%s.new~", real);
    struct stat st;
    int old = !stat(real, &st), straight = 0;
    FILE* f = fopen(tmp, "wb");
    if (!f) { straight = 1; f = fopen(real, "wb"); }                 /* (a folder that is not ours, a file that is) */
    int bad = !f || (n && fwrite(d, 1, n, f) != n) || fflush(f) || (!straight && fsync(fileno(f)));
    int why = errno;
    if (f && !straight && old) (void)!fchmod(fileno(f), st.st_mode & 07777);
    if (f && fclose(f) && !bad) { bad = 1; why = errno; }
    if (!bad && !straight && rename(tmp, real)) { bad = 1; why = errno; }
    if (bad && !straight) unlink(tmp);
    if (bad) { snprintf(err, cap, "%s", strerror(why ? why : EIO)); return -1; }
    return 0;
}
