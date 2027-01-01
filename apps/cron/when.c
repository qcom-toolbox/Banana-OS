/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The times `at` takes: a time, then a day, then "+ 3 hours" (POSIX's grammar). */
#include "cron.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char* const MONTHS[] = { "january", "february", "march", "april", "may", "june", "july", "august", "september", "october", "november", "december" };
static const char* const DAYS[] = { "sunday", "monday", "tuesday", "wednesday", "thursday", "friday", "saturday" };

typedef struct { const char* p; char w[24]; int num, digits; } lex_t;      /* the word now: letters, a number, or one sign; "" at the end */

static void next(lex_t* x) {
    while (isspace((unsigned char)*x->p)) x->p++;
    size_t n = 0;
    x->digits = 0;
    x->num = -1;
    if (isdigit((unsigned char)*x->p)) {
        x->num = 0;
        while (isdigit((unsigned char)*x->p)) {
            if (x->num < 100000000) x->num = x->num * 10 + *x->p - '0';
            x->digits++;
            if (n < sizeof(x->w) - 1) x->w[n++] = *x->p;
            x->p++;
        }
    } else if (isalpha((unsigned char)*x->p)) {
        while (isalpha((unsigned char)*x->p)) { if (n < sizeof(x->w) - 1) x->w[n++] = (char)tolower((unsigned char)*x->p); x->p++; }
    } else if (*x->p) x->w[n++] = *x->p++;
    x->w[n] = 0;
}
static int is(const lex_t* x, const char* w) { return !strcmp(x->w, w); }
static int took(lex_t* x, const char* w) { if (!is(x, w)) return 0; next(x); return 1; }

/* "jan" or more of "january" */
static int among(const lex_t* x, const char* const* names, int n) {
    size_t len = strlen(x->w);
    if (len < 3) return -1;
    for (int i = 0; i < n; i++) if (!strncmp(x->w, names[i], len)) return i;
    return -1;
}

int when_parse(const char* words, time_t now, time_t* out, char* err, size_t cap) {
    lex_t x = { .p = words };
    next(&x);
    struct tm tm;
    int is_now = 0, utc = 0, dated = 0;
    localtime_r(&now, &tm);
    struct tm today = tm;
    if (took(&x, "now")) is_now = 1;
    else {
        int h = 0, m = 0;
        if (took(&x, "noon")) h = 12;
        else if (took(&x, "midnight")) h = 0;
        else if (x.num >= 0) {
            if (x.digits <= 2) {
                h = x.num;
                next(&x);
                if (is(&x, ":") || is(&x, "h") || is(&x, "'")) {
                    next(&x);
                    if (x.num < 0 || x.digits != 2) goto bad;
                    m = x.num;
                    next(&x);
                }
            } else if (x.digits <= 4) { h = x.num / 100; m = x.num % 100; next(&x); }
            else goto bad;
            int pm = is(&x, "pm");
            if (pm || is(&x, "am")) {
                if (h < 1 || h > 12) goto bad;
                h = h % 12 + (pm ? 12 : 0);
                next(&x);
            }
            if (took(&x, "utc") || took(&x, "gmt")) utc = 1;
        } else goto bad;
        if (h > 23 || m > 59) goto bad;
        if (utc) { gmtime_r(&now, &tm); today = tm; }
        tm.tm_hour = h;
        tm.tm_min = m;
        tm.tm_sec = 0;
    }
    int i;
    if (took(&x, "today")) dated = 1;
    else if (took(&x, "tomorrow")) { tm.tm_mday++; dated = 1; }
    else if ((i = among(&x, MONTHS, 12)) >= 0) {
        next(&x);
        if (x.num < 1 || x.num > 31) goto bad;
        tm.tm_mon = i;
        tm.tm_mday = x.num;
        next(&x);
        if (took(&x, ",") || (x.num >= 1970 && x.digits == 4)) {
            if (x.num < 1970 || x.num > 9999) goto bad;
            tm.tm_year = x.num - 1900;
            next(&x);
        } else if (i < today.tm_mon || (i == today.tm_mon && tm.tm_mday < today.tm_mday)) tm.tm_year++;
        int want = tm.tm_mday;
        struct tm t2 = tm;
        t2.tm_hour = 12;
        t2.tm_isdst = -1;
        mktime(&t2);
        if (t2.tm_mday != want) goto bad;                        /* (february 30) */
        dated = 1;
    } else if ((i = among(&x, DAYS, 7)) >= 0) {
        next(&x);
        tm.tm_mday += (i - tm.tm_wday + 7) % 7;
        dated = 2;                                               /* (that day today, but earlier: in a week) */
    }
    int plus = 0, minutes = 0, days = 0, months = 0, years = 0;
    if (took(&x, "+")) plus = x.num >= 0 ? x.num : -1;
    else if (is(&x, "next")) plus = 1;
    else if (x.w[0]) goto bad;
    if (plus < 0) goto bad;
    if (plus || x.w[0]) {
        next(&x);
        size_t n = strlen(x.w);
        if (n > 1 && x.w[n - 1] == 's') x.w[n - 1] = 0;
        if (plus > 5000000) goto bad;
        if (is(&x, "minute") || is(&x, "min")) minutes = plus;
        else if (is(&x, "hour")) minutes = plus * 60;
        else if (is(&x, "day")) days = plus;
        else if (is(&x, "week")) days = plus * 7;
        else if (is(&x, "month")) months = plus;
        else if (is(&x, "year")) years = plus;
        else goto bad;
        next(&x);
        if (x.w[0]) goto bad;
    }
    tm.tm_isdst = -1;
    struct tm base = tm;
    time_t t = utc ? timegm(&tm) : mktime(&tm);
    if (!is_now && t <= now && !plus) {
        if (!dated) base.tm_mday++;                           /* (that time has passed today: tomorrow) */
        else if (dated == 2) base.tm_mday += 7;
    }
    base.tm_mday += days;
    base.tm_mon += months;
    base.tm_year += years;
    t = utc ? timegm(&base) : mktime(&base);
    if (t == (time_t)-1) goto bad;
    t += (time_t)minutes * 60;
    if (!is_now && t <= now) { snprintf(err, cap, "that time has passed"); return -1; }
    *out = t;
    return 0;
bad:
    snprintf(err, cap, "I do not understand that time: %s", words);
    return -1;
}

int when_stamp(const char* s, time_t now, time_t* out) {
    size_t n = strspn(s, "0123456789");
    int sec = 0, v[6], k = 0;
    if (s[n] == '.') {
        if (strlen(s + n + 1) != 2 || !isdigit((unsigned char)s[n + 1]) || !isdigit((unsigned char)s[n + 2])) return -1;
        sec = atoi(s + n + 1);
    } else if (s[n]) return -1;
    if (n != 8 && n != 10 && n != 12) return -1;
    for (size_t i = 0; i < n; i += 2) v[k++] = (s[i] - '0') * 10 + s[i + 1] - '0';
    struct tm tm;
    localtime_r(&now, &tm);
    int *p = v;
    if (n == 12) { tm.tm_year = v[0] * 100 + v[1] - 1900; p = v + 2; }
    else if (n == 10) { tm.tm_year = v[0] < 69 ? v[0] + 100 : v[0]; p = v + 1; }
    tm.tm_mon = p[0] - 1;
    tm.tm_mday = p[1];
    tm.tm_hour = p[2];
    tm.tm_min = p[3];
    tm.tm_sec = sec;
    tm.tm_isdst = -1;
    if (p[0] < 1 || p[0] > 12 || p[1] < 1 || p[1] > 31 || p[2] > 23 || p[3] > 59 || sec > 60) return -1;
    *out = mktime(&tm);
    return *out == (time_t)-1 ? -1 : 0;
}
