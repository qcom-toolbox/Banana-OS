/* SPDX-License-Identifier: GPL-3.0-or-later */
/* .docx files: XML in a ZIP (../office/pack.c). What a document has and we do
 * not (notes, headers, text boxes) is named in doc->lost */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "files.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static int least(int a, int b) { return a < b ? a : b; }
static int most(int a, int b) { return a > b ? a : b; }
static void* grown(void* p, size_t n) { p = realloc(p, n ? n : 1); if (!p) { fputs("writer: no memory\n", stderr); abort(); } return p; }

/* ── reading ── */

#define AUTO 0x1000000                   /* a colour said to be the usual one */
typedef struct {                         /* -1: not said */
    int b, i, u, strike, mono, vert, size, color, mark;
    int before, after, line, jc, ind, num, level, page;
} prop_t;
typedef struct { char id[64], based[64], name[64]; prop_t p; int done, known, para, lines; } sty_t;
typedef struct { int id, of, kind[LEVELS], start; int d_num; } num_t;  /* w:num, and its w:abstractNum */
typedef struct {
    zip_t z; doc_t* d;
    char base[256];
    char* rels; size_t nrels;
    sty_t* st; int nst;
    prop_t def;
    num_t* num; int nnum;
    num_t* abs; int nabs;
    int page_next, normal;               /* the next paragraph begins a page; the style of those that say none */
} rd_t;

static prop_t none(void) { prop_t p; memset(&p, 0xFF, sizeof(p)); return p; }
static void over(prop_t* a, const prop_t* b) { int *x = (int*)a; const int* y = (const int*)b; for (size_t i = 0; i < sizeof(prop_t) / sizeof(int); i++) if (y[i] != -1) x[i] = y[i]; }
static void lose(rd_t* r, const char* what) {
    char* l = r->d->lost;
    size_t n = strlen(l);
    if (strstr(l, what) || n + strlen(what) + 3 > sizeof(r->d->lost)) return;
    snprintf(l + n, sizeof(r->d->lost) - n, "%s%s", n ? ", " : "", what);
}
static void skip(xml_t* x) { for (int k, deep = 1; deep && (k = xml_next(x)) != X_END; ) deep += k == X_OPEN ? 1 : k == X_CLOSE ? -1 : 0; }

/* where a relation leads: 1, 2 when it is outside the file */
static int relation(rd_t* r, const char* id, char* to, size_t cap, int full) {
    xml_t x = xml(r->rels, r->nrels);
    char t[1024];
    for (int k; (k = xml_next(&x)) != X_END; ) {
        if (k != X_OPEN || !xml_is(&x, "Relationship") || !xml_attr(&x, "Id", t, sizeof(t)) || strcmp(t, id)) continue;
        int out = xml_attr(&x, "TargetMode", t, sizeof(t)) && !strcmp(t, "External");
        if (!xml_attr(&x, "Target", t, sizeof(t))) return 0;
        if (out || !full) snprintf(to, cap, "%s", t);
        else if (*t == '/') snprintf(to, cap, "%s", t + 1);
        else if (!strncmp(t, "../", 3)) snprintf(to, cap, "%s", t + 3);
        else snprintf(to, cap, "%s%s", r->base, t);
        return 1 + out;
    }
    return 0;
}
static char* part_of(rd_t* r, const char* type, size_t* n) {           /* styles, numbering: by what they are */
    xml_t x = xml(r->rels, r->nrels);
    char t[256], to[520];
    *n = 0;
    for (int k; (k = xml_next(&x)) != X_END; ) {
        if (k != X_OPEN || !xml_is(&x, "Relationship") || !xml_attr(&x, "Type", t, sizeof(t)) || !strrchr(t, '/') || strcmp(strrchr(t, '/') + 1, type) || !xml_attr(&x, "Target", t, sizeof(t))) continue;
        if (*t == '/') snprintf(to, sizeof(to), "%s", t + 1); else snprintf(to, sizeof(to), "%s%s", r->base, t);
        return zip_take(&r->z, to, n);
    }
    return NULL;
}

static int is_mono(const char* f) { return strcasestr(f, "mono") || strcasestr(f, "courier") || strcasestr(f, "consol") || !strcasecmp(f, "Menlo"); }
static int yes(const xml_t* x) { return xml_attr_yes(x, "val", 1); }
static int color_in(const char* t) { char* e; long v = strtol(t, &e, 16); return !strcmp(t, "auto") || *e || e - t != 6 ? AUTO : (int)v; }
static const struct { const char* name; int rgb; } MARKS[] = { { "yellow", 0xFFFF00 }, { "green", 0x00FF00 }, { "cyan", 0x00FFFF }, { "magenta", 0xFF00FF }, { "blue", 0x0000FF }, { "red", 0xFF0000 }, { "darkBlue", 0x000080 }, { "darkCyan", 0x008080 },
    { "darkGreen", 0x008000 }, { "darkMagenta", 0x800080 }, { "darkRed", 0x800000 }, { "darkYellow", 0x808000 }, { "darkGray", 0x808080 }, { "lightGray", 0xC0C0C0 }, { "black", 0x000000 }, { "white", 0xFFFFFF } };
static sty_t* style_of(rd_t* r, const char* id);

/* <w:rPr>, up to its end; link: what its "Hyperlink" style says is not kept */
static void read_rpr(rd_t* r, xml_t* x, prop_t* p, int styled) {
    char t[128];
    prop_t own = none();
    for (int k; (k = xml_next(x)) != X_END && k != X_CLOSE; ) {
        if (k != X_OPEN) continue;
        if (xml_is(x, "b")) own.b = yes(x);
        else if (xml_is(x, "i")) own.i = yes(x);
        else if (xml_is(x, "strike") || xml_is(x, "dstrike")) own.strike = yes(x);
        else if (xml_is(x, "u")) own.u = !(xml_attr(x, "val", t, sizeof(t)) && !strcmp(t, "none"));
        else if (xml_is(x, "sz")) own.size = least(most(xml_attr_int(x, "val", 22), 2), 400);
        else if (xml_is(x, "color")) { if (xml_attr(x, "val", t, sizeof(t))) own.color = color_in(t); }
        else if (xml_is(x, "highlight")) { if (xml_attr(x, "val", t, sizeof(t))) { own.mark = AUTO; for (size_t i = 0; i < sizeof(MARKS) / sizeof(*MARKS); i++) if (!strcmp(t, MARKS[i].name)) own.mark = MARKS[i].rgb; } }
        else if (xml_is(x, "shd")) { if (own.mark == -1 && xml_attr(x, "fill", t, sizeof(t))) own.mark = color_in(t); }
        else if (xml_is(x, "vertAlign")) own.vert = !xml_attr(x, "val", t, sizeof(t)) ? 0 : !strcmp(t, "superscript") ? 1 : !strcmp(t, "subscript") ? 2 : 0;
        else if (xml_is(x, "rFonts")) { if (xml_attr(x, "ascii", t, sizeof(t))) own.mono = is_mono(t) != 0; else if (xml_attr(x, "asciiTheme", t, sizeof(t))) own.mono = 0; }
        else if (xml_is(x, "rStyle") && styled) { sty_t* s; if (xml_attr(x, "val", t, sizeof(t)) && (s = style_of(r, t)) && strcasecmp(s->name, "Hyperlink")) over(p, &s->p); }
        skip(x);
    }
    over(p, &own);
}
static int jc_in(const char* t) { return !strcmp(t, "center") ? PA_CENTER : !strcmp(t, "right") || !strcmp(t, "end") ? PA_RIGHT : !strcmp(t, "both") || !strcmp(t, "distribute") ? PA_JUSTIFY : PA_LEFT; }
/* <w:pPr>, up to its end; *style: the one it names; *mark: how its end looks (an empty one's text) */
static void read_ppr(rd_t* r, xml_t* x, prop_t* p, sty_t** style, prop_t* mark) {
    char t[128];
    for (int k; (k = xml_next(x)) != X_END && k != X_CLOSE; ) {
        if (k != X_OPEN) continue;
        if (xml_is(x, "pStyle")) { if (style && xml_attr(x, "val", t, sizeof(t))) *style = style_of(r, t); }
        else if (xml_is(x, "jc")) { if (xml_attr(x, "val", t, sizeof(t))) p->jc = jc_in(t); }
        else if (xml_is(x, "pageBreakBefore")) p->page = yes(x);
        else if (xml_is(x, "spacing")) {
            int v = xml_attr_int(x, "before", -1), a = xml_attr_int(x, "after", -1), l = xml_attr_int(x, "line", -1);
            if (v >= 0) p->before = least(v, 2000);
            if (a >= 0) p->after = least(a, 2000);
            if (l > 0) p->line = !xml_attr(x, "lineRule", t, sizeof(t)) || !strcmp(t, "auto") ? least(most((l + 6) / 12, 16), 80) : 20;
        }
        else if (xml_is(x, "ind")) { int v = xml_attr_int(x, "left", xml_attr_int(x, "start", -1)); if (v != -1) p->ind = least(most((v + 142) / 284, 0), 40); }
        else if (xml_is(x, "numPr")) {
            for (int q; (q = xml_next(x)) != X_END && q != X_CLOSE; ) if (q == X_OPEN) { if (xml_is(x, "ilvl")) p->level = least(most(xml_attr_int(x, "val", 0), 0), LEVELS - 1); else if (xml_is(x, "numId")) p->num = most(xml_attr_int(x, "val", 0), 0); skip(x); }
            continue;
        }
        else if (xml_is(x, "rPr") && mark) { read_rpr(r, x, mark, 1); continue; }
        else if (xml_is(x, "sectPr")) {                               /* (a part of the document ends here: the next is on a new page) */
            int page = 1;
            for (int q; (q = xml_next(x)) != X_END && q != X_CLOSE; ) if (q == X_OPEN) { if (xml_is(x, "type") && xml_attr(x, "val", t, sizeof(t)) && !strcmp(t, "continuous")) page = 0; if (xml_is(x, "cols") && xml_attr_int(x, "num", 1) > 1) lose(r, "columns"); skip(x); }
            if (page) r->page_next = 2;
            continue;
        }
        skip(x);
    }
}

static const struct { const char* name; int style; } KNOWN[] = { { "Normal", PS_NORMAL }, { "Title", PS_TITLE }, { "Subtitle", PS_SUBTITLE }, { "heading 1", PS_H1 }, { "heading 2", PS_H2 }, { "heading 3", PS_H3 }, { "heading 4", PS_H4 },
    { "heading 5", PS_H4 }, { "heading 6", PS_H4 }, { "Quote", PS_QUOTE }, { "Intense Quote", PS_QUOTE }, { "Code", PS_CODE }, { "HTML Preformatted", PS_CODE } };
static void finish(rd_t* r, sty_t* s, int deep) {                     /* with what it is based on */
    if (s->done) return;
    s->done = 1;
    prop_t p = none();
    if (*s->based && deep < 32) for (int i = 0; i < r->nst; i++) if (!strcmp(r->st[i].id, s->based)) { finish(r, &r->st[i], deep + 1); p = r->st[i].p; if (s->known < 0 && r->st[i].known > 0) s->known = r->st[i].known; if (r->st[i].lines) s->lines = 1; break; }
    over(&p, &s->p);
    s->p = p;
}
static sty_t* style_of(rd_t* r, const char* id) { for (int i = 0; i < r->nst; i++) if (!strcmp(r->st[i].id, id)) { finish(r, &r->st[i], 0); return &r->st[i]; } return NULL; }
static int border(xml_t* x) {                                         /* <w:tblBorders>: any line there */
    int any = 0;
    char t[32];
    for (int k; (k = xml_next(x)) != X_END && k != X_CLOSE; ) if (k == X_OPEN) { if (xml_attr(x, "val", t, sizeof(t)) && strcmp(t, "nil") && strcmp(t, "none")) any = 1; skip(x); }
    return any;
}
static void to_style(style_t* s, const prop_t* p) {
    if (p->b != -1) s->flags = (uint16_t)(p->b ? s->flags | TF_BOLD : s->flags & ~TF_BOLD);
    if (p->i != -1) s->flags = (uint16_t)(p->i ? s->flags | TF_ITALIC : s->flags & ~TF_ITALIC);
    if (p->u != -1) s->flags = (uint16_t)(p->u ? s->flags | TF_UNDERLINE : s->flags & ~TF_UNDERLINE);
    if (p->mono != -1) s->flags = (uint16_t)(p->mono ? s->flags | TF_MONO : s->flags & ~TF_MONO);
    if (p->size != -1) s->size = (uint16_t)p->size;
    if (p->color != -1) s->color = p->color == AUTO ? NO_COLOR : (uint32_t)p->color;
    if (p->before != -1) s->before = (uint16_t)p->before;
    if (p->after != -1) s->after = (uint16_t)p->after;
    if (p->line != -1) s->line = (uint8_t)p->line;
    if (p->jc != -1) s->align = (uint8_t)p->jc;
    if (p->ind != -1) s->indent = (uint8_t)p->ind;
}
static void read_styles(rd_t* r) {
    size_t n;
    char* s = part_of(r, "styles", &n);
    /* what a style does not say, in Word's way: 10 pt, lines and paragraphs close together */
    r->def = none();
    r->def.size = 20; r->def.before = r->def.after = 0; r->def.line = 20; r->def.ind = 0; r->def.jc = PA_LEFT; r->def.b = r->def.i = r->def.u = r->def.mono = 0; r->def.color = AUTO;
    r->normal = -1;
    if (!s) return;
    xml_t x = xml(s, n);
    for (int k; (k = xml_next(&x)) != X_END; ) {
        if (k != X_OPEN) continue;
        if (xml_is(&x, "latentStyles")) { skip(&x); continue; }
        if (xml_is(&x, "docDefaults")) {
            for (int deep = 1; deep && (k = xml_next(&x)) != X_END; ) {
                if (k == X_CLOSE) { deep--; continue; }
                if (k != X_OPEN) continue;
                if (xml_is(&x, "rPr")) { xml_t f = x; for (int q; (q = xml_next(&f)) != X_END && q != X_CLOSE; ) if (q == X_OPEN) { if (xml_is(&f, "rFonts")) xml_attr(&f, "ascii", r->d->font, sizeof(r->d->font)); skip(&f); } read_rpr(r, &x, &r->def, 0); }
                else if (xml_is(&x, "pPr")) read_ppr(r, &x, &r->def, NULL, NULL);
                else deep++;
            }
            continue;
        }
        if (!xml_is(&x, "style")) continue;
        char t[64];
        r->st = (sty_t*)grown(r->st, (size_t)(r->nst + 1) * sizeof(sty_t));
        sty_t* y = &r->st[r->nst];
        memset(y, 0, sizeof(*y));
        y->p = none();
        y->known = -1;
        y->para = xml_attr(&x, "type", t, sizeof(t)) && !strcmp(t, "paragraph");
        xml_attr(&x, "styleId", y->id, sizeof(y->id));
        int usual = xml_attr_yes(&x, "default", 0);
        while ((k = xml_next(&x)) != X_END && k != X_CLOSE) {
            if (k != X_OPEN) continue;
            if (xml_is(&x, "name")) xml_attr(&x, "val", y->name, sizeof(y->name));
            else if (xml_is(&x, "basedOn")) xml_attr(&x, "val", y->based, sizeof(y->based));
            else if (xml_is(&x, "rPr")) { read_rpr(r, &x, &y->p, 0); continue; }
            else if (xml_is(&x, "pPr")) { read_ppr(r, &x, &y->p, NULL, NULL); continue; }
            else if (xml_is(&x, "tblPr")) { while ((k = xml_next(&x)) != X_END && k != X_CLOSE) if (k == X_OPEN) { if (xml_is(&x, "tblBorders")) y->lines |= border(&x); else skip(&x); } continue; }
            skip(&x);
        }
        if (y->para) for (size_t i = 0; i < sizeof(KNOWN) / sizeof(*KNOWN); i++) if (!strcasecmp(y->name, KNOWN[i].name)) y->known = KNOWN[i].style;
        if (y->para && usual) r->normal = r->nst;
        r->nst++;
    }
    free(s);
    to_style(&r->d->st[PS_NORMAL], &r->def);
    for (int i = 0; i < r->nst; i++) finish(r, &r->st[i], 0);
    if (r->normal >= 0) { r->st[r->normal].known = PS_NORMAL; to_style(&r->d->st[PS_NORMAL], &r->st[r->normal].p); }
    char seen[PS_STYLES] = { 1 };
    for (int i = 0; i < r->nst; i++) {
        sty_t* y = &r->st[i];
        /* (only those that are one of ours, not those based on one) */
        int own = 0;
        for (size_t q = 0; q < sizeof(KNOWN) / sizeof(*KNOWN); q++) own |= !strcasecmp(y->name, KNOWN[q].name);
        if (!y->para || y->known <= 0 || !own || seen[y->known]) continue;
        seen[y->known] = 1;
        style_t z = r->d->st[PS_NORMAL];
        to_style(&z, &r->def);
        to_style(&z, &y->p);
        r->d->st[y->known] = z;
    }
}

static int fmt_in(const char* t) {
    static const struct { const char* name; int kind; } F[] = { { "bullet", PL_BULLET }, { "lowerLetter", PL_LETTER }, { "upperLetter", PL_ULETTER }, { "lowerRoman", PL_ROMAN }, { "upperRoman", PL_UROMAN }, { "none", PL_NONE } };
    for (size_t i = 0; i < sizeof(F) / sizeof(*F); i++) if (!strcmp(t, F[i].name)) return F[i].kind;
    return PL_NUMBER;
}
static void read_numbering(rd_t* r) {
    size_t n;
    char *s = part_of(r, "numbering", &n), t[64];
    if (!s) return;
    xml_t x = xml(s, n);
    num_t* a = NULL;
    int level = 0;
    for (int k; (k = xml_next(&x)) != X_END; ) {
        if (k != X_OPEN) continue;
        if (xml_is(&x, "abstractNum")) {
            r->abs = (num_t*)grown(r->abs, (size_t)(r->nabs + 1) * sizeof(num_t));
            a = &r->abs[r->nabs++];
            memset(a, 0, sizeof(*a));
            a->id = xml_attr_int(&x, "abstractNumId", -1);
        } else if (xml_is(&x, "num")) {
            r->num = (num_t*)grown(r->num, (size_t)(r->nnum + 1) * sizeof(num_t));
            a = &r->num[r->nnum++];
            memset(a, 0, sizeof(*a));
            a->id = xml_attr_int(&x, "numId", -1);
        } else if (xml_is(&x, "abstractNumId")) { if (a) a->of = xml_attr_int(&x, "val", -1); }
        else if (xml_is(&x, "lvl")) level = least(most(xml_attr_int(&x, "ilvl", 0), 0), LEVELS - 1);
        else if (xml_is(&x, "numFmt")) { if (a && xml_attr(&x, "val", t, sizeof(t))) a->kind[level] = fmt_in(t); }
        else if (xml_is(&x, "startOverride")) { if (a) a->start = 1; }
    }
    free(s);
}
/* the list `id` of the file is this one of ours (and its kind at that level) */
static int list_of(rd_t* r, int id, int level, int* kind) {
    for (int i = 0; i < r->nnum; i++) {
        num_t* u = &r->num[i];
        if (u->id != id) continue;
        num_t* a = NULL;
        for (int k = 0; k < r->nabs; k++) if (r->abs[k].id == u->of) a = &r->abs[k];
        *kind = u->kind[level] ? u->kind[level] : a ? a->kind[level] : PL_NUMBER;
        int* d = a && !u->start ? &a->d_num : &u->d_num;             /* (two that share their look go on counting) */
        if (!*d) *d = r->d->nums < 65000 ? ++r->d->nums : r->d->nums;
        return *d;
    }
    *kind = PL_NONE;
    return 0;
}

static look_t to_look(const rd_t* r, const prop_t* p, int style) {
    const style_t* s = &r->d->st[style];
    look_t l = { 0, 0, NO_COLOR, NO_COLOR, 0, 0 };
    int bold = p->b == -1 ? 0 : p->b, ital = p->i == -1 ? 0 : p->i;
    if (s->flags & TF_BOLD) { if (!bold) l.flags |= TF_NO_BOLD; } else if (bold) l.flags |= TF_BOLD;
    if (s->flags & TF_ITALIC) { if (!ital) l.flags |= TF_NO_ITALIC; } else if (ital) l.flags |= TF_ITALIC;
    if (p->u > 0 && !(s->flags & TF_UNDERLINE)) l.flags |= TF_UNDERLINE;
    if (p->strike > 0 && !(s->flags & TF_STRIKE)) l.flags |= TF_STRIKE;
    if (p->mono > 0 && !(s->flags & TF_MONO)) l.flags |= TF_MONO;
    if (p->vert > 0) l.flags |= p->vert == 1 ? TF_SUPER : TF_SUB;
    if (p->size != -1 && p->size != s->size) l.size = (uint16_t)p->size;
    uint32_t c = p->color == -1 || p->color == AUTO ? NO_COLOR : (uint32_t)p->color;
    if (c != s->color) l.color = c == NO_COLOR ? 0 : c;
    if (p->mark != -1 && p->mark != AUTO) l.mark = (uint32_t)p->mark;
    return l;
}

typedef struct { build_t b; shape_t s; prop_t p; look_t end; int brk, made; } par_t;
static void flush_para(rd_t* r, par_t* a) { doc_append(r->d, build_done(&a->b, a->s, a->end)); a->s.new_page = 0; a->made++; }
static void add(rd_t* r, par_t* a, const char* s, size_t n, look_t l) {
    if (!n) return;
    if (a->brk && !a->s.table) { if (a->b.n) flush_para(r, a); a->s.new_page = 1; }
    a->brk = 0;
    build_add(&a->b, s, (int)n, l);
}
static void read_picture(rd_t* r, xml_t* x, par_t* a, look_t l) {     /* <w:drawing>, <w:pict> */
    int cx = 0, cy = 0, got = 0;
    char id[64], to[520];
    for (int k, deep = 1; deep && (k = xml_next(x)) != X_END; ) {
        if (k == X_CLOSE) { deep--; continue; }
        if (k != X_OPEN) continue;
        deep++;
        if (xml_is(x, "extent")) { cx = (int)(xml_attr_num(x, "cx", 0) / 9525 + 0.5); cy = (int)(xml_attr_num(x, "cy", 0) / 9525 + 0.5); }
        else if (xml_is(x, "txbxContent")) { lose(r, "text boxes"); got = 1; skip(x); deep--; }
        else if (xml_is(x, "chart")) { lose(r, "charts"); got = 1; }
        else if ((xml_is(x, "blip") && xml_attr(x, "embed", id, sizeof(id))) || (xml_is(x, "imagedata") && xml_attr(x, "id", id, sizeof(id)))) {
            size_t n = 0;
            int w, h;
            uint8_t* d = relation(r, id, to, sizeof(to), 1) == 1 ? (uint8_t*)zip_take(&r->z, to, &n) : NULL;
            const char* kind = d ? image_kind(d, n, &w, &h) : NULL;
            if (!kind) lose(r, "some pictures");
            else if (!got) {
                if (cx < 1 || cy < 1) { cx = w; cy = h; }
                l.image = (uint16_t)doc_add_image(r->d, d, n, kind, least(most(cx, 1), 4000), least(most(cy, 1), 4000));
                if (l.image) add(r, a, "\xEF\xBF\xBC", 3, l);
            }
            got = 1;
            free(d);
        }
    }
    if (!got) lose(r, "drawings");
}
static void read_run(rd_t* r, xml_t* x, par_t* a, int link) {
    prop_t p = a->p;
    look_t l = to_look(r, &p, a->s.style);
    char t[64];
    l.link = (uint16_t)link;
    for (int k; (k = xml_next(x)) != X_END && k != X_CLOSE; ) {
        if (k != X_OPEN) continue;
        if (xml_is(x, "rPr")) { read_rpr(r, x, &p, 1); l = to_look(r, &p, a->s.style); l.link = (uint16_t)link; continue; }
        if (xml_is(x, "t")) {
            int keep = xml_attr(x, "space", t, sizeof(t)) && !strcmp(t, "preserve");
            out_t o = { 0 };
            while ((k = xml_next(x)) == X_TEXT) xml_text(&o, x->name, x->n, 0);
            if (k == X_OPEN) skip(x);
            for (size_t i = 0; i < o.n; i++) if (o.s[i] == '\n' || o.s[i] == '\r' || o.s[i] == '\t') o.s[i] = ' ';
            size_t from = 0, n = o.n;
            if (!keep) { while (from < n && o.s[from] == ' ') from++; while (n > from && o.s[n - 1] == ' ') n--; }
            if (o.s) add(r, a, o.s + from, (size_t)doc_clean(o.s + from, (int)(n - from)), l);
            free(o.s);
            continue;
        }
        if (xml_is(x, "tab") || xml_is(x, "ptab")) add(r, a, "\t", 1, l);
        else if (xml_is(x, "br")) { if (xml_attr(x, "type", t, sizeof(t)) && (!strcmp(t, "page") || !strcmp(t, "column"))) a->brk = 1; else add(r, a, LINE_END, 3, l); }
        else if (xml_is(x, "cr")) add(r, a, LINE_END, 3, l);
        else if (xml_is(x, "noBreakHyphen")) add(r, a, "\xE2\x80\x91", 3, l);
        else if (xml_is(x, "sym")) add(r, a, "\xE2\x80\xA2", 3, l);
        else if (xml_is(x, "drawing") || xml_is(x, "pict")) { read_picture(r, x, a, l); continue; }
        else if (xml_is(x, "AlternateContent")) {                     /* (the first way to say it that we know) */
            while ((k = xml_next(x)) != X_END && k != X_CLOSE) {
                if (k != X_OPEN) continue;
                if (!xml_is(x, "Choice")) { skip(x); continue; }
                while ((k = xml_next(x)) != X_END && k != X_CLOSE) if (k == X_OPEN) { if (xml_is(x, "drawing") || xml_is(x, "pict")) read_picture(r, x, a, l); else skip(x); }
            }
            continue;
        }
        else if (xml_is(x, "footnoteReference") || xml_is(x, "endnoteReference")) lose(r, "notes");
        else if (xml_is(x, "commentReference")) lose(r, "comments");
        else if (xml_is(x, "object")) lose(r, "embedded objects");
        skip(x);
    }
}
static int through(const xml_t* x) {                                   /* what only holds other things */
    return xml_is(x, "ins") || xml_is(x, "moveTo") || xml_is(x, "smartTag") || xml_is(x, "sdt") || xml_is(x, "sdtContent") || xml_is(x, "customXml") || xml_is(x, "fldSimple") || xml_is(x, "dir") || xml_is(x, "bdo");
}
static void read_inline(rd_t* r, xml_t* x, par_t* a, int link) {
    char id[64], to[1024];
    for (int k; (k = xml_next(x)) != X_END && k != X_CLOSE; ) {
        if (k != X_OPEN) continue;
        if (xml_is(x, "r")) read_run(r, x, a, link);
        else if (xml_is(x, "hyperlink")) read_inline(r, x, a, xml_attr(x, "id", id, sizeof(id)) && relation(r, id, to, sizeof(to), 0) ? doc_add_link(r->d, to) : link);
        else if (through(x)) read_inline(r, x, a, link);
        else {
            if (xml_is(x, "oMath") || xml_is(x, "oMathPara")) lose(r, "formulas");
            if (xml_is(x, "del")) lose(r, "tracked changes");
            skip(x);
        }
    }
}
static void read_para(rd_t* r, xml_t* x, shape_t in) {
    par_t a = { .s = in, .p = r->def };
    sty_t* st = r->normal >= 0 ? &r->st[r->normal] : NULL;
    prop_t own = none(), mark = none();
    xml_t from = *x;
    int k = xml_next(x), section = 0;
    while (k == X_TEXT) k = xml_next(x);
    if (k == X_OPEN && xml_is(x, "pPr")) { int was = r->page_next; r->page_next = 0; read_ppr(r, x, &own, &st, &mark); section = r->page_next; r->page_next = was; } else *x = from;
    const style_t* s;
    if (st) { over(&a.p, &st->p); a.s.style = (uint8_t)most(st->known, 0); }
    s = &r->d->st[a.s.style];
    over(&a.p, &own);
    /* what this one, or a style we do not have, does otherwise */
    if (a.p.jc != -1 && a.p.jc != s->align) a.s.align = (uint8_t)a.p.jc;
    if (a.p.line != -1 && a.p.line != (in.table && a.s.style == PS_NORMAL ? 20 : s->line)) a.s.line = (uint8_t)a.p.line;
    if (a.p.num > 0) {
        int kind, level = a.p.level == -1 ? 0 : a.p.level, num = list_of(r, a.p.num, level, &kind);
        if (kind) { a.s.list = (uint8_t)kind; a.s.num = (uint16_t)num; a.s.level = (uint8_t)level; if (a.s.style != PS_NORMAL) { a.s.list = PL_NONE; a.s.num = 0; a.s.level = 0; lose(r, "numbered headings"); } }
    }
    if (!a.s.list && a.p.ind != -1) a.s.indent = (uint8_t)least(most(a.p.ind - s->indent, 0), 24);
    a.s.new_page = (uint8_t)(!in.table && (a.p.page > 0 || r->page_next));
    r->page_next = 0;
    prop_t e = a.p;
    over(&e, &mark);
    a.end = to_look(r, &e, a.s.style);
    read_inline(r, x, &a, 0);
    /* (a paragraph with only a page break: the next one begins the page) */
    if (!(a.brk && !a.b.n && !in.table && !a.made)) flush_para(r, &a);
    else { free(a.b.t); free(a.b.r); if (a.s.new_page) { par_t z = { .s = a.s, .end = a.end }; flush_para(r, &z); } }
    if ((a.brk && !in.table) || section) r->page_next = 1;
}
static void read_table(rd_t* r, xml_t* x, shape_t in);
static void read_blocks(rd_t* r, xml_t* x, shape_t in) {
    for (int k; (k = xml_next(x)) != X_END && k != X_CLOSE; ) {
        if (k != X_OPEN) continue;
        if (xml_is(x, "p")) read_para(r, x, in);
        else if (xml_is(x, "tbl")) read_table(r, x, in);
        else if (through(x)) read_blocks(r, x, in);
        else if (xml_is(x, "sectPr")) {
            doc_t* d = r->d;
            while ((k = xml_next(x)) != X_END && k != X_CLOSE) {
                if (k != X_OPEN) continue;
                if (xml_is(x, "pgSz")) { d->page_w = least(most(xml_attr_int(x, "w", 11906) / 15, 200), 3000); d->page_h = least(most(xml_attr_int(x, "h", 16838) / 15, 200), 3000); }
                else if (xml_is(x, "pgMar")) {
                    d->left = least(most(xml_attr_int(x, "left", 1417) / 15, 0), 600); d->right = least(most(xml_attr_int(x, "right", 1417) / 15, 0), 600);
                    d->top = least(most(abs(xml_attr_int(x, "top", 1417)) / 15, 0), 600); d->bottom = least(most(abs(xml_attr_int(x, "bottom", 1417)) / 15, 0), 600);
                }
                else if (xml_is(x, "headerReference")) lose(r, "headers");
                else if (xml_is(x, "footerReference")) lose(r, "footers");
                else if (xml_is(x, "cols") && xml_attr_int(x, "num", 1) > 1) lose(r, "columns");
                skip(x);
            }
            if (d->left + d->right > d->page_w - 100) d->left = d->right = 20;
            if (d->top + d->bottom > d->page_h - 100) d->top = d->bottom = 20;
        }
        else skip(x);
    }
}
/* a cell's width in columns, and whether it goes on from the one above */
static int span_of(xml_t c, int* merged, int* lines) {
    int n = 1, k = xml_next(&c);
    char t[32];
    while (k == X_TEXT) k = xml_next(&c);
    if (k != X_OPEN || !xml_is(&c, "tcPr")) return 1;
    while ((k = xml_next(&c)) != X_END && k != X_CLOSE) {
        if (k != X_OPEN) continue;
        if (xml_is(&c, "gridSpan")) { n = least(most(xml_attr_int(&c, "val", 1), 1), 63); if (n > 1) *merged = 1; }
        if (xml_is(&c, "vMerge") && !(xml_attr(&c, "val", t, sizeof(t)) && !strcmp(t, "restart"))) *merged = 1;
        if (xml_is(&c, "tcBorders")) { *lines |= border(&c); continue; }
        skip(&c);
    }
    return n;
}
static void read_table(rd_t* r, xml_t* x, shape_t in) {
    uint16_t w[63];
    int grid = 0, cols = 0, lines = 0, merged = 0, rows = 0, k;
    char t[64];
    if (!in.table) {                                                   /* how wide it is, first */
        xml_t s = *x;
        int at = 0;
        for (int deep = 1; deep && (k = xml_next(&s)) != X_END; ) {
            if (k == X_CLOSE) { deep--; if (xml_is(&s, "tr")) cols = most(cols, at); continue; }
            if (k != X_OPEN) continue;
            if (xml_is(&s, "gridCol")) { if (grid < 63) w[grid++] = (uint16_t)least(most(xml_attr_int(&s, "w", 0) / 15, 0), 3000); skip(&s); }
            else if (xml_is(&s, "tblBorders")) lines |= border(&s);
            else if (xml_is(&s, "tblStyle")) { sty_t* y = xml_attr(&s, "val", t, sizeof(t)) ? style_of(r, t) : NULL; if (y && y->lines) lines = 1; skip(&s); }
            else if (xml_is(&s, "tr")) { at = 0; rows++; deep++; }
            else if (xml_is(&s, "tc")) { at += span_of(s, &merged, &lines); skip(&s); }
            else deep++;
        }
        cols = least(most(cols, 1), 63);
        if (!rows) { skip(x); return; }
        int sum = 0, page = r->d->page_w - r->d->left - r->d->right;
        for (int i = 0; i < cols && i < grid; i++) sum += w[i];
        if (grid < cols || sum < 20 * cols) { for (int i = 0; i < cols; i++) w[i] = (uint16_t)(page / cols); sum = page / cols * cols; }
        for (int i = 0; i < cols; i++) w[i] = (uint16_t)most(w[i], 20);
        in.table = (uint16_t)doc_add_table(r->d, cols, w, lines);
        if (!in.table) { skip(x); return; }
        if (merged) lose(r, "merged cells");
        rows = 0;
    } else { lose(r, "tables in tables"); rows = -1; }
    for (int deep = 1; deep && (k = xml_next(x)) != X_END; ) {
        if (k == X_CLOSE) { deep--; continue; }
        if (k != X_OPEN) continue;
        if (!xml_is(x, "tr")) { if (through(x)) deep++; else skip(x); continue; }
        int at = 0;
        if (rows >= 0) in.row = (uint16_t)rows++;
        for (int in_row = 1; in_row && (k = xml_next(x)) != X_END; ) {
            if (k == X_CLOSE) { in_row--; continue; }
            if (k != X_OPEN) continue;
            if (!xml_is(x, "tc")) { if (through(x)) in_row++; else skip(x); continue; }
            int span = span_of(*x, &merged, &lines), was = r->d->n;
            if (rows < 0) { read_blocks(r, x, in); continue; }        /* (in a cell: its text) */
            in.col = (uint16_t)least(at, cols - 1);
            read_blocks(r, x, in);
            if (at >= cols) continue;
            if (r->d->n == was) { par_t a = { .s = in, .end = { 0, 0, NO_COLOR, NO_COLOR, 0, 0 } }; flush_para(r, &a); }
            for (int i = 1; i < span && at + i < cols; i++) { par_t a = { .s = in, .end = { 0, 0, NO_COLOR, NO_COLOR, 0, 0 } }; a.s.col = (uint16_t)(at + i); flush_para(r, &a); }
            at += span;
        }
        if (rows >= 0) for (; at < cols; at++) { par_t a = { .s = in, .end = { 0, 0, NO_COLOR, NO_COLOR, 0, 0 } }; a.s.col = (uint16_t)at; flush_para(r, &a); }
    }
}

int docx_load(doc_t** out, const uint8_t* d, size_t n, char* err, size_t cap) {
    rd_t r = { 0 };
    char path[256] = "word/document.xml", t[256];
    size_t dn = 0, tn = 0;
    if (zip_open(&r.z, d, n)) { snprintf(err, cap, "The file is damaged: its end is missing."); return -1; }
    char* top = zip_take(&r.z, "_rels/.rels", &tn);
    if (top) {
        xml_t x = xml(top, tn);
        for (int k; (k = xml_next(&x)) != X_END; ) if (k == X_OPEN && xml_is(&x, "Relationship") && xml_attr(&x, "Type", t, sizeof(t)) && strrchr(t, '/') && !strcmp(strrchr(t, '/'), "/officeDocument") && xml_attr(&x, "Target", t, sizeof(t))) snprintf(path, sizeof(path), "%s", *t == '/' ? t + 1 : t);
        free(top);
    }
    char* s = zip_take(&r.z, path, &dn);
    if (!s || !memmem(s, dn, "document", 8)) {
        size_t mn = 0;
        char* m = zip_take(&r.z, "mimetype", &mn);
        snprintf(err, cap, m && strstr(m, "opendocument.text") ? "This is an OpenDocument text (.odt). Save it as .docx first." : "This is not a text (.docx).");
        free(m); free(s);
        return -1;
    }
    char* slash = strrchr(path, '/');
    char rel[540];
    snprintf(r.base, sizeof(r.base), "%.*s", slash ? (int)(slash + 1 - path) : 0, path);
    snprintf(rel, sizeof(rel), "%s_rels/%s.rels", r.base, slash ? slash + 1 : path);
    r.rels = zip_take(&r.z, rel, &r.nrels);
    if (!r.rels) { r.nrels = 0; }
    r.d = doc_new();
    doc_clear(r.d);
    r.normal = -1;
    read_styles(&r);
    read_numbering(&r);
    xml_t x = xml(s, dn);
    for (int k; (k = xml_next(&x)) != X_END; ) {
        if (k != X_OPEN || !xml_is(&x, "body")) continue;
        /* (the page first: a table without widths is as wide) */
        xml_t y = x;
        for (int deep = 1, q; deep && (q = xml_next(&y)) != X_END; ) {
            if (q == X_CLOSE) { deep--; continue; }
            if (q != X_OPEN) continue;
            if (xml_is(&y, "pgSz")) r.d->page_w = least(most(xml_attr_int(&y, "w", 11906) / 15, 200), 3000);
            if (xml_is(&y, "pgMar")) { r.d->left = least(most(xml_attr_int(&y, "left", 1417) / 15, 0), 600); r.d->right = least(most(xml_attr_int(&y, "right", 1417) / 15, 0), 600); }
            deep++;
        }
        read_blocks(&r, &x, (shape_t){ 0 });
    }
    doc_tidy(r.d);
    free(s); free(r.rels); free(r.st); free(r.num); free(r.abs);
    *out = r.d;
    return 0;
}

/* ── writing ── */

#define HEAD "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
#define W "http://schemas.openxmlformats.org/wordprocessingml/2006/main"
#define DOCS "http://schemas.openxmlformats.org/officeDocument/2006/relationships"
static const char* const ID[PS_STYLES] = { "Normal", "Title", "Subtitle", "Heading1", "Heading2", "Heading3", "Heading4", "Quote", "Code" };
static const char* const NAME[PS_STYLES] = { "Normal", "Title", "Subtitle", "heading 1", "heading 2", "heading 3", "heading 4", "Quote", "Code" };
static const char* const JC[] = { "left", "left", "center", "right", "both" };

static void mono(out_t* o) { put_s(o, "<w:rFonts w:ascii=\"Courier New\" w:hAnsi=\"Courier New\" w:cs=\"Courier New\"/>"); }
static void write_look(out_t* o, const look_t* l) {
    look_t z = { 0, 0, NO_COLOR, NO_COLOR, 0, 0 }, c = *l;
    c.image = 0;
    if (same_look(&c, &z)) return;
    put_s(o, "<w:rPr>");
    if (l->link) put_s(o, "<w:rStyle w:val=\"Hyperlink\"/>");
    if (l->flags & TF_MONO) mono(o);
    if (l->flags & (TF_BOLD | TF_NO_BOLD)) put_s(o, l->flags & TF_BOLD ? "<w:b/>" : "<w:b w:val=\"0\"/>");
    if (l->flags & (TF_ITALIC | TF_NO_ITALIC)) put_s(o, l->flags & TF_ITALIC ? "<w:i/>" : "<w:i w:val=\"0\"/>");
    if (l->flags & TF_STRIKE) put_s(o, "<w:strike/>");
    if (l->color != NO_COLOR) put_f(o, "<w:color w:val=\"%06X\"/>", l->color & 0xFFFFFF);
    if (l->size) put_f(o, "<w:sz w:val=\"%d\"/><w:szCs w:val=\"%d\"/>", l->size, l->size);
    if (l->flags & TF_UNDERLINE) put_s(o, "<w:u w:val=\"single\"/>");
    if (l->mark != NO_COLOR) put_f(o, "<w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"%06X\"/>", l->mark & 0xFFFFFF);
    if (l->flags & (TF_SUPER | TF_SUB)) put_s(o, l->flags & TF_SUPER ? "<w:vertAlign w:val=\"superscript\"/>" : "<w:vertAlign w:val=\"subscript\"/>");
    put_s(o, "</w:rPr>");
}
/* lists: one w:num for each of ours (one more where a level of it has two kinds) */
typedef struct { int num; uint8_t kind[LEVELS]; } wnum_t;
typedef struct { wnum_t* v; int n; } wnums_t;
static int wnum(wnums_t* w, const shape_t* s) {
    for (int i = w->n - 1; i >= 0; i--) {
        if (w->v[i].num != s->num) continue;
        uint8_t* k = &w->v[i].kind[s->level];
        if (*k && *k != s->list) continue;
        *k = s->list;
        return i + 1;
    }
    w->v = (wnum_t*)grown(w->v, (size_t)(w->n + 1) * sizeof(wnum_t));
    memset(&w->v[w->n], 0, sizeof(wnum_t));
    w->v[w->n].num = s->num;
    w->v[w->n].kind[s->level] = s->list;
    return ++w->n;
}
static void write_picture(out_t* o, const doc_t* d, int image, int id) {
    const image_t* m = &d->image[image - 1];
    long cx = (long)m->w * 9525, cy = (long)m->h * 9525;
    put_f(o, "<w:drawing><wp:inline distT=\"0\" distB=\"0\" distL=\"0\" distR=\"0\"><wp:extent cx=\"%ld\" cy=\"%ld\"/><wp:docPr id=\"%d\" name=\"Picture %d\"/><a:graphic xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\">", cx, cy, id, id);
    put_f(o, "<a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\"><pic:pic xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\"><pic:nvPicPr><pic:cNvPr id=\"%d\" name=\"image%d.%s\"/><pic:cNvPicPr/></pic:nvPicPr>", id, image, m->kind);
    put_f(o, "<pic:blipFill><a:blip r:embed=\"rIdP%d\"/><a:stretch><a:fillRect/></a:stretch></pic:blipFill><pic:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"%ld\" cy=\"%ld\"/></a:xfrm><a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></pic:spPr></pic:pic></a:graphicData></a:graphic></wp:inline></w:drawing>", image, cx, cy);
}
static void write_para(out_t* o, const doc_t* d, const para_t* p, wnums_t* w, char* used, int* pics) {
    const shape_t* s = &p->s;
    put_s(o, "<w:p>");
    look_t z = { 0, 0, NO_COLOR, NO_COLOR, 0, 0 };
    int look = !p->n && !same_look(&p->r[0].look, &z);
    if (s->style || s->align || s->list || s->new_page || s->line || s->indent || look || (s->table && !s->style)) {
        put_s(o, "<w:pPr>");
        if (s->style) put_f(o, "<w:pStyle w:val=\"%s\"/>", ID[s->style]);
        if (s->new_page) put_s(o, "<w:pageBreakBefore/>");
        if (s->list) put_f(o, "<w:numPr><w:ilvl w:val=\"%d\"/><w:numId w:val=\"%d\"/></w:numPr>", s->level, wnum(w, s));
        int cell = s->table && s->style == PS_NORMAL;                /* (a cell's text: close together) */
        if (s->line || cell) { put_s(o, "<w:spacing"); if (cell) put_s(o, " w:before=\"0\" w:after=\"0\""); put_f(o, " w:line=\"%d\" w:lineRule=\"auto\"/>", (s->line ? s->line : 20) * 12); }
        if (s->indent && !s->list) put_f(o, "<w:ind w:left=\"%d\"/>", (s->indent + d->st[s->style].indent) * 284);
        if (s->align) put_f(o, "<w:jc w:val=\"%s\"/>", JC[s->align]);
        if (look) write_look(o, &p->r[0].look);
        put_s(o, "</w:pPr>");
    }
    int link = 0;
    for (int k = 0, a = 0; k < p->nr && p->n; a = p->r[k++].end) {
        const look_t* l = &p->r[k].look;
        if (l->link != link) {
            if (link) put_s(o, "</w:hyperlink>");
            if (l->link) put_f(o, "<w:hyperlink r:id=\"rIdL%d\">", l->link);
            link = l->link;
        }
        put_s(o, "<w:r>");
        write_look(o, l);
        out_t t = { 0 };
#define TEXT() do { if (t.n) { put_n(&t, "", 1); put_s(o, "<w:t xml:space=\"preserve\">"); put_esc(o, t.s); put_s(o, "</w:t>"); t.n = 0; } } while (0)
        for (int i = a; i < p->r[k].end; i++) {
            if (p->t[i] == '\t') { TEXT(); put_s(o, "<w:tab/>"); }
            else if (p->r[k].end - i >= 3 && !memcmp(p->t + i, LINE_END, 3)) { TEXT(); put_s(o, "<w:br/>"); i += 2; }
            else if (p->r[k].end - i >= 3 && !memcmp(p->t + i, "\xEF\xBF\xBC", 3)) { TEXT(); if (l->image) { used[l->image] = 1; write_picture(o, d, l->image, ++*pics); } i += 2; }
            else put_n(&t, p->t + i, 1);
        }
        TEXT();
#undef TEXT
        free(t.s);
        put_s(o, "</w:r>");
    }
    if (link) put_s(o, "</w:hyperlink>");
    put_s(o, "</w:p>");
}
static void write_styles(out_t* o, const doc_t* d) {
    put_s(o, HEAD "<w:styles xmlns:w=\"" W "\"><w:docDefaults><w:rPrDefault><w:rPr><w:rFonts w:ascii=\"");
    put_esc(o, d->font); put_s(o, "\" w:hAnsi=\""); put_esc(o, d->font); put_s(o, "\" w:eastAsia=\""); put_esc(o, d->font); put_s(o, "\" w:cs=\""); put_esc(o, d->font);
    put_s(o, "\"/><w:sz w:val=\"22\"/><w:szCs w:val=\"22\"/></w:rPr></w:rPrDefault><w:pPrDefault/></w:docDefaults>");
    for (int i = 0; i < PS_STYLES; i++) {
        const style_t* s = &d->st[i];
        put_f(o, "<w:style w:type=\"paragraph\"%s w:styleId=\"%s\"><w:name w:val=\"%s\"/>", i ? "" : " w:default=\"1\"", ID[i], NAME[i]);
        if (i) put_s(o, "<w:basedOn w:val=\"Normal\"/>");
        if (i && i != PS_CODE && i != PS_QUOTE) put_s(o, "<w:next w:val=\"Normal\"/>");
        put_s(o, "<w:qFormat/><w:pPr>");
        if (i == PS_TITLE || (i >= PS_H1 && i <= PS_H4)) put_s(o, "<w:keepNext/>");
        put_f(o, "<w:spacing w:before=\"%d\" w:after=\"%d\" w:line=\"%d\" w:lineRule=\"auto\"/><w:ind w:left=\"%d\"/><w:jc w:val=\"%s\"/>", s->before, s->after, (s->line ? s->line : 20) * 12, s->indent * 284, JC[s->align]);
        if (i >= PS_H1 && i <= PS_H4) put_f(o, "<w:outlineLvl w:val=\"%d\"/>", i - PS_H1);
        put_s(o, "</w:pPr><w:rPr>");
        if (s->flags & TF_MONO) mono(o);
        put_s(o, s->flags & TF_BOLD ? "<w:b/>" : "<w:b w:val=\"0\"/>");
        put_s(o, s->flags & TF_ITALIC ? "<w:i/>" : "<w:i w:val=\"0\"/>");
        if (s->color != NO_COLOR) put_f(o, "<w:color w:val=\"%06X\"/>", s->color & 0xFFFFFF); else put_s(o, "<w:color w:val=\"auto\"/>");
        put_f(o, "<w:sz w:val=\"%d\"/><w:szCs w:val=\"%d\"/>", s->size, s->size);
        put_s(o, s->flags & TF_UNDERLINE ? "<w:u w:val=\"single\"/>" : "<w:u w:val=\"none\"/>");
        put_s(o, "</w:rPr></w:style>");
    }
    put_s(o, "<w:style w:type=\"character\" w:styleId=\"Hyperlink\"><w:name w:val=\"Hyperlink\"/><w:rPr><w:color w:val=\"0563C1\"/><w:u w:val=\"single\"/></w:rPr></w:style></w:styles>");
}
static void write_numbering(out_t* o, const wnums_t* w) {
    static const char* const F[PL_KINDS] = { "decimal", "bullet", "decimal", "lowerLetter", "lowerRoman", "upperLetter", "upperRoman" };
    static const uint8_t NUMBERS[3] = { PL_NUMBER, PL_LETTER, PL_ROMAN };
    put_s(o, HEAD "<w:numbering xmlns:w=\"" W "\">");
    for (int i = 0; i < w->n; i++) {
        put_f(o, "<w:abstractNum w:abstractNumId=\"%d\"><w:multiLevelType w:val=\"multilevel\"/>", i);
        int bullets = 1;
        for (int k = 0; k < LEVELS; k++) if (w->v[i].kind[k] && w->v[i].kind[k] != PL_BULLET) bullets = 0;
        for (int k = 0; k < LEVELS; k++) {
            int kind = w->v[i].kind[k] ? w->v[i].kind[k] : bullets ? PL_BULLET : NUMBERS[k % 3];
            put_f(o, "<w:lvl w:ilvl=\"%d\"><w:start w:val=\"1\"/><w:numFmt w:val=\"%s\"/><w:lvlText w:val=\"", k, F[kind]);
            if (kind == PL_BULLET) put_s(o, k % 3 == 0 ? "\xE2\x80\xA2" : k % 3 == 1 ? "\xE2\x97\xA6" : "\xE2\x96\xAA"); else put_f(o, "%%%d.", k + 1);
            put_f(o, "\"/><w:lvlJc w:val=\"left\"/><w:pPr><w:ind w:left=\"%d\" w:hanging=\"360\"/></w:pPr></w:lvl>", 480 * (k + 1));
        }
        put_s(o, "</w:abstractNum>");
    }
    for (int i = 0; i < w->n; i++) put_f(o, "<w:num w:numId=\"%d\"><w:abstractNumId w:val=\"%d\"/></w:num>", i + 1, i);
    put_s(o, "</w:numbering>");
}
int docx_text(doc_t* d, out_t* out) {
    zipw_t z = { 0 };
    out_t o = { 0 };
    wnums_t w = { 0 };
    char* used = (char*)memset(grown(NULL, (size_t)d->nimage + 1), 0, (size_t)d->nimage + 1);
    int bad = 0, pics = 0;
#define PUT(name) do { bad |= zip_put(&z, name, &o); o.n = 0; } while (0)
    put_s(&o, HEAD "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\"><Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/><Default Extension=\"xml\" ContentType=\"application/xml\"/>"
          "<Default Extension=\"png\" ContentType=\"image/png\"/><Default Extension=\"jpg\" ContentType=\"image/jpeg\"/><Default Extension=\"gif\" ContentType=\"image/gif\"/><Default Extension=\"bmp\" ContentType=\"image/bmp\"/>"
          "<Override PartName=\"/word/document.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/><Override PartName=\"/word/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml\"/>"
          "<Override PartName=\"/word/numbering.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.numbering+xml\"/></Types>");
    PUT("[Content_Types].xml");
    put_s(&o, HEAD "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"><Relationship Id=\"rId1\" Type=\"" DOCS "/officeDocument\" Target=\"word/document.xml\"/></Relationships>");
    PUT("_rels/.rels");
    put_s(&o, HEAD "<w:document xmlns:w=\"" W "\" xmlns:r=\"" DOCS "\" xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\"><w:body>");
    for (int i = 0; i < d->n; i++) {
        const shape_t *s = &d->p[i]->s, *b = i ? &d->p[i - 1]->s : NULL, *a = i + 1 < d->n ? &d->p[i + 1]->s : NULL;
        if (s->table) {
            const table_t* t = &d->table[s->table - 1];
            if (!b || b->table != s->table) {
                static const char* const SIDE[] = { "top", "left", "bottom", "right", "insideH", "insideV" };
                int sum = 0;
                for (int c = 0; c < t->cols; c++) sum += t->w[c];
                put_f(&o, "<w:tbl><w:tblPr><w:tblW w:w=\"%d\" w:type=\"dxa\"/>", sum * 15);
                if (t->lines) { put_s(&o, "<w:tblBorders>"); for (int k = 0; k < 6; k++) put_f(&o, "<w:%s w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"808080\"/>", SIDE[k]); put_s(&o, "</w:tblBorders>"); }
                put_s(&o, "<w:tblLayout w:type=\"fixed\"/></w:tblPr><w:tblGrid>");
                for (int c = 0; c < t->cols; c++) put_f(&o, "<w:gridCol w:w=\"%d\"/>", t->w[c] * 15);
                put_s(&o, "</w:tblGrid>");
            }
            if (!b || b->table != s->table || b->row != s->row) put_s(&o, "<w:tr>");
            if (!b || b->table != s->table || b->row != s->row || b->col != s->col) put_f(&o, "<w:tc><w:tcPr><w:tcW w:w=\"%d\" w:type=\"dxa\"/></w:tcPr>", t->w[s->col] * 15);
        }
        write_para(&o, d, d->p[i], &w, used, &pics);
        if (s->table) {
            int end = !a || a->table != s->table, row = end || a->row != s->row, cell = row || a->col != s->col;
            if (cell) put_s(&o, "</w:tc>");
            if (row) put_s(&o, "</w:tr>");
            if (end) put_s(&o, "</w:tbl>");
        }
    }
    put_f(&o, "<w:sectPr><w:pgSz w:w=\"%d\" w:h=\"%d\"%s/><w:pgMar w:top=\"%d\" w:right=\"%d\" w:bottom=\"%d\" w:left=\"%d\" w:header=\"708\" w:footer=\"708\" w:gutter=\"0\"/></w:sectPr></w:body></w:document>",
          d->page_w == 794 ? 11906 : d->page_w * 15, d->page_h == 1123 ? 16838 : d->page_h * 15, d->page_w > d->page_h ? " w:orient=\"landscape\"" : "", d->top * 15, d->right * 15, d->bottom * 15, d->left * 15);
    PUT("word/document.xml");
    put_s(&o, HEAD "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"><Relationship Id=\"rId1\" Type=\"" DOCS "/styles\" Target=\"styles.xml\"/><Relationship Id=\"rId2\" Type=\"" DOCS "/numbering\" Target=\"numbering.xml\"/>");
    for (int i = 0; i < d->nlink; i++) { put_f(&o, "<Relationship Id=\"rIdL%d\" Type=\"" DOCS "/hyperlink\" Target=\"", i + 1); put_esc(&o, d->link[i]); put_s(&o, "\" TargetMode=\"External\"/>"); }
    for (int i = 1; i <= d->nimage; i++) if (used[i]) put_f(&o, "<Relationship Id=\"rIdP%d\" Type=\"" DOCS "/image\" Target=\"media/image%d.%s\"/>", i, i, d->image[i - 1].kind);
    put_s(&o, "</Relationships>");
    PUT("word/_rels/document.xml.rels");
    write_styles(&o, d);
    PUT("word/styles.xml");
    write_numbering(&o, &w);
    PUT("word/numbering.xml");
    for (int i = 1; i <= d->nimage; i++) if (used[i]) {
        char name[64];
        put_n(&o, d->image[i - 1].d, d->image[i - 1].n);
        snprintf(name, sizeof(name), "word/media/image%d.%s", i, d->image[i - 1].kind);
        PUT(name);
    }
#undef PUT
    zip_end(&z);
    free(o.s); free(used); free(w.v);
    *out = z.o;
    return bad;
}
