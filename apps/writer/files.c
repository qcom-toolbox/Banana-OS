/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A document's file: which kind it is, and plain text */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "files.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static int ends(const char* s, const char* with) { size_t a = strlen(s), b = strlen(with); return a >= b && !strcasecmp(s + a - b, with); }
int doc_keeps_looks(const char* path) { return ends(path, ".docx"); }

static uint32_t be(const uint8_t* p, int n) { uint32_t v = 0; while (n--) v = v << 8 | *p++; return v; }
const char* image_kind(const uint8_t* d, size_t n, int* w, int* h) {
    *w = *h = 0;
    if (n >= 24 && !memcmp(d, "\x89PNG\r\n\x1A\n", 8)) { *w = (int)be(d + 16, 4); *h = (int)be(d + 20, 4); return "png"; }
    if (n >= 10 && !memcmp(d, "GIF8", 4)) { *w = d[6] | d[7] << 8; *h = d[8] | d[9] << 8; return "gif"; }
    if (n >= 26 && !memcmp(d, "BM", 2)) { *w = d[18] | d[19] << 8 | d[20] << 16; *h = abs((int)(d[22] | d[23] << 8 | d[24] << 16 | (uint32_t)d[25] << 24)); return "bmp"; }
    if (n >= 4 && d[0] == 0xFF && d[1] == 0xD8) {
        for (size_t i = 2; i + 9 < n && d[i] == 0xFF; ) {
            int m = d[i + 1];
            if (m == 0xFF) { i++; continue; }
            if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) { *h = (int)be(d + i + 5, 2); *w = (int)be(d + i + 7, 2); break; }
            i += 2 + be(d + i + 2, 2);
        }
        return "jpg";
    }
    return NULL;
}

int doc_load(doc_t** out, const char* path, char* err, size_t cap) {
    size_t n;
    *out = NULL;
    uint8_t* d = file_read(path, &n, err, cap);
    if (!d) return -1;
    int rc = -1;
    if (n >= 4 && !memcmp(d, "PK\3\4", 4)) rc = docx_load(out, d, n, err, cap);
    else if (n >= 4 && !memcmp(d, "\xD0\xCF\x11\xE0", 4)) snprintf(err, cap, "This is an old .doc file, or one with a password. Save it as .docx, without a password, first.");
    else if (n >= 5 && !memcmp(d, "{\\rtf", 5)) snprintf(err, cap, "This is a .rtf file. Save it as .docx first.");
    else if (n >= 5 && !memcmp(d, "%PDF-", 5)) snprintf(err, cap, "This is a PDF: it can be read, but not edited.");
    else if (memchr(d, 0, n < 4096 ? n : 4096) && !(n >= 2 && ((d[0] == 0xFF && d[1] == 0xFE) || (d[0] == 0xFE && d[1] == 0xFF)))) snprintf(err, cap, "This is not a text.");
    else {
        size_t len;
        char* t = as_utf8(d, n, &len);
        doc_t* o = *out = doc_new();
        int m = doc_clean(t, (int)len);
        if (m && t[m - 1] == '\n') m--;
        /* (a text's lines are close together) */
        o->st[PS_NORMAL].after = 0;
        o->st[PS_NORMAL].line = 20;
        doc_type(o, (pos_t){ 0, 0 }, t, m, doc_look(o, (pos_t){ 0, 0 }));
        doc_forget(o);
        free(t);
        rc = 0;
    }
    free(d);
    if (*out) doc_saved(*out);
    return rc;
}

int doc_save(doc_t* d, const char* path, char* err, size_t cap) {
    out_t o = { 0 };
    *err = 0;
    if (!doc_keeps_looks(path)) {
        o.s = doc_text(d, (pos_t){ 0, 0 }, doc_last(d), &o.n);
        if (o.n) put_s(&o, "\n");
    } else if (docx_text(d, &o)) { free(o.s); snprintf(err, cap, "%s", strerror(ENOMEM)); return -1; }
    int bad = file_write(path, o.s, o.n, err, cap);
    free(o.s);
    if (bad) return -1;
    doc_saved(d);
    return 0;
}
