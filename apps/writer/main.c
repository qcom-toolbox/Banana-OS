/* SPDX-License-Identifier: GPL-3.0-or-later */
/* writer [FILE]: letters and documents - the window: its menus and buttons,
 * the keys, what each command does (page.c: the pages; doc.h: the document) */
#include <ctype.h>
#include <sys/stat.h>
#include <time.h>
#include <sys/wait.h>
#include <unistd.h>
#include "i18n.h"
#include "ui.h"
#include "files.h"
#include "kport.h"
#include "font.h"
#include "filechooser.h"
#include "kbnav.h"
#include "../office/pdf.h"

doc_t* D;
pos_t  g_at, g_from;
int    g_end;
static int     g_win, g_left, g_goal = -1;                             /* goal: the x the arrows up and down keep to */
static look_t  g_next;                   /* how the next letter typed looks, chosen with nothing chosen */
static int     g_next_on;
static field_t g_with, g_link;
static enum { F_PAGE, F_FIND, F_WITH } g_focus;
static int     g_replacing;              /* the box has its second line */
static doc_t*  g_clip;                   /* what was copied */
static char*   g_clip_text;              /* ... and what other programs get of it */
static int     g_bx, g_by, g_bw;         /* where the box with the second line is */
static int     g_tx, g_ty, g_tr, g_tc;   /* the table being chosen: its box, rows and columns */
static int     g_words, g_letters, g_zx; /* counted; the zoom's place at the bottom */

int chosen(pos_t* a, pos_t* b) {
    int c = pos_cmp(g_at, g_from);
    *a = c < 0 ? g_at : g_from;
    *b = c < 0 ? g_from : g_at;
    return c != 0;
}
int picture(void) {
    pos_t a, b;
    return chosen(&a, &b) && a.p == b.p && b.o - a.o == 3 ? doc_look_of(D->p[a.p], a.o).image : 0;
}
static int in_table(void) { return D->p[g_at.p]->s.table; }
static look_t look_now(void) {
    pos_t a, b;
    if (chosen(&a, &b)) { while (a.p < b.p && a.o >= D->p[a.p]->n) a = (pos_t){ a.p + 1, 0 }; return doc_look_of(D->p[a.p], a.o); }
    return g_next_on ? g_next : doc_look(D, g_at);
}
/* the cursor is there, nothing is chosen */
static void go(pos_t to) { g_at = g_from = to; g_end = 0; g_goal = -1; g_next_on = 0; page_show(); }
static void choose(pos_t a, pos_t b) { g_from = a; g_at = b; g_end = 0; g_goal = -1; g_next_on = 0; page_show(); }

/* ── files ── */
static void take(doc_t* d) {
    page_take();
    if (D) doc_free(D);
    D = d;
    g_at = g_from = (pos_t){ 0, 0 };
    g_end = g_next_on = 0;
    g_goal = -1;
    g_focus = F_PAGE;
    g_gen++;
}
static void fresh(void) { take(doc_new()); }
static void load(const char* path) {
    char err[200] = "", t[400];
    doc_t* d = NULL;
    if (doc_load(&d, path, err, sizeof(err))) { snprintf(t, sizeof(t), "%s: %s", base(path), _(err)); say(t, 1); return; }
    take(d);
    file_taken(path);
    if (*D->lost) { snprintf(t, sizeof(t), _("Not shown: %s"), lost_text(D->lost)); say(t, 0); } else say("", 0);
}
static int  save(const char* path, char* err, size_t cap) { int rc = doc_save(D, path, err, cap); if (!rc) doc_saved(D); return rc; }
static int  pdf(const char* path, char* err, size_t cap) { return doc_pdf(D, path, err, cap); }
static int  dirty(void) { return D->dirty; }
static const char* lost(void) { return D->lost; }
static int  more(void) {                                             /* than its letters */
    for (int i = 0; i < D->n; i++) {
        const para_t* p = D->p[i];
        if (p->s.style || p->s.list || p->s.table || p->s.align > PA_LEFT || p->s.new_page) return 1;
        for (int k = 0; k < p->nr; k++) { const look_t* l = &p->r[k].look; if (l->flags || l->size || l->link || l->image || l->color != NO_COLOR || l->mark != NO_COLOR) return 1; }
    }
    return 0;
}
static const char* const TYPES[] = { ".docx", ".txt", ".md", ".log", NULL };
const files_t FILES = {
    "Document", ".docx", TYPES, "Open a document", "%s keeps only the text: no bold, pictures or tables.", "Saving removes from this file what Writer does not keep: %s.",
    dirty, fresh, load, save, pdf, more, lost,
};

/* ── copying ── */
static void erase(void) { pos_t a, b; if (chosen(&a, &b)) go(doc_erase(D, a, b)); }
static void copy(int cut) {
    pos_t a, b;
    size_t n;
    if (!chosen(&a, &b)) return;
    if (g_clip) doc_free(g_clip);
    free(g_clip_text);
    g_clip = doc_clip(D, a, b);
    g_clip_text = doc_text(D, a, b, &n);
    __banana->clipboard_set(g_clip_text, n);
    if (cut) erase();
}
static void paste(int text) {
    unsigned long n = 0;
    const char* c = __banana->clipboard_get(&n);
    pos_t a, b;
    int some = chosen(&a, &b), ours = g_clip && !text && (!c || !n || (strlen(g_clip_text) == n && !memcmp(c, g_clip_text, n)));
    if (!ours && (!c || !n)) return;
    look_t l = look_now();
    l.image = 0;
    doc_begin(D, g_at);
    if (some) a = doc_erase(D, a, b);
    if (ours) a = doc_paste(D, a, g_clip);
    else {
        char* t = malloc(n + 1);
        if (t) { memcpy(t, c, n); t[n] = 0; a = doc_type(D, a, t, doc_clean(t, (int)n), l); free(t); }
    }
    doc_end(D, a);
    go(a);
}
static void type(const char* s, int n) {
    pos_t a, b;
    look_t l = look_now();
    l.image = 0;
    if (chosen(&a, &b)) { doc_begin(D, g_at); a = doc_erase(D, a, b); a = doc_type(D, a, s, n, l); doc_end(D, a); } else a = doc_type(D, a, s, n, l);
    go(a);
}

/* ── pictures ── */
static void picture_add(const char* path) {
    char err[200] = "", t[400];
    size_t n;
    int w, h;
    uint8_t* d = file_read(path, &n, err, sizeof(err));
    const char* kind = d ? image_kind(d, n, &w, &h) : NULL;
    if (!kind || w < 1 || h < 1) { snprintf(t, sizeof(t), "%s: %s", base(path), d ? _("This is not a picture Writer can show (.png, .jpg, .gif, .bmp)") : err); say(t, 1); free(d); return; }
    int room = page_room(), tall = (D->page_h - D->top - D->bottom) * 9 / 10;
    if (w > room) { h = most(1, (int)((long)h * room / w)); w = room; }
    if (h > tall) { w = most(1, (int)((long)w * tall / h)); h = tall; }
    pos_t a, b;
    int some = chosen(&a, &b);
    doc_begin(D, g_at);
    if (some) a = doc_erase(D, a, b);
    a = doc_image(D, a, doc_add_image(D, d, n, kind, w, h));
    doc_end(D, a);
    free(d);
    go(a);
}
static int is_picture(const char* n) { return ends(n, ".png") || ends(n, ".jpg") || ends(n, ".jpeg") || ends(n, ".gif") || ends(n, ".bmp"); }
static void picture_size(int w) {
    int i = picture();
    pos_t a, b;
    if (!i) return;
    const image_t* m = &D->image[i - 1];
    chosen(&a, &b);
    w = least(most(w, 12), page_room());
    doc_resize(D, a, w, most(1, (int)((long)m->h * w / most(m->w, 1))));
    page_show();
}

/* ── finding ── */
static void find_next(void) {
    pos_t a, b;
    chosen(&a, &b);
    if (!*g_find.t) return;
    if (doc_find(D, b, g_find.t, &a, &b)) { choose(a, b); say("", 0); } else say(_("Not found"), 1);
}
static int is_found(void) {                                          /* what is chosen is what is looked for */
    pos_t a, b, c, d;
    return chosen(&a, &b) && *g_find.t && doc_find(D, a, g_find.t, &c, &d) && !pos_cmp(a, c) && !pos_cmp(b, d);
}
static pos_t put_in(pos_t a, pos_t b) {
    look_t l = doc_look_of(D->p[a.p], a.o);
    l.image = 0;
    a = doc_erase(D, a, b);
    return *g_with.t ? doc_type(D, a, g_with.t, (int)strlen(g_with.t), l) : a;
}
static void replace(int all) {
    pos_t a, b, at = { 0, 0 };
    int n = 0;
    if (!*g_find.t) return;
    if (!all) {
        if (is_found()) { chosen(&a, &b); doc_begin(D, g_at); a = put_in(a, b); doc_end(D, a); go(a); }
        find_next();
        return;
    }
    doc_begin(D, g_at);
    while (doc_find(D, at, g_find.t, &a, &b) && pos_cmp(a, at) >= 0) { at = put_in(a, b); n++; }
    doc_end(D, n ? at : g_at);
    if (n) go(at);
    char t[100];
    snprintf(t, sizeof(t), _("%d replaced"), n);
    say(n ? t : _("Not found"), !n);
}

/* ── commands ── */
static const int SIZES[] = { 8, 9, 10, 11, 12, 14, 16, 18, 20, 24, 28, 32, 36, 48, 60, 72 };
static const int LINES[] = { 20, 23, 30, 40 };
static const char* const LINE_NAME[] = { "Single", "1.15 lines", "1.5 lines", "Double" };
static const char* const LIST_NAME[PL_KINDS] = { "No list", "Bullets", "1. 2. 3.", "a. b. c.", "i. ii. iii.", "A. B. C.", "I. II. III." };

static void look(int what, uint32_t v) {
    pos_t a, b;
    if (chosen(&a, &b)) { doc_set_look(D, a, b, what, v); page_show(); return; }
    look_t l = look_now();
    doc_relook(&l, what, v, lay_style(D, D->p[g_at.p]).flags);
    g_next = l;
    g_next_on = 1;
    g_gen++;
}
static void shape(int what, int v) { pos_t a, b; chosen(&a, &b); doc_set_shape(D, a.p, b.p, what, v); page_show(); }
static int flags(void) { look_t l = look_now(); pos_t a, b; chosen(&a, &b); return doc_flags(D, D->p[a.p], &l); }
static void flag(int f) { look(flags() & f ? L_FLAG_OFF : L_FLAG_ON, (uint32_t)f); }
static int half_points(void) { look_t l = look_now(); pos_t a, b; chosen(&a, &b); return l.size ? l.size : lay_style(D, D->p[a.p]).size; }
static void page_is(int w, int h, int margin) {                      /* 0: as it is */
    if (w) { D->page_w = w; D->page_h = h; }
    if (margin) D->left = D->right = D->top = D->bottom = margin;
    doc_touched(D);
    page_show();
}
static void list_open(int cmd, const char* const* names, int n, int first) {
    ctx_item_t it[CTX_MAX_ITEMS];
    static char t[CTX_MAX_ITEMS][80];
    for (int i = 0; i < n && i < CTX_MAX_ITEMS; i++) { snprintf(t[i], sizeof(t[i]), "%s%s", on(first + i) ? "\xE2\x9C\x93 " : "", _(names[i])); it[i] = (ctx_item_t){ t[i], first + i, 0 }; }
    g_menu = -1;
    ctxmenu_open(tool_x(cmd), MENU_H + TOOL_H, it, least(n, CTX_MAX_ITEMS), do_command, NULL);
    g_gen++;
}
static void link_open(void) {
    look_t l = look_now();
    if (!l.link) return;
    const char* to = D->link[l.link - 1];
    if (strncasecmp(to, "http://", 7) && strncasecmp(to, "https://", 8)) { say(_("Only web addresses can be opened"), 1); return; }
    pid_t p = fork();                                                /* (twice: nobody here waits for the browser's end) */
    if (p == 0) {
        if (fork() == 0) { setsid(); execlp("browser", "browser", to, (char*)NULL); _exit(127); }
        _exit(0);
    }
    if (p > 0) waitpid(p, NULL, 0);
}
static void link_done(void) {
    pos_t a, b;
    char to[sizeof(g_link.t) + 8];
    int some = chosen(&a, &b);
    g_pop = P_NONE;
    g_gen++;
    snprintf(to, sizeof(to), "%s%s", *g_link.t && !strstr(g_link.t, "://") && strncasecmp(g_link.t, "mailto:", 7) ? (strchr(g_link.t, '@') ? "mailto:" : "https://") : "", g_link.t);
    look_t l = look_now();
    if (!some && l.link) {                                           /* (the cursor is in one: all of it) */
        const para_t* p = D->p[g_at.p];
        int o = 0;
        for (int k = 0; k < p->nr; k++) {
            if (p->r[k].look.link == l.link && o <= g_at.o && p->r[k].end >= g_at.o) { a = (pos_t){ g_at.p, o }; b = (pos_t){ g_at.p, p->r[k].end }; some = 1; break; }
            o = p->r[k].end;
        }
    }
    if (!*g_link.t) { if (some) doc_set_look(D, a, b, L_LINK, 0); page_show(); return; }
    int n = doc_add_link(D, to);
    if (some) { doc_set_look(D, a, b, L_LINK, (uint32_t)n); page_show(); return; }
    l.link = (uint16_t)n;
    go(doc_type(D, g_at, g_link.t, (int)strlen(g_link.t), l));
}
static void date_add(void) {
    static const char* const M[5][12] = {
        { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" },
        { "janvier", "f\xC3\xA9vrier", "mars", "avril", "mai", "juin", "juillet", "ao\xC3\xBBt", "septembre", "octobre", "novembre", "d\xC3\xA9" "cembre" },
        { "Januar", "Februar", "M\xC3\xA4rz", "April", "Mai", "Juni", "Juli", "August", "September", "Oktober", "November", "Dezember" },
        { "gennaio", "febbraio", "marzo", "aprile", "maggio", "giugno", "luglio", "agosto", "settembre", "ottobre", "novembre", "dicembre" },
        { "schaner", "favrer", "mars", "avrigl", "matg", "zercladur", "fanadur", "avust", "settember", "october", "november", "december" },
    };
    const char* g = i18n_lang();
    int i = !strcmp(g, "fr") ? 1 : !strcmp(g, "de") ? 2 : !strcmp(g, "it") ? 3 : !strcmp(g, "rm") ? 4 : 0;
    time_t now = time(NULL);
    struct tm m;
    char t[60];
    localtime_r(&now, &m);
    snprintf(t, sizeof(t), i == 1 && m.tm_mday == 1 ? "%der %s %d" : i == 2 ? "%d. %s %d" : "%d %s %d", m.tm_mday, M[i][m.tm_mon], m.tm_year + 1900);
    type(t, (int)strlen(t));
}
static void table_do(int what) { if (in_table()) go(doc_edit_table(D, g_at, what)); }

void do_it(int cmd) {
    pos_t a, b;
    int some = chosen(&a, &b);
    const shape_t* s = &D->p[a.p]->s;
    if (file_do(cmd)) return;
    if (cmd >= CMD_STYLE && cmd < CMD_STYLE + PS_STYLES) { shape(S_STYLE, cmd - CMD_STYLE); return; }
    if (cmd >= CMD_SIZE && cmd < CMD_SIZE + N(SIZES)) { look(L_SIZE, (uint32_t)SIZES[cmd - CMD_SIZE] * 2); return; }
    if (cmd >= CMD_LINE && cmd < CMD_LINE + N(LINES)) { shape(S_LINE, LINES[cmd - CMD_LINE]); return; }
    if (cmd >= CMD_LIST && cmd < CMD_LIST + PL_KINDS) { shape(S_LIST, cmd - CMD_LIST); return; }
    switch (cmd) {
    case CMD_UNDO: if (doc_undo(D, &a)) go(a); break;
    case CMD_REDO: if (doc_redo(D, &a)) go(a); break;
    case CMD_CUT: copy(1); break;
    case CMD_COPY: copy(0); break;
    case CMD_PASTE: paste(0); break;
    case CMD_PASTE_TEXT: paste(1); break;
    case CMD_CLEAR: erase(); break;
    case CMD_ALL: g_from = (pos_t){ 0, 0 }; g_at = doc_last(D); g_end = 0; break;
    case CMD_FIND: case CMD_REPLACE:
        if (some && a.p == b.p && b.o - a.o < 200 && !picture()) { char* t = doc_text(D, a, b, NULL); field_set(&g_find, t); free(t); }
        g_finding = 1; g_replacing = cmd == CMD_REPLACE; g_focus = F_FIND; g_find.all = 1;
        break;
    case CMD_FIND_NEXT: if (*g_find.t) find_next(); else do_it(CMD_FIND); break;
    case CMD_BOLD: flag(TF_BOLD); break;
    case CMD_ITALIC: flag(TF_ITALIC); break;
    case CMD_UNDERLINE: flag(TF_UNDERLINE); break;
    case CMD_STRIKE: flag(TF_STRIKE); break;
    case CMD_MONO: flag(TF_MONO); break;
    case CMD_SUPER: flag(TF_SUPER); break;
    case CMD_SUB: flag(TF_SUB); break;
    case CMD_COLOR: colors_open(P_COLOR); break;
    case CMD_MARK: colors_open(P_PAPER); break;
    case CMD_BIGGER: case CMD_SMALLER: {
        int z = half_points() / 2, i = 0;
        if (cmd == CMD_BIGGER) { while (i < N(SIZES) - 1 && SIZES[i] <= z) i++; } else for (i = N(SIZES) - 1; i && SIZES[i] >= z; ) i--;
        look(L_SIZE, (uint32_t)SIZES[i] * 2);
        break;
    }
    case CMD_PLAIN: look(L_PLAIN, 0); break;
    case CMD_LEFT: shape(S_ALIGN, PA_LEFT); break;
    case CMD_CENTER: shape(S_ALIGN, PA_CENTER); break;
    case CMD_RIGHT: shape(S_ALIGN, PA_RIGHT); break;
    case CMD_JUSTIFY: shape(S_ALIGN, PA_JUSTIFY); break;
    case CMD_BULLETS: shape(S_LIST, s->list == PL_BULLET ? PL_NONE : PL_BULLET); break;
    case CMD_NUMBERS: shape(S_LIST, s->list > PL_BULLET ? PL_NONE : PL_NUMBER); break;
    case CMD_IN: shape(s->list ? S_LEVEL : S_INDENT, s->list ? 1 : 2); break;
    case CMD_OUT: shape(s->list ? S_LEVEL : S_INDENT, s->list ? -1 : -2); break;
    case CMD_STYLES: list_open(CMD_STYLES, STYLE_NAME, PS_STYLES, CMD_STYLE); break;
    case CMD_SIZES: {
        static char n[N(SIZES)][8];
        static const char* v[N(SIZES)];
        for (int i = 0; i < N(SIZES); i++) { snprintf(n[i], sizeof(n[i]), "%d", SIZES[i]); v[i] = n[i]; }
        list_open(CMD_SIZES, v, N(SIZES), CMD_SIZE);
        break;
    }
    case CMD_LINES: list_open(CMD_LINES, LINE_NAME, N(LINES), CMD_LINE); break;
    case CMD_LISTS: list_open(CMD_NUMBERS, LIST_NAME, PL_KINDS, CMD_LIST); break;
    case CMD_TABLE: g_pop = P_TABLE; g_tx = least(tool_x(CMD_TABLE), W - 8 * 22 - 20); g_ty = TOP; g_tr = g_tc = 0; break;
    case CMD_PICTURE: fc_open(_("Insert a picture"), folder(""), is_picture, picture_add); break;
    case CMD_LINK: { look_t l = look_now(); field_set(&g_link, l.link ? D->link[l.link - 1] : ""); g_pop = P_LINK; break; }
    case CMD_UNLINK: *g_link.t = 0; link_done(); break;
    case CMD_OPEN_LINK: link_open(); break;
    case CMD_DATE: date_add(); break;
    case CMD_PAGE_BREAK:
        if (in_table()) { say(_("Not in a table"), 1); break; }
        doc_begin(D, g_at);
        a = doc_enter(D, some ? doc_erase(D, a, b) : a);
        doc_set_shape(D, a.p, a.p, S_PAGE, 1);
        doc_end(D, a);
        go(a);
        break;
    case CMD_NO_BREAK: shape(S_PAGE, 0); break;
    case CMD_LINE_BREAK: type(LINE_END, 3); break;
    case CMD_ROW_ABOVE: table_do(T_ROW_ABOVE); break;
    case CMD_ROW_BELOW: table_do(T_ROW_BELOW); break;
    case CMD_COL_LEFT: table_do(T_COL_LEFT); break;
    case CMD_COL_RIGHT: table_do(T_COL_RIGHT); break;
    case CMD_DEL_ROW: table_do(T_DEL_ROW); break;
    case CMD_DEL_COL: table_do(T_DEL_COL); break;
    case CMD_DEL_TABLE: table_do(T_DEL_TABLE); break;
    case CMD_TABLE_LINES: table_do(T_LINES); break;
    case CMD_PIC_SMALLER: case CMD_PIC_BIGGER: { int i = picture(); if (i) picture_size(D->image[i - 1].w * (cmd == CMD_PIC_BIGGER ? 125 : 80) / 100); break; }
    case CMD_PIC_WIDE: picture_size(page_room()); break;
    case CMD_PIC_OWN: { int i = picture(), w, h; if (i && image_kind(D->image[i - 1].d, D->image[i - 1].n, &w, &h)) picture_size(w); break; }
    case CMD_A4: page_is(least(D->page_w, D->page_h) == D->page_w ? 794 : 1123, least(D->page_w, D->page_h) == D->page_w ? 1123 : 794, 0); break;
    case CMD_LETTER: page_is(least(D->page_w, D->page_h) == D->page_w ? 816 : 1056, least(D->page_w, D->page_h) == D->page_w ? 1056 : 816, 0); break;
    case CMD_UPRIGHT: if (D->page_w > D->page_h) page_is(D->page_h, D->page_w, 0); break;
    case CMD_ACROSS: if (D->page_w < D->page_h) page_is(D->page_h, D->page_w, 0); break;
    case CMD_NARROW: page_is(0, 0, 48); break;
    case CMD_USUAL: page_is(0, 0, 94); break;
    case CMD_WIDE: page_is(0, 0, 132); break;
    case CMD_ZOOM_IN: page_zoom((g_zoom / 10 + 1) * 10); break;
    case CMD_ZOOM_OUT: page_zoom((g_zoom - 1) / 10 * 10); break;
    case CMD_ZOOM_100: page_zoom(100); break;
    case CMD_ZOOM_WIDE: page_zoom(0); break;
    case CMD_ABOUT_KEYS: g_pop = P_KEYS; break;
    }
    g_gen++;
}

/* ── menus ── */
const item_t ITEMS[] = {
    { CMD_NEW, "New", "Ctrl+N" }, { CMD_OPEN, "Open...", "Ctrl+O" }, { CMD_SAVE, "Save", "Ctrl+S" }, { CMD_SAVE_AS, "Save As...", "Ctrl+Shift+S" }, { CMD_PDF, "Export as PDF...", NULL }, { CMD_PRINT, "Print...", "Ctrl+P" }, { CMD_CLOSE, "Close", "Ctrl+W" },
    { CMD_UNDO, "Undo", "Ctrl+Z" }, { CMD_REDO, "Redo", "Ctrl+Y" }, { CMD_CUT, "Cut", "Ctrl+X" }, { CMD_COPY, "Copy", "Ctrl+C" }, { CMD_PASTE, "Paste", "Ctrl+V" }, { CMD_PASTE_TEXT, "Paste text only", "Ctrl+Shift+V" },
    { CMD_CLEAR, "Delete", "Del" }, { CMD_ALL, "Select all", "Ctrl+A" }, { CMD_FIND, "Find...", "Ctrl+F" }, { CMD_FIND_NEXT, "Find next", "F3" }, { CMD_REPLACE, "Replace...", "Ctrl+Shift+F" },
    { CMD_BOLD, "Bold", "Ctrl+B" }, { CMD_ITALIC, "Italic", "Ctrl+I" }, { CMD_UNDERLINE, "Underline", "Ctrl+U" }, { CMD_STRIKE, "Strikethrough", NULL }, { CMD_MONO, "Fixed-width letters", NULL }, { CMD_SUPER, "Superscript", NULL }, { CMD_SUB, "Subscript", NULL },
    { CMD_COLOR, "Text color", NULL }, { CMD_MARK, "Highlight", NULL }, { CMD_BIGGER, "Bigger text", "Ctrl+Shift+>" }, { CMD_SMALLER, "Smaller text", "Ctrl+Shift+<" }, { CMD_PLAIN, "Remove formats", "Ctrl+Space" },
    { CMD_LEFT, "Align left", "Ctrl+L" }, { CMD_CENTER, "Center", "Ctrl+E" }, { CMD_RIGHT, "Align right", "Ctrl+R" }, { CMD_JUSTIFY, "Align on both sides", NULL },
    { CMD_BULLETS, "Bulleted list", NULL }, { CMD_NUMBERS, "Numbered list", NULL }, { CMD_LISTS, "Kind of list...", NULL }, { CMD_IN, "More indent", "Tab" }, { CMD_OUT, "Less indent", "Shift+Tab" },
    { CMD_STYLES, "Style", NULL }, { CMD_SIZES, "Size", NULL }, { CMD_LINES, "Line spacing...", NULL },
    { CMD_TABLE, "Table...", NULL }, { CMD_PICTURE, "Picture...", NULL }, { CMD_LINK, "Link...", "Ctrl+K" }, { CMD_UNLINK, "Remove the link", NULL }, { CMD_OPEN_LINK, "Open the link", "Ctrl+click" },
    { CMD_DATE, "Today's date", NULL }, { CMD_PAGE_BREAK, "Page break", "Ctrl+Enter" }, { CMD_LINE_BREAK, "Line break", "Shift+Enter" }, { CMD_NO_BREAK, "Remove the page break", NULL },
    { CMD_ROW_ABOVE, "Insert row above", NULL }, { CMD_ROW_BELOW, "Insert row below", NULL }, { CMD_COL_LEFT, "Insert column left", NULL }, { CMD_COL_RIGHT, "Insert column right", NULL },
    { CMD_DEL_ROW, "Delete row", NULL }, { CMD_DEL_COL, "Delete column", NULL }, { CMD_DEL_TABLE, "Delete table", NULL }, { CMD_TABLE_LINES, "Lines around the cells", NULL },
    { CMD_PIC_SMALLER, "Smaller picture", NULL }, { CMD_PIC_BIGGER, "Bigger picture", NULL }, { CMD_PIC_WIDE, "As wide as the text", NULL }, { CMD_PIC_OWN, "Its own size", NULL },
    { CMD_A4, "A4", NULL }, { CMD_LETTER, "Letter", NULL }, { CMD_UPRIGHT, "Portrait", NULL }, { CMD_ACROSS, "Landscape", NULL }, { CMD_NARROW, "Narrow margins", NULL }, { CMD_USUAL, "Normal margins", NULL }, { CMD_WIDE, "Wide margins", NULL },
    { CMD_ZOOM_IN, "Zoom in", "Ctrl++" }, { CMD_ZOOM_OUT, "Zoom out", "Ctrl+-" }, { CMD_ZOOM_100, "100%", NULL }, { CMD_ZOOM_WIDE, "As wide as the window", NULL }, { CMD_ABOUT_KEYS, "Keys", "F1" },
};
const int NITEMS = N(ITEMS);
static const int M_FILE[] = { CMD_NEW, CMD_OPEN, 0, CMD_SAVE, CMD_SAVE_AS, CMD_PDF, 0, CMD_PRINT, 0, CMD_ABOUT_KEYS, 0, CMD_CLOSE };
static const int M_EDIT[] = { CMD_UNDO, CMD_REDO, 0, CMD_CUT, CMD_COPY, CMD_PASTE, CMD_PASTE_TEXT, CMD_CLEAR, 0, CMD_ALL, CMD_FIND, CMD_FIND_NEXT, CMD_REPLACE };
static const int M_INSERT[] = { CMD_PICTURE, CMD_TABLE, CMD_LINK, CMD_DATE, 0, CMD_PAGE_BREAK, CMD_LINE_BREAK };
static const int M_TEXT[] = { CMD_BOLD, CMD_ITALIC, CMD_UNDERLINE, CMD_STRIKE, CMD_MONO, CMD_SUPER, CMD_SUB, 0, CMD_COLOR, CMD_MARK, CMD_BIGGER, CMD_SMALLER, CMD_PLAIN };
static const int M_PARA[] = { CMD_STYLES, 0, CMD_LEFT, CMD_CENTER, CMD_RIGHT, CMD_JUSTIFY, 0, CMD_BULLETS, CMD_NUMBERS, CMD_LISTS, CMD_IN, CMD_OUT, 0, CMD_LINES, CMD_NO_BREAK };
static const int M_TABLE[] = { CMD_TABLE, 0, CMD_ROW_ABOVE, CMD_ROW_BELOW, CMD_COL_LEFT, CMD_COL_RIGHT, 0, CMD_DEL_ROW, CMD_DEL_COL, CMD_DEL_TABLE, 0, CMD_TABLE_LINES };
static const int M_PAGE[] = { CMD_A4, CMD_LETTER, 0, CMD_UPRIGHT, CMD_ACROSS, 0, CMD_NARROW, CMD_USUAL, CMD_WIDE, 0, CMD_ZOOM_IN, CMD_ZOOM_OUT, CMD_ZOOM_100, CMD_ZOOM_WIDE };
static const int M_HERE[] = { CMD_CUT, CMD_COPY, CMD_PASTE, CMD_PASTE_TEXT, 0, CMD_BOLD, CMD_ITALIC, CMD_UNDERLINE, 0, CMD_LINK };
static const int M_LINK[] = { CMD_OPEN_LINK, CMD_LINK, CMD_UNLINK, 0, CMD_CUT, CMD_COPY, CMD_PASTE };
static const int M_PICTURE[] = { CMD_PIC_SMALLER, CMD_PIC_BIGGER, CMD_PIC_WIDE, CMD_PIC_OWN, 0, CMD_CUT, CMD_COPY, CMD_PASTE, CMD_CLEAR };
static const int M_CELL[] = { CMD_CUT, CMD_COPY, CMD_PASTE, 0, CMD_ROW_ABOVE, CMD_ROW_BELOW, CMD_COL_LEFT, CMD_COL_RIGHT, 0, CMD_DEL_ROW, CMD_DEL_COL, CMD_DEL_TABLE, 0, CMD_TABLE_LINES };
const menu_t MENUS[] = {
    { "File", M_FILE, N(M_FILE) }, { "Edit", M_EDIT, N(M_EDIT) }, { "Insert", M_INSERT, N(M_INSERT) }, { "Text", M_TEXT, N(M_TEXT) }, { "Paragraph", M_PARA, N(M_PARA) }, { "Table", M_TABLE, N(M_TABLE) }, { "Page", M_PAGE, N(M_PAGE) },
};
const int NMENUS = N(MENUS);
int menu_ready(void) { return 1; }

int off(int cmd) {
    pos_t a, b;
    switch (cmd) {
    case CMD_UNDO: return !D->undo;
    case CMD_REDO: return !D->redo;
    case CMD_CUT: case CMD_COPY: case CMD_CLEAR: return !chosen(&a, &b);
    case CMD_FIND_NEXT: return !*g_find.t;
    case CMD_ROW_ABOVE: case CMD_ROW_BELOW: case CMD_COL_LEFT: case CMD_COL_RIGHT: case CMD_DEL_ROW: case CMD_DEL_COL: case CMD_DEL_TABLE: case CMD_TABLE_LINES: return !in_table();
    case CMD_TABLE: case CMD_PAGE_BREAK: return in_table();
    case CMD_NO_BREAK: return !D->p[g_at.p]->s.new_page;
    case CMD_UNLINK: case CMD_OPEN_LINK: return !look_now().link;
    }
    return 0;
}
int on(int cmd) {
    pos_t a, b;
    chosen(&a, &b);
    const para_t* p = D->p[a.p];
    int f = flags(), al = lay_style(D, p).align, across = D->page_w > D->page_h, m = D->left;
    if (cmd >= CMD_STYLE && cmd < CMD_STYLE + PS_STYLES) return p->s.style == cmd - CMD_STYLE;
    if (cmd >= CMD_SIZE && cmd < CMD_SIZE + N(SIZES)) return half_points() == 2 * SIZES[cmd - CMD_SIZE];
    if (cmd >= CMD_LINE && cmd < CMD_LINE + N(LINES)) return lay_style(D, p).line == LINES[cmd - CMD_LINE];
    if (cmd >= CMD_LIST && cmd < CMD_LIST + PL_KINDS) return p->s.list == cmd - CMD_LIST;
    switch (cmd) {
    case CMD_BOLD: return f & TF_BOLD;
    case CMD_ITALIC: return f & TF_ITALIC;
    case CMD_UNDERLINE: return f & TF_UNDERLINE;
    case CMD_STRIKE: return f & TF_STRIKE;
    case CMD_MONO: return f & TF_MONO;
    case CMD_SUPER: return f & TF_SUPER;
    case CMD_SUB: return f & TF_SUB;
    case CMD_LEFT: return al == PA_LEFT || al == PA_AUTO;
    case CMD_CENTER: return al == PA_CENTER;
    case CMD_RIGHT: return al == PA_RIGHT;
    case CMD_JUSTIFY: return al == PA_JUSTIFY;
    case CMD_BULLETS: return p->s.list == PL_BULLET;
    case CMD_NUMBERS: return p->s.list > PL_BULLET;
    case CMD_LINK: return look_now().link;
    case CMD_TABLE_LINES: return in_table() && D->table[in_table() - 1].lines;
    case CMD_A4: return abs(least(D->page_w, D->page_h) - 794) < 3;
    case CMD_LETTER: return abs(least(D->page_w, D->page_h) - 816) < 3;
    case CMD_UPRIGHT: return !across;
    case CMD_ACROSS: return across;
    case CMD_NARROW: return m == 48;
    case CMD_USUAL: return m == 94;
    case CMD_WIDE: return m == 132;
    }
    return 0;
}

/* ── the buttons ── */
const int TOOLS[] = { CMD_NEW, CMD_OPEN, CMD_SAVE, 0, CMD_UNDO, CMD_REDO, 0, CMD_STYLES, CMD_SIZES, 0, CMD_BOLD, CMD_ITALIC, CMD_UNDERLINE, CMD_COLOR, CMD_MARK, 0, CMD_LEFT, CMD_CENTER, CMD_RIGHT, CMD_JUSTIFY, 0,
                      CMD_BULLETS, CMD_NUMBERS, CMD_OUT, CMD_IN, CMD_LINES, 0, CMD_PICTURE, CMD_TABLE, CMD_LINK };
const int NTOOLS = N(TOOLS);
uint32_t ink_now(void) { return look_now().color; }
int tool_text(int cmd, char* t, size_t cap) {
    pos_t a, b;
    chosen(&a, &b);
    if (cmd == CMD_STYLES) { snprintf(t, cap, "%s", _(STYLE_NAME[D->p[a.p]->s.style])); return 124; }
    if (cmd == CMD_SIZES) { int z = half_points(); snprintf(t, cap, z & 1 ? "%d.5" : "%d", z / 2); return 56; }
    return 0;
}
#define LN(a, b, d, e) ln(x + (a), y + (b), x + (d), y + (e), c)
int icon_own(int cmd, int x, int y, uint32_t c) {
    switch (cmd) {
    case CMD_MARK: { uint32_t m = look_now().mark; letter(x, y - 2, "ab", 0, 0, 12, c); box(x + 1, y + 13, x + 15, y + 16, m == NO_COLOR ? C_EDGE : m); break; }
    case CMD_JUSTIFY: for (int i = 0; i < 4; i++) box(x + 1, y + 2 + i * 4, x + 14, y + 3 + i * 4, c); break;
    case CMD_BULLETS: for (int i = 0; i < 3; i++) { box(x + 1, y + 2 + i * 5, x + 4, y + 5 + i * 5, c); box(x + 6, y + 3 + i * 5, x + 15, y + 4 + i * 5, c); } break;
    case CMD_NUMBERS: for (int i = 0; i < 3; i++) { char t[2] = { (char)('1' + i), 0 }; text_at(x, y - 1 + i * 5, x, y + i * 5 - 1, x + 6, y + i * 5 + 6, t, 0, 0, 7, c); box(x + 7, y + 3 + i * 5, x + 15, y + 4 + i * 5, c); } break;
    case CMD_IN: case CMD_OUT: box(x + 1, y + 2, x + 15, y + 3, c); box(x + 8, y + 6, x + 15, y + 7, c); box(x + 8, y + 10, x + 15, y + 11, c); box(x + 1, y + 14, x + 15, y + 15, c);
        if (cmd == CMD_IN) { LN(1, 6, 4, 8); LN(4, 8, 1, 10); } else { LN(4, 6, 1, 8); LN(1, 8, 4, 10); } break;
    case CMD_LINES: for (int i = 0; i < 3; i++) box(x + 7, y + 3 + i * 5, x + 15, y + 4 + i * 5, c); LN(3, 2, 3, 14); LN(3, 2, 1, 4); LN(3, 2, 5, 4); LN(3, 14, 1, 12); LN(3, 14, 5, 12); break;
    case CMD_PICTURE: LN(1, 3, 15, 3); LN(15, 3, 15, 13); LN(15, 13, 1, 13); LN(1, 13, 1, 3); LN(2, 12, 6, 7); LN(6, 7, 9, 10); LN(9, 10, 11, 8); LN(11, 8, 14, 11); box(x + 11, y + 5, x + 13, y + 7, c); break;
    case CMD_TABLE: LN(1, 2, 15, 2); LN(1, 14, 15, 14); LN(1, 2, 1, 14); LN(15, 2, 15, 14); LN(1, 6, 15, 6); LN(1, 10, 15, 10); LN(6, 2, 6, 14); LN(10, 2, 10, 14); break;
    case CMD_LINK: LN(6, 10, 10, 6); LN(7, 4, 10, 2); LN(10, 2, 14, 2); LN(14, 2, 14, 6); LN(14, 6, 11, 9); LN(5, 7, 2, 10); LN(2, 10, 2, 14); LN(2, 14, 6, 14); LN(6, 14, 9, 11); break;
    default: return 0;
    }
    return 1;
}

/* ── the bottom, the boxes ── */
static void status_draw(void) {
    static uint32_t counted, when;
    uint32_t now = __banana->ticks_ms();
    char t[200], z[16];
    int y = H - STATUS_H, ty = y + (STATUS_H - text_h(12)) / 2, x, page;
    box(0, y, W, H, C_BAR);
    box(0, y, W, y + 1, C_LINE);
    if (counted != D->now && (!when || now - when > 400)) { doc_count(D, &g_words, &g_letters); counted = D->now; when = now; }
    lay_doc(&L, D);
    page = lay_find(&L, D, g_at, g_end).page + 1;
    snprintf(t, sizeof(t), _("Page %d of %d"), page, L.pages);
    text_at(12, ty, 0, y, W, H, t, 0, 0, 12, C_DIM);
    x = 12 + text_w(t, 0, 12) + 22;
    snprintf(t, sizeof(t), _("Words: %d"), g_words);
    text_at(x, ty, 0, y, W, H, t, 0, 0, 12, C_DIM);
    x += text_w(t, 0, 12) + 22;
    g_zx = W - 104;
    snprintf(z, sizeof(z), "%d%%", g_zoom);
    for (int i = 0; i < 2; i++) { int bx = g_zx + i * 76; if (in(g_mx, g_my, bx, y, 24, STATUS_H) && !over_any()) gfx_round_rect(bx, y + 3, 24, STATUS_H - 6, 5, C_FIELD); box(bx + 7, y + 13, bx + 17, y + 14, C_INK); if (i) box(bx + 11, y + 9, bx + 12, y + 18, C_INK); }
    text_at(g_zx + 50 - text_w(z, 0, 12) / 2, ty, 0, y, W, H, z, 0, 0, 12, C_INK);
    const char* r = *g_say ? g_say : tool_says();
    if (r) text_at(most(x, g_zx - 16 - text_w(r, 0, 12)), ty, x, y, g_zx - 8, H, r, 0, 0, 12, *g_say && g_say_bad ? C_ERR : C_DIM);
}
static void with_draw(void) {                                        /* under the box Ctrl+F opens: what to put there instead */
    if (!g_finding || !g_replacing) return;
    int w = least(300, W - 40), x = VIEW_R - 10 - w, y = TOP + 46;
    const char *one = _("Replace"), *all = _("All");
    g_bx = x; g_by = y; g_bw = w;
    int wa = text_w(all, 0, 12) + 18, wo = text_w(one, 0, 12) + 18, f = w - 12 - wa - wo - 8;
    gfx_soft_shadow(x, y, w, 36, 7, 10, 3, 110);
    gfx_round_frame(x, y, w, 36, 7, C_BAR, C_EDGE);
    field_draw(&g_with, x + 6, y + 6, f, 24, g_focus == F_WITH);
    if (!*g_with.t) text_at(x + 14, y + 6 + (24 - text_h(13)) / 2, x, y, x + 6 + f, y + 36, _("Replace with"), 0, 0, 13, C_DIM);
    gfx_round_frame(x + 10 + f, y + 6, wo, 24, 5, C_FIELD, C_EDGE);
    text_at(x + 19 + f, y + 6 + (24 - text_h(12)) / 2, 0, 0, W, H, one, 0, 0, 12, C_INK);
    gfx_round_frame(x + 14 + f + wo, y + 6, wa, 24, 5, C_FIELD, C_EDGE);
    text_at(x + 23 + f + wo, y + 6 + (24 - text_h(12)) / 2, 0, 0, W, H, all, 0, 0, 12, C_INK);
}
static int with_click(int x, int y) {
    if (!g_finding || !g_replacing || !in(x, y, g_bx, g_by, g_bw, 36)) return 0;
    int wa = text_w(_("All"), 0, 12) + 18, wo = text_w(_("Replace"), 0, 12) + 18, f = g_bw - 12 - wa - wo - 8;
    if (x < g_bx + 8 + f) { g_focus = F_WITH; g_with.all = 1; } else replace(x >= g_bx + 12 + f + wo);
    g_gen++;
    return 1;
}
static void table_draw(void) {                                       /* how many rows and columns */
    int w = 8 * 22 + 12, h = 8 * 22 + 36;
    char t[60];
    gfx_soft_shadow(g_tx, g_ty, w, h, 7, 12, 3, 130);
    gfx_round_frame(g_tx, g_ty, w, h, 7, C_BAR, C_EDGE);
    for (int r = 0; r < 8; r++) for (int c = 0; c < 8; c++) { int yes = r < g_tr && c < g_tc; gfx_round_frame(g_tx + 7 + c * 22, g_ty + 7 + r * 22, 20, 20, 3, yes ? gfx_mix(C_FIELD, C_SEL, 120) : C_FIELD, yes ? C_SEL : C_EDGE); }
    if (g_tr) snprintf(t, sizeof(t), _("%d rows, %d columns"), g_tr, g_tc); else snprintf(t, sizeof(t), "%s", _("Choose the size"));
    text_at(g_tx + (w - text_w(t, 0, 12)) / 2, g_ty + 8 * 22 + 12, g_tx, g_ty, g_tx + w, g_ty + h, t, 0, 0, 12, C_INK);
}
static void table_add(int rows, int cols) {
    g_pop = P_NONE;
    g_gen++;
    if (rows > 0 && cols > 0 && !in_table()) go(doc_new_table(D, g_at, rows, cols, page_room()));
}
static void link_draw(void) {
    int w = least(440, W - 20), h = 104, x = (W - w) / 2, y = most(10, (H - h) / 3);
    gfx_blend_rect(0, 0, W, H, 0x000000, 90);
    gfx_soft_shadow(x, y, w, h, 10, 18, 5, 150);
    gfx_round_frame(x, y, w, h, 10, C_BAR, C_EDGE);
    text_at(x + 20, y + 14, x, y, x + w, y + h, _("Link to"), 1, 0, 14, C_INK);
    field_draw(&g_link, x + 20, y + 38, w - 40, 26, 1);
    if (!*g_link.t) text_at(x + 28, y + 38 + (26 - text_h(13)) / 2, x, y, x + w - 20, y + h, "https://", 0, 0, 13, C_DIM);
    text_at(x + 20, y + 74, x, y, x + w - 10, y + h, _("Enter: keep it    Esc: leave it as it was"), 0, 0, 12, C_DIM);
}
static const char* const KEYS[][2] = {
    { "Ctrl+1 ... Ctrl+4", "Headings" }, { "Ctrl+0", "Normal text" }, { "Tab / Shift+Tab", "In a list: a level down / up; in a table: the next / last cell" }, { "* and a space", "A bulleted list" }, { "1. and a space", "A numbered list" },
    { "Ctrl+Enter", "A new page" }, { "Shift+Enter", "A new line, the same paragraph" }, { "Ctrl+arrows", "A word, or a paragraph, on" }, { "Shift+arrows", "Choose text" }, { "Ctrl+Home / End", "To the beginning / the end" },
    { "Ctrl+Backspace", "Delete a word" }, { "Ctrl+Space", "Remove formats" }, { "Ctrl+wheel", "Zoom" }, { "Ctrl+Z / Ctrl+Y", "Undo / redo" },
};

/* ── the window ── */
static void draw(void) {
    page_draw();
    find_box(VIEW_R - 10, TOP + 8, g_focus == F_FIND);
    with_draw();
    menus_draw();
    tools_draw();
    status_draw();
    if (g_pop == P_TABLE) table_draw();
    if (g_pop == P_LINK) link_draw();
    over_draw(KEYS, N(KEYS));
}
static void target(void) {
    __banana->win_size(g_win, &W, &H);
    PX = __banana->win_pixels(g_win);
    kport_target(PX, W, W, H);
    g_gen++;
}
static int  width_of(int face, int px, const char* s, int n) { return text_n(s, n, face, px); }
static void face_of(int face, int px, int* above, int* line) {
    static struct { int a, l; } kept[4][256];
    px &= 255;
    if (!kept[face][px].l) font_metrics(face, px, &kept[face][px].a, NULL, &kept[face][px].l);
    *above = kept[face][px].a;
    *line = kept[face][px].l;
}

/* ── the keys ── */
static void to(pos_t p, int end, int more) { g_at = p; g_end = end; g_next_on = 0; if (!more) g_from = p; page_show(); }
static void up_down(int dir, int more) {
    int e;
    lay_doc(&L, D);
    if (g_goal < 0) g_goal = lay_find(&L, D, g_at, g_end).x;
    pos_t p = lay_updown(&L, D, g_at, g_end, g_goal, dir, &e);
    if (!pos_cmp(p, g_at)) { p = dir < 0 ? (g_at.p ? p : (pos_t){ 0, 0 }) : (g_at.p == D->n - 1 ? doc_last(D) : p); e = 0; }
    to(p, e, more);
}
static void leap(int dir, int more) {                                /* a window up or down */
    int x, y, h, e, goal = g_goal;
    page_spot(&x, &y, &h);
    if (goal < 0) goal = lay_find(&L, D, g_at, g_end).x;
    page_scroll(0, dir * (VIEW_B - TOP - 40));
    pos_t p, was = g_at;
    page_hit(x, y + h / 2, &p, &e);
    if (!pos_cmp(p, was)) p = dir < 0 ? (pos_t){ 0, 0 } : doc_last(D);
    to(p, e, more);
    g_goal = goal;
}
static void cell_go(int dir) {                                       /* Tab in a table */
    int first, last, p = g_at.p, r = D->p[p]->s.row, c = D->p[p]->s.col, rows = doc_rows(D, p, &first, &last);
    while (p >= first && p <= last && D->p[p]->s.row == r && D->p[p]->s.col == c) p += dir;
    if (p > last && r == rows - 1) {                                 /* (after the last one: another row) */
        pos_t n = doc_edit_table(D, g_at, T_ROW_BELOW);
        doc_rows(D, n.p, &first, &last);
        for (p = first; p < last && D->p[p]->s.row <= r; p++) {}
    } else if (p < first) p = first;
    if (dir < 0) while (p > first && D->p[p - 1]->s.row == D->p[p]->s.row && D->p[p - 1]->s.col == D->p[p]->s.col) p--;
    go((pos_t){ least(p, last), 0 });
}
static void backspace(int word) {
    pos_t a, b;
    const shape_t* s = &D->p[g_at.p]->s;
    if (chosen(&a, &b)) { erase(); return; }
    if (!g_at.o && (s->list || s->indent || s->new_page)) { shape(s->list ? S_LIST : s->new_page ? S_PAGE : S_INDENT, s->list || s->new_page ? 0 : -(int)s->indent); return; }
    a = doc_step(D, g_at, -1, word);
    if (pos_cmp(a, g_at)) go(doc_erase(D, a, g_at));
}
/* "* " and "1. " at the beginning: a list */
static int list_begins(void) {
    const para_t* p = D->p[g_at.p];
    pos_t a, b;
    if (chosen(&a, &b) || p->s.list || p->s.style == PS_CODE || g_at.o < 1 || g_at.o > 2) return 0;
    int kind = g_at.o == 1 && (*p->t == '*' || *p->t == '-') ? PL_BULLET : g_at.o == 2 && p->t[1] == '.' && *p->t == '1' ? PL_NUMBER : g_at.o == 2 && (p->t[1] == '.' || p->t[1] == ')') && *p->t == 'a' ? PL_LETTER : 0;
    if (!kind) return 0;
    type(" ", 1);                                                    /* (Ctrl+Z: as it was typed) */
    doc_begin(D, g_at);
    a = doc_erase(D, (pos_t){ g_at.p, 0 }, g_at);
    doc_set_shape(D, a.p, a.p, S_LIST, kind);
    doc_end(D, a);
    go(a);
    return 1;
}
static void key(int k) {
    static char part[5];                 /* a letter comes byte by byte */
    static int have, want;
    int mods = mods_of(k), shift = mods & BANANA_MOD_SHIFT, ctrl = mods & BANANA_MOD_CTRL, code = kb(k, mods), some;
    pos_t a, b;
    if (k == 127) k = '\b';
    g_gen++;
    if (over_key(k, mods)) return;
    if (g_pop == P_LINK) { if (code == KB_ENTER) link_done(); else if (code == KB_ESC) g_pop = P_NONE; else field_key(&g_link, k); return; }
    if (g_pop == P_TABLE) {
        if (code == KB_ESC) g_pop = P_NONE;
        else if (code == KB_ENTER) table_add(g_tr, g_tc);
        else { g_tr = least(most(g_tr + (code == KB_DOWN) - (code == KB_UP), 1), 8); g_tc = least(most(g_tc + (code == KB_RIGHT) - (code == KB_LEFT), 1), 8); }
        return;
    }
    *g_say = 0;
    if (k == BANANA_KEY_F1) { do_it(CMD_ABOUT_KEYS); return; }
    if (k == BANANA_KEY_F1 + 9) { menu_open(0); ctxmenu_select_first(); return; }                       /* F10 */
    if (k == BANANA_KEY_F1 + 2) { do_it(CMD_FIND_NEXT); return; }
    if (ctrl) switch (k) {                                           /* (wherever the keys go) */
    case 14: do_it(CMD_NEW); return;
    case 15: do_it(CMD_OPEN); return;
    case 19: do_it(shift ? CMD_SAVE_AS : CMD_SAVE); return;
    case 16: do_it(CMD_PRINT); return;
    case 23: do_it(CMD_CLOSE); return;
    case 6:  do_it(shift ? CMD_REPLACE : CMD_FIND); return;
    case '+': case '=': do_it(CMD_ZOOM_IN); return;
    case '-': case 31: do_it(CMD_ZOOM_OUT); return;
    }
    if (g_focus != F_PAGE) {
        if (code == KB_ESC) { g_finding = 0; g_focus = F_PAGE; }
        else if (code == KB_TAB || code == KB_BACKTAB) g_focus = g_replacing && g_focus == F_FIND ? F_WITH : g_replacing ? F_FIND : F_PAGE;
        else if (code == KB_ENTER) { if (g_focus == F_FIND) find_next(); else replace(0); }
        else field_key(g_focus == F_FIND ? &g_find : &g_with, k);
        return;
    }
    some = chosen(&a, &b);
    switch (k) {
    case BANANA_KEY_LEFT: case BANANA_KEY_RIGHT: {
        int on = k == BANANA_KEY_RIGHT;
        g_goal = -1;
        if (some && !shift) { to(on ? b : a, 0, 0); return; }
        to(doc_step(D, g_at, on ? 1 : -1, ctrl), 0, shift);
        return;
    }
    case BANANA_KEY_UP: case BANANA_KEY_DOWN: {
        int on = k == BANANA_KEY_DOWN;
        if (ctrl) { g_goal = -1; to(on ? (g_at.p < D->n - 1 ? (pos_t){ g_at.p + 1, 0 } : doc_last(D)) : (pos_t){ g_at.o ? g_at.p : most(0, g_at.p - 1), 0 }, 0, shift); return; }
        up_down(on ? 1 : -1, shift);
        return;
    }
    case BANANA_KEY_PGUP: case BANANA_KEY_PGDN: leap(k == BANANA_KEY_PGDN ? 1 : -1, shift); return;
    case BANANA_KEY_HOME: case BANANA_KEY_END: {
        int on = k == BANANA_KEY_END, e = 0;
        g_goal = -1;
        lay_doc(&L, D);
        pos_t p = ctrl ? (on ? doc_last(D) : (pos_t){ 0, 0 }) : lay_edge(&L, D, g_at, g_end, on, &e);
        to(p, e, shift);
        return;
    }
    case BANANA_KEY_DELETE:
        if (some) { erase(); return; }
        b = doc_step(D, g_at, 1, ctrl);
        if (pos_cmp(b, g_at)) { a = doc_erase(D, g_at, b); go(a); }
        return;
    case '\b': backspace(ctrl); return;
    case '\r': case '\n':
        if (ctrl) { do_it(CMD_PAGE_BREAK); return; }
        if (shift) { do_it(CMD_LINE_BREAK); return; }
        doc_begin(D, g_at);
        if (some) a = doc_erase(D, a, b);
        a = doc_enter(D, a);
        doc_end(D, a);
        go(a);
        return;
    case '\t':
        if (ctrl) { do_it(CMD_ITALIC); return; }
        if (in_table()) { cell_go(shift ? -1 : 1); return; }
        if (shift) { do_it(CMD_OUT); return; }
        if (D->p[a.p]->s.list || (some && a.p != b.p)) { do_it(CMD_IN); return; }
        type("\t", 1);
        return;
    case 27: if (some) to(g_at, g_end, 0); return;
    }
    if (ctrl) {
        switch (k) {
        case 1: do_it(CMD_ALL); break;
        case 2: do_it(CMD_BOLD); break;
        case 3: do_it(CMD_COPY); break;
        case 5: do_it(CMD_CENTER); break;
        case 11: do_it(CMD_LINK); break;
        case 12: do_it(CMD_LEFT); break;
        case 18: do_it(CMD_RIGHT); break;
        case 21: do_it(CMD_UNDERLINE); break;
        case 22: do_it(shift ? CMD_PASTE_TEXT : CMD_PASTE); break;
        case 24: do_it(CMD_CUT); break;
        case 25: do_it(CMD_REDO); break;
        case 26: do_it(shift ? CMD_REDO : CMD_UNDO); break;
        case ' ': case 0: do_it(CMD_PLAIN); break;
        case '>': case '.': do_it(CMD_BIGGER); break;
        case '<': case ',': do_it(CMD_SMALLER); break;
        case '0': do_it(CMD_STYLE + PS_NORMAL); break;
        case '1': case '2': case '3': case '4': do_it(CMD_STYLE + PS_H1 + k - '1'); break;
        }
        return;
    }
    if (k < 32 || k > 255) return;
    if (k < 0x80) { have = 0; if (k == ' ' && list_begins()) return; char c = (char)k; type(&c, 1); return; }
    if (k >= 0xC0) { part[0] = (char)k; have = 1; want = k >= 0xF0 ? 4 : k >= 0xE0 ? 3 : 2; return; }
    if (have && have < want) { part[have++] = (char)k; if (have == want) { type(part, want); have = 0; } }
}

/* ── the mouse ── */
static int g_by_word;                    /* dragged: letters, 1 words, 2 paragraphs */
static pos_t g_wa, g_wb;                 /* ... the one it began in */
static void left_down(int x, int y) {
    static uint32_t last;
    static int lx, ly, times;
    uint32_t now = __banana->ticks_ms();
    int i, e, mods = __banana->key_mods(), shift = mods & BANANA_MOD_SHIFT;
    times = now - last < 400 && abs(x - lx) < 5 && abs(y - ly) < 5 ? times % 3 + 1 : 1;
    last = now;
    lx = x; ly = y;
    g_gen++;
    if (over_click(x, y)) return;
    if (g_pop == P_COLOR || g_pop == P_PAPER) { uint32_t c; int what = g_pop == P_COLOR ? L_COLOR : L_MARK; if (colors_click(x, y, &c)) look(what, c == COLOR_NONE ? NO_COLOR : c); return; }
    if (g_pop == P_TABLE) { int r = (y - g_ty - 7) / 22 + 1, c = (x - g_tx - 7) / 22 + 1; if (x >= g_tx + 7 && y >= g_ty + 7 && r <= 8 && c <= 8) table_add(r, c); else g_pop = P_NONE; return; }
    if (g_pop == P_LINK) { int w = least(440, W - 20), x0 = (W - w) / 2, y0 = most(10, (H - 104) / 3); if (!in(x, y, x0, y0, w, 104)) g_pop = P_NONE; return; }
    *g_say = 0;
    if ((i = menu_at(x, y)) >= 0) { menu_open(i); return; }
    if ((i = tool_at(x, y))) { if (!off(i)) { g_menu = -1; do_it(i); } return; }
    if (y < TOP) return;
    if ((i = find_hit(x, y))) { if (i == 3) { g_finding = 0; g_focus = F_PAGE; } else if (i == 2) find_next(); else { g_focus = F_FIND; g_find.all = 1; } return; }
    if (with_click(x, y)) return;
    g_focus = F_PAGE;
    if (y >= H - STATUS_H) { if (in(x, y, g_zx, H - STATUS_H, 24, STATUS_H)) do_it(CMD_ZOOM_OUT); else if (x >= g_zx + 76 && x < g_zx + 100) do_it(CMD_ZOOM_IN); else if (x >= g_zx + 24 && x < g_zx + 76) do_it(CMD_ZOOM_100); return; }
    if (page_down(x, y)) return;
    pos_t p;
    if (!page_hit(x, y, &p, &e)) return;
    g_goal = -1;
    g_next_on = 0;
    if (picture_at(x, y, &p)) { g_from = p; g_at = (pos_t){ p.p, p.o + 3 }; g_end = 0; return; }
    g_at = p; g_end = e;
    if (!shift) g_from = p;
    g_by_word = times - 1;
    if (times == 2) { doc_word(D, p, &g_wa, &g_wb); g_from = g_wa; g_at = g_wb; g_end = 0; }
    if (times == 3) { g_wa = g_from = (pos_t){ p.p, 0 }; g_wb = g_at = (pos_t){ p.p, D->p[p.p]->n }; g_end = 0; }
    g_left = 2;
    if (mods & BANANA_MOD_CTRL && times == 1) { g_left = 1; link_open(); }
}
static void dragged(int x, int y) {
    pos_t p, a, b;
    int e;
    page_hit(x, y, &p, &e);
    if (!g_by_word) { g_at = p; g_end = e; return; }
    if (g_by_word == 1) doc_word(D, p, &a, &b); else { a = (pos_t){ p.p, 0 }; b = (pos_t){ p.p, D->p[p.p]->n }; }
    if (pos_cmp(a, g_wa) < 0) { g_from = g_wb; g_at = a; } else { g_from = g_wa; g_at = pos_cmp(b, g_wb) > 0 ? b : g_wb; }
    g_end = 0;
}
static void right_down(int x, int y) {
    pos_t p, a, b;
    int e, pic;
    if (g_pop || fc_active()) return;
    ctxmenu_close();
    g_gen++;
    g_menu = -1;
    *g_say = 0;
    if (!page_hit(x, y, &p, &e)) return;
    if ((pic = picture_at(x, y, &p))) { g_from = p; g_at = (pos_t){ p.p, p.o + 3 }; g_end = 0; open_at(x, y, M_PICTURE, N(M_PICTURE)); return; }
    if (!chosen(&a, &b) || pos_cmp(p, a) < 0 || pos_cmp(p, b) > 0) { g_at = g_from = p; g_end = e; g_next_on = 0; }
    if (look_now().link) open_at(x, y, M_LINK, N(M_LINK)); else if (in_table()) open_at(x, y, M_CELL, N(M_CELL)); else open_at(x, y, M_HERE, N(M_HERE));
}
static void moved(int x, int y) {
    if (fc_active()) { g_mx = x; g_my = y; if (fc_mouse(x, y, g_left != 0)) g_gen++; return; }
    int low = g_my >= H - STATUS_H;
    if (over_moved(x, y) || low || y >= H - STATUS_H) g_gen++;
    if (g_pop == P_TABLE) { g_tr = y < g_ty + 7 ? 0 : least((y - g_ty - 7) / 22 + 1, 8); g_tc = x < g_tx + 7 ? 0 : least((x - g_tx - 7) / 22 + 1, 8); if (!g_tc) g_tr = 0; g_gen++; }
    if (!g_left) return;
    if (page_busy()) page_drag(x, y); else if (g_left == 2) { dragged(x, y); g_gen++; }
}

int main(int argc, char** argv) {
    kport_refresh();                                 /* (the theme, and the language: the title is in it) */
    g_win = __banana->win_open(_("Writer"), 900, 640);
    if (g_win < 0) { fputs("writer: Writer needs the desktop - run `startx` first\n", stderr); return 1; }
    __banana->win_set_resizable(g_win, 460, 300);
    __banana->win_wheel(g_win);
    target();
    gfx_init();
    lay_width = width_of;
    lay_face = face_of;
    pdf_font = system_font;
    take(doc_new());
    if (argc > 1) file_first(argv[1]);
    if (D->page_w > VIEW_R) page_zoom(0);                            /* (a narrow window: all of the page's width) */
    uint32_t shown = 0, refreshed = __banana->ticks_ms(), rolled = 0;
    while (!g_quit) {
        banana_event_t ev;
        int any = 0;
        while (!g_quit && __banana->win_event(g_win, &ev)) {
            any = 1;
            switch (ev.type) {
            case BANANA_EV_CLOSE: g_pop = g_pop >= P_OWN ? P_NONE : g_pop; over_close(); break;
            case BANANA_EV_RESIZE: target(); break;
            case BANANA_EV_FOCUS: g_gen++; break;
            case BANANA_EV_MOUSE_DOWN:
                g_mx = ev.x; g_my = ev.y;
                if (ev.button == 1) { g_left = 1; left_down(ev.x, ev.y); } else if (ev.button == 2) right_down(ev.x, ev.y);
                break;
            case BANANA_EV_MOUSE_UP: if (ev.button == 1) { if (g_left) moved(ev.x, ev.y); page_up(); g_left = 0; fc_mouse(ev.x, ev.y, 0); } break;
            case BANANA_EV_MOUSE_MOVE: moved(ev.x, ev.y); break;
            case BANANA_EV_WHEEL:
                if (fc_active()) { fc_wheel(ev.y); g_gen++; }
                else if (!over_any()) { int m = __banana->key_mods(); if (m & BANANA_MOD_CTRL) page_zoom(g_zoom - ev.y * 10); else page_scroll(m & BANANA_MOD_SHIFT ? ev.y * 48 : 0, m & BANANA_MOD_SHIFT ? 0 : ev.y * 48); }
                break;
            case BANANA_EV_DROP:
                if (!g_pop && !fc_active()) { char p[1024]; if (__banana->win_dropped(g_win, 0, p, sizeof(p)) == 0) { if (is_picture(p)) picture_add(p); else file_open(p); } }
                break;
            case BANANA_EV_KEY: key(ev.key); break;
            }
        }
        if (g_quit) break;
        uint32_t now = __banana->ticks_ms();
        if (g_left == 2 && (g_my < TOP + 4 || g_my >= VIEW_B - 4) && now - rolled > 40) { rolled = now; page_scroll(0, g_my < TOP + 4 ? -24 : 24); dragged(g_mx, g_my); }
        if (now - refreshed >= 1000) { refreshed = now; if (kport_refresh()) g_gen++; g_gen += g_words < 0; }
        file_title(g_win, _("Writer"));
        uint32_t sig = over_sig() ^ D->now;
        if (sig != shown) { draw(); __banana->win_update(g_win); shown = sig; }
        else if (!any) __banana->sleep_ms(15);
    }
    __banana->win_close(g_win);
    return 0;
}
