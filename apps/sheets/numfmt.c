/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Numbers, dates and times as text, by the formats other spreadsheet programs
 * have ("#,##0.00", "yyyy-mm-dd", "[Red]-0.0%"), and what a person types as
 * a number. */
#include "formula.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ── names of days and months ── */

static const char* const NAMES[4][4] = {
    { "Sunday\0Monday\0Tuesday\0Wednesday\0Thursday\0Friday\0Saturday\0", "Sun\0Mon\0Tue\0Wed\0Thu\0Fri\0Sat\0",
      "January\0February\0March\0April\0May\0June\0July\0August\0September\0October\0November\0December\0", "Jan\0Feb\0Mar\0Apr\0May\0Jun\0Jul\0Aug\0Sep\0Oct\0Nov\0Dec\0" },
    { "dimanche\0lundi\0mardi\0mercredi\0jeudi\0vendredi\0samedi\0", "dim\0lun\0mar\0mer\0jeu\0ven\0sam\0",
      "janvier\0février\0mars\0avril\0mai\0juin\0juillet\0août\0septembre\0octobre\0novembre\0décembre\0", "janv\0févr\0mars\0avr\0mai\0juin\0juil\0août\0sept\0oct\0nov\0déc\0" },
    { "Sonntag\0Montag\0Dienstag\0Mittwoch\0Donnerstag\0Freitag\0Samstag\0", "So\0Mo\0Di\0Mi\0Do\0Fr\0Sa\0",
      "Januar\0Februar\0März\0April\0Mai\0Juni\0Juli\0August\0September\0Oktober\0November\0Dezember\0", "Jan\0Feb\0Mär\0Apr\0Mai\0Jun\0Jul\0Aug\0Sep\0Okt\0Nov\0Dez\0" },
    { "domenica\0lunedì\0martedì\0mercoledì\0giovedì\0venerdì\0sabato\0", "dom\0lun\0mar\0mer\0gio\0ven\0sab\0",
      "gennaio\0febbraio\0marzo\0aprile\0maggio\0giugno\0luglio\0agosto\0settembre\0ottobre\0novembre\0dicembre\0", "gen\0feb\0mar\0apr\0mag\0giu\0lug\0ago\0set\0ott\0nov\0dic\0" },
};
static int g_lang;
void num_language(const char* l) { g_lang = !strcmp(l, "fr") ? 1 : !strcmp(l, "de") ? 2 : !strcmp(l, "it") ? 3 : 0; }
static const char* name_in(int lang, int list, int i) {
    const char* p = NAMES[lang][list];
    while (i-- > 0) p += strlen(p) + 1;
    return p;
}
const char* num_name_at(int list, int i) { return name_in(g_lang, list & 3, i); }
int num_name(const char* s, int* list, int* i) {
    for (int k = 0; k < 4; k++) for (int j = 0; j < (k < 2 ? 7 : 12); j++)
        if (!text_cmp(num_name_at(k, j), s)) { *list = k; *i = j; return 1; }
    return 0;
}

/* ── dates ── */

static long days_of(int y, int m, int d) {                           /* since 1970-01-01 */
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400), doy = (unsigned)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1), doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long)doe - 719468;
}
double date_serial(int y, int m, int d) {
    long n = days_of(y, m, d) + 25569;
    return (double)(n < 61 ? n - 1 : n);                             /* (their 1900 had a 29 February) */
}
void date_parts(double s, int* y, int* m, int* d, int* hh, int* mm, int* ss, int* wday) {
    double day = floor(s), t = floor((s - day) * 86400 + 0.5);
    if (t >= 86400) { t -= 86400; day++; }
    *hh = (int)(t / 3600);
    *mm = (int)(t / 60) % 60;
    *ss = (int)fmod(t, 60);
    *wday = (int)fmod(day + 6, 7);
    if (day == 60) { *y = 1900; *m = 2; *d = 29; return; }
    long z = (long)(day < 60 ? day + 1 : day) - 25569 + 719468;
    long era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097), yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)(yoe + (unsigned)era * 400) + (*m <= 2);
}

/* ── as text ── */

typedef struct { char* s; size_t n, cap; } buf_t;
static void ch(buf_t* b, char c) { if (b->n + 1 < b->cap) { b->s[b->n++] = c; b->s[b->n] = 0; } }
static void st(buf_t* b, const char* s) { while (*s) ch(b, *s++); }

static void plain(double v, char decimal, int digits, char* out, size_t cap) {
    char t[48];
    if (v == 0) v = 0;                                               /* (no -0) */
    if (fabs(v) < 1e15 && v == floor(v)) snprintf(t, sizeof(t), "%.0f", v); else snprintf(t, sizeof(t), "%.*g", digits, v);
    buf_t b = { out, 0, cap };
    if (cap) *out = 0;
    for (char* p = t; *p; p++) ch(&b, *p == '.' ? decimal : *p == 'e' ? 'E' : *p);
}
void num_general(double v, char decimal, char* out, size_t cap) { plain(v, decimal, 15, out, cap); }

/* one of the format's parts: up to the ; */
static size_t section(const char* f) {
    size_t i = 0;
    for (; f[i] && f[i] != ';'; i++) {
        if (f[i] == '"') { do i++; while (f[i] && f[i] != '"'); if (!f[i]) break; }
        else if (f[i] == '\\' && f[i + 1]) i++;
        else if (f[i] == '[') { while (f[i] && f[i] != ']') i++; if (!f[i]) break; }
    }
    return i;
}
/* the next piece of a format: what is written as it is goes out; 0 at its end */
static int literal(const char** f, const char* end, buf_t* o) {
    const char* p = *f;
    if (p >= end) return 0;
    if (*p == '"') { for (p++; p < end && *p != '"'; p++) if (o) ch(o, *p); *f = p + (p < end); return 1; }
    if (*p == '\\' && p + 1 < end) { if (o) ch(o, p[1]); *f = p + 2; return 1; }
    if (*p == '_' && p + 1 < end) { if (o) ch(o, ' '); *f = p + 2; return 1; }
    if (*p == '*' && p + 1 < end) { *f = p + 2; return 1; }
    if (*p == '[') {
        const char* q = p;
        while (q < end && *q != ']') q++;
        if (p[1] == '$' && o) for (const char* k = p + 2; k < q && *k != '-'; k++) ch(o, *k);     /* [$€-407] */
        *f = q + (q < end);
        return 1;
    }
    return 0;
}
static uint32_t color_of(const char* f, const char* end) {
    static const struct { const char* n; uint32_t c; } C[] = { { "[red]", 0xD02020 }, { "[blue]", 0x2040D0 }, { "[green]", 0x108030 }, { "[black]", 0x000000 },
                                                              { "[white]", 0xFFFFFF }, { "[yellow]", 0xC0A000 }, { "[magenta]", 0xC020C0 }, { "[cyan]", 0x10A0A0 } };
    for (; f < end; f++) if (*f == '[') for (int i = 0; i < 8; i++) if (!strncasecmp(f, C[i].n, strlen(C[i].n))) return C[i].c;
    return NO_COLOR;
}
static int elapsed(const char* p) { return *p == '[' && strchr("hHmMsS", p[1]) && p[1] && (p[2] == ']' || (p[2] == p[1] && p[3] == ']')); }
static int is_date(const char* f, const char* end) {
    while (f < end) {
        if (elapsed(f)) return 1;
        if (literal(&f, end, NULL)) continue;
        if (!strncasecmp(f, "general", 7)) { f += 7; continue; }
        if (strchr("yYdDhHsSmM", *f)) return 1;
        if ((*f == 'E' || *f == 'e') && f + 1 < end) f++;
        f++;
    }
    return 0;
}
int fmt_is_date(const char* fmt) { return is_date(fmt, fmt + section(fmt)); }

static void two(buf_t* o, int v, int n) { char t[16]; snprintf(t, sizeof(t), "%0*d", n, v); st(o, t); }
static void dated(const char* f, const char* end, double v, char decimal, buf_t* o) {
    int y, m, d, h, mi, s, w, half = 0, after_h = 0;
    for (const char* p = f; p + 1 < end; p++) {
        if (*p == '"') { do p++; while (p < end && *p != '"'); continue; }
        if (!strncasecmp(p, "am/pm", 5) || !strncasecmp(p, "a/p", 3)) half = 1;
    }
    int parts = 0;                                                   /* of a second: "ss.00" */
    for (const char* p = f; p + 2 < end; p++) if ((*p == 's' || *p == 'S') && p[1] == '.' && p[2] == '0') { for (p += 2; p < end && *p == '0'; p++) parts++; break; }
    double sub = 0;
    if (parts) {
        double k = pow(10, parts), t = floor(v * 86400 * k + 0.5), whole = floor(t / k);
        sub = t - whole * k;
        v = whole / 86400;
    }
    date_parts(v, &y, &m, &d, &h, &mi, &s, &w);
    while (f < end) {
        if (elapsed(f)) {
            char k = (char)tolower((unsigned char)f[1]), t[32];
            double all = floor(v * 86400 + 0.5);
            snprintf(t, sizeof(t), "%0*.0f", f[2] == ']' ? 1 : 2, k == 'h' ? floor(all / 3600) : k == 'm' ? floor(all / 60) : all);
            st(o, t);
            after_h = k == 'h';
            while (*f != ']') f++;
            f++;
            continue;
        }
        if (literal(&f, end, o)) continue;
        if (!strncasecmp(f, "am/pm", 5)) { st(o, h < 12 ? "AM" : "PM"); f += 5; continue; }
        if (!strncasecmp(f, "a/p", 3)) { st(o, h < 12 ? "A" : "P"); f += 3; continue; }
        char c = (char)tolower((unsigned char)*f);
        int n = 1;
        while (f + n < end && tolower((unsigned char)f[n]) == c) n++;
        if (c == 'y') { if (n <= 2) two(o, y % 100, 2); else two(o, y, 4); }
        else if (c == 'd') { if (n <= 2) two(o, d, n); else st(o, num_name_at(n == 3, w)); }
        else if (c == 'h') { two(o, half ? (h % 12 ? h % 12 : 12) : h, n > 1 ? 2 : 1); after_h = 1; }
        else if (c == 's') {
            two(o, s, n > 1 ? 2 : 1);
            if (parts && f + n < end && f[n] == '.') { char t[24]; snprintf(t, sizeof(t), "%c%0*.0f", decimal, parts, sub); st(o, t); n += 1 + parts; }
            after_h = 0;
        } else if (c == 'm') {
            const char* q = f + n;                                   /* minutes: after hours, or before seconds */
            while (q < end && !isalpha((unsigned char)*q) && *q != '[') q++;
            if (n <= 2 && (after_h || (q < end && (*q == 's' || *q == 'S')))) { two(o, mi, n); after_h = 0; }
            else if (n <= 2) two(o, m, n);
            else if (n == 5) { char t[8] = ""; const char* k = num_name_at(2, m - 1); memcpy(t, k, (k[0] & 0x80) ? 2 : 1); st(o, t); }
            else st(o, num_name_at(n == 3 ? 3 : 2, m - 1));
        } else { ch(o, *f); n = 1; }
        f += n;
    }
}

static void fraction(double v, int most, long* p, long* q) {         /* the nearest one with a divisor up to most */
    double best = 2;
    *p = 0;
    *q = 1;
    for (long d = 1; d <= most; d++) {
        long n = (long)floor(v * (double)d + 0.5);
        double e = fabs(v - (double)n / (double)d);
        if (e < best - 1e-12) { best = e; *p = n; *q = d; }
    }
}

static void numeric(const char* f, const char* end, double v, char decimal, buf_t* o) {
    char thousands = decimal == ',' ? ' ' : ',';
    /* what the format asks for */
    int whole = 0, dec = 0, dec_min = 0, comma = 0, scale = 0, percent = 0, expo = 0, expo_min = 0, slash = 0, seen = 0, last = 0;
    const char* first = NULL;
    for (const char* p = f; p < end; ) {
        if (literal(&p, end, NULL)) continue;
        if (*p == '0' || *p == '#' || *p == '?') {
            if (!first) first = p;
            if (expo) expo_min += *p == '0';
            else if (seen) { dec++; if (*p == '0') dec_min = dec; }
            else whole += *p == '0';
            last = 1;
            scale = 0;
        } else if (*p == '.') { if (!first) first = p; seen = 1; last = 0; }
        else if (*p == ',' && first) { scale++; if (last && !seen && p + 1 < end && (p[1] == '0' || p[1] == '#' || p[1] == '?')) comma = 1; }
        else if (*p == '%') { percent++; last = 0; }
        else if ((*p == 'E' || *p == 'e') && p + 1 < end && (p[1] == '+' || p[1] == '-')) { expo = p[1] == '+' ? 1 : 2; p++; }
        else if (*p == '/' && first) slash = 1;
        else last = 0;
        p++;
    }
    for (int i = 0; i < percent; i++) v *= 100;
    for (int i = 0; i < scale; i++) v /= 1000;
    char t[400], ex[16] = "";
    if (slash) {                                                     /* "# ?/?", "# ??/??" */
        int big = 0;
        for (const char* p = strchr(f, '/') + 1; p < end && (*p == '?' || *p == '#' || *p == '0'); p++) big++;
        long p, q;
        double w = floor(v);
        fraction(v - w, big >= 3 ? 999 : big == 2 ? 99 : 9, &p, &q);
        if (p == q) { w++; p = 0; }
        if (w || !p) { snprintf(t, sizeof(t), "%.0f", w); st(o, t); }
        if (p) { snprintf(t, sizeof(t), "%s%ld/%ld", w ? " " : "", p, q); st(o, t); }
        return;
    }
    if (dec > 30) dec = 30;
    if (expo) {
        int e = v ? (int)floor(log10(v)) : 0;
        double k = v / pow(10, e);
        snprintf(t, sizeof(t), "%.*f", dec, k);
        if (strtod(t, NULL) >= 10) { e++; snprintf(t, sizeof(t), "%.*f", dec, k / 10); }
        snprintf(ex, sizeof(ex), "E%s%0*d", e < 0 ? "-" : expo == 1 ? "+" : "", expo_min ? expo_min : 1, abs(e));
    } else {
        /* (1.005 is a little under it: the 15 digits a person sees are what is rounded) */
        double k = pow(10, dec), r = v * k;
        if (r < 1e15) { snprintf(t, sizeof(t), "%.15g", r); r = floor(strtod(t, NULL) + 0.5); snprintf(t, sizeof(t), "%.*f", dec, r / k); }
        else snprintf(t, sizeof(t), "%.*f", dec, v);
    }
    char* point = strchr(t, '.');
    char* frac = point ? point + 1 : t + strlen(t);
    if (point) *point = 0;
    int nf = (int)strlen(frac), ni;
    while (nf > dec_min && frac[nf - 1] == '0') nf--;                /* (# after the point: only if there is something) */
    char* ip = t;
    if (!whole && !strcmp(t, "0")) ip = t + 1;
    ni = (int)strlen(ip);
    /* the pieces, with the number at the place of its first digit */
    int done = 0;
    for (const char* p = f; p < end; ) {
        if (literal(&p, end, o)) continue;
        if (p == first) {
            done = 1;
            int pad = whole > ni ? whole - ni : 0, all = pad + ni;
            for (int i = 0; i < all; i++) {
                ch(o, i < pad ? '0' : ip[i - pad]);
                if (comma && (all - 1 - i) % 3 == 0 && i + 1 < all) ch(o, thousands);
            }
            if (nf || (seen && dec_min)) { ch(o, decimal); for (int i = 0; i < nf; i++) ch(o, frac[i]); }
            st(o, ex);
            int in_e = 0;
            while (p < end && (strchr("0#?.,", *p) || (expo && (*p == 'E' || *p == 'e')) || (in_e && strchr("+-", *p)))) { in_e = *p == 'E' || *p == 'e'; p++; }
            continue;
        }
        if (!strncasecmp(p, "general", 7)) { char g[48]; plain(v, decimal, 10, g, sizeof(g)); st(o, g); p += 7; continue; }
        if (*p == '@') { char g[48]; plain(v, decimal, 10, g, sizeof(g)); st(o, g); p++; continue; }
        if (done && *p == ',') { p++; continue; }
        ch(o, *p++);
    }
}

void num_format(const char* fmt, double v, char decimal, char* out, size_t cap, uint32_t* color) {
    if (color) *color = NO_COLOR;
    if (cap) *out = 0;
    if (!fmt || !*fmt || !strcasecmp(fmt, "general") || !strcmp(fmt, "@")) { plain(v, decimal, 10, out, cap); return; }
    const char* sec[4];
    size_t len[4];
    int n = 0;
    for (const char* p = fmt; n < 4; ) {
        sec[n] = p;
        len[n] = section(p);
        p += len[n++];
        if (*p != ';') break;
        p++;
    }
    int k = 0, minus = v < 0;
    /* [>=100] and the like: the first that holds */
    int cond = 0;
    for (int i = 0; i < n && i < 3; i++) for (const char* p = sec[i]; p < sec[i] + len[i]; p++) if (*p == '[' && strchr("<>=", p[1])) {
        double lim = strtod(p + 1 + strspn(p + 1, "<>="), NULL);
        int yes = !strncmp(p + 1, "<=", 2) ? v <= lim : !strncmp(p + 1, ">=", 2) ? v >= lim : !strncmp(p + 1, "<>", 2) ? v != lim : p[1] == '<' ? v < lim : p[1] == '>' ? v > lim : v == lim;
        if (!cond) { cond = 1; k = n - 1; }
        if (yes) { k = i; cond = 2; }
        break;
    }
    if (!cond) {
        if (v < 0 && n >= 2) { k = 1; minus = 0; }
        else if (v == 0 && n >= 3) k = 2;
    }
    const char *f = sec[k], *end = f + len[k];
    if (color) *color = color_of(f, end);
    buf_t o = { out, 0, cap };
    if (is_date(f, end)) {
        if (v < 0 || v > 2958466) { st(&o, "########"); return; }
        dated(f, end, v, decimal, &o);
        return;
    }
    char body[480];
    buf_t b = { body, 0, sizeof(body) };
    *body = 0;
    numeric(f, end, fabs(v), decimal, &b);
    if (minus) { int any = 0; for (char* p = body; *p; p++) any |= *p >= '1' && *p <= '9'; if (any) ch(&o, '-'); }     /* (-0.001 as 0.00 is 0.00) */
    st(&o, body);
}

void str_format(const char* fmt, const char* v, char* out, size_t cap) {
    buf_t o = { out, 0, cap };
    if (cap) *out = 0;
    const char* f = fmt ? fmt : "";
    for (int i = 0; i < 3; i++) { size_t n = section(f); if (f[n] != ';') { if (strchr(fmt ? fmt : "", '@') && i == 0) break; f = NULL; break; } f += n + 1; }
    if (!f || !strchr(f, '@')) { st(&o, v); return; }
    const char* end = f + section(f);
    while (f < end) {
        if (literal(&f, end, &o)) continue;
        if (*f == '@') { st(&o, v); f++; continue; }
        ch(&o, *f++);
    }
}

/* ── typed ── */

static const char* digits(const char* p, int most, int* v) {         /* NULL: none */
    int n = 0;
    *v = 0;
    while (isdigit((unsigned char)*p) && n < most) { *v = *v * 10 + (*p++ - '0'); n++; }
    return n && !isdigit((unsigned char)*p) ? p : NULL;
}
static int real_date(int y, int m, int d) {
    static const int D[] = { 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    return y >= 1900 && y <= 9999 && m >= 1 && m <= 12 && d >= 1 && d <= D[m - 1] && !(m == 2 && d == 29 && (y % 4 || (y % 100 == 0 && y % 400)));
}
static const char* typed_time(const char* p, double* v, char* fmt) {
    int h, m, s = 0;
    const char* q = digits(p, 4, &h);
    if (!q || *q != ':') return NULL;
    q = digits(q + 1, 2, &m);
    if (!q || m > 59) return NULL;
    int sec = *q == ':';
    if (sec) { q = digits(q + 1, 2, &s); if (!q || s > 59) return NULL; }
    while (*q == ' ') q++;
    int pm = !strncasecmp(q, "pm", 2), am = !strncasecmp(q, "am", 2);
    if (am || pm) { if (h < 1 || h > 12) return NULL; h = h % 12 + (pm ? 12 : 0); q += 2; }
    *v = (h * 3600.0 + m * 60 + s) / 86400;
    strcpy(fmt, h >= 24 ? "[h]:mm" : am || pm ? "h:mm" : "hh:mm");
    if (sec) strcat(fmt, ":ss");
    if (am || pm) strcat(fmt, " AM/PM");
    return q;
}
static const char* typed_date(const char* p, double* v, char* fmt) {
    int a, b, c;
    const char* q = digits(p, 4, &a);
    if (!q || !strchr("-./", *q) || !*q) return NULL;
    char sep = *q;
    const char* r = digits(q + 1, 2, &b);
    if (!r || *r != sep) return NULL;
    const char* e = digits(r + 1, 4, &c);
    if (!e) return NULL;
    if (q - p == 4) {                                                /* 2026-01-31 */
        if (!real_date(a, b, c)) return NULL;
        *v = date_serial(a, b, c);
        strcpy(fmt, sep == '/' ? "yyyy/mm/dd" : "yyyy-mm-dd");
        return e;
    }
    if (q - p > 2) return NULL;                                      /* 31.01.2026, 31/1/26; 1/31/2026 if it cannot be otherwise */
    if (e - r - 1 <= 2) c += c < 30 ? 2000 : 1900;
    int month_first = sep == '/' && b > 12 && a <= 12;
    if (month_first) { int t = a; a = b; b = t; }
    if (!real_date(c, b, a)) return NULL;
    *v = date_serial(c, b, a);
    strcpy(fmt, month_first ? "mm/dd/yyyy" : sep == '.' ? "dd.mm.yyyy" : sep == '/' ? "dd/mm/yyyy" : "dd-mm-yyyy");
    return e;
}

int num_parse(const char* s, char decimal, double* v, char* fmt, size_t cap) {
    char f[64] = "", t[80];
    double d, h;
    if (cap) *fmt = 0;
    while (*s == ' ') s++;
    size_t len = strlen(s);
    while (len && s[len - 1] == ' ') len--;
    if (!len || len >= sizeof(t)) return 0;
    memcpy(t, s, len);
    t[len] = 0;
    /* dates and times */
    const char* p = typed_date(t, &d, f);
    if (p) {
        if (*p == ' ' || *p == 'T') {
            char g[24];
            p++;
            while (*p == ' ') p++;
            p = typed_time(p, &h, g);
            if (!p || *p || h >= 1) return 0;
            strcat(f, " ");
            strcat(f, g);
            d += h;
        } else if (*p) return 0;
        *v = d;
        if (cap) snprintf(fmt, cap, "%s", f);
        return 1;
    }
    p = typed_time(t, &d, f);
    if (p && !*p) { *v = d; if (cap) snprintf(fmt, cap, "%s", f); return 1; }
    /* money, percent, a number */
    static const char* const MONEY[] = { "$", "€", "£", "¥", "CHF", "Fr.", "EUR", "USD" };
    const char *front = "", *back = "";
    int minus = 0, brackets = 0, percent = 0, grouped = 0, expo = 0;
    p = t;
    char* end = t + len;
    if (*p == '(' && end[-1] == ')') { brackets = 1; p++; *--end = 0; }
    if (*p == '-' || *p == '+') minus = *p++ == '-';
    for (int i = 0; i < 8; i++) if (!strncmp(p, MONEY[i], strlen(MONEY[i]))) { front = MONEY[i]; p += strlen(front); while (*p == ' ') p++; break; }
    if (*front && *p == '-' && !minus) { minus = 1; p++; }
    for (int i = 0; i < 8 && !*front; i++) {
        size_t n = strlen(MONEY[i]);
        if ((size_t)(end - p) > n && !strcmp(end - n, MONEY[i])) { back = MONEY[i]; end -= n; while (end > p && end[-1] == ' ') end--; *end = 0; break; }
    }
    if (end > p && end[-1] == '%') { percent = 1; *--end = 0; while (end > p && end[-1] == ' ') *--end = 0; }
    char o[80];
    int n = 0, any = 0, point = 0, dec = 0, run = 0;
    for (; *p; p++) {
        if (isdigit((unsigned char)*p)) { o[n++] = *p; any = 1; if (point) dec++; else run++; continue; }
        if (*p == decimal && !point) { if (grouped && run != 3) return 0; point = 1; o[n++] = '.'; continue; }
        /* 1,234  1 234  1'234  (and U+00A0, U+202F, U+2019): three digits after each */
        int sep = 0;
        if (*p == ' ' || *p == '\'' || (*p == ',' && decimal != ',') || (*p == '.' && decimal == ',')) sep = 1;
        else if (!strncmp(p, "\xC2\xA0", 2)) sep = 2;
        else if (!strncmp(p, "\xE2\x80\xAF", 3) || !strncmp(p, "\xE2\x80\x99", 3)) sep = 3;
        if (sep && any && !point && (grouped ? run == 3 : run <= 3)) { grouped = 1; run = 0; p += sep - 1; continue; }
        if ((*p == 'e' || *p == 'E') && any && !*front && !*back && !percent) {
            const char* q = p + 1;
            if (*q == '+' || *q == '-') q++;
            if (!isdigit((unsigned char)*q)) return 0;
            o[n++] = 'e';
            for (q = p + 1; *q; q++) { if (!isdigit((unsigned char)*q) && q != p + 1) return 0; o[n++] = *q; }
            expo = 1;
            break;
        }
        return 0;
    }
    if (!any || (grouped && !point && run != 3)) return 0;
    o[n] = 0;
    d = strtod(o, NULL);
    if (!isfinite(d)) return 0;
    if (percent) d /= 100;
    *v = minus || brackets ? -d : d;
    if (*front || *back) snprintf(f, sizeof(f), "%s%s%s%s", *front ? (front[1] && (front[0] & 0x80) == 0 ? "\"" : "") : "", front, *front ? (front[1] && (front[0] & 0x80) == 0 ? " \"" : "") : "", dec ? "#,##0.00" : "#,##0");
    if (*back) { strcat(f, " "); if (!(back[0] & 0x80)) strcat(f, "\""); strcat(f, back); if (!(back[0] & 0x80)) strcat(f, "\""); }
    else if (percent) { strcpy(f, "0"); if (dec) { strcat(f, "."); for (int i = 0; i < dec && i < 8; i++) strcat(f, "0"); } strcat(f, "%"); }
    else if (expo) strcpy(f, "0.00E+00");
    else if (grouped) strcpy(f, dec ? "#,##0.00" : "#,##0");
    if (cap) snprintf(fmt, cap, "%s", f);
    return 1;
}
