/* SPDX-License-Identifier: GPL-3.0-or-later */
/* gencat: message catalogues for catgets(), from their sources. What is
 * written, catopen() reads (ports/mlibc/extra/xsi.c has the format). */
#include "tools.h"
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAGIC 0xff88ff89u
typedef struct { uint32_t set, msg, n; char* text; } msg_t;
static msg_t* g_m;
static size_t g_n, g_cap;

static size_t place(uint32_t set, uint32_t msg) {               /* the first that is not before it */
    size_t a = 0, b = g_n;
    while (a < b) {
        size_t k = (a + b) / 2;
        if (g_m[k].set < set || (g_m[k].set == set && g_m[k].msg < msg)) a = k + 1; else b = k;
    }
    return a;
}
static void put(uint32_t set, uint32_t msg, const char* t, size_t n) {      /* n with its 0; t NULL: away */
    size_t i = place(set, msg);
    int is = i < g_n && g_m[i].set == set && g_m[i].msg == msg;
    if (is) free(g_m[i].text);
    if (!t) {
        if (is) memmove(g_m + i, g_m + i + 1, (--g_n - i) * sizeof(msg_t));
        return;
    }
    if (!is) {
        if (g_n == g_cap) {
            g_cap = g_cap ? g_cap * 2 : 256;
            if (!(g_m = realloc(g_m, g_cap * sizeof(msg_t)))) { perror("gencat"); exit(1); }
        }
        memmove(g_m + i + 1, g_m + i, (g_n++ - i) * sizeof(msg_t));
    }
    char* c = malloc(n);
    if (!c) { perror("gencat"); exit(1); }
    memcpy(c, t, n);
    g_m[i] = (msg_t){ set, msg, (uint32_t)n, c };
}
static void drop_set(uint32_t set) {
    size_t k = 0;
    for (size_t i = 0; i < g_n; i++) if (g_m[i].set == set) free(g_m[i].text); else g_m[k++] = g_m[i];
    g_n = k;
}

static uint32_t be(const unsigned char* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* a catalogue there already: what it has is kept */
static int old(const char* path) {
    FILE* f = !strcmp(path, "-") ? NULL : fopen(path, "r");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    if (!n) { fclose(f); return 0; }
    unsigned char* b = malloc((size_t)n);
    int ok = b && fread(b, 1, (size_t)n, f) == (size_t)n && n >= 20 && be(b) == MAGIC;
    fclose(f);
    if (ok) {
        uint64_t msgs = 20ull + be(b + 12), text = 20ull + be(b + 16);
        for (uint32_t s = 0; ok && s < be(b + 4); s++) {
            const unsigned char* e = b + 20 + 12ull * s;
            if (e + 12 > b + n) { ok = 0; break; }
            for (uint32_t m = 0; m < be(e + 4); m++) {
                uint64_t at = msgs + 12ull * ((uint64_t)be(e + 8) + m);
                if (at + 12 > (uint64_t)n) { ok = 0; break; }
                uint64_t t = text + be(b + at + 8);
                if (t + be(b + at + 4) > (uint64_t)n) { ok = 0; break; }
                put(be(e), be(b + at), (const char*)b + t, be(b + at + 4));
            }
        }
    }
    free(b);
    if (!ok) fprintf(stderr, "gencat: %s: it is no message catalogue\n", path);
    return ok ? 0 : -1;
}

/* the escapes, in place: the length */
static size_t unescape(char* t) {
    char* o = t;
    for (const char* p = t; *p; p++) {
        if (*p != '\\') { *o++ = *p; continue; }
        p++;
        if (!*p) break;
        static const char from[] = "ntvbrf", to[] = "\n\t\v\b\r\f";
        const char* k = strchr(from, *p);
        if (k) { *o++ = to[k - from]; continue; }
        if (*p >= '0' && *p <= '7') {
            int v = 0, d = 0;
            for (; d < 3 && *p >= '0' && *p <= '7'; d++, p++) v = v * 8 + *p - '0';
            p--;
            *o++ = (char)v;
            continue;
        }
        *o++ = *p;
    }
    *o = 0;
    return (size_t)(o - t);
}

static int source(FILE* f, const char* name) {
    char *l = NULL, *whole = NULL;
    size_t cap = 0;
    ssize_t n;
    uint32_t set = 1, last_set = 0, last = 0;
    int quote = 0, line = 0, bad = 0;
    while ((n = getline(&l, &cap, f)) > 0) {
        line++;
        size_t have = 0;
        free(whole);
        whole = NULL;
        for (;;) {                                              /* (a \ at the end: the next line goes on) */
            if (n && l[n - 1] == '\n') l[--n] = 0;
            char* w = realloc(whole, have + (size_t)n + 1);
            if (!w) { perror("gencat"); exit(1); }
            whole = w;
            memcpy(whole + have, l, (size_t)n + 1);
            have += (size_t)n;
            size_t s = 0;
            while (s < have && whole[have - 1 - s] == '\\') s++;
            if (s % 2 == 0) break;
            whole[--have] = 0;
            if ((n = getline(&l, &cap, f)) <= 0) break;
            line++;
        }
        char* p = whole;
        if (*p == '$') {
            if (p[1] == ' ' || p[1] == '\t' || !p[1]) continue; /* (a remark) */
            char* arg = p + strcspn(p, " \t");
            if (*arg) *arg++ = 0;
            arg += strspn(arg, " \t");
            char* e;
            unsigned long v = strtoul(arg, &e, 10);
            if (!strcmp(p, "$set") || !strcmp(p, "$delset")) {
                if (e == arg || v < 1 || v > INT_MAX) { fprintf(stderr, "gencat: %s:%d: a set is a number from 1\n", name, line); bad = 1; continue; }
                if (p[1] == 'd') { drop_set((uint32_t)v); continue; }
                if (v <= last_set) { fprintf(stderr, "gencat: %s:%d: sets come in order, and %lu is not after %u\n", name, line, v, last_set); bad = 1; }
                set = last_set = (uint32_t)v;
                last = 0;
            } else if (!strcmp(p, "$quote")) quote = (unsigned char)*arg;
            else { fprintf(stderr, "gencat: %s:%d: %s is not known\n", name, line, p); bad = 1; }
            continue;
        }
        p += strspn(p, " \t");
        if (!*p) continue;
        char* e;
        unsigned long v = strtoul(p, &e, 10);
        if (e == p || v < 1 || v > INT_MAX || (*e && *e != ' ' && *e != '\t')) {
            fprintf(stderr, "gencat: %s:%d: a line starts with a message's number\n", name, line);
            bad = 1;
            continue;
        }
        if (v <= last) { fprintf(stderr, "gencat: %s:%d: messages come in order, and %lu is not after %u\n", name, line, v, last); bad = 1; }
        last = (uint32_t)v;
        if (!*e) { put(set, last, NULL, 0); continue; }         /* (a number alone: the message goes) */
        char* t = e + 1;
        if (quote && (unsigned char)*t == quote) {
            char* q = ++t;
            while (*q && (unsigned char)*q != quote) q += *q == '\\' && q[1] ? 2 : 1;
            if (!*q) { fprintf(stderr, "gencat: %s:%d: the quote is not closed\n", name, line); bad = 1; }
            *q = 0;
        }
        size_t len = unescape(t);
        put(set, last, t, len + 1);
    }
    free(l);
    free(whole);
    return bad ? -1 : 0;
}

static void w32(FILE* f, uint32_t v) { for (int i = 24; i >= 0; i -= 8) putc((int)(v >> i & 255), f); }

int gencat_main(int argc, char** argv) {
    if (argc > 1 && !strcmp(argv[1], "--")) { argc--; argv++; }
    if (argc < 3) {
        fputs("usage: gencat CATALOGUE SOURCE...\n", stderr);
        return 1;
    }
    if (old(argv[1]) < 0) return 1;
    int bad = 0;
    for (int i = 2; i < argc; i++) {
        FILE* f = strcmp(argv[i], "-") ? fopen(argv[i], "r") : stdin;
        if (!f) { fprintf(stderr, "gencat: %s: %s\n", argv[i], strerror(errno)); return 1; }
        if (source(f, argv[i]) < 0) bad = 1;
        if (f != stdin) fclose(f);
    }
    if (bad) return 1;
    FILE* o = strcmp(argv[1], "-") ? fopen(argv[1], "w") : stdout;
    if (!o) { fprintf(stderr, "gencat: %s: %s\n", argv[1], strerror(errno)); return 1; }
    uint32_t sets = 0, text = 0;
    for (size_t i = 0; i < g_n; i++) {
        if (!i || g_m[i].set != g_m[i - 1].set) sets++;
        text += g_m[i].n;
    }
    w32(o, MAGIC);
    w32(o, sets);
    w32(o, sets * 12 + (uint32_t)g_n * 12 + text);
    w32(o, sets * 12);
    w32(o, sets * 12 + (uint32_t)g_n * 12);
    for (size_t i = 0, k; i < g_n; i = k) {
        for (k = i; k < g_n && g_m[k].set == g_m[i].set; k++) { }
        w32(o, g_m[i].set);
        w32(o, (uint32_t)(k - i));
        w32(o, (uint32_t)i);
    }
    uint32_t at = 0;
    for (size_t i = 0; i < g_n; i++) { w32(o, g_m[i].msg); w32(o, g_m[i].n); w32(o, at); at += g_m[i].n; }
    for (size_t i = 0; i < g_n; i++) fwrite(g_m[i].text, 1, g_m[i].n, o);
    if (ferror(o) || (o == stdout ? fflush(o) : fclose(o))) { fprintf(stderr, "gencat: %s: %s\n", argv[1], strerror(errno)); return 1; }
    return 0;
}
