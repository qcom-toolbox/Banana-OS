/* SPDX-License-Identifier: GPL-3.0-or-later */
/* cxref [-cs] [-o FILE] [-w COLUMNS] [-D NAME[=VALUE]] [-I FOLDER] [-U NAME] FILE...
 * every name of a C program: in which files and functions it is, and on which
 * lines; a "*" before those that declare it. The #if's are followed, with what
 * the files themselves, -D and -U say; the headers are not read (name them
 * too), and macros are not replaced by what they stand for. */
#include "tools.h"
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void* more(void* p, size_t n) {
    if (!(p = realloc(p, n))) { fputs("cxref: no memory\n", stderr); exit(1); }
    return p;
}
static char* copy(const char* s, size_t n) {
    char* p = (char*)more(NULL, n + 1);
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}
static int id_char(int c) { return isalnum((unsigned char)c) || c == '_' || c == '$' || (c & 0x80); }
static int in(const char* list, const char* s, size_t n) {          /* a word of the list, which has a space at each end */
    for (const char* p = list; (p = strchr(p, ' ')) && p[1]; p++) if (!strncmp(p + 1, s, n) && p[1 + n] == ' ') return 1;
    return 0;
}

/* ── what was found ────────────────────────────────────────────────── */

typedef struct { const char *name, *file, *func; int line, declares; } ref_t;
static ref_t* g_r;
static size_t g_n, g_cap;
static const char *g_file, *g_func;

static void ref(const char* s, size_t n, int line, int declares) {
    static const char KEY[] = " auto break case char const continue default do double else enum extern float for goto if inline int long register restrict return "
        "short signed sizeof static struct switch typedef union unsigned void volatile while _Bool _Complex _Imaginary _Alignas _Alignof _Atomic _Generic "
        "_Noreturn _Static_assert _Thread_local defined __attribute__ __extension__ ";
    if (!n || isdigit((unsigned char)*s) || in(KEY, s, n)) return;
    if (g_n == g_cap) g_r = (ref_t*)more(g_r, (g_cap = g_cap ? g_cap * 2 : 1024) * sizeof(ref_t));
    g_r[g_n++] = (ref_t){ copy(s, n), g_file, g_func, line, declares };
}

/* ── the #if's ─────────────────────────────────────────────────────── */

typedef struct { char *name, *is; int call, set, busy; } macro_t;    /* call: with (...), its value is not known here; busy: it is being looked at */
static macro_t* g_m;
static size_t g_mn, g_given;                                        /* given: those of -D and -U, which each file begins with */

static void define(const char* s, size_t n, const char* is, size_t isn, int call, int set) {
    g_m = (macro_t*)more(g_m, (g_mn + 1) * sizeof(macro_t));
    g_m[g_mn++] = (macro_t){ copy(s, n), copy(is, isn), call, set, 0 };
}
static macro_t* macro(const char* s, size_t n) {
    for (size_t i = g_mn; i--;) if (strlen(g_m[i].name) == n && !memcmp(g_m[i].name, s, n)) return g_m[i].set ? &g_m[i] : NULL;
    return NULL;
}

typedef struct { const char* p; int depth, unknown, uses, line; } expr_t;
static long long term(expr_t* e);
static const char* gap(const char* p) {
    for (;;) {
        if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\f' || *p == '\v') p++;
        else if (*p == '\\' && (p[1] == '\n' || (p[1] == '\r' && p[2] == '\n'))) p += p[1] == '\r' ? 3 : 2;
        else if (*p == '/' && p[1] == '*') { const char* q = strstr(p + 2, "*/"); p = q ? q + 2 : p + strlen(p); }
        else return p;
    }
}
static int level(const char* p, int* n) {
    static const struct { char op[3]; char n, level; } OP[] = { { "||", 2, 1 }, { "&&", 2, 2 }, { "==", 2, 6 }, { "!=", 2, 6 }, { "<=", 2, 7 }, { ">=", 2, 7 },
        { "<<", 2, 8 }, { ">>", 2, 8 }, { "|", 1, 3 }, { "^", 1, 4 }, { "&", 1, 5 }, { "<", 1, 7 }, { ">", 1, 7 }, { "+", 1, 9 }, { "-", 1, 9 }, { "*", 1, 10 }, { "/", 1, 10 }, { "%", 1, 10 } };
    for (size_t i = 0; i < sizeof(OP) / sizeof(OP[0]); i++) if (!strncmp(p, OP[i].op, (size_t)OP[i].n)) { *n = OP[i].n; return OP[i].level; }
    return 0;
}
static long long binary(expr_t* e, int least) {
    long long a = term(e);
    for (int n, l; l = level(e->p = gap(e->p), &n), l && l >= least;) {
        char op = *e->p, two = n == 2 ? e->p[1] : 0;
        e->p += n;
        long long b = binary(e, l + 1);
        unsigned long long x = (unsigned long long)a, y = (unsigned long long)b;
        switch (op) {
        case '|': a = two ? a || b : a | b; break;
        case '&': a = two ? a && b : a & b; break;
        case '^': a ^= b; break;
        case '=': a = a == b; break;
        case '!': a = a != b; break;
        case '<': a = two == '<' ? (b >= 0 && b < 64 ? (long long)(x << b) : 0) : two ? a <= b : a < b; break;
        case '>': a = two == '>' ? (b >= 0 && b < 64 ? a >> b : 0) : two ? a >= b : a > b; break;
        case '+': a = (long long)(x + y); break;
        case '-': a = (long long)(x - y); break;
        case '*': a = (long long)(x * y); break;
        case '/': a = b && !(a == LLONG_MIN && b == -1) ? a / b : 0; break;
        case '%': a = b && b != -1 ? a % b : 0; break;
        }
    }
    return a;
}
static long long choice(expr_t* e) {
    long long a = binary(e, 1);
    if (*(e->p = gap(e->p)) != '?') return a;
    e->p++;
    long long b = choice(e), c = 0;
    if (*(e->p = gap(e->p)) == ':') { e->p++; c = choice(e); }
    return a ? b : c;
}
static long long term(expr_t* e) {
    const char* p = e->p = gap(e->p);
    long long v = 0;
    if (++e->depth > 200) { e->unknown = 1; e->p += strlen(e->p); }
    else if (*p == '!' || *p == '-' || *p == '+' || *p == '~') {
        e->p++;
        v = term(e);
        v = *p == '!' ? !v : *p == '-' ? (long long)(0 - (unsigned long long)v) : *p == '~' ? ~v : v;
    } else if (*p == '(') {
        e->p++;
        v = choice(e);
        if (*(e->p = gap(e->p)) == ')') e->p++;
    } else if (isdigit((unsigned char)*p)) {
        char* end;
        v = (long long)strtoull(p, &end, 0);
        while (id_char(*end)) end++;
        e->p = end;
    } else if (*p == '\'') {
        v = p[1] == '\\' ? p[2] : p[1];
        for (p++; *p && *p != '\'' && *p != '\n'; p++) if (*p == '\\' && p[1]) p++;
        e->p = *p == '\'' ? p + 1 : p;
    } else if (id_char(*p)) {
        size_t n = 0;
        while (id_char(p[n])) n++;
        e->p = p + n;
        if (n == 7 && !memcmp(p, "defined", 7)) {
            const char* q = gap(e->p);
            int b = *q == '(';
            if (b) q = gap(q + 1);
            for (n = 0; id_char(q[n]); n++) { }
            if (e->uses) ref(q, n, e->line, 0);
            v = macro(q, n) != NULL;
            e->p = gap(q + n);
            if (b && *e->p == ')') e->p++;
        } else {
            macro_t* m = macro(p, n);
            if (e->uses) ref(p, n, e->line, 0);
            if (m && m->busy) { }                               /* (#define X X: a name, 0 here) */
            else if (m && !m->call) { expr_t in_it = { m->is, e->depth, 0, 0, 0 }; m->busy = 1; v = choice(&in_it); m->busy = 0; e->unknown |= in_it.unknown; }
            else if (m || *gap(e->p) == '(') {                                 /* (what it makes is not known here) */
                int k = 0;
                e->unknown = 1;
                for (e->p = gap(e->p); *e->p && *e->p != '\n'; e->p++) { k += (*e->p == '(') - (*e->p == ')'); if (k <= 0) { e->p += *e->p == ')'; break; } }
            }
        }
    } else if (*p && *p != '\n' && *p != ')') e->p++;
    e->depth--;
    return v;
}

/* ── the words of the file ─────────────────────────────────────────── */

typedef struct { const char* s; int n, line; char kind; } tok_t;    /* kind: 'a' a name, '0' a number or a string, or the sign itself; 0: the end */
static tok_t* g_t;
static size_t g_tn, g_tcap;
static void token(const char* s, size_t n, int line, char kind) {
    if (g_tn == g_tcap) g_t = (tok_t*)more(g_t, (g_tcap = g_tcap ? g_tcap * 2 : 4096) * sizeof(tok_t));
    g_t[g_tn++] = (tok_t){ s, (int)n, line, kind };
}
static const char* quoted(const char* p) {
    char q = *p++;
    while (*p && *p != q && *p != '\n') p += *p == '\\' && p[1] ? 2 : 1;
    return *p == q ? p + 1 : p;
}

/* #define's line: its name, what it uses */
static void defines(const char* p, const char* end, int line) {
    size_t n = 0, an = 0;
    const char *s = p, *args = NULL;
    while (id_char(p[n])) n++;
    if (!n) return;
    ref(s, n, line, 1);
    p += n;
    if (*p == '(') { args = ++p; while (p < end && *p != ')') p++; an = (size_t)(p - args); p += p < end; }
    p = gap(p);
    define(s, n, p, p < end ? (size_t)(end - p) : 0, args != NULL, 1);
    for (; p < end; line += *p == '\n', p++) {
        if (*p == '"' || *p == '\'') { p = quoted(p) - 1; continue; }
        if (*p == '/' && p[1] == '*') { const char* q = strstr(p + 2, "*/"); for (q = q && q < end ? q + 1 : end - 1; p < q; p++) line += *p == '\n'; continue; }
        if (*p == '/' && p[1] == '/') break;
        if (!id_char(*p)) continue;
        for (n = 0; id_char(p[n]); n++) { }
        int mine = 0;                                       /* (its own arguments are no names of the program) */
        for (const char* a = args; a && a < args + an;) {
            size_t k = 0;
            while (!id_char(*a) && a < args + an) a++;
            while (a + k < args + an && id_char(a[k])) k++;
            mine |= k == n && !memcmp(a, p, n);
            a += k;
        }
        if (!mine && p[n] != '"' && p[n] != '\'') ref(p, n, line, 0);
        p += n - 1;
    }
}

#define IFS 64
static void words(const char* text) {
    struct { int on, was, done; } ifs[IFS];                 /* this part is read; what is around it was; a part of it has been */
    int depth = 0, on = 1, line = 1, bol = 1;
    g_tn = 0;
    for (const char* p = text; *p;) {
        if (*p == '\n') { line++; bol = 1; p++; continue; }
        if (isspace((unsigned char)*p) || (*p == '\\' && (p[1] == '\n' || p[1] == '\r'))) { p++; continue; }
        if (*p == '/' && p[1] == '/') { while (*p && *p != '\n') { if (*p == '\\' && p[1] == '\n') { line++; p++; } p++; } continue; }
        if (*p == '/' && p[1] == '*') {
            const char* e = strstr(p + 2, "*/");
            for (e = e ? e + 2 : p + strlen(p); p < e; p++) line += *p == '\n';
            continue;
        }
        if (*p == '#' && bol) {
            const char *w = gap(p + 1), *e = p, *q;
            int first = line;
            size_t n = 0;
            while (*e && *e != '\n') {                      /* to where the line ends, comments and "\" lines counted */
                if (*e == '/' && e[1] == '*') { const char* c = strstr(e + 2, "*/"); for (c = c ? c + 2 : e + strlen(e); e < c; e++) line += *e == '\n'; continue; }
                if (*e == '"') { e = quoted(e); continue; }
                if (*e == '\\' && (e[1] == '\n' || (e[1] == '\r' && e[2] == '\n'))) { line++; e += e[1] == '\r' ? 3 : 2; continue; }
                e++;
            }
            while (w + n < e && id_char(w[n])) n++;
            q = gap(w + n);
#define IS(x) (n == sizeof(x) - 1 && !memcmp(w, x, sizeof(x) - 1))
            if (IS("if") || IS("ifdef") || IS("ifndef")) {
                int yes = 0;
                if (on) {
                    if (IS("if")) { expr_t x = { q, 0, 0, 1, first }; yes = choice(&x) != 0 || x.unknown; }
                    else { size_t k = 0; while (id_char(q[k])) k++; ref(q, k, first, 0); yes = (macro(q, k) != NULL) == IS("ifdef"); }
                }
                if (depth < IFS) { ifs[depth].was = on; ifs[depth].done = yes; ifs[depth].on = yes; on = on && yes; }
                depth++;
            } else if ((IS("elif") || IS("else")) && depth && depth <= IFS) {
                int yes = ifs[depth - 1].was && !ifs[depth - 1].done;
                if (yes && IS("elif")) { expr_t x = { q, 0, 0, 1, first }; yes = choice(&x) != 0 || x.unknown; }
                on = yes;
                ifs[depth - 1].done |= yes;
            } else if (IS("endif") && depth) { if (--depth < IFS) on = ifs[depth].was; }
            else if (on && IS("define")) defines(q, e, first);
            else if (on && IS("undef")) { size_t k = 0; while (id_char(q[k])) k++; ref(q, k, first, 0); define(q, k, "", 0, 0, 0); }
#undef IS
            p = e;
            continue;
        }
        bol = 0;
        const char* s = p;
        char kind = *p;
        if (*p == '"' || *p == '\'') { p = quoted(p); kind = '0'; for (const char* c = s; c < p; c++) line += *c == '\n'; }
        else if (isdigit((unsigned char)*p) || (*p == '.' && isdigit((unsigned char)p[1]))) { while (id_char(*p) || *p == '.' || ((*p == '+' || *p == '-') && strchr("eEpP", p[-1]))) p++; kind = '0'; }
        else if (id_char(*p)) {
            while (id_char(*p)) p++;
            if ((*p == '"' || *p == '\'') && p - s <= 2) continue;              /* (L"...") */
            kind = 'a';
        } else p++;
        if (on) token(s, (size_t)(p - s), line, kind);
    }
    for (int i = 0; i < 4; i++) token("", 0, line, 0);      /* (a few ends, to look ahead) */
}

/* ── which of them declare ─────────────────────────────────────────── */

static size_t g_at;
#define T (&g_t[g_at])
#define AT(i) (g_at + (i) < g_tn ? &g_t[g_at + (i)] : &g_t[g_tn - 1])
static void step(void) { if (T->kind) g_at++; }
static int word(const tok_t* t, const char* list) { return t->kind == 'a' && in(list, t->s, (size_t)t->n); }
static const char TYPE[] = " auto char const double extern float inline int long register restrict short signed static typedef unsigned void volatile _Bool _Complex _Imaginary "
                           "_Atomic _Noreturn _Thread_local __inline __inline__ __extension__ __const __volatile__ __restrict __signed__ __thread ";
static const char BOX[] = " struct union enum ";
static const char WITH[] = " __attribute__ _Alignas __declspec typeof __typeof__ __typeof __asm__ asm __asm ";
static void use(int declares) { ref(T->s, (size_t)T->n, T->line, declares); step(); }

/* what is used up to the end of this (...), [...] or {...}, or to one of the signs in `stop`, which is not passed */
static void uses(const char* stop) {
    int k = 0;
    for (; T->kind; ) {
        char c = T->kind;
        if (!k && c != 'a' && c != '0' && strchr(stop, c)) return;
        if (c == '(' || c == '[' || c == '{') k++;
        else if ((c == ')' || c == ']' || c == '}') && --k < 0) return;
        if (c == 'a') use(0); else step();
    }
}
static void group(void) { step(); uses(""); step(); }       /* from "(" to past its ")" */

static int g_deep;
static void declaration(int where);
enum { OUTSIDE, INSIDE, MEMBER, ARGUMENT };

/* a name with its "*", [...] and (...); `func`: where to say that it is a function with a body */
static void declarator(int where, int* func) {
    if (++g_deep > 300) { uses(",;"); g_deep--; return; }
    while (T->kind == '*' || T->kind == '^' || word(T, TYPE)) step();
    while (word(T, WITH)) { step(); if (T->kind == '(') group(); }
    if (T->kind == '(' && (AT(1)->kind == '*' || AT(1)->kind == '(' || AT(1)->kind == '^' || (AT(1)->kind == 'a' && !word(AT(1), TYPE) && !word(AT(1), BOX) && where != ARGUMENT))) {
        step();
        declarator(where, func);
        if (T->kind == ')') step();
    } else if (T->kind == 'a' && !word(T, BOX)) {
        const tok_t* name = T;
        use(1);
        if (func && T->kind == '(') {                       /* its (...), then "{" or the types of old C: a function */
            size_t i = g_at;
            int k = 0;
            do { k += (g_t[i].kind == '(') - (g_t[i].kind == ')'); i++; } while (g_t[i].kind && k > 0);
            while (word(&g_t[i], WITH)) { i++; if (g_t[i].kind == '(') { k = 0; do { k += (g_t[i].kind == '(') - (g_t[i].kind == ')'); i++; } while (g_t[i].kind && k > 0); } }
            if (g_t[i].kind == '{' || word(&g_t[i], TYPE) || word(&g_t[i], BOX) || (g_t[i].kind == 'a' && g_t[i + 1].kind != '(')) { *func = 1; g_func = copy(name->s, (size_t)name->n); }
        }
    }
    for (;;) {
        if (T->kind == '[') group();
        else if (T->kind == '(') {
            step();
            while (T->kind && T->kind != ')') {
                size_t was = g_at;
                if (T->kind == '.') { step(); continue; }
                declaration(ARGUMENT);
                if (T->kind == ',') step();
                else if (g_at == was) step();
            }
            step();
        } else if (word(T, WITH)) { step(); if (T->kind == '(') group(); }
        else break;
    }
    g_deep--;
}

/* a declaration, from its first word to past its ";" (an argument: to its "," or ")") */
static void declaration(int where) {
    int typed = 0, func = 0;
    if (++g_deep > 300) { uses(",;"); g_deep--; return; }
    for (;;) {
        if (word(T, TYPE)) { typed |= !word(T, " const extern inline register restrict static typedef volatile _Noreturn _Thread_local __extension__ __inline __inline__ __const __thread "); step(); }
        else if (word(T, WITH)) { typed |= T->s[0] == 't' || !strncmp(T->s, "__typeof", 8); step(); if (T->kind == '(') group(); }
        else if (word(T, BOX)) {
            int is_enum = T->s[0] == 'e';
            typed = 1;
            step();
            while (word(T, WITH)) { step(); if (T->kind == '(') group(); }
            if (T->kind == 'a') use(AT(1)->kind == '{' || (AT(1)->kind == ';' && where != ARGUMENT));
            if (T->kind != '{') continue;
            step();
            while (T->kind && T->kind != '}') {
                if (!is_enum) { size_t was = g_at; declaration(MEMBER); if (g_at == was) step(); continue; }
                if (T->kind == 'a') use(1);
                uses(",");
                if (T->kind == ',') step();
                else if (T->kind != '}' && T->kind) step();
            }
            step();
        } else if (T->kind == 'a' && !typed && (where == ARGUMENT || (AT(1)->kind != '(' || (AT(2)->kind == '*' && where != OUTSIDE)) ) && !(where == OUTSIDE && strchr("=;,[", AT(1)->kind) && AT(1)->kind)) { typed = 1; use(0); }
        else break;
    }
    for (;;) {
        declarator(where, where == OUTSIDE ? &func : NULL);
        if (where == ARGUMENT) { uses(","); break; }
        if (func) break;
        if (T->kind == ':') { step(); uses(",;"); }
        if (T->kind == '=') { step(); uses(",;"); }
        if (T->kind == ',') { step(); continue; }
        if (T->kind && T->kind != ';' && T->kind != '}' && T->kind != '{') uses(";{");       /* (a macro, most often) */
        if (T->kind == ';') step();
        break;
    }
    g_deep--;
}

static int declares(void) {                                 /* does a statement that begins here? */
    size_t i = 1;
    if (word(T, TYPE) || word(T, BOX) || word(T, " typeof __typeof__ __typeof _Alignas ")) return 1;
    if (T->kind != 'a' || word(T, " break case continue default do else for goto if return sizeof switch while asm __asm__ _Static_assert ")) return 0;
    while (AT(i)->kind == '*' || word(AT(i), " const volatile restrict ")) i++;
    return AT(i)->kind == 'a' && !word(AT(i), " sizeof ") && (i == 1 || (AT(i + 1)->kind && strchr("=;,[(", AT(i + 1)->kind)));
}

static void body(void) {                                    /* of a function, from its "{" to past its "}" */
    int k = 0, start = 1;
    do {
        char c = T->kind;
        if (c == '{') { k++; step(); start = 1; }
        else if (c == '}') { k--; step(); start = 1; }
        else if (c == ';') { step(); start = 1; }
        else if (start && c == 'a' && AT(1)->kind == ':' && !word(T, " default ")) { use(1); step(); }
        else if (start && declares()) declaration(INSIDE);
        else if (word(T, " for ") && AT(1)->kind == '(') { step(); step(); start = 1; }
        else if (word(T, " else do default ")) { step(); if (T->kind == ':') step(); start = 1; }
        else if (word(T, " case ")) { uses(":"); step(); start = 1; }
        else if (word(T, " if while switch ") && AT(1)->kind == '(') { step(); group(); start = 1; }
        else { start = 0; if (c == '(' || c == '[') group(); else if (c == 'a') use(0); else step(); }
    } while (T->kind && k > 0);
}

static void c_file(const char* text) {
    g_mn = g_given;
    g_func = NULL;
    words(text);
    for (g_at = 0; T->kind;) {
        size_t was = g_at;
        if (T->kind == ';' || T->kind == '}') { step(); continue; }
        if (T->kind == '{') { if (g_func) body(); else group(); g_func = NULL; continue; }
        declaration(OUTSIDE);
        if (g_func) {
            while (T->kind && T->kind != '{') { size_t w = g_at; declaration(INSIDE); if (g_at == w) step(); }          /* (old C: its arguments' types) */
            if (T->kind == '{') body();
            g_func = NULL;
        }
        if (g_at == was) step();
    }
}

/* ── the table ─────────────────────────────────────────────────────── */

static int by_name(const void* a, const void* b) {
    const ref_t *x = (const ref_t*)a, *y = (const ref_t*)b;
    int c = strcmp(x->name, y->name);
    if (!c) c = strcmp(x->file, y->file);
    if (!c) c = strcmp(x->func ? x->func : "", y->func ? y->func : "");
    return c ? c : x->line - y->line;
}

static size_t column(FILE* o, size_t at, size_t to, const char* s) {
    if (at > to) { fputc('\n', o); at = 0; }
    fprintf(o, "%*s%s", (int)(to - at), "", s);
    return to + strlen(s);
}

static void table(FILE* o, size_t from, size_t width) {
    size_t w[3] = { 16, 32, 50 };
    if (g_n > from) qsort(g_r + from, g_n - from, sizeof(ref_t), by_name);
    fprintf(o, "\n%-16s%-16s%-18s%s\n\n", "NAME", "FILE", "FUNCTION", "LINE");
    if (width < 64) { w[0] = 12; w[1] = 24; w[2] = 38; }
    for (size_t i = from; i < g_n;) {
        const ref_t* r = &g_r[i];
        size_t at = column(o, 0, 0, r->name);
        at = column(o, at + 1 > w[0] ? w[0] + 1 : at, w[0], r->file);
        at = column(o, at + 1 > w[1] ? w[1] + 1 : at, w[1], r->func ? r->func : "--");
        if (at + 1 > w[2]) at = w[2] + 1;
        int first = 1;
        while (i < g_n && !strcmp(g_r[i].name, r->name) && !strcmp(g_r[i].file, r->file) && !strcmp(g_r[i].func ? g_r[i].func : "", r->func ? r->func : "")) {
            int line = g_r[i].line, d = 0;
            char b[24];
            for (; i < g_n && g_r[i].line == line && !strcmp(g_r[i].name, r->name) && !strcmp(g_r[i].file, r->file) && !strcmp(g_r[i].func ? g_r[i].func : "", r->func ? r->func : ""); i++) d |= g_r[i].declares;
            int n = snprintf(b, sizeof(b), "%s%d", d ? "*" : "", line);
            if (!first && at + 1 + (size_t)n > width) { fputc('\n', o); at = 0; first = 1; }
            if (first) at = column(o, at, w[2], b);
            else { fprintf(o, " %s", b); at += 1 + (size_t)n; }
            first = 0;
        }
        fputc('\n', o);
    }
}

static char* read_all(FILE* f) {
    size_t n = 0, cap = 65536, k;
    char* t = (char*)more(NULL, cap);
    while ((k = fread(t + n, 1, cap - 1 - n, f)) > 0) if ((n += k) + 1 == cap) t = (char*)more(t, cap *= 2);
    t[n] = 0;
    return t;
}

int cxref_main(int argc, char** argv) {
    const char* out = NULL;
    int c, together = 0, silent = 0, bad = 0;
    long width = 80;
    while ((c = getopt(argc, argv, "co:sw:D:I:U:")) != -1) {
        if (c == 'c') together = 1;
        else if (c == 'o') out = optarg;
        else if (c == 's') silent = 1;
        else if (c == 'w') { width = strtol(optarg, NULL, 10); if (width < 51 || width > 100000) width = 80; }
        else if (c == 'D' || c == 'U') {
            size_t n = strcspn(optarg, "="), k = 0;
            while (k < n && id_char(optarg[k])) k++;
            define(optarg, k, optarg[n] ? optarg + n + 1 : "1", optarg[n] ? strlen(optarg + n + 1) : 1, k < n, c == 'D');
        } else if (c != 'I') break;
    }
    if (c != -1 || optind == argc) { fputs("usage: cxref [-cs] [-o FILE] [-w COLUMNS] [-D NAME[=VALUE]] [-I FOLDER] [-U NAME] FILE...\n", stderr); return 2; }
    g_given = g_mn;
    FILE* o = out ? fopen(out, "w") : stdout;
    if (!o) { fprintf(stderr, "cxref: %s: %s\n", out, strerror(errno)); return 1; }
    for (int i = optind; i < argc; i++) {
        FILE* f = fopen(argv[i], "r");
        if (!f) { fprintf(stderr, "cxref: %s: %s\n", argv[i], strerror(errno)); bad = 1; continue; }
        char* t = read_all(f);
        if (ferror(f)) { fprintf(stderr, "cxref: %s: %s\n", argv[i], strerror(errno)); bad = 1; }
        fclose(f);
        size_t from = g_n;
        g_file = argv[i];
        c_file(t);
        free(t);
        if (!silent) fprintf(o, "%s:\n", argv[i]);
        if (!together) { table(o, from, (size_t)width); if (i + 1 < argc) fputc('\n', o); }
    }
    if (together) table(o, 0, (size_t)width);
    if ((out ? fclose(o) : fflush(o)) != 0) { fprintf(stderr, "cxref: %s: %s\n", out ? out : "stdout", strerror(errno)); return 1; }
    return bad;
}
