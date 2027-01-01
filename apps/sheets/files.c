/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A workbook's file: which kind it is, and CSV (.xlsx: xlsx.c; ZIP and XML:
 * ../office/pack.c) */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include "files.h"
#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ── CSV ── */

/* a field from p on: where it ends; what it says in o, *quoted: it was in quotes */
static const char* field(const char* p, const char* e, char sep, out_t* o, int* quoted) {
    o->n = 0;
    put_n(o, "", 0);
    *quoted = 0;
    if (p < e && *p == '"') {
        *quoted = 1;
        for (p++; p < e; p++) {
            if (*p == '"') { if (p + 1 < e && p[1] == '"') p++; else { p++; break; } }
            else if (*p == '\r' && p + 1 < e && p[1] == '\n') continue;
            put_n(o, p, 1);
        }
    }
    const char* s = p;
    while (p < e && *p != sep && *p != '\n' && *p != '\r') p++;
    put_n(o, s, (size_t)(p - s));
    return p;
}
static char which_sep(const char* p, const char* e) {
    static const char SEPS[] = ",;\t|";
    int best = 0, most = 0;
    out_t o = { 0 };
    for (int k = 0; SEPS[k]; k++) {
        const char* q = p;
        int first = 0, same = 0, lines = 0, n = 0, quoted;
        while (q < e && lines < 30) {
            q = field(q, e, SEPS[k], &o, &quoted);
            if (q < e && *q == SEPS[k]) { n++; q++; continue; }
            if (q < e && *q == '\r') q++;
            if (q < e && *q == '\n') q++;
            if (!lines++) first = n;
            same += n == first;
            n = 0;
        }
        int score = first ? same * 100 / (lines ? lines : 1) + (first > 20 ? 20 : first) : 0;
        if (score > most) { most = score; best = k; }
    }
    free(o.s);
    return SEPS[best];
}

/* 1,5 or 1.5? a look at the numbers that have either */
static char which_decimal(const char* p, const char* e, char sep, char usual) {
    if (sep == ',') return '.';
    int comma = 0, point = 0, quoted;
    out_t o = { 0 };
    for (int i = 0; p < e && i < 5000; i++) {
        p = field(p, e, sep, &o, &quoted);
        if (p < e) p++;
        const char* s = o.s + (*o.s == '-');
        size_t n = strspn(s, "0123456789");
        if (!n || (s[n] != ',' && s[n] != '.')) continue;
        size_t m = strspn(s + n + 1, "0123456789");
        if (!m || s[n + 1 + m]) continue;
        if (s[n] == ',') comma += m == 3 ? 1 : 4; else point += m == 3 ? 1 : 4;      /* (1,234 may be a thousand) */
    }
    free(o.s);
    return comma > point ? ',' : point > comma ? '.' : usual;
}

/* a number that is one, and not a name made of digits: 00123, +41791234567, 20 digits */
static int is_number(const char* t, char decimal, double* v, char* fmt, size_t cap) {
    const char* s = t + (*t == '-');
    if (*t == '+' || (*s == '0' && s[1] >= '0' && s[1] <= '9')) return 0;
    if (strspn(s, "0123456789") > 15) return 0;
    return num_parse(t, decimal, v, fmt, cap);
}

int csv_load(book_t* b, int s, const char* data, size_t n, char sep) {
    size_t len;
    char* text = as_utf8((const uint8_t*)data, n, &len);
    const char* p = text;
    const char* e = text + len;
    if (len > 5 && !strncasecmp(p, "sep=", 4) && (p[5] == '\r' || p[5] == '\n')) {                  /* (Excel's first line) */
        if (!sep) sep = p[4];
        for (p += 5; p < e && (*p == '\r' || *p == '\n'); p++) if (*p == '\n') { p++; break; }
    }
    if (!sep) sep = which_sep(p, e);
    char decimal = which_decimal(p, e, sep, b->decimal);
    int row = 0, col = 0, quoted, lost = 0, was = b->quiet;
    out_t o = { 0 };
    b->quiet = 1;
    while (p < e) {
        p = field(p, e, sep, &o, &quoted);
        if (row >= ROWS_MAX || col >= COLS_MAX) lost = 1;
        else if (o.n) {
            double v;
            char fmt[48] = "";
            if (!quoted && is_number(o.s, decimal, &v, fmt, sizeof(fmt))) {
                book_set_num(b, s, row, col, v);
                if (*fmt) { style_t st = *book_style_at(b, s, row, col); snprintf(st.fmt, sizeof(st.fmt), "%s", fmt); book_set_style(b, s, row, col, book_style(b, &st)); }
            } else if (!quoted && (!strcasecmp(o.s, "TRUE") || !strcasecmp(o.s, "FALSE"))) book_set_bool(b, s, row, col, (*o.s | 32) == 't');
            else book_set_str(b, s, row, col, o.s);                  /* (=... too: a file from somewhere else runs nothing) */
        }
        if (p < e && *p == sep) { p++; col++; continue; }
        if (p < e && *p == '\r') p++;
        if (p < e && *p == '\n') p++;
        row++;
        col = 0;
    }
    b->quiet = was;
    book_changed(b);
    free(o.s);
    free(text);
    return lost;
}

char* csv_text(book_t* b, int s, char sep, size_t* n) {
    const sheet_t* t = b->sheet[s];
    out_t o = { 0 };
    put_n(&o, "", 0);
    static char shown[32768];
    int rows = 0, cols = 0;
    for (int r = 0; r < t->rows; r++) for (int c = t->cols - 1; c >= 0; c--) {                       /* (cells with only a colour do not count) */
        const cell_t* x = sheet_at(t, r, c);
        if (x && (x->type != V_EMPTY || x->f)) { rows = r + 1; if (c >= cols) cols = c + 1; break; }
    }
    for (int r = 0; r < rows; r++) {
        for (int c = 0; c < cols; c++) {
            if (c) put_n(&o, &sep, 1);
            cell_t* x = sheet_at(t, r, c);
            if (!x) continue;
            book_calc(b, s, r, c);
            x = sheet_at(t, r, c);
            const char* f = b->styles[x->style < b->nstyles ? x->style : 0].fmt;
            const char* v = shown;
            if (x->type == V_STR) v = x->str;
            else if (x->type == V_NUM && !fmt_is_date(f) && !strchr(f, '%')) {                        /* (all its digits; a result's first 15, as shown: 12 * 0.8 is 9.6, not 9.600000000000001) */
                if (x->f) snprintf(shown, sizeof(shown), "%.15g", x->num); else num_out(x->num, shown, sizeof(shown));
                if (b->decimal == ',') { char* d = strchr(shown, '.'); if (d) *d = ','; }
            } else book_show(b, s, r, c, shown, sizeof(shown));
            size_t len = strlen(v);
            double d;
            char fm[48];
            /* (a text that would be read as a number stays one in quotes) */
            int quote = strchr(v, sep) || strpbrk(v, "\"\r\n") || (len && (v[0] == ' ' || v[len - 1] == ' ')) ||
                        (x->type == V_STR && (is_number(v, b->decimal, &d, fm, sizeof(fm)) || !strcasecmp(v, "TRUE") || !strcasecmp(v, "FALSE")));
            if (!quote) { put_n(&o, v, len); continue; }
            put_n(&o, "\"", 1);
            for (; *v; v++) { if (*v == '"') put_n(&o, "\"", 1); put_n(&o, v, 1); }
            put_n(&o, "\"", 1);
        }
        put_n(&o, "\r\n", 2);
    }
    *n = o.n;
    return o.s;
}

/* ── a file ── */

static int ends(const char* s, const char* with) { size_t a = strlen(s), b = strlen(with); return a >= b && !strcasecmp(s + a - b, with); }

int book_load(book_t** out, const char* path, char* err, size_t cap) {
    size_t n;
    *out = NULL;
    uint8_t* d = file_read(path, &n, err, cap);
    if (!d) return -1;
    int rc = -1;
    if (n >= 4 && !memcmp(d, "PK\3\4", 4)) rc = xlsx_load(out, d, n, err, cap);
    else if (n >= 4 && !memcmp(d, "\xD0\xCF\x11\xE0", 4)) snprintf(err, cap, "This is an old .xls file, or one with a password. Save it as .xlsx, without a password, first.");
    else if (memchr(d, 0, n < 4096 ? n : 4096) && !(n >= 2 && ((d[0] == 0xFF && d[1] == 0xFE) || (d[0] == 0xFE && d[1] == 0xFF)))) snprintf(err, cap, "This is not a table.");
    else {
        book_t* b = book_new();
        if (csv_load(b, 0, (const char*)d, n, ends(path, ".tsv") || ends(path, ".tab") ? '\t' : 0)) snprintf(err, cap, "The file has more rows or columns than fit: the rest was left out.");
        const char* name = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
        char t[SHEET_NAME];
        snprintf(t, sizeof(t), "%s", name);
        if (strrchr(t, '.') && strrchr(t, '.') != t) *strrchr(t, '.') = 0;
        b->quiet = 1;
        book_rename_sheet(b, 0, t);
        b->quiet = 0;
        *out = b;
        rc = 0;
    }
    free(d);
    if (*out) book_saved(*out);
    return rc;
}

int book_save(book_t* b, const char* path, char* err, size_t cap) {
    out_t o = { 0 };
    *err = 0;
    if (ends(path, ".csv") || ends(path, ".tsv") || ends(path, ".tab") || ends(path, ".txt"))
        o.s = csv_text(b, b->active, ends(path, ".csv") ? (b->decimal == ',' ? ';' : ',') : '\t', &o.n);
    else if (xlsx_text(b, &o)) { free(o.s); snprintf(err, cap, "%s", strerror(ENOMEM)); return -1; }
    int bad = file_write(path, o.s, o.n, err, cap);
    free(o.s);
    if (bad) return -1;
    book_saved(b);
    return 0;
}
