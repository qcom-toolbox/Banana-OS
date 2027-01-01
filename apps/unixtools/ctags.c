/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ctags [-a] [-f TAGS] FILE..., ctags -x FILE...: where the functions, the
 * macros and the types of a program are written, for vi's ^] and -t. C, C++
 * and Java by their braces; other languages by how such a line begins. */
#include "tools.h"
#include <errno.h>
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>

typedef struct { char *name, *file, *text; int line; } tag_t;
static tag_t* g_tags;
static size_t g_n, g_cap;
static int g_bad;

static char* copy(const char* s, size_t n) {
    char* p = (char*)malloc(n + 1);
    if (!p) { fputs("ctags: no memory\n", stderr); exit(1); }
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

/* the name s of n letters, in the line that holds `at` of text */
static void tag(const char* s, size_t n, const char* file, const char* text, const char* at) {
    if (!n) return;
    if (g_n == g_cap) {
        g_cap = g_cap ? g_cap * 2 : 256;
        if (!(g_tags = (tag_t*)realloc(g_tags, g_cap * sizeof(tag_t)))) { fputs("ctags: no memory\n", stderr); exit(1); }
    }
    const char *b = at, *e = at;
    while (b > text && b[-1] != '\n') b--;
    while (*e && *e != '\n') e++;
    if (e > b && e[-1] == '\r') e--;
    int line = 1;
    for (const char* p = text; p < b; p++) line += *p == '\n';
    g_tags[g_n++] = (tag_t){ copy(s, n), (char*)file, copy(b, (size_t)(e - b)), line };
}

static int id_char(int c) { return isalnum((unsigned char)c) || c == '_' || c == '$' || (c & 0x80); }
static int is(const char* s, size_t n, const char* word) { return strlen(word) == n && !memcmp(s, word, n); }

/* ── C and its family ──────────────────────────────────────────────── */

/* past a comment, a string or a character at p; p itself: none there */
static const char* skip(const char* p) {
    if (p[0] == '/' && p[1] == '/') { while (*p && *p != '\n') p += p[0] == '\\' && p[1] ? 2 : 1; return p; }
    if (p[0] == '/' && p[1] == '*') { const char* e = strstr(p + 2, "*/"); return e ? e + 2 : p + strlen(p); }
    if (*p != '"' && *p != '\'') return p;
    char q = *p++;
    while (*p && *p != q && *p != '\n') p += p[0] == '\\' && p[1] ? 2 : 1;
    return *p == q ? p + 1 : p;
}

static const char* white(const char* p) {
    for (;;) {
        const char* q = p;
        while (isspace((unsigned char)*p) || (p[0] == '\\' && (p[1] == '\n' || p[1] == '\r'))) p++;
        if (p[0] == '/' && (p[1] == '/' || p[1] == '*')) p = skip(p);
        if (p == q) return p;
    }
}

#define IFS 32
/* what has been seen of a declaration, and how deep in braces it is */
typedef struct {
    int depth, paren, inside;                            /* inside: the braces of namespaces and classes, which hold names of their own */
    const char *last, *call, *type;                      /* the last name; the one before the "("; the one after struct, class... */
    size_t lastn, calln, typen;
    int want_type, is_typedef, td_depth, space, init, enumish;
    int shut;                                            /* past a constructor's ":": what it sets, no other name */
    int after, knr;                                      /* names after the call's ")"; its parameters' types follow (a function of old C) */
} seen_t;

/* a directive: #define's name; where the line ends. Each part of an #if
 * begins as the first did: the braces of two of them do not add up */
static const char* directive(const char* p, const char* file, const char* text, seen_t* s, seen_t* kept, int* nkept) {
    const char* w = white(p + 1);
    size_t n = 0;
    while (id_char(w[n])) n++;
    if (is(w, n, "if") || is(w, n, "ifdef") || is(w, n, "ifndef")) { if (*nkept < IFS) kept[*nkept] = *s; ++*nkept; }
    else if (is(w, n, "else") || is(w, n, "elif")) { if (*nkept > 0 && *nkept <= IFS) *s = kept[*nkept - 1]; }
    else if (is(w, n, "endif")) { if (*nkept > 0) --*nkept; }
    else if (is(w, n, "define")) {
        const char* d = white(w + n);
        size_t k = 0;
        while (id_char(d[k])) k++;
        tag(d, k, file, text, d);
    }
    while (*p && *p != '\n') {
        const char* q = p[0] == '/' && p[1] == '*' ? skip(p) : p;
        p = q != p ? q : p + (p[0] == '\\' && p[1] ? (p[1] == '\r' && p[2] == '\n' ? 3 : 2) : 1);
    }
    return p;
}

static void c_file(const char* file, const char* text, int old_c) {
    seen_t s, kept[IFS];
    int bol = 1, nkept = 0;
    memset(&s, 0, sizeof(s));
#define START() (s.call = s.type = s.last = NULL, s.calln = s.typen = s.lastn = 0, s.want_type = s.space = s.init = s.enumish = s.after = s.knr = s.shut = 0)
    const char* id;
    size_t idn;
    for (const char* p = text; *p;) {
        const char* q = skip(p);
        if (q != p) { if (*p == '"' && s.space == 1) s.space = 2; p = q; bol = 0; continue; }      /* (extern "C") */
        if (*p == '\n') { bol = 1; p++; continue; }
        if (isspace((unsigned char)*p)) { p++; continue; }
        if (*p == '#' && bol) { p = directive(p, file, text, &s, kept, &nkept); continue; }
        bol = 0;
        if (id_char(*p)) {
            id = p;
            while (id_char(*p)) p++;
            idn = (size_t)(p - id);
            if (s.depth > s.inside && !s.is_typedef) continue;
            if (isdigit((unsigned char)*id)) continue;
            if (is(id, idn, "__attribute__") || is(id, idn, "__declspec") || is(id, idn, "alignas") || is(id, idn, "__asm__")) {
                const char* a = white(p);
                if (*a != '(') continue;
                int k = 0;
                do { const char* e = skip(a); if (e != a) { a = e; continue; } k += (*a == '(') - (*a == ')'); a++; } while (*a && k > 0);
                p = a;
                continue;
            }
            if (is(id, idn, "typedef")) { s.is_typedef = 1; s.td_depth = s.depth; continue; }
            if (is(id, idn, "extern")) { s.space = 1; continue; }
            if (is(id, idn, "namespace")) { s.space = 2; s.want_type = 1; continue; }
            if (is(id, idn, "struct") || is(id, idn, "union") || is(id, idn, "enum") || is(id, idn, "class") || is(id, idn, "interface")) {
                if (!s.paren && s.depth == s.inside) { s.want_type = 1; s.enumish = is(id, idn, "enum"); if (!s.enumish) s.space = s.space == 2 ? 2 : 0; }
                continue;
            }
            if (s.want_type && !s.paren) { s.type = id; s.typen = idn; s.want_type = 0; continue; }
            if (!s.paren && s.depth <= (s.is_typedef ? s.td_depth : s.inside)) {
                if (is(id, idn, "noexcept") || is(id, idn, "throw") || is(id, idn, "requires")) continue;
                s.last = id;
                s.lastn = idn;
                s.after += s.call != NULL;             /* (a macro's call, no ";" after it: the real one is the next) */
            }
            continue;
        }
        if (s.is_typedef) {                                /* to its ";", whatever is between */
            if (*p == '{') {
                if (s.depth == s.td_depth && s.type) tag(s.type, s.typen, file, text, s.type);
                s.type = NULL;
                s.depth++;
            } else if (*p == '}') { if (s.depth > s.td_depth) s.depth--; s.last = NULL; }
            else if (*p == '(') { if (s.depth == s.td_depth && !s.paren && p[1] == '*') { const char* a = white(p + 2); size_t k = 0; while (id_char(a[k])) k++; if (k) { s.call = a; s.calln = k; } } s.paren++; }
            else if (*p == ')') { if (s.paren) s.paren--; }
            else if ((*p == ';' || *p == ',') && s.depth == s.td_depth && !s.paren) {
                if (s.call) tag(s.call, s.calln, file, text, s.call);
                else if (s.last) tag(s.last, s.lastn, file, text, s.last);
                s.last = s.call = NULL;
                if (*p == ';') { s.is_typedef = 0; START(); }
            }
            p++;
            continue;
        }
        switch (*p) {
        case '(':
            if (!s.paren++ && s.depth == s.inside && s.last && (!s.call || (s.after && !s.shut)) && !s.init && white(s.last + s.lastn) == p) { s.call = s.last; s.calln = s.lastn; s.after = s.knr = 0; }
            break;
        case ')': if (s.paren) s.paren--; break;
        case '=': if (!s.paren && s.depth == s.inside) s.init = 1; break;
        case ':': if (s.call && !s.paren && p[1] != ':' && p[-1] != ':') s.shut = 1; break;
        case '{':
            if (s.paren) { s.depth++; break; }               /* (a lambda, a compound literal: to its "}") */
            if (s.depth == s.inside && !s.init) {
                if (s.call) tag(s.call, s.calln, file, text, s.call);
                else if (s.type && s.space != 2) tag(s.type, s.typen, file, text, s.type);
                if (!s.call && !s.enumish && (s.space == 2 || s.type)) s.inside++;      /* (what is in it has names of its own) */
            }
            s.depth++;
            START();
            break;
        case '}':
            if (s.depth) s.depth--;
            if (s.inside > s.depth) s.inside = s.depth;
            if (s.depth == s.inside) START();
            break;
        case ';':
            if (s.paren || s.depth != s.inside) break;
            if (old_c && s.call && s.after >= 2) { s.knr = 1; s.after = 0; }
            else if (!(s.knr && s.after >= 2)) START();
            break;
        }
        p++;
    }
#undef START
}

/* ── other languages ───────────────────────────────────────────────── */

#define W "[[:space:]]"
#define NAME "([A-Za-z_][A-Za-z0-9_]*)"
static const struct { const char *ext, *rx; int group, flags; } LANG[] = {
    { "py", "^" W "*(async" W "+)?(def|class)" W "+" NAME, 3, 0 },
    { "sh bash", "^" W "*(function" W "+)?" NAME W "*\\(\\)", 2, 0 },
    { "sh bash", "^" W "*function" W "+" NAME W "*(\\{|$)", 1, 0 },
    { "js mjs ts", "^" W "*(export" W "+)?(default" W "+)?(async" W "+)?(function\\*?|class|interface|enum)" W "+" NAME, 5, 0 },
    { "js mjs ts", "^" W "*(export" W "+)?(const|let|var)" W "+" NAME W "*=" W "*(async" W "*)?(function|\\([^)]*\\)" W "*=>|[A-Za-z_]+" W "*=>)", 3, 0 },
    { "go", "^func" W "*(\\([^)]*\\)" W "*)?" NAME, 2, 0 },
    { "go", "^type" W "+" NAME, 1, 0 },
    { "rs", "^" W "*(pub(\\([^)]*\\))?" W "+)?((const|async|unsafe|extern" W "+\"[^\"]*\")" W "+)*(fn|struct|enum|trait|union|mod|type|macro_rules!)" W "+" NAME, 6, 0 },
    { "pl pm", "^" W "*(sub|package)" W "+" NAME, 2, 0 },
    { "lua", "^" W "*(local" W "+)?function" W "+([A-Za-z_][A-Za-z0-9_.:]*)", 2, 0 },
    { "rb", "^" W "*(def|class|module)" W "+(self\\.)?([A-Za-z_][A-Za-z0-9_]*[?!]?)", 3, 0 },
    { "f for f90 f95", "^" W "*([a-z0-9_*() ]+" W "+)?(subroutine|function|program|module|entry)" W "+" NAME, 3, REG_ICASE },
    { "asm s S", "^" NAME ":", 1, 0 },
};

static int has_ext(const char* list, const char* e) {
    size_t n = strlen(e);
    for (const char* p = list; n && (p = strstr(p, e)); p++)
        if ((p == list || p[-1] == ' ') && (!p[n] || p[n] == ' ')) return 1;
    return 0;
}

static int line_file(const char* file, const char* text, const char* ext) {
    int known = 0;
    for (size_t i = 0; i < sizeof(LANG) / sizeof(LANG[0]); i++) {
        regex_t rx;
        if (!has_ext(LANG[i].ext, ext)) continue;
        known = 1;
        if (regcomp(&rx, LANG[i].rx, REG_EXTENDED | LANG[i].flags) != 0) { fprintf(stderr, "ctags: %s: a bad pattern\n", LANG[i].ext); g_bad = 1; continue; }
        for (const char* p = text; *p;) {
            size_t n = strcspn(p, "\n");
            char* l = copy(p, n);
            regmatch_t m[8];
            if (regexec(&rx, l, 8, m, 0) == 0) {
                const regmatch_t* g = &m[LANG[i].group];
                if (g->rm_so >= 0 && !(LANG[i].flags && g->rm_so >= 4 && strncasecmp(l + strspn(l, " \t"), "end", 3) == 0))
                    tag(l + g->rm_so, (size_t)(g->rm_eo - g->rm_so), file, text, p + g->rm_so);
            }
            free(l);
            p += n + (p[n] == '\n');
        }
        regfree(&rx);
    }
    return known;
}

/* ── the tags file ─────────────────────────────────────────────────── */

static int by_name(const void* a, const void* b) {
    const tag_t *x = (const tag_t*)a, *y = (const tag_t*)b;
    int c = strcmp(x->name, y->name);
    if (!c) c = strcmp(x->file, y->file);
    return c ? c : x->line - y->line;
}
static int by_text(const void* a, const void* b) { return strcmp(*(char* const*)a, *(char* const*)b); }

static char* read_all(FILE* f) {
    size_t n = 0, cap = 65536;
    char* t = (char*)malloc(cap);
    while (t) {
        size_t k = fread(t + n, 1, cap - 1 - n, f);
        if (!k) break;
        n += k;
        if (n + 1 == cap) { char* u = (char*)realloc(t, cap *= 2); if (!u) free(t); t = u; }
    }
    if (!t) { fputs("ctags: no memory\n", stderr); exit(1); }
    t[n] = 0;
    return t;
}

int ctags_main(int argc, char** argv) {
    const char* out = "tags";
    int c, add = 0, show = 0;
    while ((c = getopt(argc, argv, "af:x")) != -1) {
        if (c == 'a') add = 1;
        else if (c == 'f') out = optarg;
        else if (c == 'x') show = 1;
        else c = '?';
        if (c == '?') break;
    }
    if (c == '?' || optind == argc) { fputs("usage: ctags [-a] [-f TAGS] FILE...\n       ctags -x FILE...\n", stderr); return 2; }
    for (int i = optind; i < argc; i++) {
        FILE* f = fopen(argv[i], "r");
        if (!f) { fprintf(stderr, "ctags: %s: %s\n", argv[i], strerror(errno)); g_bad = 1; continue; }
        char* t = read_all(f);
        if (ferror(f)) { fprintf(stderr, "ctags: %s: %s\n", argv[i], strerror(errno)); g_bad = 1; }
        fclose(f);
        const char *base = strrchr(argv[i], '/'), *ext = strrchr(base ? base : argv[i], '.');
        if (!ext || !line_file(argv[i], t, ext + 1)) c_file(argv[i], t, ext && !strcmp(ext, ".c"));
        free(t);
    }
    if (g_n) qsort(g_tags, g_n, sizeof(tag_t), by_name);
    if (show) {
        for (size_t i = 0; i < g_n; i++) printf("%-16s %4d %-16s %s\n", g_tags[i].name, g_tags[i].line, g_tags[i].file, g_tags[i].text);
        return fflush(stdout) != 0 || g_bad;
    }
    /* (-a: with the lines that are there, in order) */
    size_t nl = 0, cap = 0;
    char **line = NULL, *old = NULL;
    FILE* f = add ? fopen(out, "r") : NULL;
    if (f) { old = read_all(f); fclose(f); }
#define ROOM() do { if (nl == cap && !(line = (char**)realloc(line, (cap = cap ? cap * 2 : 256) * sizeof(char*)))) { fputs("ctags: no memory\n", stderr); return 1; } } while (0)
    for (char* p = old; p && *p;) {
        size_t n = strcspn(p, "\n");
        int more = p[n] == '\n';
        p[n] = 0;
        if (n) { ROOM(); line[nl++] = p; }
        p += n + (size_t)more;
    }
    for (size_t i = 0; i < g_n; i++) {
        tag_t* t = &g_tags[i];
        size_t k = strlen(t->name) + strlen(t->file) + 2 * strlen(t->text) + 16, n;
        char* s = (char*)malloc(k);
        if (!s) { fputs("ctags: no memory\n", stderr); return 1; }
        n = (size_t)snprintf(s, k, "%s\t%s\t/^", t->name, t->file);
        for (const char* p = t->text; *p; p++) { if (*p == '\\' || *p == '/') s[n++] = '\\'; s[n++] = *p; }
        strcpy(s + n, "$/");
        ROOM();
        line[nl++] = s;
    }
    if (nl) qsort(line, nl, sizeof(char*), by_text);
    if (!(f = fopen(out, "w"))) { fprintf(stderr, "ctags: %s: %s\n", out, strerror(errno)); return 1; }
    for (size_t i = 0; i < nl; i++) if (!i || strcmp(line[i], line[i - 1])) fprintf(f, "%s\n", line[i]);
    if (fclose(f) != 0) { fprintf(stderr, "ctags: %s: %s\n", out, strerror(errno)); return 1; }
    return g_bad;
}
