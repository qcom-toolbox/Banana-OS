/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Sheets' formulas: read, written back, moved, worked out. The functions
 * themselves are in funcs.c. */
#include "formula.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

void* need(size_t n) {
    void* p = calloc(1, n ? n : 1);
    if (!p) { fputs("sheets: out of memory\n", stderr); exit(1); }
    return p;
}
char* need_str(const char* s, size_t n) {
    char* p = (char*)need(n + 1);
    memcpy(p, s, n);
    return p;
}

static const char* const ERR[] = { "", "#NULL!", "#DIV/0!", "#VALUE!", "#REF!", "#NAME?", "#NUM!", "#N/A", "#CIRC!" };
#define NERR ((int)(sizeof(ERR) / sizeof(ERR[0])))
const char* err_name(int e) { return e > 0 && e < NERR ? ERR[e] : "#VALUE!"; }
int err_of(const char* s, size_t n) {
    for (int i = 1; i < NERR; i++) if (strlen(ERR[i]) == n && !strncasecmp(ERR[i], s, n)) return i;
    return E_NONE;
}

/* ── names of cells ── */

int col_name(int col, char* out) {
    char t[4];
    int n = 0;
    for (col++; col > 0 && n < 3; col = (col - 1) / 26) t[n++] = (char)('A' + (col - 1) % 26);
    for (int i = 0; i < n; i++) out[i] = t[n - 1 - i];
    out[n] = 0;
    return n;
}
void cell_name(int row, int col, char* out, size_t cap) {
    char c[4];
    col_name(col, c);
    snprintf(out, cap, "%s%d", c, row + 1);
}
static int read_col(const char* s, int* col) {
    int n = 0, v = 0;
    while (n < 4 && isalpha((unsigned char)s[n])) v = v * 26 + (toupper((unsigned char)s[n++]) - 'A' + 1);
    if (!n || n > 3 || v > COLS_MAX) return 0;
    *col = v - 1;
    return n;
}
static int read_row(const char* s, int* row) {
    int n = 0;
    long v = 0;
    if (s[0] < '1' || s[0] > '9') return 0;
    while (n < 8 && isdigit((unsigned char)s[n])) v = v * 10 + (s[n++] - '0');
    if (v > ROWS_MAX) return 0;
    *row = (int)v - 1;
    return n;
}
int cell_parse(const char* s, int* row, int* col) {
    int a = read_col(s, col), b = a ? read_row(s + a, row) : 0;
    return b ? a + b : 0;
}

/* ── reading ── */

typedef struct {
    const book_t* b;
    const char *s, *p;
    char  decimal, sep;
    int   depth;
    const char* why;
    const char* where;
} in_t;

static node_t* node(int kind, int n) {
    node_t* x = (node_t*)need(sizeof(node_t) + (size_t)n * sizeof(node_t*));
    x->kind = (uint8_t)kind;
    x->n = n;
    x->sheet = -1;
    return x;
}
void formula_free(node_t* n) {
    if (!n) return;
    for (int i = 0; i < n->n; i++) formula_free(n->a[i]);
    free(n->str);
    free(n);
}
node_t* formula_copy(const node_t* n) {
    if (!n) return NULL;
    node_t* c = node(n->kind, n->n);
    memcpy(c, n, sizeof(*n));
    c->str = n->str ? need_str(n->str, strlen(n->str)) : NULL;
    for (int i = 0; i < n->n; i++) c->a[i] = formula_copy(n->a[i]);
    return c;
}
static node_t* fail(in_t* in, const char* why) {
    if (!in->why) { in->why = why; in->where = in->p; }
    return NULL;
}
static void space(in_t* in) { while (*in->p == ' ' || *in->p == '\t' || *in->p == '\n' || *in->p == '\r') in->p++; }
static int name_byte(unsigned char c) { return isalnum(c) || c == '_' || c == '.' || c >= 0x80; }

static node_t* expr(in_t* in, int level);

/* [$]A[$]1 */
static int read_ref(const char* s, int* row, int* col, int* abs_r, int* abs_c) {
    const char* p = s;
    *abs_c = *p == '$';
    p += *abs_c;
    int n = read_col(p, col);
    if (!n) return 0;
    p += n;
    *abs_r = *p == '$';
    p += *abs_r;
    n = read_row(p, row);
    if (!n) return 0;
    p += n;
    return name_byte((unsigned char)*p) || *p == '(' ? 0 : (int)(p - s);
}
/* A:C or 2:5 (whole columns, whole rows) */
static int read_whole(const char* s, node_t* x) {
    const char* p = s;
    int a = *p == '$', v0, v1, n;
    p += a;
    int cols = isalpha((unsigned char)*p) != 0;
    n = cols ? read_col(p, &v0) : read_row(p, &v0);
    if (!n || p[n] != ':') return 0;
    p += n + 1;
    int b = *p == '$';
    p += b;
    n = cols ? read_col(p, &v1) : read_row(p, &v1);
    if (!n || name_byte((unsigned char)p[n]) || p[n] == '$') return 0;
    p += n;
    if (v0 > v1) { int t = v0; v0 = v1; v1 = t; t = a; a = b; b = t; }
    if (cols) { x->c0 = v0; x->c1 = v1; x->r0 = 0; x->r1 = ROWS_MAX - 1; x->abs = (uint8_t)((a ? ABS_C0 : 0) | (b ? ABS_C1 : 0)); }
    else { x->r0 = v0; x->r1 = v1; x->c0 = 0; x->c1 = COLS_MAX - 1; x->abs = (uint8_t)((a ? ABS_R0 : 0) | (b ? ABS_R1 : 0)); }
    return (int)(p - s);
}
static node_t* reference(in_t* in, int sheet) {
    node_t* x = node(N_REF, 0);
    x->sheet = sheet;
    int ar, ac, n = read_ref(in->p, &x->r0, &x->c0, &ar, &ac);
    if (n) {
        in->p += n;
        x->abs = (uint8_t)((ar ? ABS_R0 : 0) | (ac ? ABS_C0 : 0));
        x->r1 = x->r0;
        x->c1 = x->c0;
        const char* p = in->p;
        while (*p == ' ') p++;
        if (*p == ':') {
            p++;
            while (*p == ' ') p++;
            n = read_ref(p, &x->r1, &x->c1, &ar, &ac);
            if (n) {
                in->p = p + n;
                x->kind = N_AREA;
                x->abs |= (uint8_t)((ar ? ABS_R1 : 0) | (ac ? ABS_C1 : 0));
                if (x->r0 > x->r1) {
                    int t = x->r0; x->r0 = x->r1; x->r1 = t;
                    x->abs = (uint8_t)((x->abs & ~(ABS_R0 | ABS_R1)) | (x->abs & ABS_R0 ? ABS_R1 : 0) | (x->abs & ABS_R1 ? ABS_R0 : 0));
                }
                if (x->c0 > x->c1) {
                    int t = x->c0; x->c0 = x->c1; x->c1 = t;
                    x->abs = (uint8_t)((x->abs & ~(ABS_C0 | ABS_C1)) | (x->abs & ABS_C0 ? ABS_C1 : 0) | (x->abs & ABS_C1 ? ABS_C0 : 0));
                }
            }
        }
        return x;
    }
    n = read_whole(in->p, x);
    if (n) { in->p += n; x->kind = N_AREA; return x; }
    formula_free(x);
    return NULL;
}

static node_t* number(in_t* in) {
    char t[64];
    int n = 0;
    const char* p = in->p;
    while (isdigit((unsigned char)*p) && n < 50) t[n++] = *p++;
    if ((*p == '.' || (*p == ',' && in->decimal == ',' && in->sep == ';')) && (isdigit((unsigned char)p[1]) || n)) {
        t[n++] = '.';
        p++;
        while (isdigit((unsigned char)*p) && n < 50) t[n++] = *p++;
    }
    if (!n) return NULL;
    if (*p == 'e' || *p == 'E') {
        const char* q = p + 1;
        if (*q == '+' || *q == '-') q++;
        if (isdigit((unsigned char)*q)) {
            while (p < q) t[n++] = *p++;
            while (isdigit((unsigned char)*p) && n < 62) t[n++] = *p++;
        }
    }
    t[n] = 0;
    node_t* x = node(N_NUM, 0);
    x->num = strtod(t, NULL);
    in->p = p;
    return x;
}

static node_t* call(in_t* in, const char* name, size_t len) {
    int fn = fn_find(name, len);
    node_t* arg[256];
    int n = 0;
    in->p++;                                                         /* ( */
    space(in);
    if (*in->p != ')') for (;;) {
        space(in);
        node_t* a = *in->p == in->sep || *in->p == ')' ? node(N_MISSING, 0) : expr(in, 0);
        if (!a) goto bad;
        if (n == 255) { formula_free(a); fail(in, "too many arguments"); goto bad; }
        arg[n++] = a;
        space(in);
        if (*in->p == in->sep) { in->p++; continue; }
        break;
    }
    if (*in->p != ')') { fail(in, *in->p ? "an operator or ) is missing here" : "a ) is missing"); goto bad; }
    in->p++;
    if (fn >= 0 && (n < g_fn[fn].min || (g_fn[fn].max >= 0 && n > g_fn[fn].max))) {
        fail(in, n < g_fn[fn].min ? "too few arguments" : "too many arguments");
        goto bad;
    }
    node_t* x = node(N_CALL, n);
    x->fn = fn;
    if (fn < 0) x->str = need_str(name, len);                        /* (kept as it was written: #NAME?) */
    memcpy(x->a, arg, (size_t)n * sizeof(arg[0]));
    return x;
bad:
    while (n) formula_free(arg[--n]);
    return NULL;
}

static node_t* primary(in_t* in) {
    space(in);
    const char* p = in->p;
    if (*p == '(') {
        in->p++;
        node_t* e = expr(in, 0);
        if (!e) return NULL;
        space(in);
        if (*in->p != ')') { formula_free(e); return fail(in, *in->p ? "an operator or ) is missing here" : "a ) is missing"); }
        in->p++;
        node_t* x = node(N_PAREN, 1);
        x->a[0] = e;
        return x;
    }
    if (*p == '"') {
        size_t n = 0;
        char* t = (char*)need(strlen(p));
        for (p++; ; p++) {
            if (!*p) { free(t); return fail(in, "a \" is missing"); }
            if (*p == '"') { if (p[1] != '"') break; p++; }
            t[n++] = *p;
        }
        in->p = p + 1;
        node_t* x = node(N_STR, 0);
        x->str = t;
        return x;
    }
    if (*p == '#') {
        size_t n = 1;
        while (isalnum((unsigned char)p[n]) || p[n] == '/' || p[n] == '!' || p[n] == '?') n++;
        int e = err_of(p, n);
        if (!e) return fail(in, "not something a formula can have");
        in->p += n;
        node_t* x = node(N_ERR, 0);
        x->op = (uint8_t)e;
        return x;
    }
    if (*p == '\'') {                                                /* 'A sheet'!A1 */
        char t[SHEET_NAME * 2];
        size_t n = 0;
        const char* q = p + 1;
        for (; *q; q++) {
            if (*q == '\'') { if (q[1] != '\'') break; q++; }
            if (n < sizeof(t) - 1) t[n++] = *q;
        }
        if (*q != '\'' || q[1] != '!') return fail(in, "a ' is missing");
        int s = book_find_sheet(in->b, t, n);
        if (s < 0) return fail(in, "there is no such sheet");
        in->p = q + 2;
        node_t* x = reference(in, s);
        return x ? x : fail(in, "a cell is missing after the sheet's name");
    }
    if (isdigit((unsigned char)*p) || *p == '.' || (*p == ',' && in->sep == ';')) {
        node_t* x = *p != '.' ? reference(in, -1) : NULL;            /* (2:5) */
        if (!x) x = number(in);
        return x ? x : fail(in, "not something a formula can have");
    }
    if (*p == '$' || name_byte((unsigned char)*p)) {
        size_t n = 0;
        while (name_byte((unsigned char)p[n])) n++;
        if (n && p[n] == '!') {
            int s = book_find_sheet(in->b, p, n);
            if (s < 0) return fail(in, "there is no such sheet");
            in->p += n + 1;
            node_t* x = reference(in, s);
            return x ? x : fail(in, "a cell is missing after the sheet's name");
        }
        if (n && p[n] == '(') { in->p += n; return call(in, p, n); }
        node_t* x = reference(in, -1);
        if (x) return x;
        if (!n) return fail(in, "not the name of a cell");
        in->p += n;
        static const char* const T[] = { "TRUE", "VRAI", "WAHR", "VERO", "FALSE", "FAUX", "FALSCH", "FALSO" };
        for (int i = 0; i < 8; i++) if (strlen(T[i]) == n && !strncasecmp(T[i], p, n)) { x = node(N_BOOL, 0); x->num = i < 4; return x; }
        x = node(N_NAME, 0);
        x->str = need_str(p, n);
        return x;
    }
    return fail(in, *p ? "not something a formula can have" : "something is missing at the end");
}

static node_t* postfix(in_t* in) {
    node_t* x = primary(in);
    while (x) {
        space(in);
        if (*in->p != '%') break;
        in->p++;
        node_t* y = node(N_PERCENT, 1);
        y->a[0] = x;
        x = y;
    }
    return x;
}
static node_t* unary(in_t* in) {
    space(in);
    if (*in->p == '-' || *in->p == '+') {
        int minus = *in->p++ == '-';
        if (++in->depth > 200) return fail(in, "too long");
        node_t* a = unary(in);
        in->depth--;
        if (!a) return NULL;
        node_t* x = node(minus ? N_NEG : N_PLUS, 1);
        x->a[0] = a;
        return x;
    }
    return postfix(in);
}

static const struct { const char* s; uint8_t level, op; } OPS[] = {          /* (the longer ones first) */
    { "<>", 0, O_NE }, { "<=", 0, O_LE }, { ">=", 0, O_GE }, { "=", 0, O_EQ }, { "<", 0, O_LT }, { ">", 0, O_GT },
    { "&", 1, O_CAT }, { "+", 2, O_ADD }, { "-", 2, O_SUB }, { "*", 3, O_MUL }, { "/", 3, O_DIV }, { "^", 4, O_POW },
};
static const char* op_text(int op) { for (int i = 0; i < 12; i++) if (OPS[i].op == op) return OPS[i].s; return "?"; }

static node_t* expr(in_t* in, int level) {
    if (level == 5) return unary(in);
    if (++in->depth > 200) return fail(in, "too long");
    node_t* x = expr(in, level + 1);
    in->depth--;
    while (x) {
        space(in);
        int k = 0;
        while (k < 12 && strncmp(in->p, OPS[k].s, strlen(OPS[k].s))) k++;
        if (k == 12 || OPS[k].level != level) break;
        in->p += strlen(OPS[k].s);
        if (++in->depth > 200) { formula_free(x); return fail(in, "too long"); }
        node_t* y = expr(in, level + 1);
        in->depth--;
        if (!y) { formula_free(x); return NULL; }
        node_t* z = node(N_OP, 2);
        z->op = OPS[k].op;
        z->a[0] = x;
        z->a[1] = y;
        x = z;
    }
    return x;
}

node_t* formula_parse(const book_t* b, int s, const char* text, char decimal, char* err, size_t cap, int* at) {
    (void)s;
    in_t in = { b, text, text, decimal, ',', 0, NULL, NULL };
    /* 1,5 and ; between arguments, or 1.5 and , - as it is written */
    int quoted = 0;
    for (const char* p = text; *p; p++) {
        if (*p == '"') quoted = !quoted;
        else if (*p == ';' && !quoted) in.sep = ';';
    }
    if (decimal == ',' && in.sep == ',') {                           /* (none of either: a lone 1,5 is a number) */
        const char* p = strchr(text, '(');
        if (!p) in.sep = ';';
    }
    node_t* x = expr(&in, 0);
    space(&in);
    if (x && *in.p) { fail(&in, "an operator is missing here"); formula_free(x); x = NULL; }
    if (!x) {
        if (err && cap) snprintf(err, cap, "%s", in.why ? in.why : "it cannot be read");
        if (at) *at = (int)((in.where ? in.where : in.p) - text);
    }
    return x;
}

/* ── written back ── */

typedef struct { char* s; size_t n, cap; } out_t;
static void put(out_t* o, const char* s, size_t n) {
    if (o->n + n + 1 > o->cap) {
        o->cap = (o->n + n + 1) * 2;
        o->s = (char*)realloc(o->s, o->cap);
        if (!o->s) { fputs("sheets: out of memory\n", stderr); exit(1); }
    }
    memcpy(o->s + o->n, s, n);
    o->n += n;
    o->s[o->n] = 0;
}
static void puts_(out_t* o, const char* s) { put(o, s, strlen(s)); }

static void put_sheet(out_t* o, const char* name) {
    int plain = name[0] && !isdigit((unsigned char)name[0]), r, c;
    for (const char* p = name; *p; p++) if (!name_byte((unsigned char)*p)) plain = 0;
    if (cell_parse(name, &r, &c) == (int)strlen(name)) plain = 0;
    if (plain) puts_(o, name);
    else {
        puts_(o, "'");
        for (const char* p = name; *p; p++) { if (*p == '\'') puts_(o, "'"); put(o, p, 1); }
        puts_(o, "'");
    }
    puts_(o, "!");
}
static void put_ref(out_t* o, int row, int col, int abs_r, int abs_c) {
    char t[24], c[4];
    col_name(col, c);
    snprintf(t, sizeof(t), "%s%s%s%d", abs_c ? "$" : "", c, abs_r ? "$" : "", row + 1);
    puts_(o, t);
}
static int level_of(const node_t* n) {
    if (n->kind == N_OP) for (int i = 0; i < 12; i++) if (OPS[i].op == n->op) return OPS[i].level;
    return n->kind == N_NEG || n->kind == N_PLUS ? 5 : 6;
}
static void text_of(const book_t* b, const node_t* n, char decimal, out_t* o) {
    char t[64];
    switch (n->kind) {
    case N_NUM:
        snprintf(t, sizeof(t), "%.15g", n->num);
        if (strtod(t, NULL) != n->num) snprintf(t, sizeof(t), "%.17g", n->num);
        for (char* p = t; *p; p++) if (*p == '.' && decimal == ',') *p = ','; else if (*p == 'e') *p = 'E';
        puts_(o, t);
        break;
    case N_STR:
        puts_(o, "\"");
        for (const char* p = n->str; *p; p++) { if (*p == '"') puts_(o, "\""); put(o, p, 1); }
        puts_(o, "\"");
        break;
    case N_BOOL: puts_(o, n->num ? "TRUE" : "FALSE"); break;
    case N_ERR: puts_(o, err_name(n->op)); break;
    case N_MISSING: break;
    case N_NAME: puts_(o, n->str); break;
    case N_REF: case N_AREA:
        if (n->sheet >= 0 && n->sheet < b->nsheets) put_sheet(o, b->sheet[n->sheet]->name);
        if (n->kind == N_AREA && n->r0 == 0 && n->r1 == ROWS_MAX - 1) {
            char c[4];
            if (n->abs & ABS_C0) puts_(o, "$");
            col_name(n->c0, c); puts_(o, c); puts_(o, ":");
            if (n->abs & ABS_C1) puts_(o, "$");
            col_name(n->c1, c); puts_(o, c);
            break;
        }
        if (n->kind == N_AREA && n->c0 == 0 && n->c1 == COLS_MAX - 1) {
            snprintf(t, sizeof(t), "%s%d:%s%d", n->abs & ABS_R0 ? "$" : "", n->r0 + 1, n->abs & ABS_R1 ? "$" : "", n->r1 + 1);
            puts_(o, t);
            break;
        }
        put_ref(o, n->r0, n->c0, n->abs & ABS_R0, n->abs & ABS_C0);
        if (n->kind == N_AREA) { puts_(o, ":"); put_ref(o, n->r1, n->c1, n->abs & ABS_R1, n->abs & ABS_C1); }
        break;
    case N_NEG: case N_PLUS:
        puts_(o, n->kind == N_NEG ? "-" : "+");
        text_of(b, n->a[0], decimal, o);
        break;
    case N_PERCENT: text_of(b, n->a[0], decimal, o); puts_(o, "%"); break;
    case N_PAREN: puts_(o, "("); text_of(b, n->a[0], decimal, o); puts_(o, ")"); break;
    case N_OP: {
        int l = level_of(n);
        for (int i = 0; i < 2; i++) {
            int inner = level_of(n->a[i]) < l + i;                   /* (brackets a person did not write: never needed) */
            if (i) puts_(o, op_text(n->op));
            if (inner) puts_(o, "(");
            text_of(b, n->a[i], decimal, o);
            if (inner) puts_(o, ")");
        }
        break;
    }
    case N_CALL:
        puts_(o, n->fn >= 0 ? g_fn[n->fn].name : n->str);
        puts_(o, "(");
        for (int i = 0; i < n->n; i++) { if (i) puts_(o, decimal == ',' ? ";" : ","); text_of(b, n->a[i], decimal, o); }
        puts_(o, ")");
        break;
    }
}
char* formula_text(const book_t* b, int s, const node_t* n, char decimal) {
    (void)s;
    out_t o = { 0 };
    puts_(&o, "");
    text_of(b, n, decimal, &o);
    return o.s;
}

/* ── moved ── */

static void lost(node_t* n) { n->kind = N_ERR; n->op = E_REF; n->sheet = -1; }

void formula_shift(node_t* n, int drow, int dcol) {
    if (n->kind == N_REF || n->kind == N_AREA) {
        int rows = n->kind == N_AREA && n->c0 == 0 && n->c1 == COLS_MAX - 1;
        int cols = n->kind == N_AREA && n->r0 == 0 && n->r1 == ROWS_MAX - 1;
        if (!cols) {
            if (!(n->abs & ABS_R0)) n->r0 += drow;
            if (n->kind == N_REF) n->r1 = n->r0;
            else if (!(n->abs & ABS_R1)) n->r1 += drow;
        }
        if (!rows) {
            if (!(n->abs & ABS_C0)) n->c0 += dcol;
            if (n->kind == N_REF) n->c1 = n->c0;
            else if (!(n->abs & ABS_C1)) n->c1 += dcol;
        }
        if (n->r0 > n->r1) { int t = n->r0; n->r0 = n->r1; n->r1 = t; }
        if (n->c0 > n->c1) { int t = n->c0; n->c0 = n->c1; n->c1 = t; }
        if (n->r0 < 0 || n->c0 < 0 || n->r1 >= ROWS_MAX || n->c1 >= COLS_MAX) lost(n);
        return;
    }
    for (int i = 0; i < n->n; i++) formula_shift(n->a[i], drow, dcol);
}

int formula_follow(node_t* n, int home, int s, int columns, int at, int count) {
    int did = 0;
    if (n->kind == N_REF || n->kind == N_AREA) {
        if ((n->sheet < 0 ? home : n->sheet) != s) return 0;
        int *lo = columns ? &n->c0 : &n->r0, *hi = columns ? &n->c1 : &n->r1, most = columns ? COLS_MAX : ROWS_MAX;
        if (n->kind == N_AREA && *lo == 0 && *hi == most - 1) return 0;     /* (all of them) */
        int a = *lo, b = *hi;
        if (count > 0) {
            if (a >= at) a += count;
            if (b >= at) b += count;
            if (a >= most) { lost(n); return 1; }
            if (b >= most) b = most - 1;
        } else {
            int end = at - count;                                    /* (at .. end - 1 go) */
            if (a >= at && b < end) { lost(n); return 1; }
            if (a >= end) a += count; else if (a >= at) a = at;
            if (b >= end) b += count; else if (b >= at) b = at - 1;
        }
        did = a != *lo || b != *hi;
        *lo = a;
        *hi = b;
        return did;
    }
    for (int i = 0; i < n->n; i++) did |= formula_follow(n->a[i], home, s, columns, at, count);
    return did;
}

void formula_sheets(node_t* n, int from, int to) {
    if ((n->kind == N_REF || n->kind == N_AREA) && n->sheet >= 0) {
        if (n->sheet == from) { if (to < 0) lost(n); else n->sheet = to; }
        else {
            int k = n->sheet;
            if (k > from) k--;
            if (to >= 0 && k >= to) k++;
            n->sheet = k;
        }
    }
    for (int i = 0; i < n->n; i++) formula_sheets(n->a[i], from, to);
}
void formula_home(node_t* n, int from, int to) {
    if (n->kind == N_REF || n->kind == N_AREA) {
        if (n->sheet < 0) n->sheet = from;
        if (n->sheet == to) n->sheet = -1;
    }
    for (int i = 0; i < n->n; i++) formula_home(n->a[i], from, to);
}

/* ── values ── */

val_t v_none(void) { val_t v; memset(&v, 0, sizeof(v)); return v; }
val_t v_num(double d) { val_t v = v_none(); if (isfinite(d)) { v.type = V_NUM; v.num = d; } else { v.type = V_ERR; v.err = E_NUM; } return v; }
val_t v_bool(int b) { val_t v = v_none(); v.type = V_BOOL; v.num = b != 0; return v; }
val_t v_err(int e) { val_t v = v_none(); v.type = V_ERR; v.err = (uint8_t)e; return v; }
val_t v_own(char* s) { val_t v = v_none(); v.type = V_STR; v.str = s; return v; }
val_t v_str(const char* s) { return v_own(need_str(s, strlen(s))); }
void val_free(val_t* v) {
    if (v->type == V_STR) free(v->str);
    if (v->type == V_ARR && v->arr) {
        for (int i = 0; i < v->arr->rows * v->arr->cols; i++) val_free(&v->arr->v[i]);
        free(v->arr);
    }
    *v = v_none();
}
static val_t dup(const val_t* v) { val_t c = *v; if (c.type == V_STR) c.str = need_str(v->str ? v->str : "", strlen(v->str ? v->str : "")); return c; }

int to_num(run_t* x, val_t* v, double* d) {
    char f[8];
    *d = 0;
    if (v->type == V_ERR) return v->err;
    if (v->type == V_NUM || v->type == V_BOOL) *d = v->num;
    if (v->type == V_STR && !num_parse(v->str, x->b->decimal, d, f, sizeof(f)) && !num_parse(v->str, '.', d, f, sizeof(f))) return E_VALUE;
    return 0;
}
int to_bool(val_t* v, int* b) {
    *b = 0;
    if (v->type == V_ERR) return v->err;
    if (v->type == V_NUM || v->type == V_BOOL) *b = v->num != 0;
    if (v->type == V_STR) {
        if (!strcasecmp(v->str, "true")) *b = 1;
        else if (strcasecmp(v->str, "false")) return E_VALUE;
    }
    return 0;
}
char* to_str(run_t* x, val_t* v) {
    char t[64];
    if (v->type == V_STR) return need_str(v->str, strlen(v->str));
    if (v->type == V_EMPTY) return need_str("", 0);
    if (v->type == V_BOOL) return need_str(v->num ? "TRUE" : "FALSE", v->num ? 4 : 5);
    if (v->type == V_ERR) return need_str(err_name(v->err), strlen(err_name(v->err)));
    num_general(v->num, x->b->decimal, t, sizeof(t));
    return need_str(t, strlen(t));
}

static const char* letter(const char* s, wint_t* w) {
    unsigned char c = (unsigned char)*s;
    if (c < 0x80) { *w = (wint_t)tolower(c); return s + (c != 0); }
    int n = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
    wint_t v = c & (0xFF >> (n + 1));
    for (int i = 1; i < n; i++) { if ((s[i] & 0xC0) != 0x80) { n = i; break; } v = v << 6 | (s[i] & 0x3F); }
    *w = towlower(v);
    return s + n;
}
int text_cmp(const char* a, const char* b) {
    for (;;) {
        wint_t x, y;
        a = letter(a, &x);
        b = letter(b, &y);
        if (x != y) return x < y ? -1 : 1;
        if (!x) return 0;
    }
}
int val_cmp(const val_t* a, const val_t* b) {
    val_t none = v_none();
    if (a->type == V_EMPTY && b->type == V_EMPTY) return 0;
    if (a->type == V_EMPTY) { none.type = b->type; none.str = (char*)""; a = &none; }
    else if (b->type == V_EMPTY) { none.type = a->type; none.str = (char*)""; b = &none; }
    if (a->type != b->type) return a->type < b->type ? -1 : 1;       /* (V_NUM < V_STR < V_BOOL) */
    if (a->type == V_STR) return text_cmp(a->str, b->str);
    return a->num < b->num ? -1 : a->num > b->num;
}

/* ── worked out ── */

#define DEEP 60                  /* formulas that need formulas ... : more, and those are worked out first */

static int calc(run_t* x, int s, int row, int col, cell_t* c) {
    if (!c->f || c->done == x->b->now) return 0;
    if (x->depth >= DEEP) {
        if (!x->stop) { x->stop = 1; x->want = (area_t){ s, row, col, row, col }; }
        return -1;
    }
    run_t in = { x->b, s, row, col, x->depth + 1, 0, { 0 } };
    c->busy = 1;
    val_t v = ev1(&in, c->f);
    c->busy = 0;
    if (in.stop) {
        if (!x->stop) { x->stop = 1; x->want = in.want; }
        val_free(&v);
        return -1;
    }
    if (c->type == V_STR) free(c->str);
    c->str = NULL;
    c->type = v.type == V_EMPTY ? V_NUM : v.type;                    /* (=A1 of an empty A1 is 0) */
    c->err = v.err;
    c->num = v.num;
    if (v.type == V_STR) c->str = v.str;
    c->done = x->b->now;
    return 0;
}
void formula_run(book_t* b, int s, int row, int col, cell_t* c) {
    if (!c->f || c->done == b->now || c->busy) return;
    area_t* todo = NULL;
    int n = 0, cap = 0;
    area_t me = { s, row, col, row, col };
    for (;;) {
        if (n == cap) {
            cap = cap ? cap * 2 : 16;
            todo = (area_t*)realloc(todo, (size_t)cap * sizeof(*todo));
            if (!todo) { fputs("sheets: out of memory\n", stderr); exit(1); }
        }
        todo[n++] = me;
        while (n) {
            me = todo[n - 1];
            cell_t* k = sheet_at(b->sheet[me.sheet], me.r0, me.c0);
            run_t x = { b, me.sheet, me.r0, me.c0, 0, 0, { 0 } };
            if (!k || calc(&x, me.sheet, me.r0, me.c0, k) == 0) { n--; continue; }
            me = x.want;
            break;
        }
        if (!n) break;
        for (int i = 0; i < n; i++) if (todo[i].sheet == me.sheet && todo[i].r0 == me.r0 && todo[i].c0 == me.c0) {
            cell_t* k = sheet_at(b->sheet[me.sheet], me.r0, me.c0);  /* (it needs itself, the long way round) */
            if (k->type == V_STR) free(k->str);
            k->str = NULL;
            k->type = V_ERR;
            k->err = E_CIRC;
            k->done = b->now;
            me = todo[n - 1];
            n--;
            break;
        }
    }
    free(todo);
}

const cell_t* cell_ready(run_t* x, int s, int row, int col) {
    static const cell_t circ = { 0, 0, V_ERR, E_CIRC, 0, 0, 0, NULL, NULL };
    cell_t* c = sheet_at(x->b->sheet[s], row, col);
    if (!c || !c->f) return c;
    if (c->busy) return &circ;
    if (calc(x, s, row, col, c)) return &circ;                       /* (x->stop: nobody keeps it) */
    return c;
}
void cell_val(const cell_t* c, val_t* v) {
    *v = v_none();
    if (!c) return;
    v->type = c->type;
    v->err = c->err;
    v->num = c->num;
    v->str = c->str;
}

/* a range where one value is wanted: the one beside the formula */
void one(run_t* x, val_t* v) {
    if (v->type == V_ARR) {
        val_t t = v->arr->rows && v->arr->cols ? dup(&v->arr->v[0]) : v_none();
        val_free(v);
        *v = t;
    } else if (v->type == V_REF) {
        area_t a = v->ref;
        int r = a.r0, c = a.c0;
        if (a.r0 != a.r1 || a.c0 != a.c1) {
            if (a.c0 == a.c1 && x->row >= a.r0 && x->row <= a.r1) r = x->row;
            else if (a.r0 == a.r1 && x->col >= a.c0 && x->col <= a.c1) c = x->col;
            else { *v = v_err(E_VALUE); return; }
        }
        val_t t;
        cell_val(cell_ready(x, a.sheet, r, c), &t);
        *v = dup(&t);
    }
}
val_t ev1(run_t* x, const node_t* n) { val_t v = ev(x, n, 0); one(x, &v); return v; }

static val_t operate(run_t* x, int op, val_t* a, val_t* b) {
    if (a->type == V_ERR) return v_err(a->err);
    if (b->type == V_ERR) return v_err(b->err);
    if (op <= O_GE) {
        int c = val_cmp(a, b);
        return v_bool(op == O_EQ ? !c : op == O_NE ? c : op == O_LT ? c < 0 : op == O_GT ? c > 0 : op == O_LE ? c <= 0 : c >= 0);
    }
    if (op == O_CAT) {
        char *s = to_str(x, a), *t = to_str(x, b);
        size_t n = strlen(s), m = strlen(t);
        char* r = (char*)need(n + m + 1);
        memcpy(r, s, n);
        memcpy(r + n, t, m);
        free(s);
        free(t);
        return v_own(r);
    }
    double p, q;
    int e = to_num(x, a, &p);
    if (!e) e = to_num(x, b, &q);
    if (e) return v_err(e);
    switch (op) {
    case O_ADD: case O_SUB: {
        double r = op == O_ADD ? p + q : p - q;
        /* (0.3 - 0.2 - 0.1 is 0, as in other programs: what is left is far under what went in) */
        if (r && fabs(r) < (fabs(p) > fabs(q) ? fabs(p) : fabs(q)) * 1e-15) r = 0;
        return v_num(r);
    }
    case O_MUL: return v_num(p * q);
    case O_DIV: return q == 0 ? v_err(E_DIV0) : v_num(p / q);
    default: return p == 0 && q < 0 ? v_err(E_DIV0) : p == 0 && q == 0 ? v_err(E_NUM) : v_num(pow(p, q));
    }
}

static int size_of(run_t* x, val_t* v, mat_t* m) {
    memset(m, 0, sizeof(*m));
    m->x = x;
    m->v = *v;
    m->rows = m->cols = 1;
    if (v->type == V_ARR) { m->rows = v->arr->rows; m->cols = v->arr->cols; }
    if (v->type == V_REF) { m->rows = v->ref.r1 - v->ref.r0 + 1; m->cols = v->ref.c1 - v->ref.c0 + 1; }
    m->used_rows = m->rows;
    m->used_cols = m->cols;
    if (v->type == V_REF) {
        const sheet_t* s = x->b->sheet[v->ref.sheet];
        if (v->ref.r0 + m->used_rows > s->rows) m->used_rows = s->rows > v->ref.r0 ? s->rows - v->ref.r0 : 0;
        if (v->ref.c0 + m->used_cols > s->cols) m->used_cols = s->cols > v->ref.c0 ? s->cols - v->ref.c0 : 0;
    }
    return 0;
}
int mat_open(run_t* x, const node_t* n, mat_t* m) {
    val_t v = ev(x, n, 1);
    size_of(x, &v, m);
    return v.type == V_ERR ? v.err : 0;
}
void mat_at(mat_t* m, int r, int c, val_t* v) {
    if (r < 0 || c < 0 || r >= m->rows || c >= m->cols) { *v = v_err(E_NA); return; }
    if (m->v.type == V_ARR) *v = m->v.arr->v[r * m->cols + c];
    else if (m->v.type == V_REF) cell_val(cell_ready(m->x, m->v.ref.sheet, m->v.ref.r0 + r, m->v.ref.c0 + c), v);
    else *v = m->v;
}
void mat_close(mat_t* m) { val_free(&m->v); }

/* an operator over ranges (in SUMPRODUCT and the like): each with each */
static val_t over(run_t* x, int op, val_t* a, val_t* b) {
    mat_t p, q;
    size_of(x, a, &p);
    size_of(x, b, &q);
    int rows = p.rows > q.rows ? p.rows : q.rows, cols = p.cols > q.cols ? p.cols : q.cols;
    /* (whole columns: only as far as something is there) */
    int ur = p.rows == 1 ? q.used_rows : q.rows == 1 ? p.used_rows : p.used_rows > q.used_rows ? p.used_rows : q.used_rows;
    int uc = p.cols == 1 ? q.used_cols : q.cols == 1 ? p.used_cols : p.used_cols > q.used_cols ? p.used_cols : q.used_cols;
    if (rows > ur && ur > 0) rows = ur;
    if (cols > uc && uc > 0) cols = uc;
    if ((double)rows * cols > 4e6) return v_err(E_VALUE);
    val_t v = v_none();
    v.type = V_ARR;
    v.arr = (arr_t*)need(sizeof(arr_t) + (size_t)rows * (size_t)cols * sizeof(val_t));
    v.arr->rows = rows;
    v.arr->cols = cols;
    for (int r = 0; r < rows && !x->stop; r++) for (int c = 0; c < cols; c++) {
        val_t s, t;
        mat_at(&p, p.rows == 1 ? 0 : r, p.cols == 1 ? 0 : c, &s);
        mat_at(&q, q.rows == 1 ? 0 : r, q.cols == 1 ? 0 : c, &t);
        v.arr->v[r * cols + c] = operate(x, op, &s, &t);
    }
    return v;
}

val_t ev(run_t* x, const node_t* n, int arrays) {
    if (x->stop) return v_err(E_VALUE);
    switch (n->kind) {
    case N_NUM: return v_num(n->num);
    case N_STR: return v_str(n->str);
    case N_BOOL: return v_bool(n->num != 0);
    case N_ERR: return v_err(n->op);
    case N_MISSING: return v_none();
    case N_NAME: return v_err(E_NAME);
    case N_PAREN: return ev(x, n->a[0], arrays);
    case N_REF: case N_AREA: {
        val_t v = v_none();
        v.type = V_REF;
        v.ref = (area_t){ n->sheet < 0 ? x->s : n->sheet, n->r0, n->c0, n->r1, n->c1 };
        return v.ref.sheet < x->b->nsheets ? v : v_err(E_REF);
    }
    case N_PLUS: return ev(x, n->a[0], arrays);
    case N_NEG: case N_PERCENT: case N_OP: {
        val_t a = ev(x, n->a[0], arrays), b = n->kind == N_OP ? ev(x, n->a[1], arrays) : v_num(n->kind == N_NEG ? -1 : 100);
        int op = n->kind == N_OP ? n->op : n->kind == N_NEG ? O_MUL : O_DIV;
        int wide = arrays && ((a.type == V_REF && (a.ref.r0 != a.ref.r1 || a.ref.c0 != a.ref.c1)) || a.type == V_ARR ||
                              (b.type == V_REF && (b.ref.r0 != b.ref.r1 || b.ref.c0 != b.ref.c1)) || b.type == V_ARR);
        val_t r;
        if (wide) r = over(x, op, &a, &b);
        else { one(x, &a); one(x, &b); r = operate(x, op, &a, &b); }
        val_free(&a);
        val_free(&b);
        return r;
    }
    case N_CALL: {
        val_t r = v_err(E_NAME);
        if (n->fn >= 0) g_fn[n->fn].run(x, n, &r);
        if (r.type == V_NUM && !isfinite(r.num)) r = v_err(E_NUM);
        if (!arrays && r.type == V_ARR) one(x, &r);
        return r;
    }
    }
    return v_err(E_VALUE);
}

int each_num(run_t* x, const node_t* n, int from, num_fn f, void* ctx) {
    for (int i = from; i < n->n && !x->stop; i++) {
        if (n->a[i]->kind == N_MISSING) { f(ctx, 0); continue; }
        val_t v = ev(x, n->a[i], 1);
        int e = 0;
        if (v.type == V_REF) {
            const sheet_t* s = x->b->sheet[v.ref.sheet];
            int r1 = v.ref.r1 < s->rows ? v.ref.r1 : s->rows - 1;
            for (int r = v.ref.r0; r <= r1 && !e && !x->stop; r++) {
                const row_t* b = s->block[r / ROW_BLOCK];
                if (!b) { r |= ROW_BLOCK - 1; continue; }
                const row_t* w = &b[r % ROW_BLOCK];
                uint32_t lo = 0, hi = w->n;
                while (lo < hi) { uint32_t m = (lo + hi) / 2; if (w->c[m].col < v.ref.c0) lo = m + 1; else hi = m; }
                for (; lo < w->n && w->c[lo].col <= v.ref.c1; lo++) {
                    const cell_t* c = w->c[lo].f ? cell_ready(x, v.ref.sheet, r, w->c[lo].col) : &w->c[lo];
                    if (x->stop) break;
                    if (c->type == V_ERR) { e = c->err; break; }
                    if (c->type == V_NUM) f(ctx, c->num);
                }
            }
        } else if (v.type == V_ARR) {
            for (int k = 0; k < v.arr->rows * v.arr->cols && !e; k++) {
                if (v.arr->v[k].type == V_ERR) e = v.arr->v[k].err;
                else if (v.arr->v[k].type == V_NUM) f(ctx, v.arr->v[k].num);
            }
        } else {
            double d;
            e = to_num(x, &v, &d);
            if (!e) f(ctx, d);
        }
        val_free(&v);
        if (e) return e;
    }
    return 0;
}

int formula_moved(node_t* n, int home, area_t from, int s, int drow, int dcol) {
    int did = 0;
    if (n->kind == N_REF || n->kind == N_AREA) {
        if ((n->sheet < 0 ? home : n->sheet) != from.sheet || n->r0 < from.r0 || n->r1 > from.r1 || n->c0 < from.c0 || n->c1 > from.c1) return 0;
        n->r0 += drow; n->r1 += drow;
        n->c0 += dcol; n->c1 += dcol;
        if (n->r0 < 0 || n->c0 < 0 || n->r1 >= ROWS_MAX || n->c1 >= COLS_MAX) lost(n);
        else if (s != from.sheet) n->sheet = s;
        return 1;
    }
    for (int i = 0; i < n->n; i++) did |= formula_moved(n->a[i], home, from, s, drow, dcol);
    return did;
}

const char* formula_format(const book_t* b, int s, const node_t* n) {
    switch (n->kind) {
    case N_REF: case N_AREA: return book_style_at(b, n->sheet < 0 ? s : n->sheet, n->r0, n->c0)->fmt;
    case N_PAREN: case N_NEG: case N_PLUS: return formula_format(b, s, n->a[0]);
    case N_PERCENT: return "0%";
    case N_OP: {
        if (n->op != O_ADD && n->op != O_SUB && n->op != O_MUL && n->op != O_DIV) return "";
        const char *l = formula_format(b, s, n->a[0]), *r = formula_format(b, s, n->a[1]);
        int dl = fmt_is_date(l), dr = fmt_is_date(r);
        if (n->op == O_ADD) return *l ? l : r;
        if (n->op == O_SUB) return dl && dr ? "" : l;
        return dl || dr || strchr(l, '%') || (n->op == O_DIV && *r) ? "" : *l ? l : strchr(r, '%') || dr ? "" : r;
    }
    case N_CALL: {
        if (n->fn < 0) return "";
        static const char* const AS[][2] = { { "TODAY", "yyyy-mm-dd" }, { "DATE", "yyyy-mm-dd" }, { "EDATE", "yyyy-mm-dd" }, { "EOMONTH", "yyyy-mm-dd" }, { "WORKDAY", "yyyy-mm-dd" },
            { "NOW", "yyyy-mm-dd hh:mm" }, { "TIME", "hh:mm" }, { "PMT", "#,##0.00" }, { "PV", "#,##0.00" }, { "FV", "#,##0.00" }, { "NPV", "#,##0.00" }, { "IPMT", "#,##0.00" },
            { "PPMT", "#,##0.00" }, { "RATE", "0.00%" }, { "IRR", "0.00%" } };
        for (size_t i = 0; i < sizeof(AS) / sizeof(AS[0]); i++) if (!strcmp(g_fn[n->fn].name, AS[i][0])) return AS[i][1];
        static const char* const SAME[] = { "SUM", "MIN", "MAX", "AVERAGE", "MEDIAN", "SMALL", "LARGE", "ROUND", "SUMIF", "ABS", "INDEX" };
        for (size_t i = 0; i < sizeof(SAME) / sizeof(SAME[0]); i++) if (!strcmp(g_fn[n->fn].name, SAME[i])) return formula_format(b, s, n->a[0]);
        if (!strcmp(g_fn[n->fn].name, "IF") || !strcmp(g_fn[n->fn].name, "SUMIFS")) return formula_format(b, s, n->a[g_fn[n->fn].name[0] == 'I']);
        return "";
    }
    }
    return "";
}
