/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Writer's document, without its window (tools/test_writer.py) */
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "doc.h"

static int g_ok, g_bad;
static doc_t* D;
static void ok(int yes, const char* what) { if (yes) g_ok++; else { g_bad++; printf("FAIL %s\n", what); } }
static const look_t PLAIN = { 0, 0, NO_COLOR, NO_COLOR, 0, 0 };
static pos_t at(int p, int o) { return (pos_t){ p, o }; }
static pos_t type(pos_t p, const char* s) { return doc_type(D, p, s, (int)strlen(s), doc_look(D, p)); }
static void has(const char* want) {
    size_t n;
    char* t = doc_text(D, at(0, 0), doc_last(D), &n);
    if (strcmp(t, want) || n != strlen(want)) { g_bad++; printf("FAIL it has '%s', not '%s'\n", t, want); } else g_ok++;
    free(t);
}
static void fresh(void) { doc_free(D); D = doc_new(); }

/* what must always hold: NULL, or what does not */
static const char* wrong(const doc_t* d) {
    if (d->n < 1) return "no paragraph";
    if (d->p[d->n - 1]->s.table) return "ends with a table";
    for (int i = 0; i < d->n; i++) {
        const para_t* p = d->p[i];
        if (p->refs < 1) return "let go";
        if (p->nr < 1 || p->r[p->nr - 1].end != p->n || p->t[p->n]) return "the last run";
        for (int k = 0, a = 0; k < p->nr; a = p->r[k++].end) { if (p->r[k].end <= a && p->n) return "runs in disorder"; if (k && same_look(&p->r[k].look, &p->r[k - 1].look)) return "two runs alike"; }
        for (int o = 0; o < p->n; ) { int c = (unsigned char)p->t[o], n = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 ? 4 : 0; if (!n || c == '\n' || o + n > p->n) return "half a letter"; o += n; }
        int t = p->s.table;
        if (!t) continue;
        if (t > d->ntable || p->s.col >= d->table[t - 1].cols) return "a cell that is not there";
        const para_t* b = i ? d->p[i - 1] : NULL;
        if (!b || !b->s.table) { if (p->s.row || p->s.col) return "a table without its first cell"; }
        else if (b->s.table != t) return "two tables touch";
        else if (!(b->s.row == p->s.row && (b->s.col == p->s.col || b->s.col + 1 == p->s.col)) && !(p->s.row == b->s.row + 1 && !p->s.col && b->s.col == d->table[t - 1].cols - 1)) return "a cell is missing";
        if (d->p[i + 1]->s.table != t && p->s.col != d->table[t - 1].cols - 1) return "a row cut short";
    }
    return NULL;
}
static void sound(const char* when) { const char* w = wrong(D); if (w) { g_bad++; printf("FAIL %s: %s\n", when, w); } else g_ok++; }

static void edits(void) {
    fresh();
    pos_t p = type(at(0, 0), "Hello world"); ok(p.p == 0 && p.o == 11, "typed"); has("Hello world");
    p = type(at(0, 5), ","); has("Hello, world"); p = type(at(0, 6), "\n"); has("Hello,\n world"); ok(p.p == 1 && p.o == 0, "a line more");
    ok(doc_undo(D, &p) && p.p == 0 && p.o == 6, "undo"); has("Hello, world"); ok(doc_undo(D, NULL) && doc_undo(D, NULL), "undo both"); has(""); ok(!doc_undo(D, NULL), "nothing left"); ok(doc_redo(D, NULL) && doc_redo(D, NULL) && doc_redo(D, &p) && p.p == 1, "redo"); has("Hello,\n world"); ok(!doc_redo(D, NULL), "nothing left");
    /* a word is one undo */
    fresh(); p = at(0, 0);
    for (const char* s = "one two"; *s; s++) p = doc_type(D, p, s, 1, PLAIN);
    has("one two"); doc_undo(D, &p); has("one "); ok(p.o == 4, "where the word was"); doc_undo(D, &p); has("");
    /* erased */
    fresh(); type(at(0, 0), "abc\ndef\nghi"); doc_erase(D, at(0, 1), at(2, 1)); has("ahi"); doc_undo(D, NULL); has("abc\ndef\nghi"); doc_erase(D, at(2, 0), at(1, 3)); has("abc\ndefghi");
    doc_erase(D, at(0, 0), doc_last(D)); has(""); ok(D->n == 1, "one stays"); sound("erased");
    /* looks */
    fresh(); type(at(0, 0), "plain bold plain"); doc_set_look(D, at(0, 6), at(0, 10), L_FLAG_ON, TF_BOLD); ok(D->p[0]->nr == 3 && doc_look_of(D->p[0], 6).flags == TF_BOLD && !doc_look_of(D->p[0], 10).flags, "bold"); ok(doc_look(D, at(0, 10)).flags == TF_BOLD && !doc_look(D, at(0, 6)).flags, "typed like the letter before");
    type(at(0, 10), "er"); ok(D->p[0]->nr == 3 && D->p[0]->r[1].end == 12, "typed in bold"); doc_set_look(D, at(0, 0), at(0, 18), L_COLOR, 0xFF0000); doc_set_look(D, at(0, 0), at(0, 18), L_FLAG_OFF, TF_BOLD); ok(D->p[0]->nr == 1, "all alike"); doc_undo(D, NULL); ok(D->p[0]->nr == 3, "undo a look");
    doc_set_look(D, at(0, 0), at(0, 3), L_FLAG_ON, TF_SUPER); doc_set_look(D, at(0, 0), at(0, 3), L_FLAG_ON, TF_SUB); ok(doc_look_of(D->p[0], 0).flags == TF_SUB, "above or below");
    /* an empty one keeps what was chosen for it */
    fresh(); doc_set_look(D, at(0, 0), at(0, 0), L_FLAG_ON, TF_ITALIC); type(at(0, 0), "x"); ok(doc_look_of(D->p[0], 0).flags == TF_ITALIC, "chosen before it is typed");
    /* a link is not typed on */
    fresh(); type(at(0, 0), "see here"); doc_set_look(D, at(0, 4), at(0, 8), L_LINK, (uint32_t)doc_add_link(D, "https://example.org/")); ok(!doc_look(D, at(0, 8)).link && doc_look(D, at(0, 6)).link, "a link's end"); ok(doc_add_link(D, "https://example.org/") == 1, "one of each");
    /* paragraphs */
    fresh(); type(at(0, 0), "Chapter"); doc_set_shape(D, 0, 0, S_STYLE, PS_H1); p = doc_enter(D, at(0, 7)); ok(D->p[1]->s.style == PS_NORMAL && D->p[0]->s.style == PS_H1 && p.p == 1, "after a title: text");
    p = type(p, "one"); doc_set_shape(D, 1, 1, S_LIST, PL_NUMBER); p = doc_enter(D, p); ok(D->p[2]->s.list == PL_NUMBER && D->p[2]->s.num == D->p[1]->s.num, "the list goes on"); doc_set_shape(D, 2, 2, S_LEVEL, 1); ok(D->p[2]->s.level == 1, "further in"); doc_enter(D, p); ok(D->n == 3 && D->p[2]->s.level == 0, "Enter: a level out"); doc_enter(D, p); ok(D->n == 3 && !D->p[2]->s.list, "... and out of the list");
    p = type(at(2, 0), "two"); doc_set_shape(D, 2, 2, S_LIST, PL_NUMBER); ok(D->p[2]->s.num == D->p[1]->s.num, "joins the list above"); ok(doc_enter(D, at(0, 0)).p == 1 && D->p[0]->s.style == PS_NORMAL && D->p[1]->s.style == PS_H1, "Enter before a title"); sound("paragraphs");
    /* going through it */
    fresh(); type(at(0, 0), "L'\xC3\xA9t\xC3\xA9, e\xCC\x81t\xC3\xA9  fini\nsuite"); p = doc_step(D, at(0, 2), 1, 0); ok(p.o == 4, "a letter of two bytes"); p = doc_step(D, at(0, 9), 1, 0); ok(p.o == 12, "a letter and its accent"); ok(doc_step(D, p, -1, 0).o == 9, "and back");
    p = doc_step(D, at(0, 0), 1, 1); ok(p.o == 7, "a word"); p = doc_step(D, p, 1, 1); ok(p.o == 9, "a comma"); p = doc_step(D, p, 1, 1); ok(p.o == 17, "a word, and the spaces"); p = doc_step(D, p, 1, 1); ok(p.o == 21, "the last"); p = doc_step(D, p, 1, 1); ok(p.p == 1 && !p.o, "the next line"); p = doc_step(D, p, -1, 1); ok(!p.p && p.o == 21, "back up"); ok(doc_step(D, p, -1, 1).o == 17, "back a word");
    pos_t a, b; doc_word(D, at(0, 18), &a, &b); ok(a.o == 17 && b.o == 21, "the word there"); ok(doc_find(D, at(0, 0), "FINI", &a, &b) && a.o == 17 && b.o == 21, "find"); ok(doc_find(D, at(1, 2), "l'\xC3\x89T", &a, &b) && !a.p && !a.o, "find, from the top again"); ok(!doc_find(D, at(0, 0), "zebra", &a, &b), "not there");
    int w, l; doc_count(D, &w, &l); ok(w == 4, "words");
}
static void tables(void) {
    fresh(); type(at(0, 0), "before after");
    pos_t p = doc_new_table(D, at(0, 7), 2, 3, 600); ok(D->n == 8 && p.p == 1 && D->table[0].cols == 3 && D->table[0].w[0] == 200, "a table"); sound("a table");
    for (int i = 0; i < 6; i++) { char t[2] = { (char)('a' + i), 0 }; type(at(1 + i, 0), t); }
    has("before \na\tb\tc\nd\te\tf\nafter");
    p = doc_edit_table(D, at(2, 0), T_ROW_BELOW); sound("a row below"); has("before \na\tb\tc\n\t\t\nd\te\tf\nafter"); ok(D->p[p.p]->s.row == 1 && D->p[p.p]->s.col == 1, "in the new row"); doc_undo(D, NULL); has("before \na\tb\tc\nd\te\tf\nafter");
    doc_edit_table(D, at(2, 0), T_ROW_ABOVE); sound("a row above"); has("before \n\t\t\na\tb\tc\nd\te\tf\nafter"); doc_undo(D, NULL);
    p = doc_edit_table(D, at(2, 0), T_COL_LEFT); sound("a column left"); has("before \na\t\tb\tc\nd\t\te\tf\nafter"); ok(D->table[D->p[1]->s.table - 1].cols == 4, "four of them"); doc_undo(D, NULL); ok(D->table[D->p[1]->s.table - 1].cols == 3, "three again");
    doc_edit_table(D, at(3, 0), T_COL_RIGHT); sound("a column right"); has("before \na\tb\tc\t\nd\te\tf\t\nafter"); doc_undo(D, NULL);
    p = doc_edit_table(D, at(2, 0), T_DEL_COL); sound("a column less"); has("before \na\tc\nd\tf\nafter"); ok(D->p[p.p]->s.col == 1, "beside it"); p = doc_edit_table(D, at(3, 0), T_DEL_ROW); sound("a row less"); has("before \na\tc\nafter"); p = doc_edit_table(D, p, T_DEL_ROW); sound("no table"); has("before \nafter"); doc_undo(D, NULL); doc_undo(D, NULL); doc_undo(D, NULL); has("before \na\tb\tc\nd\te\tf\nafter");
    /* erasing over cells empties them */
    doc_erase(D, at(1, 0), at(3, 1)); sound("cells erased"); has("before \n\t\t\nd\te\tf\nafter"); doc_undo(D, NULL); doc_erase(D, at(0, 3), at(2, 1)); sound("from before, into it"); has("bef\n\t\tc\nd\te\tf\nafter"); doc_undo(D, NULL); doc_erase(D, at(5, 0), at(7, 2)); sound("from in it, to after"); has("before \na\tb\tc\nd\t\t\nter"); doc_undo(D, NULL);
    doc_erase(D, at(0, 3), at(7, 2)); sound("all of it"); has("befter"); doc_undo(D, NULL); has("before \na\tb\tc\nd\te\tf\nafter");
    /* copied */
    doc_t* c = doc_clip(D, at(0, 0), doc_last(D)); doc_paste(D, doc_last(D), c); sound("pasted whole"); has("before \na\tb\tc\nd\te\tf\nafterbefore \na\tb\tc\nd\te\tf\nafter"); doc_free(c); doc_undo(D, NULL);
    c = doc_clip(D, at(1, 0), at(3, 1)); doc_paste(D, doc_last(D), c); sound("a row pasted"); has("before \na\tb\tc\nd\te\tf\nafter\na\tb\tc\n"); doc_undo(D, NULL); doc_paste(D, at(5, 1), c); sound("into a cell"); has("before \na\tb\tc\nd\tea\nb\nc\tf\nafter"); doc_free(c); doc_undo(D, NULL);
    c = doc_clip(D, at(2, 0), at(2, 1)); doc_paste(D, at(0, 3), c); has("befbore \na\tb\tc\nd\te\tf\nafter"); doc_free(c); doc_undo(D, NULL); c = doc_clip(D, at(2, 0), at(5, 1)); doc_paste(D, doc_last(D), c); sound("a part of it: text"); doc_free(c);
}
/* anything, in any order: it stays sound, and undo goes all the way back */
static unsigned g_seed = 12345;
static int rnd(int n) { g_seed = g_seed * 1103515245u + 12345u; return (int)((g_seed >> 8) % (unsigned)n); }
static pos_t some(void) { pos_t p = { rnd(D->n), 0 }; for (int i = rnd(12); i; i--) { pos_t q = doc_step(D, p, 1, rnd(3) == 0); if (q.p != p.p) break; p = q; } return p; }
static void anything(void) {
    static const char* const TEXT[] = { "a", " ", "word", "two\nlines", "\xC3\xA9", "\xE2\x82\xAC 5", "\n", "\n\n", "\xF0\x9F\x98\x80", "long text, with several words" };
    for (int round = 0; round < 60; round++) {
        fresh();
        doc_t* clip = NULL;
        int done = 0;
        for (int i = 0; i < 150; i++) {
            pos_t a = some(), b = some();
            switch (rnd(14)) {
            case 0: case 1: case 2: type(a, TEXT[rnd(10)]); break;
            case 3: doc_erase(D, a, b); break;
            case 4: doc_enter(D, a); break;
            case 5: doc_set_look(D, a, b, L_FLAG_ON, 1u << rnd(7)); break;
            case 6: doc_set_look(D, a, b, rnd(2) ? L_COLOR : L_SIZE, (uint32_t)rnd(60)); break;
            case 7: doc_set_shape(D, a.p, b.p, rnd(7), rnd(4)); break;
            case 8: doc_new_table(D, a, 1 + rnd(3), 1 + rnd(4), 600); break;
            case 9: doc_edit_table(D, a, rnd(8)); break;
            case 10: doc_free(clip); clip = doc_clip(D, a, b); break;
            case 11: if (clip && D->n < 400) doc_paste(D, a, clip); break;
            case 12: if (doc_undo(D, NULL) && rnd(2)) doc_redo(D, NULL); break;
            case 13: doc_erase(D, a, doc_step(D, a, rnd(2) ? 1 : -1, 0)); break;
            }
            const char* w = wrong(D);
            if (w) { g_bad++; printf("FAIL round %d, step %d: %s\n", round, i, w); doc_free(clip); return; }
            done++;
        }
        size_t n1, n2;
        char* end = doc_text(D, at(0, 0), doc_last(D), &n1);
        int steps = 0;
        while (doc_undo(D, NULL)) { steps++; if (wrong(D)) break; }
        if (steps < 500 && (D->n != 1 || D->p[0]->n)) { g_bad++; printf("FAIL round %d: undo does not end at the start\n", round); }
        while (steps--) doc_redo(D, NULL);
        char* again = doc_text(D, at(0, 0), doc_last(D), &n2);
        ok(n1 == n2 && !strcmp(end, again) && !wrong(D), "redo: as it was");
        free(end); free(again);
        doc_free(clip);
    }
}

#include "writer_files.h"

/* changed since it was saved? */
static void saved(void) {
    look_t l = { .color = NO_COLOR, .mark = NO_COLOR };
    pos_t p = { 0, 0 };
    doc_t* d = doc_new();
    ok(!d->dirty, "a new one: not changed");
    p = doc_type(d, p, "ab", 2, l);
    ok(d->dirty, "typed: changed");
    doc_saved(d);
    ok(!d->dirty, "saved: not");
    p = doc_type(d, p, "c", 1, l);
    ok(d->dirty, "typed on: changed");
    doc_undo(d, &p);
    ok(!d->dirty && d->p[0]->n == 2, "undone as far as what was saved: not");
    doc_undo(d, &p);
    ok(d->dirty && !d->p[0]->n, "further: changed");
    doc_redo(d, &p);
    ok(!d->dirty, "redone: not");
    doc_touched(d);
    doc_undo(d, &p); doc_redo(d, &p);
    ok(d->dirty, "its page changed: undo does not take that back");
    doc_saved(d);
    for (int i = 0; i < 600; i++) { doc_begin(d, p); p = doc_type(d, p, "x", 1, l); doc_end(d, p); }
    while (doc_undo(d, &p)) {}
    ok(d->dirty, "more than undo keeps: changed");
    doc_free(d);
}

/* damaged ones (tools/bent.py): refused, or a sound document that can be laid out and saved */
static int bent(const char* dir) {
    int read = 0, bad = 0;
    for (int i = 0; ; i++) {
        char path[600], err[300];
        doc_t* x;
        snprintf(path, sizeof(path), "%s/bent-%d.docx", dir, i);
        FILE* f = fopen(path, "rb");
        if (!f) break;
        fclose(f);
        if (doc_load(&x, path, err, sizeof(err))) continue;
        read++;
        const char* w = wrong(x);
        if (!w) { snprintf(path, sizeof(path), "%s/out.docx", dir); if (doc_save(x, path, err, sizeof(err))) w = err; else { doc_t* y; if (doc_load(&y, path, err, sizeof(err))) w = err; else { w = wrong(y); doc_free(y); } } }
        if (w) { bad++; printf("FAIL damaged file %d: %s\n", i, w); }
        doc_free(x);
    }
    printf("damaged files: %d read\n", read);
    return bad || read < 50;
}
int main(int argc, char** argv) {
    setlocale(LC_CTYPE, "C.UTF-8");
    if (argc > 2) return bent(argv[1]);
    edits();
    tables();
    anything();
    saved();
    files(argc > 1 ? argv[1] : ".");
    doc_free(D);
    printf("writer: %d passed, %d failed\n", g_ok, g_bad);
    return g_bad != 0;
}
