/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A crontab: "minute hour day month weekday command", lists and ranges and
 * steps, names of months and days, @daily and its like, NAME=value. */
#include "cron.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static const char* const MONTHS[] = { "jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec" };
static const char* const DAYS[] = { "sun", "mon", "tue", "wed", "thu", "fri", "sat" };

static int number(const char** s, int lo, const char* const* names, int nnames) {
    if (isdigit((unsigned char)**s)) {
        long v = 0;
        while (isdigit((unsigned char)**s) && v < 1000) v = v * 10 + *(*s)++ - '0';
        return (int)v;
    }
    for (int i = 0; i < nnames; i++)
        if (!strncasecmp(*s, names[i], 3) && !isalpha((unsigned char)(*s)[3])) { *s += 3; return i + lo; }
    return -1;
}

/* one field, lo..hi: the bits of what it says; 0: wrong */
static uint64_t field(const char* s, int lo, int hi, const char* const* names, int nnames) {
    uint64_t bits = 0;
    for (;;) {
        int a, b, step = 1;
        if (*s == '*') { a = lo; b = hi; s++; }
        else {
            a = b = number(&s, lo, names, nnames);
            if (a < 0) return 0;
            if (*s == '-') { s++; b = number(&s, lo, names, nnames); }
            else if (*s == '/') b = hi;                          /* (5/10: from 5 on) */
        }
        if (*s == '/') {
            s++;
            step = number(&s, 0, NULL, 0);
            if (step <= 0) return 0;
        }
        if (a < lo || b > hi || a > b) return 0;
        for (int i = a; i <= b; i += step) bits |= 1ull << i;
        if (!*s) return bits;
        if (*s++ != ',') return 0;
    }
}

static char* word(char** p) {
    char* s = *p;
    while (*s == ' ' || *s == '\t') s++;
    char* w = s;
    while (*s && *s != ' ' && *s != '\t') s++;
    if (*s) *s++ = 0;
    *p = s;
    return w;
}

/* NAME = value, quotes around either gone: 1 and "NAME=value" */
static int setting(const char* l, char** out) {
    char name[128], q = 0;
    size_t n = 0;
    if (*l == '"' || *l == '\'') q = *l++;
    while (*l && (q ? *l != q : *l != '=' && !isspace((unsigned char)*l)) && n < sizeof(name) - 1) name[n++] = *l++;
    name[n] = 0;
    if (q && *l == q) l++;
    while (isspace((unsigned char)*l)) l++;
    if (!n || *l++ != '=' || (!q && !(isalpha((unsigned char)name[0]) || name[0] == '_'))) return 0;
    while (isspace((unsigned char)*l)) l++;
    size_t len = strlen(l);
    while (len && isspace((unsigned char)l[len - 1])) len--;
    if (len >= 2 && (*l == '"' || *l == '\'') && l[len - 1] == *l) { l++; len -= 2; }
    if (!(*out = malloc(n + len + 2))) return 0;
    sprintf(*out, "%s=%.*s", name, (int)len, l);
    return 1;
}

static int shorthand(const char* w, entry_t* e) {
    static const struct { const char* name; const char* f[5]; } S[] = {
        { "@yearly", { "0", "0", "1", "1", "*" } }, { "@annually", { "0", "0", "1", "1", "*" } }, { "@monthly", { "0", "0", "1", "*", "*" } },
        { "@weekly", { "0", "0", "*", "*", "0" } }, { "@daily", { "0", "0", "*", "*", "*" } }, { "@midnight", { "0", "0", "*", "*", "*" } },
        { "@hourly", { "0", "*", "*", "*", "*" } },
    };
    if (!strcasecmp(w, "@reboot")) { e->reboot = 1; return 1; }
    for (unsigned i = 0; i < sizeof(S) / sizeof(S[0]); i++) {
        if (strcasecmp(w, S[i].name)) continue;
        e->min = field(S[i].f[0], 0, 59, NULL, 0);
        e->hour = (uint32_t)field(S[i].f[1], 0, 23, NULL, 0);
        e->dom = (uint32_t)field(S[i].f[2], 1, 31, NULL, 0);
        e->month = (uint32_t)field(S[i].f[3], 1, 12, NULL, 0);
        e->dow = (uint8_t)field(S[i].f[4], 0, 6, NULL, 0);
        e->any_dom = *S[i].f[2] == '*';
        e->any_dow = *S[i].f[4] == '*';
        return 1;
    }
    return 0;
}

/* the command up to the first %, and the lines after it (\% is a %) */
static int command(const char* s, entry_t* e) {
    while (*s == ' ' || *s == '\t') s++;
    size_t n = strlen(s);
    if (!n || !(e->cmd = malloc(n + 1))) return 0;
    char* o = e->cmd;
    for (; *s; s++) {
        if (*s == '\\' && s[1] == '%') { *o++ = '%'; s++; }
        else if (*s == '%') {
            *o++ = e->input ? '\n' : 0;
            if (!e->input) e->input = o;
        } else *o++ = *s;
    }
    *o = 0;
    return 1;
}

int tab_parse(tab_t* t, const char* text, int with_user, char* err, size_t cap) {
    memset(t, 0, sizeof(*t));
    char* copy = strdup(text);
    if (!copy) { snprintf(err, cap, "out of memory"); return -1; }
    const char* wrong = NULL;
    int line = 0;
    for (char *l = copy, *next; l && !wrong; l = next) {
        next = strchr(l, '\n');
        if (next) *next++ = 0;
        line++;
        size_t n = strlen(l);
        if (n && l[n - 1] == '\r') l[n - 1] = 0;
        while (isspace((unsigned char)*l)) l++;
        if (!*l || *l == '#') continue;
        char* set;
        if (!isdigit((unsigned char)*l) && *l != '*' && *l != '@' && setting(l, &set)) {
            char** v = realloc(t->env, (size_t)(t->nenv + 1) * sizeof(*v));
            if (!v) { free(set); wrong = "out of memory"; break; }
            t->env = v;
            t->env[t->nenv++] = set;
            continue;
        }
        entry_t* g = realloc(t->e, (size_t)(t->n + 1) * sizeof(*g));
        if (!g) { wrong = "out of memory"; break; }
        t->e = g;
        entry_t* e = &t->e[t->n];
        memset(e, 0, sizeof(*e));
        e->env = t->nenv;
        if (*l == '@') { if (!shorthand(word(&l), e)) wrong = "no such @word"; }
        else {
            char *m = word(&l), *h = word(&l), *d = word(&l), *mo = word(&l), *w = word(&l);
            e->any_dom = *d == '*';
            e->any_dow = *w == '*';
            if (!(e->min = field(m, 0, 59, NULL, 0))) wrong = "bad minute";
            else if (!(e->hour = (uint32_t)field(h, 0, 23, NULL, 0))) wrong = "bad hour";
            else if (!(e->dom = (uint32_t)field(d, 1, 31, NULL, 0))) wrong = "bad day of the month";
            else if (!(e->month = (uint32_t)field(mo, 1, 12, MONTHS, 12))) wrong = "bad month";
            else {
                uint64_t v = field(w, 0, 7, DAYS, 7);
                if (!v) wrong = "bad day of the week";
                e->dow = (uint8_t)((v | v >> 7) & 0x7F);         /* (7 is Sunday too) */
            }
        }
        if (!wrong && with_user) {
            const char* u = word(&l);
            if (!*u || strlen(u) >= sizeof(e->user)) wrong = "no user";
            else strcpy(e->user, u);
        }
        if (!wrong && !command(l, e)) wrong = "no command";
        if (!wrong) t->n++;
    }
    free(copy);
    if (!wrong) return 0;
    snprintf(err, cap, "line %d: %s", line, wrong);
    tab_free(t);
    return -1;
}

void tab_free(tab_t* t) {
    for (int i = 0; i < t->n; i++) free(t->e[i].cmd);
    for (int i = 0; i < t->nenv; i++) free(t->env[i]);
    free(t->e);
    free(t->env);
    memset(t, 0, sizeof(*t));
}

int tab_due(const entry_t* e, const struct tm* tm) {
    if (e->reboot || !(e->min >> tm->tm_min & 1) || !(e->hour >> tm->tm_hour & 1) || !(e->month >> (tm->tm_mon + 1) & 1)) return 0;
    int d = e->dom >> tm->tm_mday & 1, w = e->dow >> tm->tm_wday & 1;
    return e->any_dom || e->any_dow ? d && w : d || w;           /* (both given: either will do) */
}
