/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Sheets' functions. Names and arguments as in other spreadsheet programs;
 * some are also known by their French, German and Italian names (fn_find). */
#include "formula.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#define F(name) static void name(run_t* x, const node_t* n, val_t* out)
#define FAIL(e) do { *out = v_err(e); return; } while (0)

/* argument i as a number; `other` if it is not there */
static int num_at(run_t* x, const node_t* n, int i, double other, double* d) {
    *d = other;
    if (i >= n->n || n->a[i]->kind == N_MISSING) return 0;
    val_t v = ev1(x, n->a[i]);
    int e = to_num(x, &v, d);
    val_free(&v);
    return e;
}
#define NUM(i, other, d) do { int e_ = num_at(x, n, i, other, &d); if (e_) FAIL(e_); } while (0)
/* ... as a text (to be freed) */
static int str_at(run_t* x, const node_t* n, int i, char** s) {
    val_t v = ev1(x, n->a[i]);
    int e = v.type == V_ERR ? v.err : 0;
    *s = e ? NULL : to_str(x, &v);
    val_free(&v);
    return e;
}
#define STR(i, s) do { int e_ = str_at(x, n, i, &s); if (e_) FAIL(e_); } while (0)

/* ── sums ── */

typedef struct { double sum, sq, prod, min, max, lost; long n; double* v; size_t cap; int keep; } acc_t;
static void acc(void* ctx, double d) {
    acc_t* a = (acc_t*)ctx;
    double t = a->sum + d;                                           /* (Neumaier: what a sum of many loses) */
    a->lost += fabs(a->sum) >= fabs(d) ? (a->sum - t) + d : (d - t) + a->sum;
    a->sum = t;
    a->sq += d * d;
    a->prod *= d;
    if (!a->n || d < a->min) a->min = d;
    if (!a->n || d > a->max) a->max = d;
    if (a->keep) {
        if ((size_t)a->n == a->cap) {
            a->cap = a->cap ? a->cap * 2 : 64;
            a->v = (double*)realloc(a->v, a->cap * sizeof(double));
            if (!a->v) { fputs("sheets: out of memory\n", stderr); exit(1); }
        }
        a->v[a->n] = d;
    }
    a->n++;
}
static int gather(run_t* x, const node_t* n, int from, acc_t* a, int keep) {
    memset(a, 0, sizeof(*a));
    a->prod = 1;
    a->keep = keep;
    int e = each_num(x, n, from, acc, a);
    a->sum += a->lost;
    if (e) { free(a->v); a->v = NULL; }
    return e;
}
static int by_num(const void* a, const void* b) { double p = *(const double*)a, q = *(const double*)b; return p < q ? -1 : p > q; }

F(f_sum)     { acc_t a; int e = gather(x, n, 0, &a, 0); *out = e ? v_err(e) : v_num(a.sum); }
F(f_average) { acc_t a; int e = gather(x, n, 0, &a, 0); *out = e ? v_err(e) : a.n ? v_num(a.sum / (double)a.n) : v_err(E_DIV0); }
F(f_min)     { acc_t a; int e = gather(x, n, 0, &a, 0); *out = e ? v_err(e) : v_num(a.min); }
F(f_max)     { acc_t a; int e = gather(x, n, 0, &a, 0); *out = e ? v_err(e) : v_num(a.max); }
F(f_product) { acc_t a; int e = gather(x, n, 0, &a, 0); *out = e ? v_err(e) : v_num(a.n ? a.prod : 0); }
F(f_sumsq)   { acc_t a; int e = gather(x, n, 0, &a, 0); *out = e ? v_err(e) : v_num(a.sq); }
static void variance(run_t* x, const node_t* n, val_t* out, int all, int root) {
    acc_t a;
    int e = gather(x, n, 0, &a, 1);
    if (e) FAIL(e);
    if (a.n < (all ? 1 : 2)) { free(a.v); FAIL(E_DIV0); }
    double m = a.sum / (double)a.n, s = 0;
    for (long i = 0; i < a.n; i++) s += (a.v[i] - m) * (a.v[i] - m);
    free(a.v);
    s /= (double)(all ? a.n : a.n - 1);
    *out = v_num(root ? sqrt(s) : s);
}
F(f_var)    { variance(x, n, out, 0, 0); }
F(f_varp)   { variance(x, n, out, 1, 0); }
F(f_stdev)  { variance(x, n, out, 0, 1); }
F(f_stdevp) { variance(x, n, out, 1, 1); }
static double at_part(const double* v, long n, double p) {
    double k = p * (double)(n - 1);
    long i = (long)k;
    return i + 1 < n ? v[i] + (k - (double)i) * (v[i + 1] - v[i]) : v[n - 1];
}
F(f_median) {
    acc_t a;
    int e = gather(x, n, 0, &a, 1);
    if (e) FAIL(e);
    if (!a.n) FAIL(E_NUM);
    qsort(a.v, (size_t)a.n, sizeof(double), by_num);
    *out = v_num(at_part(a.v, a.n, 0.5));
    free(a.v);
}
F(f_mode) {
    acc_t a;
    int e = gather(x, n, 0, &a, 1);
    if (e) FAIL(e);
    qsort(a.v, (size_t)a.n, sizeof(double), by_num);
    long most = 1;
    double what = 0;
    for (long i = 0, j; i < a.n; i = j) {
        for (j = i; j < a.n && a.v[j] == a.v[i]; j++) ;
        if (j - i > most) { most = j - i; what = a.v[i]; }
    }
    free(a.v);
    *out = most > 1 ? v_num(what) : v_err(E_NA);
}
/* the numbers of argument 0 alone, sorted */
static int sorted(run_t* x, const node_t* n, acc_t* a) {
    node_t* one_ = (node_t*)need(sizeof(node_t) + sizeof(node_t*));
    one_->n = 1;
    one_->a[0] = n->a[0];
    int e = gather(x, one_, 0, a, 1);
    free(one_);
    if (!e && a->n) qsort(a->v, (size_t)a->n, sizeof(double), by_num);
    return e;
}
static void kth(run_t* x, const node_t* n, val_t* out, int how) {
    double k;
    NUM(1, 1, k);
    acc_t a;
    int e = sorted(x, n, &a);
    if (e) FAIL(e);
    double r = 0;
    e = a.n ? 0 : E_NUM;
    if (!e && how < 2) { long i = (long)k; if (i < 1 || i > a.n) e = E_NUM; else r = how ? a.v[a.n - i] : a.v[i - 1]; }
    if (!e && how >= 2) { double p = how == 3 ? floor(k) / 4 : k; if (p < 0 || p > 1) e = E_NUM; else r = at_part(a.v, a.n, p); }
    free(a.v);
    *out = e ? v_err(e) : v_num(r);
}
F(f_small)      { kth(x, n, out, 0); }
F(f_large)      { kth(x, n, out, 1); }
F(f_percentile) { kth(x, n, out, 2); }
F(f_quartile)   { kth(x, n, out, 3); }
F(f_rank) {
    double d, up;
    NUM(0, 0, d);
    NUM(2, 0, up);
    mat_t m;
    int e = mat_open(x, n->a[1], &m), found = 0;
    long before = 0;
    for (int r = 0; !e && r < m.used_rows; r++) for (int c = 0; c < m.used_cols; c++) {
        val_t v;
        mat_at(&m, r, c, &v);
        if (v.type != V_NUM) continue;
        if (v.num == d) found = 1;
        if (up ? v.num < d : v.num > d) before++;
    }
    mat_close(&m);
    *out = e ? v_err(e) : found ? v_num((double)before + 1) : v_err(E_NA);
}

static void counting(run_t* x, const node_t* n, val_t* out, int what) {         /* 0 numbers, 1 anything, 2 nothing */
    double k = 0;
    for (int i = 0; i < n->n; i++) {
        mat_t m;
        int e = mat_open(x, n->a[i], &m);
        if (e) { k += what == 1; mat_close(&m); continue; }
        double full = 0;
        for (int r = 0; r < m.used_rows && !x->stop; r++) for (int c = 0; c < m.used_cols; c++) {
            val_t v;
            mat_at(&m, r, c, &v);
            if (what == 0) k += v.type == V_NUM || (m.v.type != V_REF && m.v.type != V_ARR && v.type == V_BOOL);
            else full += what == 1 ? v.type != V_EMPTY : v.type != V_EMPTY && !(v.type == V_STR && !*v.str);
        }
        if (what == 1) k += full;
        if (what == 2) k += (double)m.rows * m.cols - full;
        mat_close(&m);
    }
    *out = v_num(k);
}
F(f_count)      { counting(x, n, out, 0); }
F(f_counta)     { counting(x, n, out, 1); }
F(f_countblank) { counting(x, n, out, 2); }

/* ── by a condition: ">5", "<>a", "b*" ── */

typedef struct { int op, isnum; double num; char* str; val_t v; } crit_t;
static int like(const char* p, const char* s) {                      /* * ? ~ */
    for (; *p; p++) {
        if (*p == '*') {
            while (*p == '*') p++;
            if (!*p) return 1;
            for (; ; s++) { if (like(p, s)) return 1; if (!*s) return 0; }
        }
        if (!*s) return 0;
        if (*p == '?') { s++; while ((*s & 0xC0) == 0x80) s++; continue; }
        if (*p == '~' && (p[1] == '*' || p[1] == '?' || p[1] == '~')) p++;
        if (tolower((unsigned char)*p) != tolower((unsigned char)*s)) return 0;
        s++;
    }
    return !*s;
}
static void crit_open(run_t* x, const node_t* a, crit_t* c) {
    memset(c, 0, sizeof(*c));
    c->v = ev1(x, a);
    c->op = O_EQ;
    if (c->v.type == V_STR) {
        const char* s = c->v.str;
        static const struct { const char* s; int op; } OP[] = { { "<>", O_NE }, { "<=", O_LE }, { ">=", O_GE }, { "=", O_EQ }, { "<", O_LT }, { ">", O_GT } };
        for (int i = 0; i < 6; i++) if (!strncmp(s, OP[i].s, strlen(OP[i].s))) { c->op = OP[i].op; s += strlen(OP[i].s); break; }
        char f[48];
        c->str = need_str(s, strlen(s));
        c->isnum = num_parse(s, x->b->decimal, &c->num, f, sizeof(f)) || num_parse(s, '.', &c->num, f, sizeof(f));
    } else if (c->v.type == V_NUM || c->v.type == V_EMPTY) { c->isnum = 1; c->num = c->v.num; }
}
static void crit_close(crit_t* c) { free(c->str); val_free(&c->v); }
static int crit_is(const crit_t* c, const val_t* v) {
    if (c->v.type == V_ERR) return v->type == V_ERR && v->err == c->v.err;
    if (c->v.type == V_BOOL) return v->type == V_BOOL && v->num == c->v.num;
    if (c->isnum) {
        if (v->type != V_NUM) return c->op == O_NE;
        double a = v->num, b = c->num;
        return c->op == O_EQ ? a == b : c->op == O_NE ? a != b : c->op == O_LT ? a < b : c->op == O_GT ? a > b : c->op == O_LE ? a <= b : a >= b;
    }
    if (c->str && !*c->str) return c->op == O_EQ ? v->type == V_EMPTY || (v->type == V_STR && !*v->str) : v->type != V_EMPTY;
    if (v->type != V_STR) return c->op == O_NE;
    if (c->op == O_EQ || c->op == O_NE) {
        int is = strpbrk(c->str, "*?~") ? like(c->str, v->str) : !text_cmp(c->str, v->str);
        return is == (c->op == O_EQ);
    }
    int k = text_cmp(v->str, c->str);
    return c->op == O_LT ? k < 0 : c->op == O_GT ? k > 0 : c->op == O_LE ? k <= 0 : k >= 0;
}
/* what: 0 count, 1 sum, 2 average, 3 min, 4 max. values: the argument with the
 * numbers (-1: the first range); first: the first pair of range and condition */
static void by_crit(run_t* x, const node_t* n, val_t* out, int what, int values, int first, int pairs) {
    mat_t r[32], v;
    crit_t c[32];
    int e = 0, m = 0;
    if (pairs < 1 || pairs > 32) FAIL(E_VALUE);
    for (; m < pairs && !e; m++) {
        e = mat_open(x, n->a[first + 2 * m], &r[m]);
        if (!e && r[m].v.type != V_REF && r[m].v.type != V_ARR) e = E_VALUE;
        crit_open(x, n->a[first + 2 * m + 1], &c[m]);
        if (!e && (r[m].rows != r[0].rows || r[m].cols != r[0].cols)) e = E_VALUE;
    }
    int has = what && values >= 0;
    if (has) {
        int e2 = mat_open(x, n->a[values], &v);
        if (!e) e = e2;
        if (!e && v.v.type == V_REF) {                               /* (as big as the first range, from its own corner) */
            v.rows = r[0].rows;
            v.cols = r[0].cols;
            if (v.v.ref.r0 + v.rows > ROWS_MAX || v.v.ref.c0 + v.cols > COLS_MAX) e = E_REF;
        }
    }
    acc_t a = { 0 };
    int ur = r[0].used_rows, uc = r[0].used_cols;
    double beyond = 0;                                               /* cells nobody has: they may fit ("<>a") */
    for (int i = 1; i < m; i++) { if (r[i].used_rows > ur) ur = r[i].used_rows; if (r[i].used_cols > uc) uc = r[i].used_cols; }
    for (int i = 0; !e && i < ur && !x->stop; i++) for (int j = 0; j < uc && !e; j++) {
        int yes = 1;
        for (int k = 0; k < m && yes; k++) { val_t t; mat_at(&r[k], i, j, &t); yes = crit_is(&c[k], &t); }
        if (!yes) continue;
        if (!what) { a.n++; continue; }
        val_t t;
        mat_at(has ? &v : &r[0], i, j, &t);
        if (t.type == V_ERR) e = t.err;
        if (t.type == V_NUM) acc(&a, t.num);
    }
    if (!what && !e) {
        val_t none = v_none();
        int yes = 1;
        for (int k = 0; k < m; k++) yes &= crit_is(&c[k], &none);
        if (yes) beyond = (double)r[0].rows * r[0].cols - (double)ur * uc;
    }
    for (int i = 0; i < m; i++) { mat_close(&r[i]); crit_close(&c[i]); }
    if (has) mat_close(&v);
    if (e) FAIL(e);
    double s = a.sum + a.lost;
    *out = what == 0 ? v_num((double)a.n + beyond) : what == 1 ? v_num(s) : what == 2 ? (a.n ? v_num(s / (double)a.n) : v_err(E_DIV0)) : v_num(what == 3 ? a.min : a.max);
}
F(f_countif)    { by_crit(x, n, out, 0, -1, 0, 1); }
F(f_countifs)   { if (n->n % 2) FAIL(E_VALUE); by_crit(x, n, out, 0, -1, 0, n->n / 2); }
F(f_sumif)      { by_crit(x, n, out, 1, n->n > 2 ? 2 : -1, 0, 1); }
F(f_averageif)  { by_crit(x, n, out, 2, n->n > 2 ? 2 : -1, 0, 1); }
F(f_sumifs)     { if (n->n % 2 == 0) FAIL(E_VALUE); by_crit(x, n, out, 1, 0, 1, n->n / 2); }
F(f_averageifs) { if (n->n % 2 == 0) FAIL(E_VALUE); by_crit(x, n, out, 2, 0, 1, n->n / 2); }
F(f_minifs)     { if (n->n % 2 == 0) FAIL(E_VALUE); by_crit(x, n, out, 3, 0, 1, n->n / 2); }
F(f_maxifs)     { if (n->n % 2 == 0) FAIL(E_VALUE); by_crit(x, n, out, 4, 0, 1, n->n / 2); }
F(f_sumproduct) {
    mat_t m[30] = { 0 };
    int k = 0, e = 0;
    if (n->n > 30) FAIL(E_VALUE);
    for (; k < n->n && !e; k++) {
        e = mat_open(x, n->a[k], &m[k]);
        if (!e && m[k].v.type != V_REF && m[k].v.type != V_ARR && n->n == 1) { double d; e = to_num(x, &m[k].v, &d); m[k].v = e ? m[k].v : v_num(d); }
        if (!e && (m[k].rows != m[0].rows || m[k].cols != m[0].cols)) {
            /* (whole columns cut to what is there beside others: as long as the shorter) */
            if (m[k].v.type == V_ARR || m[0].v.type == V_ARR) { if (m[k].rows < m[0].rows) m[0].rows = m[k].rows; if (m[k].cols != m[0].cols) e = E_VALUE; }
            else e = E_VALUE;
        }
    }
    acc_t a = { 0 };
    int ur = e ? 0 : m[0].used_rows, uc = e ? 0 : m[0].used_cols;
    for (int i = 1; i < k; i++) { if (m[i].used_rows < ur) ur = m[i].used_rows; if (m[i].used_cols < uc) uc = m[i].used_cols; }
    for (int i = 0; i < ur && !e && !x->stop; i++) for (int j = 0; j < uc && !e; j++) {
        double p = 1;
        for (int q = 0; q < k; q++) { val_t v; mat_at(&m[q], i, j, &v); if (v.type == V_ERR) e = v.err; p *= v.type == V_NUM || (v.type == V_BOOL && n->n == 1) ? v.num : 0; }
        acc(&a, p);
    }
    for (int i = 0; i < k; i++) mat_close(&m[i]);
    *out = e ? v_err(e) : v_num(a.sum + a.lost);
}

/* ── if ── */

F(f_if) {
    val_t v = ev1(x, n->a[0]);
    int b, e = to_bool(&v, &b);
    val_free(&v);
    if (e) FAIL(e);
    if (b) *out = n->a[1]->kind == N_MISSING ? v_num(0) : ev(x, n->a[1], 0);
    else *out = n->n < 3 ? v_bool(0) : n->a[2]->kind == N_MISSING ? v_num(0) : ev(x, n->a[2], 0);
}
F(f_ifs) {
    for (int i = 0; i + 1 < n->n; i += 2) {
        val_t v = ev1(x, n->a[i]);
        int b, e = to_bool(&v, &b);
        val_free(&v);
        if (e) FAIL(e);
        if (b) { *out = ev(x, n->a[i + 1], 0); return; }
    }
    FAIL(E_NA);
}
F(f_switch) {
    val_t v = ev1(x, n->a[0]);
    if (v.type == V_ERR) { *out = v; return; }
    int i = 1;
    for (; i + 1 < n->n; i += 2) {
        val_t w = ev1(x, n->a[i]);
        int same = w.type != V_ERR && !val_cmp(&v, &w);
        val_free(&w);
        if (same) { val_free(&v); *out = ev(x, n->a[i + 1], 0); return; }
    }
    val_free(&v);
    *out = i < n->n ? ev(x, n->a[i], 0) : v_err(E_NA);
}
static void iferr(run_t* x, const node_t* n, val_t* out, int na) {
    val_t v = ev1(x, n->a[0]);
    if (v.type == V_ERR && (!na || v.err == E_NA)) { *out = ev(x, n->a[1], 0); return; }
    *out = v;
}
F(f_iferror) { iferr(x, n, out, 0); }
F(f_ifna)    { iferr(x, n, out, 1); }
static void logic(run_t* x, const node_t* n, val_t* out, int op) {   /* 0 and, 1 or, 2 xor */
    int any = 0, r = op == 0, e = 0;
    for (int i = 0; i < n->n && !e; i++) {
        mat_t m;
        e = mat_open(x, n->a[i], &m);
        int range = m.v.type == V_REF || m.v.type == V_ARR;
        for (int p = 0; p < m.used_rows && !e && !x->stop; p++) for (int q = 0; q < m.used_cols && !e; q++) {
            val_t v;
            int b;
            mat_at(&m, p, q, &v);
            if (range && (v.type == V_EMPTY || v.type == V_STR)) continue;
            e = to_bool(&v, &b);
            any = 1;
            r = op == 0 ? r & b : op == 1 ? r | b : r ^ b;
        }
        mat_close(&m);
    }
    *out = e ? v_err(e) : any ? v_bool(r) : v_err(E_VALUE);
}
F(f_and) { logic(x, n, out, 0); }
F(f_or)  { logic(x, n, out, 1); }
F(f_xor) { logic(x, n, out, 2); }
F(f_not) { val_t v = ev1(x, n->a[0]); int b, e = to_bool(&v, &b); val_free(&v); *out = e ? v_err(e) : v_bool(!b); }
F(f_true) { (void)x; (void)n; *out = v_bool(1); }
F(f_false) { (void)x; (void)n; *out = v_bool(0); }
F(f_na) { (void)x; (void)n; *out = v_err(E_NA); }

static void is_what(run_t* x, const node_t* n, val_t* out, int what) {
    val_t v = ev1(x, n->a[0]);
    int t = v.type, r = what == 0 ? t == V_EMPTY : what == 1 ? t == V_NUM : what == 2 ? t == V_STR : what == 3 ? t == V_BOOL : what == 4 ? t == V_ERR :
                        what == 5 ? t == V_ERR && v.err == E_NA : what == 6 ? t == V_ERR && v.err != E_NA : t != V_STR;
    val_free(&v);
    *out = v_bool(r);
}
F(f_isblank)   { is_what(x, n, out, 0); }
F(f_isnumber)  { is_what(x, n, out, 1); }
F(f_istext)    { is_what(x, n, out, 2); }
F(f_islogical) { is_what(x, n, out, 3); }
F(f_iserror)   { is_what(x, n, out, 4); }
F(f_isna)      { is_what(x, n, out, 5); }
F(f_iserr)     { is_what(x, n, out, 6); }
F(f_isnontext) { is_what(x, n, out, 7); }
F(f_iseven) { double d; NUM(0, 0, d); *out = v_bool(fmod(floor(fabs(d)), 2) == 0); }
F(f_isodd)  { double d; NUM(0, 0, d); *out = v_bool(fmod(floor(fabs(d)), 2) == 1); }
F(f_n)      { val_t v = ev1(x, n->a[0]); if (v.type == V_ERR) { *out = v; return; } *out = v_num(v.type == V_STR ? 0 : v.num); val_free(&v); }
F(f_type)   { val_t v = ev1(x, n->a[0]); *out = v_num(v.type == V_STR ? 2 : v.type == V_BOOL ? 4 : v.type == V_ERR ? 16 : 1); val_free(&v); }

/* ── numbers ── */

#define ONE(name, expr) F(name) { double d; NUM(0, 0, d); *out = v_num(expr); }
ONE(f_abs, fabs(d))
ONE(f_int, floor(d))
ONE(f_sign, d > 0 ? 1 : d < 0 ? -1 : 0)
ONE(f_sqrt, sqrt(d))
ONE(f_exp, exp(d))
ONE(f_ln, d > 0 ? log(d) : NAN)
ONE(f_log10, d > 0 ? log10(d) : NAN)
ONE(f_sin, sin(d))
ONE(f_cos, cos(d))
ONE(f_tan, tan(d))
ONE(f_asin, asin(d))
ONE(f_acos, acos(d))
ONE(f_atan, atan(d))
ONE(f_sinh, sinh(d))
ONE(f_cosh, cosh(d))
ONE(f_tanh, tanh(d))
ONE(f_radians, d * M_PI / 180)
ONE(f_degrees, d * 180 / M_PI)
ONE(f_even, (d < 0 ? -1 : 1) * ceil(fabs(d) / 2) * 2)
ONE(f_odd, (d < 0 ? -1 : 1) * (ceil((fabs(d) + 1) / 2) * 2 - 1))
F(f_pi) { (void)x; (void)n; *out = v_num(M_PI); }
F(f_atan2) { double a, b; NUM(0, 0, a); NUM(1, 0, b); *out = a == 0 && b == 0 ? v_err(E_DIV0) : v_num(atan2(b, a)); }
F(f_power) { double a, b; NUM(0, 0, a); NUM(1, 0, b); *out = a == 0 && b < 0 ? v_err(E_DIV0) : v_num(pow(a, b)); }
F(f_mod) { double a, b; NUM(0, 0, a); NUM(1, 0, b); if (!b) FAIL(E_DIV0); *out = v_num(a - b * floor(a / b)); }
F(f_quotient) { double a, b; NUM(0, 0, a); NUM(1, 0, b); if (!b) FAIL(E_DIV0); *out = v_num(trunc(a / b)); }
F(f_log) { double a, b; NUM(0, 0, a); NUM(1, 10, b); if (a <= 0 || b <= 0) FAIL(E_NUM); if (b == 1) FAIL(E_DIV0); *out = v_num(b == 10 ? log10(a) : log(a) / log(b)); }
/* how: 0 the nearest, 1 away from 0, 2 towards 0. (2.675 is 2.67499999999999982: what is
 * meant is looked at with 15 digits) */
static double rounded(double d, double digits, int how) {
    if (digits > 300 || digits < -300) return digits > 0 ? d : 0;
    double k = pow(10, fabs(trunc(digits))), v = digits >= 0 ? fabs(d) * k : fabs(d) / k;
    if (!isfinite(v) || v > 1e15) return d;
    char t[40];
    snprintf(t, sizeof(t), "%.15g", v);
    v = strtod(t, NULL);
    v = how == 0 ? floor(v + 0.5) : how == 1 ? ceil(v) : floor(v);
    v = digits >= 0 ? v / k : v * k;
    return d < 0 ? -v : v;
}
F(f_round)     { double a, b; NUM(0, 0, a); NUM(1, 0, b); *out = v_num(rounded(a, b, 0)); }
F(f_roundup)   { double a, b; NUM(0, 0, a); NUM(1, 0, b); *out = v_num(rounded(a, b, 1)); }
F(f_rounddown) { double a, b; NUM(0, 0, a); NUM(1, 0, b); *out = v_num(rounded(a, b, 2)); }
static void multiple(run_t* x, const node_t* n, val_t* out, int how) {
    double a, b;
    NUM(0, 0, a);
    NUM(1, a < 0 ? -1 : 1, b);
    if (!b || !a) { *out = v_num(0); return; }
    if (how == 2 && (a < 0) != (b < 0)) FAIL(E_NUM);
    if (a > 0 && b < 0) FAIL(E_NUM);
    double k = rounded(a / b, 12, 0);
    k = how == 2 ? rounded(a / b, 0, 0) : how == 1 ? ceil(a < 0 && b > 0 ? k : k) : floor(k);
    *out = v_num(k * b);
}
F(f_ceiling) { multiple(x, n, out, 1); }
F(f_floor)   { multiple(x, n, out, 0); }
F(f_mround)  { multiple(x, n, out, 2); }
F(f_rand) { (void)n; *out = v_num(book_rand(x->b)); }
F(f_randbetween) { double a, b; NUM(0, 0, a); NUM(1, 0, b); a = ceil(a); b = floor(b); if (b < a) FAIL(E_NUM); *out = v_num(a + floor(book_rand(x->b) * (b - a + 1))); }
F(f_fact) { double d, r = 1; NUM(0, 0, d); if (d < 0 || d > 170) FAIL(E_NUM); for (int i = 2; i <= (int)d; i++) r *= i; *out = v_num(r); }
F(f_combin) { double a, b, r = 1; NUM(0, 0, a); NUM(1, 0, b); a = floor(a); b = floor(b); if (b < 0 || a < b) FAIL(E_NUM); if (b > a - b) b = a - b; for (int i = 1; i <= (int)b; i++) r = r * (a - b + i) / i; *out = v_num(floor(r + 0.5)); }
F(f_permut) { double a, b, r = 1; NUM(0, 0, a); NUM(1, 0, b); a = floor(a); b = floor(b); if (b < 0 || a < b) FAIL(E_NUM); for (int i = 0; i < (int)b; i++) r *= a - i; *out = v_num(r); }
static double gcd(double a, double b) { while (b) { double t = fmod(a, b); a = b; b = t; } return a; }
static void divisors(run_t* x, const node_t* n, val_t* out, int multiple_) {
    acc_t a;
    int e = gather(x, n, 0, &a, 1);
    if (e) FAIL(e);
    double r = multiple_ ? 1 : 0;
    for (long i = 0; i < a.n; i++) {
        double d = floor(a.v[i]);
        if (d < 0) { free(a.v); FAIL(E_NUM); }
        r = multiple_ ? (d ? r / gcd(r, d) * d : 0) : gcd(r, d);
        if (multiple_ && !d) break;
    }
    free(a.v);
    *out = v_num(r);
}
F(f_gcd) { divisors(x, n, out, 0); }
F(f_lcm) { divisors(x, n, out, 1); }

/* ── looking up ── */

/* where v is in a row or a column of m. how: 0 the same; 1 the last that is
 * not more (it goes up); -1 the last that is not less (it goes down) */
static int where(mat_t* m, int columns, int fixed, const val_t* v, int how) {
    int n = columns ? m->used_cols : m->used_rows;
    if (how == 0) {
        int wild = v->type == V_STR && strpbrk(v->str, "*?~");
        for (int i = 0; i < n && !m->x->stop; i++) {
            val_t t;
            mat_at(m, columns ? fixed : i, columns ? i : fixed, &t);
            if (t.type != v->type) continue;
            if (wild ? like(v->str, t.str) : !val_cmp(&t, v)) return i;
        }
        return -1;
    }
    int lo = 0, hi = n, best = -1;
    if (how == 1) {
        while (lo < hi && !m->x->stop) {
            int k = (lo + hi) / 2, j = k;
            val_t t;
            for (;;) {                                               /* (empty cells and others say nothing) */
                mat_at(m, columns ? fixed : j, columns ? j : fixed, &t);
                if (t.type == v->type || j + 1 >= hi) break;
                j++;
            }
            if (t.type != v->type) { hi = k; continue; }
            if (val_cmp(&t, v) <= 0) { best = j; lo = j + 1; } else hi = k;
        }
        return best;
    }
    for (int i = 0; i < n; i++) {
        val_t t;
        mat_at(m, columns ? fixed : i, columns ? i : fixed, &t);
        if (t.type != v->type) continue;
        if (val_cmp(&t, v) < 0) break;
        best = i;
    }
    return best;
}
static val_t taken(mat_t* m, int r, int c) {                         /* (its own: m is closed after) */
    val_t v;
    mat_at(m, r, c, &v);
    if (v.type == V_STR) v.str = need_str(v.str, strlen(v.str));
    return v;
}
static void lookup(run_t* x, const node_t* n, val_t* out, int columns) {
    double k, near;
    val_t v = ev1(x, n->a[0]);
    if (v.type == V_ERR) { *out = v; return; }
    if (v.type == V_EMPTY) v = v_num(0);
    int e = num_at(x, n, 2, 0, &k);
    if (!e) e = num_at(x, n, 3, 1, &near);
    mat_t m;
    int e2 = mat_open(x, n->a[1], &m);
    if (!e) e = e2;
    if (!e && k < 1) e = E_VALUE;
    if (!e && k > (columns ? m.rows : m.cols)) e = E_REF;
    if (!e) {
        int i = where(&m, columns, 0, &v, near != 0);
        *out = i < 0 ? v_err(E_NA) : columns ? taken(&m, (int)k - 1, i) : taken(&m, i, (int)k - 1);
    } else *out = v_err(e);
    mat_close(&m);
    val_free(&v);
}
F(f_vlookup) { lookup(x, n, out, 0); }
F(f_hlookup) { lookup(x, n, out, 1); }
F(f_match) {
    double how;
    val_t v = ev1(x, n->a[0]);
    if (v.type == V_ERR) { *out = v; return; }
    if (v.type == V_EMPTY) v = v_num(0);
    int e = num_at(x, n, 2, 1, &how);
    mat_t m;
    int e2 = mat_open(x, n->a[1], &m);
    if (!e) e = e2;
    if (!e && m.rows > 1 && m.cols > 1) e = E_NA;
    int i = e ? -1 : where(&m, m.rows == 1, 0, &v, how > 0 ? 1 : how < 0 ? -1 : 0);
    mat_close(&m);
    val_free(&v);
    *out = e ? v_err(e) : i < 0 ? v_err(E_NA) : v_num(i + 1);
}
F(f_xlookup) {
    double mode;
    val_t v = ev1(x, n->a[0]);
    if (v.type == V_ERR) { *out = v; return; }
    int e = num_at(x, n, 4, 0, &mode);
    mat_t m, r;
    int e2 = mat_open(x, n->a[1], &m), e3 = mat_open(x, n->a[2], &r);
    if (!e) e = e2 ? e2 : e3;
    int columns = m.rows == 1 && m.cols > 1, i = -1;
    if (!e && (columns ? m.cols != r.cols : m.rows != r.rows)) e = E_VALUE;
    if (!e) {
        i = where(&m, columns, 0, &v, 0);
        if (i < 0 && mode) {                                         /* the nearest one below, or above */
            val_t best = v_none();
            int len = columns ? m.used_cols : m.used_rows;
            for (int k = 0; k < len; k++) {
                val_t t;
                mat_at(&m, columns ? 0 : k, columns ? k : 0, &t);
                if (t.type != v.type) continue;
                int c = val_cmp(&t, &v);
                if (mode < 0 ? c < 0 && (i < 0 || val_cmp(&t, &best) > 0) : c > 0 && (i < 0 || val_cmp(&t, &best) < 0)) { i = k; best = t; }
            }
        }
    }
    if (e) *out = v_err(e);
    else if (i >= 0) *out = columns ? taken(&r, 0, i) : taken(&r, i, 0);
    else if (n->n > 3 && n->a[3]->kind != N_MISSING) *out = ev1(x, n->a[3]);
    else *out = v_err(E_NA);
    mat_close(&m);
    mat_close(&r);
    val_free(&v);
}
F(f_index) {
    double r, c;
    NUM(1, 0, r);
    NUM(2, 0, c);
    val_t v = ev(x, n->a[0], 1);
    if (v.type == V_ERR) { *out = v; return; }
    if (v.type == V_REF) {
        area_t a = v.ref;
        int rows = a.r1 - a.r0 + 1, cols = a.c1 - a.c0 + 1;
        if (n->n == 2 && rows == 1) { c = r; r = 1; }
        if (r < 0 || c < 0 || r > rows || c > cols) FAIL(E_REF);
        if (r >= 1) a.r0 = a.r1 = a.r0 + (int)r - 1;
        if (c >= 1) a.c0 = a.c1 = a.c0 + (int)c - 1;
        v.ref = a;
        *out = v;
        return;
    }
    mat_t m;
    memset(&m, 0, sizeof(m));
    m.x = x;
    m.v = v;
    m.rows = v.type == V_ARR ? v.arr->rows : 1;
    m.cols = v.type == V_ARR ? v.arr->cols : 1;
    if (n->n == 2 && m.rows == 1) { c = r; r = 1; }
    *out = r > m.rows || c > m.cols || r < 0 || c < 0 ? v_err(E_REF) : taken(&m, r < 1 ? 0 : (int)r - 1, c < 1 ? 0 : (int)c - 1);
    mat_close(&m);
}
F(f_choose) {
    double k;
    NUM(0, 0, k);
    if (k < 1 || k >= n->n) FAIL(E_VALUE);
    *out = ev(x, n->a[(int)k], 1);
}
F(f_offset) {
    double r, c, h, w;
    val_t v = ev(x, n->a[0], 1);
    if (v.type != V_REF) { val_free(&v); FAIL(E_VALUE); }
    area_t a = v.ref;
    NUM(1, 0, r);
    NUM(2, 0, c);
    NUM(3, a.r1 - a.r0 + 1, h);
    NUM(4, a.c1 - a.c0 + 1, w);
    if (h < 1 || w < 1) FAIL(E_REF);
    double r0 = a.r0 + trunc(r), c0 = a.c0 + trunc(c), r1 = r0 + trunc(h) - 1, c1 = c0 + trunc(w) - 1;
    if (r0 < 0 || c0 < 0 || r1 >= ROWS_MAX || c1 >= COLS_MAX) FAIL(E_REF);
    v.ref = (area_t){ a.sheet, (int)r0, (int)c0, (int)r1, (int)c1 };
    *out = v;
}
F(f_indirect) {
    char* s;
    STR(0, s);
    node_t* r = formula_parse(x->b, x->s, s, '.', NULL, 0, NULL);
    free(s);
    if (r && (r->kind == N_REF || r->kind == N_AREA)) *out = ev(x, r, 1);
    else *out = v_err(E_REF);
    formula_free(r);
}
static void place(run_t* x, const node_t* n, val_t* out, int what) { /* 0 ROW, 1 COLUMN, 2 ROWS, 3 COLUMNS */
    if (!n->n) { *out = v_num((what ? x->col : x->row) + 1); return; }
    mat_t m;
    int e = mat_open(x, n->a[0], &m);
    if (!e && what < 2 && m.v.type != V_REF) e = E_VALUE;
    *out = e ? v_err(e) : v_num(what == 0 ? m.v.ref.r0 + 1 : what == 1 ? m.v.ref.c0 + 1 : what == 2 ? m.rows : m.cols);
    mat_close(&m);
}
F(f_row)     { place(x, n, out, 0); }
F(f_column)  { place(x, n, out, 1); }
F(f_rows)    { place(x, n, out, 2); }
F(f_columns) { place(x, n, out, 3); }
F(f_address) { double r, c, a; NUM(0, 1, r); NUM(1, 1, c); NUM(2, 1, a); if (r < 1 || c < 1 || r > ROWS_MAX || c > COLS_MAX) FAIL(E_VALUE);
    char k[4], t[24]; col_name((int)c - 1, k); snprintf(t, sizeof(t), "%s%s%s%d", a == 1 || a == 3 ? "$" : "", k, a <= 2 ? "$" : "", (int)r); *out = v_str(t); }

/* ── texts (counted in letters, not bytes) ── */

static size_t letters(const char* s) { size_t n = 0; for (; *s; s++) n += (*s & 0xC0) != 0x80; return n; }
static const char* skip(const char* s, double n) { while (n >= 1 && *s) { s++; while ((*s & 0xC0) == 0x80) s++; n--; } return s; }
static int put_letter(char* o, uint32_t c) {
    if (c < 0x80) { o[0] = (char)c; return 1; }
    if (c < 0x800) { o[0] = (char)(0xC0 | c >> 6); o[1] = (char)(0x80 | (c & 63)); return 2; }
    if (c < 0x10000) { o[0] = (char)(0xE0 | c >> 12); o[1] = (char)(0x80 | (c >> 6 & 63)); o[2] = (char)(0x80 | (c & 63)); return 3; }
    o[0] = (char)(0xF0 | c >> 18); o[1] = (char)(0x80 | (c >> 12 & 63)); o[2] = (char)(0x80 | (c >> 6 & 63)); o[3] = (char)(0x80 | (c & 63));
    return 4;
}
static const char* get_letter(const char* s, uint32_t* c) {
    unsigned char b = (unsigned char)*s;
    if (b < 0xC0) { *c = b; return s + 1; }
    int n = b >= 0xF0 ? 4 : b >= 0xE0 ? 3 : 2;
    *c = b & (0xFFu >> (n + 1));
    for (int i = 1; i < n; i++) { if ((s[i] & 0xC0) != 0x80) return s + i; *c = *c << 6 | (s[i] & 0x3Fu); }
    return s + n;
}
F(f_len) { char* s; STR(0, s); *out = v_num((double)letters(s)); free(s); }
F(f_left) { char* s; double k; NUM(1, 1, k); if (k < 0) FAIL(E_VALUE); STR(0, s); *(char*)skip(s, k) = 0; *out = v_own(s); }
F(f_right) { char* s; double k; NUM(1, 1, k); if (k < 0) FAIL(E_VALUE); STR(0, s); double l = (double)letters(s); *out = v_str(skip(s, l > k ? l - floor(k) : 0)); free(s); }
F(f_mid) { char* s; double a, k; NUM(1, 1, a); NUM(2, 0, k); if (a < 1 || k < 0) FAIL(E_VALUE); STR(0, s); char* p = (char*)skip(s, floor(a) - 1); *(char*)skip(p, k) = 0; *out = v_str(p); free(s); }
static void cased(run_t* x, const node_t* n, val_t* out, int how) {  /* 0 lower, 1 upper, 2 proper */
    char* s;
    STR(0, s);
    char *r = (char*)need(strlen(s) * 2 + 4), *o = r;
    int start = 1;
    for (const char* p = s; *p; ) {
        uint32_t c;
        p = get_letter(p, &c);
        int alpha = iswalpha((wint_t)c) != 0;
        o += put_letter(o, (uint32_t)(how == 1 || (how == 2 && start) ? towupper((wint_t)c) : towlower((wint_t)c)));
        start = !alpha;
    }
    free(s);
    *out = v_own(r);
}
F(f_lower)  { cased(x, n, out, 0); }
F(f_upper)  { cased(x, n, out, 1); }
F(f_proper) { cased(x, n, out, 2); }
F(f_trim) {
    char* s;
    STR(0, s);
    char* o = s;
    for (const char* p = s; *p; p++) if (*p != ' ' || (o > s && o[-1] != ' ')) *o++ = *p;
    while (o > s && o[-1] == ' ') o--;
    *o = 0;
    *out = v_own(s);
}
F(f_clean) { char* s; STR(0, s); char* o = s; for (const char* p = s; *p; p++) if ((unsigned char)*p >= 32) *o++ = *p; *o = 0; *out = v_own(s); }
typedef struct { char* s; size_t n; } join_t;
static void join(join_t* j, const char* s) {
    size_t n = strlen(s);
    j->s = (char*)realloc(j->s, j->n + n + 1);
    if (!j->s) { fputs("sheets: out of memory\n", stderr); exit(1); }
    memcpy(j->s + j->n, s, n + 1);
    j->n += n;
}
static void concat(run_t* x, const node_t* n, val_t* out, int from, const char* sep, int skip_empty) {
    join_t j = { 0 };
    int e = 0, some = 0;
    join(&j, "");
    for (int i = from; i < n->n && !e; i++) {
        mat_t m;
        e = mat_open(x, n->a[i], &m);
        for (int r = 0; r < m.used_rows && !e && !x->stop; r++) for (int c = 0; c < m.used_cols && !e; c++) {
            val_t v;
            mat_at(&m, r, c, &v);
            if (v.type == V_ERR) { e = v.err; break; }
            char* s = to_str(x, &v);
            if (*s || !skip_empty) { if (some++ && sep) join(&j, sep); join(&j, s); }
            free(s);
        }
        mat_close(&m);
    }
    if (e) { free(j.s); FAIL(e); }
    *out = v_own(j.s);
}
F(f_concat) { concat(x, n, out, 0, NULL, 0); }
F(f_textjoin) { char* s; val_t v = ev1(x, n->a[1]); int b, e = to_bool(&v, &b); val_free(&v); if (e) FAIL(e); STR(0, s); concat(x, n, out, 2, s, b); free(s); }
F(f_rept) {
    char* s;
    double k;
    NUM(1, 0, k);
    STR(0, s);
    size_t l = strlen(s);
    if (k < 0 || k * (double)l > 32767) { free(s); FAIL(E_VALUE); }
    char* r = (char*)need((size_t)k * l + 1);
    for (size_t i = 0; i < (size_t)k; i++) memcpy(r + i * l, s, l);
    free(s);
    *out = v_own(r);
}
F(f_substitute) {
    double which;
    NUM(3, 0, which);
    char *s = NULL, *a = NULL, *b = NULL;
    int e = str_at(x, n, 0, &s);
    if (!e) e = str_at(x, n, 1, &a);
    if (!e) e = str_at(x, n, 2, &b);
    if (!e) {
        join_t j = { 0 };
        join(&j, "");
        int k = 0;
        char* p = s;
        for (char* q; *a && (q = strstr(p, a)); p = q + strlen(a)) {
            char was = *q;
            *q = 0;
            join(&j, p);
            *q = was;
            k++;
            join(&j, which == 0 || k == (int)which ? b : a);
        }
        join(&j, p);
        *out = v_own(j.s);
    } else *out = v_err(e);
    free(s); free(a); free(b);
}
F(f_replace) {
    double at, k;
    NUM(1, 1, at);
    NUM(2, 0, k);
    if (at < 1 || k < 0) FAIL(E_VALUE);
    char *s, *w;
    STR(0, s);
    int e = str_at(x, n, 3, &w);
    if (e) { free(s); FAIL(e); }
    char* p = (char*)skip(s, floor(at) - 1);
    char* rest = need_str(skip(p, k), strlen(skip(p, k)));
    *p = 0;
    join_t j = { 0 };
    join(&j, s); join(&j, w); join(&j, rest);
    free(s); free(w); free(rest);
    *out = v_own(j.s);
}
static void find(run_t* x, const node_t* n, val_t* out, int wild) {
    double from;
    NUM(2, 1, from);
    char *a, *s;
    STR(0, a);
    int e = str_at(x, n, 1, &s);
    if (e) { free(a); FAIL(e); }
    int at = -1, i = (int)from;
    char* pat = NULL;
    if (from < 1 || from > (double)letters(s) + 1) e = E_VALUE;
    if (wild) { pat = (char*)need(strlen(a) + 2); strcpy(pat, a); strcat(pat, "*"); }
    for (const char* p = e ? "" : skip(s, from - 1); !e && at < 0; p = skip(p, 1), i++) {
        if (wild ? like(pat, p) : !strncmp(p, a, strlen(a))) at = i;
        if (!*p) break;
    }
    free(pat); free(a); free(s);
    *out = at < 0 ? v_err(E_VALUE) : v_num(at);
}
F(f_find)   { find(x, n, out, 0); }
F(f_search) { find(x, n, out, 1); }
F(f_exact) { char *a, *b; STR(0, a); int e = str_at(x, n, 1, &b); if (e) { free(a); FAIL(e); } *out = v_bool(!strcmp(a, b)); free(a); free(b); }
F(f_char) { double d; char t[8] = ""; NUM(0, 0, d); if (d < 1 || d > 0x10FFFF) FAIL(E_VALUE); put_letter(t, (uint32_t)d); *out = v_str(t); }
F(f_code) { char* s; uint32_t c; STR(0, s); if (!*s) { free(s); FAIL(E_VALUE); } get_letter(s, &c); free(s); *out = v_num(c); }
F(f_value) { val_t v = ev1(x, n->a[0]); double d; int e = to_num(x, &v, &d); val_free(&v); *out = e ? v_err(e) : v_num(d); }
F(f_text) {
    char *f, t[512];
    val_t v = ev1(x, n->a[0]);
    if (v.type == V_ERR) { *out = v; return; }
    int e = str_at(x, n, 1, &f);
    if (e) { val_free(&v); FAIL(e); }
    double d;
    if (v.type == V_STR && to_num(x, &v, &d)) str_format(f, v.str, t, sizeof(t));
    else { to_num(x, &v, &d); num_format(f, d, x->b->decimal, t, sizeof(t), NULL); }
    free(f);
    val_free(&v);
    *out = v_str(t);
}
F(f_fixed) { double d, k; char f[48] = "#,##0", t[128]; NUM(0, 0, d); NUM(1, 2, k); if (k > 0) { strcat(f, "."); for (int i = 0; i < k && i < 20; i++) strcat(f, "0"); } num_format(f, rounded(d, k, 0), x->b->decimal, t, sizeof(t), NULL); *out = v_str(t); }
F(f_t) { val_t v = ev1(x, n->a[0]); if (v.type == V_STR || v.type == V_ERR) *out = v; else *out = v_str(""); }

/* ── dates ── */

F(f_date) {
    double y, m, d;
    NUM(0, 0, y); NUM(1, 0, m); NUM(2, 0, d);
    y = floor(y); m = floor(m) - 1;
    if (y >= 0 && y < 1900) y += 1900;
    y += floor(m / 12);
    m = m - 12 * floor(m / 12);
    if (y < 1900 || y > 9999) FAIL(E_NUM);
    double s = date_serial((int)y, (int)m + 1, 1) + floor(d) - 1;
    *out = s < 0 ? v_err(E_NUM) : v_num(s);
}
F(f_time) { double h, m, s; NUM(0, 0, h); NUM(1, 0, m); NUM(2, 0, s); double t = (h * 3600 + m * 60 + s) / 86400; *out = t < 0 ? v_err(E_NUM) : v_num(t - floor(t)); }
F(f_now)   { (void)n; *out = v_num(x->b->clock ? x->b->clock() : 0); }
F(f_today) { (void)n; *out = v_num(x->b->clock ? floor(x->b->clock()) : 0); }
static void part(run_t* x, const node_t* n, val_t* out, int what) {
    double d;
    int p[7];
    NUM(0, 0, d);
    if (d < 0 || d > 2958466) FAIL(E_NUM);
    date_parts(d, &p[0], &p[1], &p[2], &p[3], &p[4], &p[5], &p[6]);
    *out = v_num(p[what]);
}
F(f_year)   { part(x, n, out, 0); }
F(f_month)  { part(x, n, out, 1); }
F(f_day)    { part(x, n, out, 2); }
F(f_hour)   { part(x, n, out, 3); }
F(f_minute) { part(x, n, out, 4); }
F(f_second) { part(x, n, out, 5); }
F(f_weekday) {
    double k;
    NUM(1, 1, k);
    part(x, n, out, 6);                                              /* (0: Sunday) */
    if (out->type != V_NUM) return;
    int w = (int)out->num;
    if (k == 1 || k == 17) *out = v_num(w + 1);
    else if (k == 2 || k == 11) *out = v_num((w + 6) % 7 + 1);
    else if (k == 3) *out = v_num((w + 6) % 7);
    else if (k >= 12 && k <= 16) *out = v_num((w + 7 - ((int)k - 10)) % 7 + 1);
    else *out = v_err(E_NUM);
}
static double iso_week(double s) {
    int y, m, d, h, mi, se, w;
    s = floor(s);
    date_parts(s, &y, &m, &d, &h, &mi, &se, &w);
    double thursday = s + 3 - (w + 6) % 7;
    date_parts(thursday, &y, &m, &d, &h, &mi, &se, &w);
    return floor((thursday - date_serial(y, 1, 1)) / 7) + 1;
}
F(f_isoweeknum) { double d; NUM(0, 0, d); *out = v_num(iso_week(d)); }
F(f_weeknum) {
    double s, k;
    int y, m, d, h, mi, se, w;
    NUM(0, 0, s);
    NUM(1, 1, k);
    if (k == 21) { *out = v_num(iso_week(s)); return; }
    date_parts(s, &y, &m, &d, &h, &mi, &se, &w);
    double first = date_serial(y, 1, 1);
    date_parts(first, &y, &m, &d, &h, &mi, &se, &w);
    if (k == 2 || k == 11) w = (w + 6) % 7;
    *out = v_num(floor((floor(s) - first + w) / 7) + 1);
}
static int month_days(int y, int m) { static const int D[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 }; return D[m - 1] + (m == 2 && ((y % 4 == 0 && y % 100) || y % 400 == 0)); }
static void months(run_t* x, const node_t* n, val_t* out, int end) {
    double s, k;
    int y, m, d, h, mi, se, w;
    NUM(0, 0, s);
    NUM(1, 0, k);
    date_parts(s, &y, &m, &d, &h, &mi, &se, &w);
    int t = y * 12 + m - 1 + (int)trunc(k);
    y = t / 12;
    m = t % 12 + 1;
    if (y < 1900 || y > 9999) FAIL(E_NUM);
    int last = month_days(y, m);
    *out = v_num(date_serial(y, m, end || d > last ? last : d));
}
F(f_edate)   { months(x, n, out, 0); }
F(f_eomonth) { months(x, n, out, 1); }
F(f_days)    { double a, b; NUM(0, 0, a); NUM(1, 0, b); *out = v_num(floor(a) - floor(b)); }
F(f_datedif) {
    double a, b;
    char* u;
    int y0, m0, d0, y1, m1, d1, h, mi, se, w;
    NUM(0, 0, a); NUM(1, 0, b);
    if (a > b) FAIL(E_NUM);
    STR(2, u);
    date_parts(a, &y0, &m0, &d0, &h, &mi, &se, &w);
    date_parts(b, &y1, &m1, &d1, &h, &mi, &se, &w);
    int mon = (y1 - y0) * 12 + m1 - m0 - (d1 < d0);
    if (!strcasecmp(u, "d")) *out = v_num(floor(b) - floor(a));
    else if (!strcasecmp(u, "m")) *out = v_num(mon);
    else if (!strcasecmp(u, "y")) *out = v_num(mon / 12);
    else if (!strcasecmp(u, "ym")) *out = v_num(mon % 12);
    else if (!strcasecmp(u, "md")) *out = v_num(d1 >= d0 ? d1 - d0 : d1 + month_days(m1 == 1 ? y1 - 1 : y1, m1 == 1 ? 12 : m1 - 1) - d0);
    else *out = v_err(E_NUM);
    free(u);
}
static int in_dates(run_t* x, const node_t* n, int i, double d) {
    if (i >= n->n) return 0;
    mat_t m;
    int yes = 0;
    if (!mat_open(x, n->a[i], &m)) for (int r = 0; r < m.used_rows; r++) for (int c = 0; c < m.used_cols; c++) { val_t v; mat_at(&m, r, c, &v); yes |= v.type == V_NUM && floor(v.num) == d; }
    mat_close(&m);
    return yes;
}
F(f_networkdays) {
    double a, b, k = 0;
    NUM(0, 0, a); NUM(1, 0, b);
    a = floor(a); b = floor(b);
    int back = a > b;
    if (back) { double t = a; a = b; b = t; }
    if (b - a > 200000) FAIL(E_NUM);
    for (double d = a; d <= b; d++) { int w = (int)fmod(d + 6, 7); if (w && w != 6 && !in_dates(x, n, 2, d)) k++; }      /* (0: Sunday) */
    *out = v_num(back ? -k : k);
}
F(f_workday) {
    double a, k;
    NUM(0, 0, a); NUM(1, 0, k);
    a = floor(a); k = trunc(k);
    if (fabs(k) > 200000) FAIL(E_NUM);
    int step = k < 0 ? -1 : 1;
    while (k != 0) { a += step; int w = (int)fmod(a + 6, 7); if (a < 0) FAIL(E_NUM); if (w && w != 6 && !in_dates(x, n, 2, a)) k -= step; }
    *out = v_num(a);
}

/* ── money ── */

/* a loan or savings: rate per period, periods, payment, value now, value then,
 * paid at the end (0) or the start (1) of each */
static double fv(double r, double k, double pmt, double pv, double due) {
    if (r == 0) return -(pv + pmt * k);
    double g = pow(1 + r, k);
    return -(pv * g + pmt * (1 + r * due) * (g - 1) / r);
}
static double pmt(double r, double k, double pv, double fv_, double due) {
    if (r == 0) return -(pv + fv_) / k;
    double g = pow(1 + r, k);
    return -(pv * g + fv_) * r / ((1 + r * due) * (g - 1));
}
F(f_fv)  { double r, k, p, v, d; NUM(0, 0, r); NUM(1, 0, k); NUM(2, 0, p); NUM(3, 0, v); NUM(4, 0, d); *out = v_num(fv(r, k, p, v, d != 0)); }
F(f_pmt) { double r, k, v, w, d; NUM(0, 0, r); NUM(1, 0, k); NUM(2, 0, v); NUM(3, 0, w); NUM(4, 0, d); if (!k) FAIL(E_NUM); *out = v_num(pmt(r, k, v, w, d != 0)); }
F(f_pv)  { double r, k, p, v, d; NUM(0, 0, r); NUM(1, 0, k); NUM(2, 0, p); NUM(3, 0, v); NUM(4, 0, d);
           if (r == 0) { *out = v_num(-(v + p * k)); return; } double g = pow(1 + r, k); *out = v_num(-(v + p * (1 + r * (d != 0)) * (g - 1) / r) / g); }
F(f_nper) { double r, p, v, w, d; NUM(0, 0, r); NUM(1, 0, p); NUM(2, 0, v); NUM(3, 0, w); NUM(4, 0, d);
           if (r == 0) { *out = p ? v_num(-(v + w) / p) : v_err(E_NUM); return; } double q = p * (1 + r * (d != 0)) / r; *out = v_num(log((q - w) / (q + v)) / log(1 + r)); }
static void interest(run_t* x, const node_t* n, val_t* out, int principal) {
    double r, i, k, v, w, d;
    NUM(0, 0, r); NUM(1, 0, i); NUM(2, 0, k); NUM(3, 0, v); NUM(4, 0, w); NUM(5, 0, d);
    if (i < 1 || i > k) FAIL(E_NUM);
    double p = pmt(r, k, v, w, d != 0), t = d && i == 1 ? 0 : fv(r, i - 1, p, v, d != 0) * r;
    if (d && i > 1) t = (fv(r, i - 2, p, v, 1) - p) * r;
    *out = v_num(principal ? p - t : t);
}
F(f_ipmt) { interest(x, n, out, 0); }
F(f_ppmt) { interest(x, n, out, 1); }
F(f_rate) {
    double k, p, v, w, d, g;
    NUM(0, 0, k); NUM(1, 0, p); NUM(2, 0, v); NUM(3, 0, w); NUM(4, 0, d); NUM(5, 0.1, g);
    for (int i = 0; i < 200; i++) {
        double a = fv(g, k, p, v, d != 0) + w, h = fabs(g) * 1e-6 + 1e-9, b = fv(g + h, k, p, v, d != 0) + w;
        if (b == a) break;
        double q = g - a * h / (b - a);
        if (q <= -1) q = (g - 1) / 2;
        if (fabs(q - g) < 1e-12) { *out = v_num(fabs(q) < 1e-13 ? 0 : q); return; }
        g = q;
    }
    FAIL(E_NUM);
}
static double npv(const double* v, long n, double r) { double s = 0, g = 1; for (long i = 0; i < n; i++) { g *= 1 + r; s += v[i] / g; } return s; }
F(f_npv) { double r; acc_t a; NUM(0, 0, r); int e = gather(x, n, 1, &a, 1); if (e) FAIL(e); *out = r == -1 ? v_err(E_DIV0) : v_num(npv(a.v, a.n, r)); free(a.v); }
F(f_irr) {
    double g;
    NUM(1, 0.1, g);
    acc_t a;
    node_t* first = (node_t*)need(sizeof(node_t) + sizeof(node_t*));
    first->n = 1;
    first->a[0] = n->a[0];
    int e = gather(x, first, 0, &a, 1), ok = 0;
    free(first);
    if (e) FAIL(e);
    for (int i = 0; i < 200 && !ok && a.min < 0 && a.max > 0; i++) {
        double p = npv(a.v, a.n, g), h = fabs(g) * 1e-6 + 1e-9, q = npv(a.v, a.n, g + h);
        if (p == q) break;
        double t = g - p * h / (q - p);
        if (t <= -1) t = (g - 1) / 2;
        ok = fabs(t - g) < 1e-11;
        g = t;
    }
    free(a.v);
    *out = ok ? v_num(g) : v_err(E_NUM);
}

/* ── two rows of numbers ── */

static void pairs(run_t* x, const node_t* n, val_t* out, int what) { /* 0 CORREL, 1 SLOPE, 2 INTERCEPT, 3 RSQ (y, x) */
    mat_t a, b;
    int e = mat_open(x, n->a[0], &a), e2 = mat_open(x, n->a[1], &b);
    if (!e) e = e2;
    if (!e && (a.rows != b.rows || a.cols != b.cols)) e = E_NA;
    double k = 0, sy = 0, sx = 0, sxy = 0, sxx = 0, syy = 0;
    for (int pass = 0; pass < 2 && !e; pass++) {
        double my = k ? sy / k : 0, mx = k ? sx / k : 0;
        for (int i = 0; i < a.used_rows && !x->stop; i++) for (int j = 0; j < a.used_cols; j++) {
            val_t p, q;
            mat_at(&a, i, j, &p);
            mat_at(&b, i, j, &q);
            if (p.type != V_NUM || q.type != V_NUM) continue;
            if (!pass) { k++; sy += p.num; sx += q.num; }
            else { sxy += (p.num - my) * (q.num - mx); sxx += (q.num - mx) * (q.num - mx); syy += (p.num - my) * (p.num - my); }
        }
    }
    mat_close(&a);
    mat_close(&b);
    if (e) FAIL(e);
    if (k < 2 || !sxx || (what != 1 && what != 2 && !syy)) FAIL(E_DIV0);
    double r = sxy / sqrt(sxx * syy), slope = sxy / sxx;
    *out = v_num(what == 0 ? r : what == 1 ? slope : what == 2 ? sy / k - slope * sx / k : r * r);
}
F(f_correl)    { pairs(x, n, out, 0); }
F(f_slope)     { pairs(x, n, out, 1); }
F(f_intercept) { pairs(x, n, out, 2); }
F(f_rsq)       { pairs(x, n, out, 3); }

/* (sorted by name: fn_find) */
const fn_t g_fn[] = {
    { "ABS", 1, 1, f_abs, "number" }, { "ACOS", 1, 1, f_acos, "number" }, { "ADDRESS", 2, 3, f_address, "row, column, [kind]" },
    { "AND", 1, -1, f_and, "condition, ..." }, { "ASIN", 1, 1, f_asin, "number" }, { "ATAN", 1, 1, f_atan, "number" }, { "ATAN2", 2, 2, f_atan2, "x, y" },
    { "AVERAGE", 1, -1, f_average, "number, ..." }, { "AVERAGEIF", 2, 3, f_averageif, "range, condition, [numbers]" },
    { "AVERAGEIFS", 3, -1, f_averageifs, "numbers, range, condition, ..." }, { "CEILING", 1, 2, f_ceiling, "number, multiple" },
    { "CHAR", 1, 1, f_char, "number" }, { "CHOOSE", 2, -1, f_choose, "index, value, ..." }, { "CLEAN", 1, 1, f_clean, "text" },
    { "CODE", 1, 1, f_code, "text" }, { "COLUMN", 0, 1, f_column, "[cell]" }, { "COLUMNS", 1, 1, f_columns, "range" }, { "COMBIN", 2, 2, f_combin, "of, taken" },
    { "CONCAT", 1, -1, f_concat, "text, ..." }, { "CONCATENATE", 1, -1, f_concat, "text, ..." }, { "CORREL", 2, 2, f_correl, "numbers, numbers" },
    { "COS", 1, 1, f_cos, "angle" }, { "COSH", 1, 1, f_cosh, "number" }, { "COUNT", 1, -1, f_count, "value, ..." }, { "COUNTA", 1, -1, f_counta, "value, ..." },
    { "COUNTBLANK", 1, 1, f_countblank, "range" }, { "COUNTIF", 2, 2, f_countif, "range, condition" }, { "COUNTIFS", 2, -1, f_countifs, "range, condition, ..." },
    { "DATE", 3, 3, f_date, "year, month, day" }, { "DATEDIF", 3, 3, f_datedif, "from, to, \"d\" \"m\" \"y\" \"ym\" \"md\"" }, { "DAY", 1, 1, f_day, "date" },
    { "DAYS", 2, 2, f_days, "to, from" }, { "DEGREES", 1, 1, f_degrees, "angle" }, { "EDATE", 2, 2, f_edate, "date, months" }, { "EOMONTH", 2, 2, f_eomonth, "date, months" },
    { "EVEN", 1, 1, f_even, "number" }, { "EXACT", 2, 2, f_exact, "text, text" }, { "EXP", 1, 1, f_exp, "number" }, { "FACT", 1, 1, f_fact, "number" },
    { "FALSE", 0, 0, f_false, "" }, { "FIND", 2, 3, f_find, "what, text, [from]" }, { "FIXED", 1, 2, f_fixed, "number, [decimals]" }, { "FLOOR", 1, 2, f_floor, "number, multiple" },
    { "FV", 3, 5, f_fv, "rate, periods, payment, [now], [at the start]" }, { "GCD", 1, -1, f_gcd, "number, ..." }, { "HLOOKUP", 3, 4, f_hlookup, "value, table, row, [nearest]" },
    { "HOUR", 1, 1, f_hour, "time" }, { "IF", 2, 3, f_if, "condition, then, [else]" }, { "IFERROR", 2, 2, f_iferror, "value, otherwise" }, { "IFNA", 2, 2, f_ifna, "value, otherwise" },
    { "IFS", 2, -1, f_ifs, "condition, value, ..." }, { "INDEX", 2, 3, f_index, "range, row, [column]" }, { "INDIRECT", 1, 1, f_indirect, "\"A1\"" }, { "INT", 1, 1, f_int, "number" },
    { "INTERCEPT", 2, 2, f_intercept, "y, x" }, { "IPMT", 4, 6, f_ipmt, "rate, period, periods, now, [then], [at the start]" }, { "IRR", 1, 2, f_irr, "payments, [guess]" },
    { "ISBLANK", 1, 1, f_isblank, "value" }, { "ISERR", 1, 1, f_iserr, "value" }, { "ISERROR", 1, 1, f_iserror, "value" }, { "ISEVEN", 1, 1, f_iseven, "number" },
    { "ISLOGICAL", 1, 1, f_islogical, "value" }, { "ISNA", 1, 1, f_isna, "value" }, { "ISNONTEXT", 1, 1, f_isnontext, "value" }, { "ISNUMBER", 1, 1, f_isnumber, "value" },
    { "ISODD", 1, 1, f_isodd, "number" }, { "ISOWEEKNUM", 1, 1, f_isoweeknum, "date" }, { "ISTEXT", 1, 1, f_istext, "value" }, { "LARGE", 2, 2, f_large, "range, which" },
    { "LCM", 1, -1, f_lcm, "number, ..." }, { "LEFT", 1, 2, f_left, "text, [letters]" }, { "LEN", 1, 1, f_len, "text" }, { "LN", 1, 1, f_ln, "number" },
    { "LOG", 1, 2, f_log, "number, [base]" }, { "LOG10", 1, 1, f_log10, "number" }, { "LOWER", 1, 1, f_lower, "text" }, { "MATCH", 2, 3, f_match, "value, range, [0 the same]" },
    { "MAX", 1, -1, f_max, "number, ..." }, { "MAXIFS", 3, -1, f_maxifs, "numbers, range, condition, ..." }, { "MEDIAN", 1, -1, f_median, "number, ..." },
    { "MID", 3, 3, f_mid, "text, from, letters" }, { "MIN", 1, -1, f_min, "number, ..." }, { "MINIFS", 3, -1, f_minifs, "numbers, range, condition, ..." },
    { "MINUTE", 1, 1, f_minute, "time" }, { "MOD", 2, 2, f_mod, "number, divisor" }, { "MODE", 1, -1, f_mode, "number, ..." }, { "MONTH", 1, 1, f_month, "date" },
    { "MROUND", 2, 2, f_mround, "number, multiple" }, { "N", 1, 1, f_n, "value" }, { "NA", 0, 0, f_na, "" }, { "NETWORKDAYS", 2, 3, f_networkdays, "from, to, [holidays]" },
    { "NOT", 1, 1, f_not, "condition" }, { "NOW", 0, 0, f_now, "" }, { "NPER", 3, 5, f_nper, "rate, payment, now, [then], [at the start]" }, { "NPV", 2, -1, f_npv, "rate, payment, ..." },
    { "ODD", 1, 1, f_odd, "number" }, { "OFFSET", 3, 5, f_offset, "cell, rows, columns, [height], [width]" }, { "OR", 1, -1, f_or, "condition, ..." },
    { "PERCENTILE", 2, 2, f_percentile, "range, part" }, { "PERMUT", 2, 2, f_permut, "of, taken" }, { "PI", 0, 0, f_pi, "" }, { "PMT", 3, 5, f_pmt, "rate, periods, now, [then], [at the start]" },
    { "POWER", 2, 2, f_power, "number, power" }, { "PPMT", 4, 6, f_ppmt, "rate, period, periods, now, [then], [at the start]" }, { "PRODUCT", 1, -1, f_product, "number, ..." },
    { "PROPER", 1, 1, f_proper, "text" }, { "PV", 3, 5, f_pv, "rate, periods, payment, [then], [at the start]" }, { "QUARTILE", 2, 2, f_quartile, "range, quarter" },
    { "QUOTIENT", 2, 2, f_quotient, "number, divisor" }, { "RADIANS", 1, 1, f_radians, "degrees" }, { "RAND", 0, 0, f_rand, "" }, { "RANDBETWEEN", 2, 2, f_randbetween, "least, most" },
    { "RANK", 2, 3, f_rank, "number, range, [1 from the least]" }, { "RATE", 3, 6, f_rate, "periods, payment, now, [then], [at the start], [guess]" },
    { "REPLACE", 4, 4, f_replace, "text, from, letters, by" }, { "REPT", 2, 2, f_rept, "text, times" }, { "RIGHT", 1, 2, f_right, "text, [letters]" },
    { "ROUND", 1, 2, f_round, "number, decimals" }, { "ROUNDDOWN", 1, 2, f_rounddown, "number, decimals" }, { "ROUNDUP", 1, 2, f_roundup, "number, decimals" },
    { "ROW", 0, 1, f_row, "[cell]" }, { "ROWS", 1, 1, f_rows, "range" }, { "RSQ", 2, 2, f_rsq, "y, x" }, { "SEARCH", 2, 3, f_search, "what, text, [from]" }, { "SECOND", 1, 1, f_second, "time" },
    { "SIGN", 1, 1, f_sign, "number" }, { "SIN", 1, 1, f_sin, "angle" }, { "SINH", 1, 1, f_sinh, "number" }, { "SLOPE", 2, 2, f_slope, "y, x" }, { "SMALL", 2, 2, f_small, "range, which" },
    { "SQRT", 1, 1, f_sqrt, "number" }, { "STDEV", 1, -1, f_stdev, "number, ..." }, { "STDEV.P", 1, -1, f_stdevp, "number, ..." }, { "STDEV.S", 1, -1, f_stdev, "number, ..." },
    { "STDEVP", 1, -1, f_stdevp, "number, ..." }, { "SUBSTITUTE", 3, 4, f_substitute, "text, what, by, [which]" }, { "SUM", 1, -1, f_sum, "number, ..." },
    { "SUMIF", 2, 3, f_sumif, "range, condition, [numbers]" }, { "SUMIFS", 3, -1, f_sumifs, "numbers, range, condition, ..." }, { "SUMPRODUCT", 1, -1, f_sumproduct, "range, ..." },
    { "SUMSQ", 1, -1, f_sumsq, "number, ..." }, { "SWITCH", 3, -1, f_switch, "value, is, then, ..., [else]" }, { "T", 1, 1, f_t, "value" }, { "TAN", 1, 1, f_tan, "angle" },
    { "TANH", 1, 1, f_tanh, "number" }, { "TEXT", 2, 2, f_text, "value, \"0.00\"" }, { "TEXTJOIN", 3, -1, f_textjoin, "between, skip empty, text, ..." }, { "TIME", 3, 3, f_time, "hours, minutes, seconds" },
    { "TODAY", 0, 0, f_today, "" }, { "TRIM", 1, 1, f_trim, "text" }, { "TRUE", 0, 0, f_true, "" }, { "TRUNC", 1, 2, f_rounddown, "number, [decimals]" }, { "TYPE", 1, 1, f_type, "value" },
    { "UNICHAR", 1, 1, f_char, "number" }, { "UNICODE", 1, 1, f_code, "text" }, { "UPPER", 1, 1, f_upper, "text" }, { "VALUE", 1, 1, f_value, "text" },
    { "VAR", 1, -1, f_var, "number, ..." }, { "VAR.P", 1, -1, f_varp, "number, ..." }, { "VAR.S", 1, -1, f_var, "number, ..." }, { "VARP", 1, -1, f_varp, "number, ..." },
    { "VLOOKUP", 3, 4, f_vlookup, "value, table, column, [nearest]" }, { "WEEKDAY", 1, 2, f_weekday, "date, [2 from Monday]" }, { "WEEKNUM", 1, 2, f_weeknum, "date, [kind]" },
    { "WORKDAY", 2, 3, f_workday, "from, days, [holidays]" }, { "XLOOKUP", 3, 5, f_xlookup, "value, range, results, [otherwise], [-1 less, 1 more]" }, { "XOR", 1, -1, f_xor, "condition, ..." },
    { "YEAR", 1, 1, f_year, "date" },
};
const int g_nfn = (int)(sizeof(g_fn) / sizeof(g_fn[0]));

/* other languages' names for the ones people write most */
static const char* const ALIAS[][2] = {
    { "SOMME", "SUM" }, { "MOYENNE", "AVERAGE" }, { "SI", "IF" }, { "ET", "AND" }, { "OU", "OR" }, { "NON", "NOT" }, { "NB", "COUNT" }, { "NBVAL", "COUNTA" },
    { "NB.VIDE", "COUNTBLANK" }, { "NB.SI", "COUNTIF" }, { "NB.SI.ENS", "COUNTIFS" }, { "SOMME.SI", "SUMIF" }, { "SOMME.SI.ENS", "SUMIFS" }, { "MOYENNE.SI", "AVERAGEIF" },
    { "SOMMEPROD", "SUMPRODUCT" }, { "PRODUIT", "PRODUCT" }, { "ARRONDI", "ROUND" }, { "ARRONDI.SUP", "ROUNDUP" }, { "ARRONDI.INF", "ROUNDDOWN" }, { "ENT", "INT" }, { "TRONQUE", "TRUNC" },
    { "RACINE", "SQRT" }, { "PUISSANCE", "POWER" }, { "ALEA", "RAND" }, { "ALEA.ENTRE.BORNES", "RANDBETWEEN" }, { "RECHERCHEV", "VLOOKUP" }, { "RECHERCHEH", "HLOOKUP" }, { "RECHERCHEX", "XLOOKUP" },
    { "EQUIV", "MATCH" }, { "CHOISIR", "CHOOSE" }, { "DECALER", "OFFSET" }, { "LIGNE", "ROW" }, { "COLONNE", "COLUMN" }, { "SIERREUR", "IFERROR" }, { "SI.CONDITIONS", "IFS" },
    { "ESTVIDE", "ISBLANK" }, { "ESTNUM", "ISNUMBER" }, { "ESTTEXTE", "ISTEXT" }, { "ESTERREUR", "ISERROR" }, { "GAUCHE", "LEFT" }, { "DROITE", "RIGHT" }, { "STXT", "MID" }, { "NBCAR", "LEN" },
    { "MAJUSCULE", "UPPER" }, { "MINUSCULE", "LOWER" }, { "NOMPROPRE", "PROPER" }, { "SUPPRESPACE", "TRIM" }, { "SUBSTITUE", "SUBSTITUTE" }, { "REMPLACER", "REPLACE" }, { "TROUVE", "FIND" },
    { "CHERCHE", "SEARCH" }, { "TEXTE", "TEXT" }, { "CNUM", "VALUE" }, { "CONCATENER", "CONCATENATE" }, { "JOINDRE.TEXTE", "TEXTJOIN" }, { "AUJOURDHUI", "TODAY" }, { "MAINTENANT", "NOW" },
    { "ANNEE", "YEAR" }, { "MOIS", "MONTH" }, { "JOUR", "DAY" }, { "HEURE", "HOUR" }, { "JOURSEM", "WEEKDAY" }, { "NO.SEMAINE", "WEEKNUM" }, { "FIN.MOIS", "EOMONTH" }, { "MOIS.DECALER", "EDATE" },
    { "MEDIANE", "MEDIAN" }, { "ECARTYPE", "STDEV" }, { "GRANDE.VALEUR", "LARGE" }, { "PETITE.VALEUR", "SMALL" }, { "RANG", "RANK" }, { "VPM", "PMT" }, { "VAN", "NPV" }, { "TRI", "IRR" }, { "TAUX", "RATE" },
    { "SUMME", "SUM" }, { "MITTELWERT", "AVERAGE" }, { "WENN", "IF" }, { "UND", "AND" }, { "ODER", "OR" }, { "NICHT", "NOT" }, { "ANZAHL", "COUNT" }, { "ANZAHL2", "COUNTA" }, { "SUMMEWENN", "SUMIF" },
    { "ZÄHLENWENN", "COUNTIF" }, { "SVERWEIS", "VLOOKUP" }, { "WVERWEIS", "HLOOKUP" }, { "XVERWEIS", "XLOOKUP" }, { "RUNDEN", "ROUND" }, { "WURZEL", "SQRT" }, { "HEUTE", "TODAY" }, { "JETZT", "NOW" },
    { "JAHR", "YEAR" }, { "MONAT", "MONTH" }, { "TAG", "DAY" }, { "LINKS", "LEFT" }, { "RECHTS", "RIGHT" }, { "TEIL", "MID" }, { "LÄNGE", "LEN" }, { "WENNFEHLER", "IFERROR" }, { "RMZ", "PMT" },
    { "SOMMA", "SUM" }, { "MEDIA", "AVERAGE" }, { "SE", "IF" }, { "CONTA.NUMERI", "COUNT" }, { "CONTA.VALORI", "COUNTA" }, { "CONTA.SE", "COUNTIF" }, { "SOMMA.SE", "SUMIF" }, { "CERCA.VERT", "VLOOKUP" },
    { "ARROTONDA", "ROUND" }, { "OGGI", "TODAY" }, { "ADESSO", "NOW" }, { "ANNO", "YEAR" }, { "MESE", "MONTH" }, { "GIORNO", "DAY" }, { "SINISTRA", "LEFT" }, { "DESTRA", "RIGHT" }, { "LUNGHEZZA", "LEN" },
};

/* (É is E: ANNÉE, DÉCALER) */
static size_t plain(const char* s, size_t n, char* o, size_t cap) {
    size_t k = 0;
    for (size_t i = 0; i < n && k + 1 < cap; i++) {
        unsigned char c = (unsigned char)s[i], d = i + 1 < n ? (unsigned char)s[i + 1] : 0;
        if (c == 0xC3 && ((d >= 0x88 && d <= 0x8B) || (d >= 0xA8 && d <= 0xAB))) { o[k++] = 'E'; i++; }
        else if (c == 0xC3 && d >= 0xA0 && d != 0xB7) { o[k++] = (char)c; if (k + 1 < cap) o[k++] = (char)(d - 0x20); i++; }
        else o[k++] = (char)toupper(c);
    }
    o[k] = 0;
    return k;
}
int fn_find(const char* name, size_t n) {
    char t[48];
    if (n >= sizeof(t)) return -1;
    if (n > 6 && !strncasecmp(name, "_xlfn.", 6)) { name += 6; n -= 6; }     /* (how files write the newer ones) */
    plain(name, n, t, sizeof(t));
    for (int tries = 0; tries < 2; tries++) {
        int lo = 0, hi = g_nfn;
        while (lo < hi) {
            int m = (lo + hi) / 2, c = strcmp(g_fn[m].name, t);
            if (!c) return m;
            if (c < 0) lo = m + 1; else hi = m;
        }
        size_t i = 0, k = sizeof(ALIAS) / sizeof(ALIAS[0]);
        while (i < k && strcmp(ALIAS[i][0], t)) i++;
        if (i == k) return -1;
        strcpy(t, ALIAS[i][1]);
    }
    return -1;
}
const char* const* formula_names(int* n) {
    static const char* names[sizeof(g_fn) / sizeof(g_fn[0])];
    for (int i = 0; i < g_nfn; i++) names[i] = g_fn[i].name;
    *n = g_nfn;
    return names;
}
const char* formula_help(const char* name) {
    static char t[160];
    int f = fn_find(name, strlen(name));
    if (f < 0) return NULL;
    snprintf(t, sizeof(t), "%s(%s)", g_fn[f].name, g_fn[f].args);
    return t;
}
