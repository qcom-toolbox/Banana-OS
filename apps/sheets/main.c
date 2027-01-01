/* SPDX-License-Identifier: GPL-3.0-or-later */
/* sheets [FILE]: a spreadsheet - the window: its menus, buttons and tabs, the
 * files, copying (grid.c: the cells; edit.c: what is typed; book.h: the
 * workbook) */
#include <ctype.h>
#include <math.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "i18n.h"
#include "ui.h"
#include "kport.h"
#include "filechooser.h"
#include "kbnav.h"
#include "font.h"
#include "files.h"
#include "chart.h"
#include "../office/pdf.h"

book_t*   B;
area_t    g_clip_area;                   /* what was copied, and whether its frame still shows */
int       g_clip_on;
int       g_clip_chart;                  /* it was a chart (charts.c) */
static book_t*  g_clip;                  /* ... as a book of its own */
static char*    g_clip_text;             /* what other programs get of it */
static int      g_clip_cut;
static uint32_t g_clip_now;
static int      g_win, g_comma_set;
static int      g_left;
static int      g_tab_first;             /* the first sheet whose tab is in view */
static int      g_tabbed = -1;           /* the column Tab was first pressed in: Enter goes back to it */

static view_t* view(void) { return &V[B->active]; }
static sheet_t* sheet(void) { return B->sheet[B->active]; }

/* ── fields, what is over the window (../office/parts.h) ── */
static field_t g_name, g_rename;
static enum { F_GRID, F_NAME, F_FIND, F_RENAME, F_TITLE } g_focus;

/* ── files ── */
static double local_now(void) {
    time_t t = time(NULL);
    struct tm m;
    localtime_r(&t, &m);
    return date_serial(m.tm_year + 1900, m.tm_mon + 1, m.tm_mday) + (m.tm_hour * 3600 + m.tm_min * 60 + m.tm_sec) / 86400.0;
}
static void take(book_t* b) {                                        /* the book in the window from now on */
    char was = B ? B->decimal : '.';
    if (B) book_free(B);
    B = b;
    B->decimal = was;
    B->clock = local_now;
    B->seed = (uint64_t)time(NULL) * 2654435761u ^ (uint64_t)getpid();
    memset(V, 0, sizeof(V));
    g_edit = 0; g_clip_on = g_clip_cut = 0; g_tab_first = 0; g_tabbed = -1;
    g_focus = F_GRID;
    chart_leave();
    book_changed(B);
    grid_layout();
    g_gen++;
}
static void open_file(const char* path) {
    char err[200] = "", t[300];
    book_t* b = NULL;
    if (book_load(&b, path, err, sizeof(err))) { snprintf(t, sizeof(t), "%s: %s", base(path), _(err)); say(t, 1); return; }
    take(b);
    file_taken(path);
    if (B->unread) { snprintf(t, sizeof(t), _("%d formulas could not be read: their last results are shown"), B->unread); say(t, 1); }
    else if (*B->lost) { snprintf(t, sizeof(t), _("Not shown: %s"), lost_text(B->lost)); say(t, 0); }
    else say("", 0);
}
static int more_than_values(void) {                                  /* a text file would not keep it all */
    if (B->nsheets > 1) return 1;
    const sheet_t* s = B->sheet[0];
    if (s->nmerges || s->ncharts) return 1;
    for (int r = 0; r < s->rows; r++) {
        const row_t* w = s->block[r / ROW_BLOCK] ? &s->block[r / ROW_BLOCK][r % ROW_BLOCK] : NULL;
        for (uint32_t i = 0; w && i < w->n; i++) if (w->c[i].f || w->c[i].style) return 1;
    }
    return 0;
}
static int  save(const char* path, char* err, size_t cap) { int rc = book_save(B, path, err, cap); if (!rc) book_saved(B); return rc; }
static int  pdf(const char* path, char* err, size_t cap) { return book_pdf(B, path, err, cap); }
static int  dirty(void) { return B->dirty; }
static void fresh(void) { take(book_new()); }
static const char* lost(void) { return B->lost; }
static const char* const TYPES[] = { ".xlsx", ".xlsm", ".csv", ".tsv", ".txt", NULL };
const files_t FILES = {
    "Workbook", ".xlsx", TYPES, "Open a spreadsheet", "%s keeps only the values of one sheet: no formulas, colors, charts or other sheets.", "Saving removes from this file what Sheets does not keep: %s.",
    dirty, fresh, open_file, save, pdf, more_than_values, lost,
};

/* ── copying ── */
void copy_cells(area_t a, int cut) {
    area_t u = a;
    u.r1 = least(a.r1, most(a.r0, B->sheet[a.sheet]->rows - 1));
    u.c1 = least(a.c1, most(a.c0, B->sheet[a.sheet]->cols - 1));
    char *t = NULL, v[4096];
    size_t n = 0, cap = 0;
    for (int r = u.r0; r <= u.r1 && n < 4u << 20; r++) for (int c = u.c0; c <= u.c1; c++) {
        book_show(B, a.sheet, r, c, v, sizeof(v));                   /* (worked out by this too) */
        size_t l = strlen(v);
        if (n + 2 * l + 8 > cap) { cap = (n + 2 * l + 8) * 2; char* m = realloc(t, cap); if (!m) { free(t); return; } t = m; }
        if (strpbrk(v, "\t\n\"")) { t[n++] = '"'; for (char* p = v; *p; p++) { if (*p == '"') t[n++] = '"'; t[n++] = *p; } t[n++] = '"'; }
        else { memcpy(t + n, v, l); n += l; }
        t[n++] = c < u.c1 ? '\t' : '\n';
    }
    if (!t) return;
    if (u.r0 == u.r1 && n) n--;                                      /* (one line: without its end) */
    t[n] = 0;
    if (g_clip) book_free(g_clip);
    free(g_clip_text);
    g_clip = book_clip(B, a);
    g_clip_text = t;
    g_clip_area = a;
    g_clip_on = 1;
    g_clip_chart = 0;
    g_clip_cut = cut;
    g_clip_now = B->now;
    __banana->clipboard_set(t, n);
    g_gen++;
}
int copied_here(void) {
    unsigned long n = 0;
    const char* c = __banana->clipboard_get(&n);
    return g_clip && (!c || !n || (strlen(g_clip_text) == n && !memcmp(c, g_clip_text, n)));
}
static void paste(int values) {
    unsigned long n = 0;
    const char* c = __banana->clipboard_get(&n);
    area_t to = chosen(), from;
    book_t *src = NULL, *made = NULL;
    int cut = 0;
    if (copied_here()) {
        from = g_clip_area;
        src = g_clip;
        cut = g_clip_cut && g_clip_now == B->now && !values;
        if (values) {
            src = made = book_clip(g_clip, from);
            for (int s = 0; s < made->nsheets; s++) for (int r = 0; r < made->sheet[s]->rows; r++) {
                row_t* w = made->sheet[s]->block[r / ROW_BLOCK] ? &made->sheet[s]->block[r / ROW_BLOCK][r % ROW_BLOCK] : NULL;
                for (uint32_t i = 0; w && i < w->n; i++) { formula_free(w->c[i].f); w->c[i].f = NULL; }
            }
        }
    } else if (c && n) {                                             /* another program's: lines and tabs */
        src = made = book_new();
        made->decimal = B->decimal;
        char* t = malloc(n + 1);
        if (!t) { book_free(made); return; }
        memcpy(t, c, n);
        t[n] = 0;
        csv_load(made, 0, t, n, '\t');
        free(t);
        from = (area_t){ 0, 0, 0, most(0, made->sheet[0]->rows - 1), most(0, made->sheet[0]->cols - 1) };
    } else return;
    if (from.r0 == from.r1 && from.c0 == from.c1 && one_chosen(to)) { to.r1 = to.r0; to.c1 = to.c0; }              /* (into cells made one) */
    book_begin(B);
    book_paste(B, src, from, to, cut);
    book_end(B);
    if (made) book_free(made);
    int h = from.r1 - from.r0 + 1, w = from.c1 - from.c0 + 1, th = to.r1 - to.r0 + 1, tw = to.c1 - to.c0 + 1;
    if (h < ROWS_MAX && w < COLS_MAX) grid_choose(to.r0, to.c0, to.r0 + h * most(1, th / h) - 1, to.c0 + w * most(1, tw / w) - 1, 0);
    if (cut) { g_clip_on = 0; g_clip_cut = 0; }
    g_clip_now = B->now;
    g_gen++;
}

/* ── commands ── */
typedef struct { const char* name; const char* fmt; } format_t;
static const format_t FORMATS[] = {
    { "General", "" }, { "Number: 1234.50", "0.00" }, { "Thousands: 1,234.50", "#,##0.00" }, { "Whole number: 1,235", "#,##0" }, { "Percent: 12.5%", "0.0%" }, { "Scientific: 1.23E+03", "0.00E+00" },
    { "-", "" }, { "Euro", "#,##0.00 \"\xE2\x82\xAC\"" }, { "Dollar", "\"$\"#,##0.00" }, { "Swiss franc", "\"CHF\" #,##0.00" }, { "Pound", "\"\xC2\xA3\"#,##0.00" },
    { "-", "" }, { "Date: 2026-12-31", "yyyy-mm-dd" }, { "Date: 31.12.2026", "dd.mm.yyyy" }, { "Date: 31/12/2026", "dd/mm/yyyy" }, { "Date: 31 December 2026", "d mmmm yyyy" }, { "Time: 23:59", "hh:mm" }, { "Date and time", "yyyy-mm-dd hh:mm" },
    { "-", "" }, { "Text", "@" },
};
#define NFORMATS ((int)(sizeof(FORMATS) / sizeof(FORMATS[0])))
static const char* const FUNCS[] = { "SUM", "AVERAGE", "COUNT", "COUNTA", "MIN", "MAX", "ROUND", "-", "IF", "SUMIF", "COUNTIF", "VLOOKUP", "INDEX", "MATCH", "-", "TEXT", "LEFT", "LEN", "-", "TODAY", "NOW", "DATE", "PMT" };
#define NFUNCS ((int)(sizeof(FUNCS) / sizeof(FUNCS[0])))

static void restyle(int what, uint32_t v, const char* fmt) { book_begin(B); book_restyle(B, chosen(), what, v, fmt); book_end(B); g_gen++; }
static const style_t* style(void) { return book_style_at(B, B->active, view()->r, view()->c); }
static void flag(int f) { restyle(style()->flags & f ? SF_FLAG_OFF : SF_FLAG_ON, (uint32_t)f, NULL); }
static void align(int a) { restyle(SF_ALIGN, style()->align == a ? AL_AUTO : (uint32_t)a, NULL); }

/* one more digit after the point of a format, or one less */
static void digits(int more) {
    char f[48], o[64];
    snprintf(f, sizeof(f), "%s", style()->fmt);
    if (fmt_is_date(f) || !strcmp(f, "@")) return;
    if (!*f) {                                                       /* General: from what shows now */
        char t[64];
        book_show(B, B->active, view()->r, view()->c, t, sizeof(t));
        char* p = strchr(t, B->decimal);
        int d = p ? (int)strspn(p + 1, "0123456789") : 0;
        snprintf(f, sizeof(f), d ? "0.%.*s" : "0", least(d, 15), "000000000000000");
    }
    size_t n = 0;
    int quoted = 0, last = -1, point = 0;
    for (const char* p = f; ; p++) {                                 /* each part between ; */
        if (*p == '"') quoted = !quoted;
        if ((!*p || *p == ';') && !quoted) {
            if (last >= 0 && n < sizeof(o) - 4) {
                if (more) { const char* add = point ? "0" : ".0"; size_t l = strlen(add); memmove(o + last + 1 + l, o + last + 1, n - (size_t)last - 1); memcpy(o + last + 1, add, l); n += l; }
                else if (point) { int cut = o[last - 1] == '.' ? 2 : 1; memmove(o + last + 1 - cut, o + last + 1, n - (size_t)last - 1); n -= (size_t)cut; }
            }
            last = -1; point = 0;
        }
        if (!*p) break;
        if (n >= sizeof(o) - 4) return;
        if (!quoted && *p == '.') point = 1;
        if (!quoted && *p == '0') last = (int)n;
        o[n++] = *p;
    }
    o[n] = 0;
    if (n < 48) restyle(SF_FMT, 0, o);
}

static int number_at(int r, int c) { if (r < 0 || c < 0 || !sheet_at(sheet(), r, c)) return 0; book_calc(B, B->active, r, c); const cell_t* x = sheet_at(sheet(), r, c); return x && x->type == V_NUM; }
static int there(int r, int c) { const cell_t* x = r < 0 || c < 0 ? NULL : sheet_at(sheet(), r, c); return x && (x->type != V_EMPTY || x->f); }
static void total(const char* fn) {                                  /* of the numbers above, or left of it; of each column chosen, below it */
    area_t a = chosen();
    char t[80], x[16], y[16];
    if (one_chosen(a)) { a.r1 = a.r0; a.c1 = a.c0; }
    a.r1 = least(a.r1, most(a.r0, sheet()->rows - 1));
    a.c1 = least(a.c1, most(a.c0, sheet()->cols - 1));
    if (a.r0 != a.r1) {
        int below = a.r1;
        while (below > a.r0 && !there(below, a.c0) && !there(below, a.c1)) below--;                                  /* (an empty line chosen with them is for it) */
        if (below + 1 >= ROWS_MAX) return;
        book_begin(B);
        for (int c = a.c0; c <= a.c1; c++) {
            cell_name(a.r0, c, x, sizeof(x));
            cell_name(below, c, y, sizeof(y));
            snprintf(t, sizeof(t), "%s(%s:%s)", fn, x, y);
            book_set_formula(B, B->active, below + 1, c, t);
        }
        book_end(B);
        grid_choose(below + 1, a.c0, below + 1, a.c1, 1);
        return;
    }
    int r = a.r0, c = a.c0, from;
    if (number_at(r - 1, c)) {
        for (from = r - 1; number_at(from - 1, c); from--) {}
        cell_name(from, c, x, sizeof(x)); cell_name(r - 1, c, y, sizeof(y));
    } else if (number_at(r, c - 1)) {
        for (from = c - 1; number_at(r, from - 1); from--) {}
        cell_name(r, from, x, sizeof(x)); cell_name(r, c - 1, y, sizeof(y));
    } else { snprintf(t, sizeof(t), "=%s(", fn); edit_begin(1, t); return; }
    snprintf(t, sizeof(t), "=%s(%s:%s)", fn, x, y);
    edit_begin(2, t);
}
/* the cells around the active one, up to an empty row and column */
static int part_of(int r, int c) { return there(r, c) && !sheet_merge(sheet(), r, c); }                            /* (a title over several columns is none) */
area_t table_around(void) {
    area_t a = chosen();
    if (!one_chosen(a)) { a.r1 = least(a.r1, most(a.r0, sheet()->rows - 1)); a.c1 = least(a.c1, most(a.c0, sheet()->cols - 1)); return a; }
    for (int grew = 1; grew; ) {
        grew = 0;
        int up = 0, down = 0, left = 0, right = 0;
        for (int c = most(0, a.c0 - 1); c <= a.c1 + 1; c++) { up |= part_of(a.r0 - 1, c); down |= part_of(a.r1 + 1, c); }
        for (int r = most(0, a.r0 - 1); r <= a.r1 + 1; r++) { left |= part_of(r, a.c0 - 1); right |= part_of(r, a.c1 + 1); }
        if (up) a.r0--, grew = 1;
        if (down) a.r1++, grew = 1;
        if (left) a.c0--, grew = 1;
        if (right) a.c1++, grew = 1;
    }
    return a;
}
static int any_merge(area_t a) { const sheet_t* s = sheet(); for (int i = 0; i < s->nmerges; i++) { const area_t* m = &s->merges[i]; if (m->r0 <= a.r1 && m->r1 >= a.r0 && m->c0 <= a.c1 && m->c1 >= a.c0) return 1; } return 0; }
static void sort(int down) {
    area_t a = table_around();
    int key = view()->c, texts = 1, numbers = 0;
    if (a.r0 == a.r1) { say(_("Choose a cell of the table to sort"), 1); return; }
    for (int c = a.c0; c <= a.c1; c++) { texts &= !number_at(a.r0, c); numbers |= number_at(a.r0 + 1, c); }          /* (titles over numbers stay on top) */
    if (key < a.c0 || key > a.c1) key = a.c0;
    book_begin(B);
    int rc = book_sort(B, a, key, down, texts && numbers);
    book_end(B);
    if (rc) { say(_("Merged cells are in the way"), 1); return; }
    grid_choose(a.r0, a.c0, a.r1, a.c1, 0);
}
static void find_next(void) {
    int r = view()->r, c = view()->c;
    if (!*g_find.t) return;
    if (book_find(B, B->active, g_find.t, 0, &r, &c)) { grid_choose(r, c, r, c, 1); say("", 0); } else say(_("Not found"), 1);
}
static void go_to(const char* t) {                                   /* A1, A1:B5, Sheet2!A1 */
    int s = B->active, r, c, r2, c2;
    const char* e = strrchr(t, '!');
    if (e) { size_t n = (size_t)(e - t); if (n > 1 && *t == '\'' && t[n - 1] == '\'') { t++; n -= 2; } if ((s = book_find_sheet(B, t, n)) < 0) { say(_("There is no such sheet"), 1); return; } t = e + 1; }
    int n = cell_parse(t, &r, &c);
    if (!n) { say(_("Type a cell's name here, such as B12"), 1); return; }
    r2 = r; c2 = c;
    if (t[n] == ':') cell_parse(t + n + 1, &r2, &c2);
    B->active = s;
    grid_choose(r, c, r2, c2, 1);
}
static void to_sheet(int s) { if (s >= 0 && s < B->nsheets) { B->active = s; grid_layout(); g_gen++; } }
static void rename_done(int keep) {
    g_focus = F_GRID;
    g_gen++;
    if (keep && strcmp(g_rename.t, sheet()->name) && book_rename_sheet(B, B->active, g_rename.t)) say(_("A sheet's name has 1 to 31 letters, none of [ ] * ? / \\ : and no other sheet has it"), 1);
}
static void remove_answer(int i) {
    if (i) return;
    int s = B->active;
    book_begin(B);
    if (!book_remove_sheet(B, s)) { memmove(&V[s], &V[s + 1], sizeof(V[0]) * (size_t)(SHEETS_MAX - 1 - s)); if (B->active >= B->nsheets) B->active = B->nsheets - 1; }
    book_end(B);
    g_clip_on = 0;
    g_gen++;
}
static void taken_back(int ok, const area_t* w) {
    if (!ok) return;
    if (B->active >= B->nsheets) B->active = B->nsheets - 1;
    if (w->sheet >= 0 && w->sheet < B->nsheets) { B->active = w->sheet; if (w->r0 >= 0) grid_choose(w->r0, w->c0, most(w->r0, w->r1), most(w->c0, w->c1), 1); else grid_layout(); }
    g_clip_on = 0;
    g_gen++;
}
static void title_done(int keep) { g_focus = F_GRID; chart_titled(keep); g_gen++; }
static void lines_changed(int bad) { if (bad) say(_("There is no room for that"), 1); g_clip_on = 0; grid_layout(); g_gen++; }

void do_it(int cmd) {
    if (g_edit && !edit_end(1)) return;
    if (g_focus == F_RENAME) rename_done(1);
    if (g_focus == F_TITLE) title_done(1);
    if (file_do(cmd)) return;
    if (chart_do(cmd)) { g_gen++; return; }
    if (cmd != CMD_UNDO && cmd != CMD_REDO && cmd != CMD_CH_TITLE && cmd != CMD_CHART && cmd != CMD_ABOUT_KEYS) chart_leave();
    area_t a = chosen(), w;
    int rows = a.r1 - a.r0 + 1, cols = a.c1 - a.c0 + 1, s = B->active;
    if (cmd >= 1000 && cmd < 1000 + NFORMATS) { restyle(SF_FMT, 0, FORMATS[cmd - 1000].fmt); return; }
    if (cmd >= 2000 && cmd < 2000 + NFUNCS) { char t[32]; snprintf(t, sizeof(t), "=%s(", FUNCS[cmd - 2000]); edit_begin(1, t); return; }
    switch (cmd) {
    case CMD_UNDO: taken_back(book_undo(B, &w), &w); break;
    case CMD_REDO: taken_back(book_redo(B, &w), &w); break;
    case CMD_CUT: copy_cells(a, 1); break;
    case CMD_COPY: copy_cells(a, 0); break;
    case CMD_PASTE: paste(0); break;
    case CMD_PASTE_VALUES: paste(1); break;
    case CMD_CLEAR: case CMD_CLEAR_ALL: book_begin(B); book_clear(B, a, cmd == CMD_CLEAR_ALL); book_end(B); break;
    case CMD_ALL: grid_choose(0, 0, ROWS_MAX - 1, COLS_MAX - 1, 0); break;
    case CMD_FIND: g_finding = 1; g_focus = F_FIND; g_find.all = 1; break;
    case CMD_FIND_NEXT: if (*g_find.t) find_next(); else do_it(CMD_FIND); break;
    case CMD_GOTO: field_set(&g_name, ""); g_focus = F_NAME; break;
    case CMD_FILL_DOWN: case CMD_FILL_RIGHT: {
        area_t from = a;                                             /* the first of them, over the others; one alone: the one before it */
        if (SEL_ALL_ROWS(a)) a.r1 = most(0, sheet()->rows - 1);
        if (SEL_ALL_COLS(a)) a.c1 = most(0, sheet()->cols - 1);
        if (cmd == CMD_FILL_DOWN) { if (a.r0 == a.r1 && a.r0) a.r0--; from.r0 = from.r1 = a.r0++; }
        else { if (a.c0 == a.c1 && a.c0) a.c0--; from.c0 = from.c1 = a.c0++; }
        if (a.r0 > a.r1 || a.c0 > a.c1) break;
        book_t* src = book_clip(B, from);
        book_begin(B); book_paste(B, src, from, a, 0); book_end(B);
        book_free(src);
        break;
    }
    case CMD_BOLD: flag(ST_BOLD); break;
    case CMD_ITALIC: flag(ST_ITALIC); break;
    case CMD_UNDERLINE: flag(ST_UNDERLINE); break;
    case CMD_STRIKE: flag(ST_STRIKE); break;
    case CMD_WRAP: flag(ST_WRAP); break;
    case CMD_LEFT: align(AL_LEFT); break;
    case CMD_CENTER: align(AL_CENTER); break;
    case CMD_RIGHT: align(AL_RIGHT); break;
    case CMD_COLOR: colors_open(P_COLOR); break;
    case CMD_FILL: colors_open(P_PAPER); break;
    case CMD_BORDERS: { static const int m[] = { CMD_BORDER_ALL, CMD_BORDER_BOX, CMD_BORDER_BOTTOM, CMD_BORDER_NONE }; open_at(g_mx, MENU_H + TOOL_H, m, 4); break; }
    case CMD_BORDER_ALL: restyle(SF_BORDER, BD_LEFT | BD_RIGHT | BD_TOP | BD_BOTTOM, NULL); break;
    case CMD_BORDER_NONE: restyle(SF_BORDER, 0, NULL); break;
    case CMD_BORDER_BOTTOM: case CMD_BORDER_BOX:
        a.r1 = least(a.r1, most(a.r0, sheet()->rows - 1)); a.c1 = least(a.c1, most(a.c0, sheet()->cols - 1));
        book_begin(B);
        for (int r = a.r0; r <= a.r1; r++) for (int c = a.c0; c <= a.c1; c++) {
            int bd = (r == a.r1 ? BD_BOTTOM : 0) | (cmd == CMD_BORDER_BOX ? (r == a.r0 ? BD_TOP : 0) | (c == a.c0 ? BD_LEFT : 0) | (c == a.c1 ? BD_RIGHT : 0) : 0);
            if (bd) book_restyle(B, (area_t){ s, r, c, r, c }, SF_BORDER, book_style_at(B, s, r, c)->border | (uint32_t)bd, NULL);
        }
        book_end(B);
        break;
    case CMD_BIGGER: case CMD_SMALLER: { int z = style()->size ? style()->size : 11; z += cmd == CMD_BIGGER ? (z >= 18 ? 4 : z >= 12 ? 2 : 1) : (z > 18 ? -4 : z > 12 ? -2 : -1); z = least(most(z, 6), 48); restyle(SF_SIZE, z == 11 ? 0 : (uint32_t)z, NULL); break; }
    case CMD_PLAIN: restyle(SF_PLAIN, 0, NULL); break;
    case CMD_AUTO_WIDTH: book_begin(B); for (int c = a.c0; c <= a.c1 && c < sheet()->cols; c++) grid_fit(c); book_end(B); break;
    case CMD_FORMATS: {
        ctx_item_t it[NFORMATS];
        for (int i = 0; i < NFORMATS; i++) it[i] = (ctx_item_t){ *FORMATS[i].name == '-' ? CTX_SEP : _(FORMATS[i].name), 1000 + i, 0 };
        ctxmenu_open(g_mx, MENU_H + TOOL_H, it, NFORMATS, do_command, NULL);
        break;
    }
    case CMD_FUNCTIONS: {
        ctx_item_t it[NFUNCS];
        for (int i = 0; i < NFUNCS; i++) { const char* h = formula_help(FUNCS[i]); it[i] = (ctx_item_t){ *FUNCS[i] == '-' ? CTX_SEP : h ? h : FUNCS[i], 2000 + i, 0 }; }
        ctxmenu_open(g_mx, MENU_H + TOOL_H, it, NFUNCS, do_command, NULL);
        break;
    }
    case CMD_MORE_DIGITS: digits(1); break;
    case CMD_LESS_DIGITS: digits(0); break;
    case CMD_F_GENERAL: restyle(SF_FMT, 0, ""); break;
    case CMD_F_NUMBER: restyle(SF_FMT, 0, "0.00"); break;
    case CMD_F_THOUSANDS: restyle(SF_FMT, 0, "#,##0.00"); break;
    case CMD_F_PERCENT: restyle(SF_FMT, 0, "0%"); break;
    case CMD_F_DATE: restyle(SF_FMT, 0, "yyyy-mm-dd"); break;
    case CMD_F_TIME: restyle(SF_FMT, 0, "hh:mm"); break;
    case CMD_F_TEXT: restyle(SF_FMT, 0, "@"); break;
    case CMD_F_CURRENCY: B->decimal = B->decimal == ',' ? '.' : ','; g_comma_set = 1; break;             /* (the menu's "Decimal comma") */
    case CMD_SUM: total("SUM"); break;
    case CMD_AVERAGE: total("AVERAGE"); break;
    case CMD_COUNT: total("COUNT"); break;
    case CMD_MIN: total("MIN"); break;
    case CMD_MAX: total("MAX"); break;
    case CMD_TODAY: book_begin(B); book_set_num(B, s, view()->r, view()->c, floor(local_now())); if (!*style()->fmt) book_restyle(B, (area_t){ s, view()->r, view()->c, view()->r, view()->c }, SF_FMT, 0, "yyyy-mm-dd"); book_end(B); break;
    case CMD_ROW_ABOVE: lines_changed(book_insert_rows(B, s, a.r0, least(rows, 10000))); break;
    case CMD_ROW_BELOW: lines_changed(book_insert_rows(B, s, a.r1 + 1, least(rows, 10000))); break;
    case CMD_COL_LEFT: lines_changed(book_insert_cols(B, s, a.c0, least(cols, 1000))); break;
    case CMD_COL_RIGHT: lines_changed(book_insert_cols(B, s, a.c1 + 1, least(cols, 1000))); break;
    case CMD_DEL_ROWS: lines_changed(book_delete_rows(B, s, a.r0, rows)); if (!SEL_ALL_COLS(a)) grid_choose(a.r0, view()->c, a.r0, view()->c, 0); break;
    case CMD_DEL_COLS: lines_changed(book_delete_cols(B, s, a.c0, cols)); if (!SEL_ALL_ROWS(a)) grid_choose(view()->r, a.c0, view()->r, a.c0, 0); break;
    case CMD_MERGE:
        if (any_merge(a)) { book_unmerge(B, a); break; }
        if (one_chosen(a) || SEL_ALL_ROWS(a) || SEL_ALL_COLS(a)) { say(_("Choose the cells to merge"), 1); break; }
        book_begin(B);
        if (book_merge(B, a)) say(_("Only the first value was kept (Ctrl+Z to undo)"), 0);
        if (style()->align == AL_AUTO && a.c0 != a.c1) book_restyle(B, (area_t){ s, a.r0, a.c0, a.r0, a.c0 }, SF_ALIGN, AL_CENTER, NULL);
        book_end(B);
        grid_choose(a.r0, a.c0, a.r0, a.c0, 0);
        break;
    case CMD_SORT_UP: sort(0); break;
    case CMD_SORT_DOWN: sort(1); break;
    case CMD_FREEZE: case CMD_FREEZE_ROW: case CMD_FREEZE_COL: case CMD_UNFREEZE:
        sheet()->frozen_rows = cmd == CMD_FREEZE ? view()->r : cmd == CMD_FREEZE_ROW;
        sheet()->frozen_cols = cmd == CMD_FREEZE ? view()->c : cmd == CMD_FREEZE_COL;
        book_touched(B);
        view()->top = view()->left = 0;
        grid_show(view()->r, view()->c);
        break;
    case CMD_SHEET_NEW: { int n; book_begin(B); n = book_add_sheet(B, NULL, s + 1); book_end(B); if (n < 0) { say(_("There is no room for that"), 1); break; } memmove(&V[n + 1], &V[n], sizeof(V[0]) * (size_t)(SHEETS_MAX - 1 - n)); memset(&V[n], 0, sizeof(V[0])); to_sheet(n); break; }
    case CMD_SHEET_RENAME: field_set(&g_rename, sheet()->name); g_focus = F_RENAME; break;
    case CMD_SHEET_REMOVE:
        if (B->nsheets == 1) say(_("A workbook has one sheet at least"), 1);
        else if (sheet()->rows) ask(remove_answer, _("Delete"), _("Cancel"), NULL, _("Delete the sheet %s and all that is in it?"), sheet()->name);
        else remove_answer(0);
        break;
    case CMD_SHEET_LEFT: case CMD_SHEET_RIGHT: {
        int to = cmd == CMD_SHEET_LEFT ? s - 1 : s + 1;
        if (to < 0 || to >= B->nsheets) break;
        book_begin(B);
        if (!book_move_sheet(B, s, to)) { view_t t = V[s]; V[s] = V[to]; V[to] = t; B->active = to; }
        book_end(B);
        g_clip_on = 0;
        break;
    }
    case CMD_CHART: { static const int m[] = { CMD_CH_COLUMN, CMD_CH_BAR, CMD_CH_LINE, CMD_CH_AREA, CMD_CH_PIE, CMD_CH_POINTS }; int x = 8; for (int i = 0; i < W; i += 4) if (tool_at(i, MENU_H + TOOL_H / 2) == CMD_CHART) { x = i; break; } open_at(x, MENU_H + TOOL_H, m, 6); break; }
    case CMD_CH_TITLE: if (chart_on() >= 0) { field_set(&g_title, sheet()->charts[chart_on()].title); g_focus = F_TITLE; } break;
    case CMD_ABOUT_KEYS: g_pop = P_KEYS; break;
    }
    g_gen++;
}

/* ── menus ── */
const item_t ITEMS[] = {
    { CMD_NEW, "New", "Ctrl+N" }, { CMD_OPEN, "Open...", "Ctrl+O" }, { CMD_SAVE, "Save", "Ctrl+S" }, { CMD_SAVE_AS, "Save As...", NULL }, { CMD_PDF, "Export as PDF...", NULL }, { CMD_PRINT, "Print...", "Ctrl+P" }, { CMD_CLOSE, "Close", "Ctrl+W" },
    { CMD_UNDO, "Undo", "Ctrl+Z" }, { CMD_REDO, "Redo", "Ctrl+Y" }, { CMD_CUT, "Cut", "Ctrl+X" }, { CMD_COPY, "Copy", "Ctrl+C" }, { CMD_PASTE, "Paste", "Ctrl+V" }, { CMD_PASTE_VALUES, "Paste values only", "Ctrl+Shift+V" },
    { CMD_CLEAR, "Clear", "Del" }, { CMD_CLEAR_ALL, "Clear with formats", NULL }, { CMD_ALL, "Select all", "Ctrl+A" }, { CMD_FIND, "Find...", "Ctrl+F" }, { CMD_FIND_NEXT, "Find next", "F3" }, { CMD_GOTO, "Go to...", "Ctrl+G" },
    { CMD_FILL_DOWN, "Fill down", "Ctrl+D" }, { CMD_FILL_RIGHT, "Fill right", "Ctrl+R" },
    { CMD_BOLD, "Bold", "Ctrl+B" }, { CMD_ITALIC, "Italic", "Ctrl+I" }, { CMD_UNDERLINE, "Underline", "Ctrl+U" }, { CMD_STRIKE, "Strikethrough", NULL }, { CMD_WRAP, "Wrap text", NULL },
    { CMD_LEFT, "Align left", NULL }, { CMD_CENTER, "Center", NULL }, { CMD_RIGHT, "Align right", NULL }, { CMD_COLOR, "Text color", NULL }, { CMD_FILL, "Cell color", NULL }, { CMD_BORDERS, "Borders", NULL },
    { CMD_BORDER_ALL, "All borders", NULL }, { CMD_BORDER_BOX, "Outside borders", NULL }, { CMD_BORDER_BOTTOM, "Bottom border", NULL }, { CMD_BORDER_NONE, "No borders", NULL },
    { CMD_BIGGER, "Bigger text", NULL }, { CMD_SMALLER, "Smaller text", NULL }, { CMD_PLAIN, "Remove formats", NULL }, { CMD_AUTO_WIDTH, "Fit the columns' width", NULL }, { CMD_FORMATS, "Number format", NULL },
    { CMD_MORE_DIGITS, "More decimals", NULL }, { CMD_LESS_DIGITS, "Fewer decimals", NULL }, { CMD_F_PERCENT, "Percent", NULL }, { CMD_F_CURRENCY, "Decimal comma (1,5)", NULL },
    { CMD_SUM, "Sum", NULL }, { CMD_AVERAGE, "Average", NULL }, { CMD_COUNT, "Count", NULL }, { CMD_MIN, "Smallest", NULL }, { CMD_MAX, "Largest", NULL }, { CMD_FUNCTIONS, "Functions...", NULL }, { CMD_TODAY, "Today's date", "Ctrl+;" },
    { CMD_ROW_ABOVE, "Insert rows above", NULL }, { CMD_ROW_BELOW, "Insert rows below", NULL }, { CMD_COL_LEFT, "Insert columns left", NULL }, { CMD_COL_RIGHT, "Insert columns right", NULL }, { CMD_DEL_ROWS, "Delete rows", NULL }, { CMD_DEL_COLS, "Delete columns", NULL },
    { CMD_MERGE, "Merge cells", NULL }, { CMD_SORT_UP, "Sort A to Z", NULL }, { CMD_SORT_DOWN, "Sort Z to A", NULL }, { CMD_FREEZE, "Freeze above and left of the cell", NULL }, { CMD_FREEZE_ROW, "Freeze the first row", NULL }, { CMD_FREEZE_COL, "Freeze the first column", NULL }, { CMD_UNFREEZE, "Unfreeze", NULL },
    { CMD_SHEET_NEW, "New sheet", NULL }, { CMD_SHEET_RENAME, "Rename", NULL }, { CMD_SHEET_REMOVE, "Delete", NULL }, { CMD_SHEET_LEFT, "Move left", NULL }, { CMD_SHEET_RIGHT, "Move right", NULL }, { CMD_ABOUT_KEYS, "Keys", "F1" },
    { CMD_CHART, "Chart...", "Ctrl+K" }, { CMD_CH_COLUMN, "Columns", NULL }, { CMD_CH_BAR, "Bars", NULL }, { CMD_CH_LINE, "Lines", NULL }, { CMD_CH_AREA, "Areas", NULL }, { CMD_CH_PIE, "Pie", NULL }, { CMD_CH_POINTS, "Points (X and Y)", NULL },
    { CMD_CH_TITLE, "Title...", "F2" }, { CMD_CH_STACKED, "Stacked", NULL }, { CMD_CH_LEGEND, "Legend", NULL }, { CMD_CH_TURN, "Swap rows and columns", NULL }, { CMD_CH_DELETE, "Delete the chart", "Del" },
};
static const int M_FILE[] = { CMD_NEW, CMD_OPEN, 0, CMD_SAVE, CMD_SAVE_AS, CMD_PDF, 0, CMD_PRINT, 0, CMD_ABOUT_KEYS, 0, CMD_CLOSE };
static const int M_EDIT[] = { CMD_UNDO, CMD_REDO, 0, CMD_CUT, CMD_COPY, CMD_PASTE, CMD_PASTE_VALUES, 0, CMD_CLEAR, CMD_CLEAR_ALL, CMD_FILL_DOWN, CMD_FILL_RIGHT, 0, CMD_ALL, CMD_FIND, CMD_FIND_NEXT, CMD_GOTO };
static const int M_INSERT[] = { CMD_ROW_ABOVE, CMD_ROW_BELOW, CMD_COL_LEFT, CMD_COL_RIGHT, 0, CMD_DEL_ROWS, CMD_DEL_COLS, 0, CMD_SUM, CMD_AVERAGE, CMD_COUNT, CMD_MIN, CMD_MAX, CMD_FUNCTIONS, CMD_TODAY, 0, CMD_CHART, CMD_SHEET_NEW };
static const int M_FORMAT[] = { CMD_BOLD, CMD_ITALIC, CMD_UNDERLINE, CMD_STRIKE, CMD_BIGGER, CMD_SMALLER, 0, CMD_LEFT, CMD_CENTER, CMD_RIGHT, CMD_WRAP, CMD_MERGE, 0, CMD_COLOR, CMD_FILL, CMD_BORDERS, 0, CMD_FORMATS, CMD_MORE_DIGITS, CMD_LESS_DIGITS, CMD_F_CURRENCY, 0, CMD_AUTO_WIDTH, CMD_PLAIN };
static const int M_DATA[] = { CMD_SORT_UP, CMD_SORT_DOWN, 0, CMD_FREEZE, CMD_FREEZE_ROW, CMD_FREEZE_COL, CMD_UNFREEZE };
static const int M_CELL[] = { CMD_CUT, CMD_COPY, CMD_PASTE, CMD_PASTE_VALUES, 0, CMD_MERGE, CMD_ROW_ABOVE, CMD_COL_LEFT, CMD_DEL_ROWS, CMD_DEL_COLS, 0, CMD_CLEAR, CMD_CLEAR_ALL, 0, CMD_SORT_UP, CMD_SORT_DOWN, 0, CMD_FORMATS, CMD_AUTO_WIDTH };
static const int M_ROWS[] = { CMD_CUT, CMD_COPY, CMD_PASTE, 0, CMD_ROW_ABOVE, CMD_ROW_BELOW, CMD_DEL_ROWS, 0, CMD_CLEAR };
static const int M_COLS[] = { CMD_CUT, CMD_COPY, CMD_PASTE, 0, CMD_COL_LEFT, CMD_COL_RIGHT, CMD_DEL_COLS, 0, CMD_CLEAR, CMD_AUTO_WIDTH, CMD_SORT_UP, CMD_SORT_DOWN };
static const int M_TAB[] = { CMD_SHEET_NEW, CMD_SHEET_RENAME, CMD_SHEET_REMOVE, 0, CMD_SHEET_LEFT, CMD_SHEET_RIGHT };
const int NITEMS = N(ITEMS);
const menu_t MENUS[] = {
    { "File", M_FILE, N(M_FILE) }, { "Edit", M_EDIT, N(M_EDIT) }, { "Insert", M_INSERT, N(M_INSERT) }, { "Cells", M_FORMAT, N(M_FORMAT) }, { "Data", M_DATA, N(M_DATA) },
};
const int NMENUS = N(MENUS);
int off(int cmd) {                                            /* nothing it could do now */
    const sheet_t* s = sheet();
    switch (cmd) {
    case CMD_UNDO: return !B->undo;
    case CMD_REDO: return !B->redo;
    case CMD_UNFREEZE: return !s->frozen_rows && !s->frozen_cols;
    case CMD_FREEZE: return !view()->r && !view()->c;
    case CMD_FIND_NEXT: return !*g_find.t;
    case CMD_SHEET_REMOVE: return B->nsheets < 2;
    case CMD_SHEET_LEFT: return !B->active;
    case CMD_SHEET_RIGHT: return B->active == B->nsheets - 1;
    }
    return chart_off(cmd);
}
int on(int cmd) {
    const style_t* st = style();
    switch (cmd) {
    case CMD_BOLD: return st->flags & ST_BOLD;
    case CMD_ITALIC: return st->flags & ST_ITALIC;
    case CMD_UNDERLINE: return st->flags & ST_UNDERLINE;
    case CMD_STRIKE: return st->flags & ST_STRIKE;
    case CMD_WRAP: return st->flags & ST_WRAP;
    case CMD_LEFT: return st->align == AL_LEFT;
    case CMD_CENTER: return st->align == AL_CENTER;
    case CMD_RIGHT: return st->align == AL_RIGHT;
    case CMD_MERGE: return any_merge(chosen());
    case CMD_F_CURRENCY: return B->decimal == ',';
    }
    return chart_is(cmd);
}
int menu_ready(void) { return !g_edit || edit_end(1); }

/* ── the buttons ── */
const int TOOLS[] = { CMD_NEW, CMD_OPEN, CMD_SAVE, 0, CMD_UNDO, CMD_REDO, 0, CMD_BOLD, CMD_ITALIC, CMD_UNDERLINE, CMD_COLOR, CMD_FILL, CMD_BORDERS, 0, CMD_LEFT, CMD_CENTER, CMD_RIGHT, CMD_WRAP, CMD_MERGE, 0,
                             CMD_FORMATS, CMD_F_PERCENT, CMD_MORE_DIGITS, CMD_LESS_DIGITS, 0, CMD_SUM, CMD_FUNCTIONS, CMD_CHART, CMD_SORT_UP, CMD_SORT_DOWN };
const int NTOOLS = N(TOOLS);
int tool_text(int cmd, char* t, size_t cap) { (void)cmd; (void)t; (void)cap; return 0; }
uint32_t ink_now(void) { return style()->color; }
#define LN(a, b, d, e) ln(x + (a), y + (b), x + (d), y + (e), c)
int icon_own(int cmd, int x, int y, uint32_t c) {
    const style_t* st = style();
    switch (cmd) {
    case CMD_FILL: gfx_round_frame(x + 1, y + 1, 14, 10, 2, st->fill == NO_COLOR ? C_FIELD : st->fill, c); box(x + 2, y + 13, x + 14, y + 16, st->fill == NO_COLOR ? C_EDGE : st->fill); break;
    case CMD_BORDERS: LN(2, 2, 14, 2); LN(2, 14, 14, 14); LN(2, 2, 2, 14); LN(14, 2, 14, 14); LN(8, 2, 8, 14); LN(2, 8, 14, 8); break;
    case CMD_WRAP: box(x + 1, y + 2, x + 15, y + 3, c); box(x + 1, y + 12, x + 6, y + 13, c); LN(1, 7, 12, 7); LN(12, 7, 14, 9); LN(14, 9, 12, 12); LN(12, 12, 9, 12); LN(9, 12, 11, 10); LN(9, 12, 11, 14); break;
    case CMD_MERGE: LN(1, 3, 15, 3); LN(1, 13, 15, 13); LN(1, 3, 1, 13); LN(15, 3, 15, 13); LN(3, 8, 7, 8); LN(7, 8, 5, 6); LN(7, 8, 5, 10); LN(13, 8, 9, 8); LN(9, 8, 11, 6); LN(9, 8, 11, 10); break;
    case CMD_FORMATS: letter(x, y, "123", 0, 0, 11, c); break;
    case CMD_F_PERCENT: letter(x, y, "%", 0, 0, 15, c); break;
    case CMD_MORE_DIGITS: letter(x, y - 3, ".00", 0, 0, 11, c); LN(3, 13, 13, 13); LN(13, 13, 10, 11); LN(13, 13, 10, 15); break;
    case CMD_LESS_DIGITS: letter(x, y - 3, ".0", 0, 0, 11, c); LN(3, 13, 13, 13); LN(3, 13, 6, 11); LN(3, 13, 6, 15); break;
    case CMD_SUM: LN(13, 2, 3, 2); LN(3, 2, 9, 8); LN(9, 8, 3, 14); LN(3, 14, 13, 14); break;
    case CMD_FUNCTIONS: letter(x, y, "fx", 0, 1, 14, c); break;
    case CMD_CHART: box(x + 1, y + 14, x + 15, y + 15, c); box(x + 2, y + 8, x + 5, y + 13, c); box(x + 7, y + 2, x + 10, y + 13, c); box(x + 12, y + 5, x + 15, y + 13, c); break;
    case CMD_SORT_UP: case CMD_SORT_DOWN: letter(x - 4, y - 4, cmd == CMD_SORT_UP ? "A" : "Z", 0, 0, 10, c); letter(x - 4, y + 4, cmd == CMD_SORT_UP ? "Z" : "A", 0, 0, 10, c); LN(12, 2, 12, 14); LN(12, 14, 9, 11); LN(12, 14, 15, 11); break;
    default: return 0;
    }
    return 1;
}
/* ── the bar with the cell's name, the tabs, what is chosen in numbers ── */
static void bar_draw(void) {
    int y = MENU_H + TOOL_H;
    box(0, y, W, y + BAR_H, C_BAR);
    if (g_focus == F_NAME) field_draw(&g_name, 4, y + 3, NAME_W, BAR_H - 6, 1);
    else {
        char t[40], n[16];
        area_t a = chosen();
        cell_name(view()->r, view()->c, n, sizeof(n));
        if (!one_chosen(a)) { if (SEL_ALL_ROWS(a) && SEL_ALL_COLS(a)) snprintf(t, sizeof(t), "%s", n); else snprintf(t, sizeof(t), "%dR x %dC", a.r1 - a.r0 + 1, a.c1 - a.c0 + 1); }
        else snprintf(t, sizeof(t), "%s", n);
        gfx_round_frame(4, y + 3, NAME_W, BAR_H - 6, 5, C_FIELD, C_EDGE);
        text_at(4 + (NAME_W - text_w(t, 0, 13)) / 2, y + (BAR_H - text_h(13)) / 2, 4, y, 4 + NAME_W, y + BAR_H, t, 0, 0, 13, C_INK);
    }
    text_at(NAME_W + 16, y + (BAR_H - text_h(14)) / 2, 0, y, W, y + BAR_H, "fx", 0, 1, 14, C_DIM);
    edit_draw_bar();
}
static int g_tab_x[SHEETS_MAX + 1], g_tab_end, g_plus_x;
static void numbers(char* t, size_t cap) {                           /* of what is chosen */
    static uint32_t now;
    static area_t was;
    static char kept[200];
    area_t a = chosen();
    if (one_chosen(a)) { *t = 0; return; }
    if (now != B->now || memcmp(&a, &was, sizeof(a))) {
        double sum = 0, lo = INFINITY, hi = -INFINITY;
        int n = 0, any = 0, looked = 0;
        now = B->now; was = a;
        for (int r = a.r0; r <= a.r1 && r < sheet()->rows; r++) for (int c = a.c0; c <= a.c1 && c < sheet()->cols; c++) {
            if (!there(r, c)) continue;
            if (++looked > 300000) { *kept = 0; r = a.r1; break; }
            any++;
            if (number_at(r, c)) { double v = sheet_at(sheet(), r, c)->num; n++; sum += v; if (v < lo) lo = v; if (v > hi) hi = v; }
        }
        char s[40], m[40];
        if (looked > 300000) snprintf(kept, sizeof(kept), " ");
        else if (n) { num_general(sum, B->decimal, s, sizeof(s)); num_general(sum / n, B->decimal, m, sizeof(m)); snprintf(kept, sizeof(kept), "%s: %s    %s: %s    %s: %d", _("Sum"), s, _("Average"), m, _("Count"), any); }
        else snprintf(kept, sizeof(kept), "%s: %d", _("Count"), any);
    }
    snprintf(t, cap, "%s", kept);
}
static void tabs_draw(void) {
    int y = H - TABS_H, x = 6;
    char t[260];
    box(0, y, W, H, C_BAR);
    box(0, y, W, y + 1, C_LINE);
    const char *right = t, *tool = tool_says();
    uint32_t ink = C_DIM;
    if (*g_say) { right = g_say; if (g_say_bad) ink = C_ERR; }
    else if (tool) right = tool;
    else numbers(t, sizeof(t));
    int rw = least(text_w(right, 0, 12), W * 2 / 3), end = W - rw - 24;
    if (g_tab_first > B->active) g_tab_first = B->active;
    for (int again = 1; again; ) {                                   /* (the active one is in view) */
        again = 0;
        x = 6;
        for (int i = g_tab_first; i <= B->active; i++) x += text_w(B->sheet[i]->name, i == B->active, 13) + 26;
        if (x > end - 26 && g_tab_first < B->active) g_tab_first++, again = 1;
    }
    x = 6;
    g_tab_end = g_tab_first;
    for (int i = g_tab_first; i < B->nsheets && x < end - 40; i++) {
        int here = i == B->active, w = text_w(B->sheet[i]->name, here, 13) + 24;
        if (here && g_focus == F_RENAME) { w = most(w, text_w(g_rename.t, 0, 13) + 24); field_draw(&g_rename, x, y + 3, w, TABS_H - 6, 1); }
        else {
            if (here) gfx_round_frame(x, y + 3, w, TABS_H - 6, 5, C_PAGE, C_SEL);
            else if (in(g_mx, g_my, x, y, w, TABS_H)) gfx_round_rect(x, y + 3, w, TABS_H - 6, 5, C_FIELD);
            text_at(x + 12, y + (TABS_H - text_h(13)) / 2, x, y, least(x + w, end), H, B->sheet[i]->name, here, 0, 13, here ? C_INK : C_DIM);
        }
        g_tab_x[i] = x;
        x += w + 2;
        g_tab_x[i + 1] = x;
        g_tab_end = i + 1;
    }
    g_plus_x = x;
    if (in(g_mx, g_my, x, y, 24, TABS_H)) gfx_round_rect(x, y + 3, 24, TABS_H - 6, 5, C_FIELD);
    box(x + 7, y + 13, x + 18, y + 15, C_DIM);
    box(x + 12, y + 8, x + 14, y + 20, C_DIM);
    text_at(W - rw - 12, y + (TABS_H - text_h(12)) / 2, g_plus_x + 26, y, W - 4, H, right, 0, 0, 12, ink);
}
static int find_click(int x, int y) {
    int h = find_hit(x, y);
    if (h == 3) { g_finding = 0; g_focus = F_GRID; } else if (h == 2) find_next(); else if (h) { g_focus = F_FIND; g_find.all = 1; }
    if (h) g_gen++;
    return h;
}

/* ── the colours, the keys ── */
static const char* const KEYS[][2] = {
    { "F2", "Change the cell" }, { "Enter / Tab", "Keep it, and go down / right" }, { "Esc", "Leave it as it was" }, { "Alt+Enter", "A new line in the cell" }, { "Ctrl+arrows", "To the end of what is there" },
    { "Shift+arrows", "Choose more cells" }, { "Ctrl+Home / End", "To the first / last cell" }, { "Ctrl+Page Up / Down", "The other sheets" }, { "F4", "In a formula: A1, $A$1, A$1, $A1" },
    { "Ctrl+D / Ctrl+R", "Fill down / right" }, { "Ctrl+;", "Today's date" }, { "Ctrl+F, F3", "Find, find next" }, { "Ctrl+G", "Go to a cell" }, { "Ctrl+K", "A chart of these cells" }, { "Ctrl+Z / Ctrl+Y", "Undo / redo" },
};

/* ── the window ── */
static void draw(void) {
    int tx, ty, tw;
    grid_draw();
    edit_draw_cell();
    if (g_focus == F_TITLE) { if (chart_title_box(&tx, &ty, &tw)) field_draw(&g_title, tx, ty, tw, 26, 1); else if (chart_on() < 0) g_focus = F_GRID; }
    find_box(GRID_R - 10, GRID_Y + HEAD_H + 8, g_focus == F_FIND);
    menus_draw();
    tools_draw();
    bar_draw();
    tabs_draw();
    if (!over_any() && g_focus == F_GRID) charts_tip();
    over_draw(KEYS, N(KEYS));
}
static void target(void) {
    __banana->win_size(g_win, &W, &H);
    PX = __banana->win_pixels(g_win);
    kport_target(PX, W, W, H);
    if (B) grid_layout();
    g_gen++;
}
void step(int dr, int dc) {                                          /* Enter, Tab: after Tab Tab, Enter goes under the first */
    int c = view()->c;
    if (dc > 0) { if (g_tabbed < 0) g_tabbed = c; grid_move(0, dc, 0, 0); return; }
    if (dr > 0 && g_tabbed >= 0) { const area_t* m = sheet_merge(sheet(), view()->r, c); int to = g_tabbed, r = least((m ? m->r1 : view()->r) + 1, ROWS_MAX - 1); g_tabbed = -1; grid_choose(r, to, r, to, 1); return; }
    grid_move(dr, dc, 0, 0);
}

static int ctrl_key(int k, int mods) {                               /* the same wherever the keys go: 1 */
    int shift = mods & BANANA_MOD_SHIFT;
    if (!(mods & BANANA_MOD_CTRL)) return 0;
    switch (k) {
    case 14: do_it(CMD_NEW); return 1;
    case 15: do_it(CMD_OPEN); return 1;
    case 19: do_it(shift ? CMD_SAVE_AS : CMD_SAVE); return 1;
    case 16: do_it(CMD_PRINT); return 1;
    case 23: do_it(CMD_CLOSE); return 1;
    case 6:  do_it(CMD_FIND); return 1;
    case 7:  do_it(CMD_GOTO); return 1;
    case 11: if (menu_ready()) { do_it(CMD_CHART); ctxmenu_select_first(); } return 1;
    }
    return 0;
}
static void key(int k) {
    int mods = mods_of(k), shift = mods & BANANA_MOD_SHIFT, ctrl = mods & BANANA_MOD_CTRL, code = kb(k, mods);
    if (k == 127) k = '\b';
    g_gen++;
    if (over_key(k, mods)) return;
    *g_say = 0;
    if (ctrl_key(k, mods)) return;
    if (k == BANANA_KEY_F1) { do_it(CMD_ABOUT_KEYS); return; }
    if (k == BANANA_KEY_F1 + 9) { menu_open(0); ctxmenu_select_first(); return; }                       /* F10 */
    if (k == BANANA_KEY_F1 + 2) { do_it(CMD_FIND_NEXT); return; }
    if (g_focus == F_NAME) {
        if (code == KB_ENTER) { g_focus = F_GRID; go_to(g_name.t); } else if (code == KB_ESC) g_focus = F_GRID; else field_key(&g_name, k);
        return;
    }
    if (g_focus == F_RENAME) { if (code == KB_ENTER || code == KB_ESC) rename_done(code == KB_ENTER); else field_key(&g_rename, k); return; }
    if (g_focus == F_FIND) { if (code == KB_ENTER) find_next(); else if (code == KB_ESC) { g_finding = 0; g_focus = F_GRID; } else if (code == KB_TAB) g_focus = F_GRID; else field_key(&g_find, k); return; }
    if (g_focus == F_TITLE) { if (code == KB_ENTER || code == KB_ESC) title_done(code == KB_ENTER); else field_key(&g_title, k); return; }
    if (g_edit) { edit_key(k, mods); return; }
    if (chart_key(k, mods, code)) return;
    if (k != '\t' && k != '\r' && k != '\n' && k < 32) g_tabbed = -1;
    switch (k) {
    case BANANA_KEY_UP: g_tabbed = -1; grid_move(-1, 0, shift, ctrl); return;
    case BANANA_KEY_DOWN: g_tabbed = -1; grid_move(1, 0, shift, ctrl); return;
    case BANANA_KEY_LEFT: g_tabbed = -1; grid_move(0, -1, shift, ctrl); return;
    case BANANA_KEY_RIGHT: g_tabbed = -1; grid_move(0, 1, shift, ctrl); return;
    case BANANA_KEY_PGUP: case BANANA_KEY_PGDN: if (ctrl) to_sheet(B->active + (k == BANANA_KEY_PGDN ? 1 : -1)); else grid_page(k == BANANA_KEY_PGDN ? 1 : -1, shift); return;
    case BANANA_KEY_HOME: case BANANA_KEY_END: {
        int end = k == BANANA_KEY_END, r = ctrl ? (end ? most(0, sheet()->rows - 1) : 0) : shift ? view()->r2 : view()->r, c = end ? most(0, sheet()->cols - 1) : 0;
        if (shift) { view()->r2 = r; view()->c2 = c; grid_show(r, c); } else grid_choose(r, c, r, c, 1);
        return;
    }
    case BANANA_KEY_DELETE: do_it(CMD_CLEAR); return;
    case BANANA_KEY_F1 + 1: edit_begin(2, NULL); return;             /* F2 */
    case '\r': case '\n': step(shift ? -1 : 1, 0); return;
    case '\t': if (ctrl) do_it(CMD_ITALIC); else step(0, shift ? -1 : 1); return;
    case '\b': edit_begin(1, ""); return;
    case 27: g_clip_on = 0; g_clip_cut = 0; return;
    }
    if (ctrl) {
        switch (k) {
        case 1: do_it(CMD_ALL); break;
        case 2: do_it(CMD_BOLD); break;
        case 3: do_it(CMD_COPY); break;
        case 4: do_it(CMD_FILL_DOWN); break;
        case 18: do_it(CMD_FILL_RIGHT); break;
        case 21: do_it(CMD_UNDERLINE); break;
        case 22: do_it(shift ? CMD_PASTE_VALUES : CMD_PASTE); break;
        case 24: do_it(CMD_CUT); break;
        case 25: do_it(CMD_REDO); break;
        case 26: do_it(shift ? CMD_REDO : CMD_UNDO); break;
        case ';': do_it(CMD_TODAY); break;
        case ' ': grid_choose(0, view()->c, ROWS_MAX - 1, view()->c, 0); break;
        }
        return;
    }
    chart_leave();
    if (k == ' ' && shift) { grid_choose(view()->r, 0, view()->r, COLS_MAX - 1, 0); return; }
    if (k >= 32 && k < 256) { edit_begin(1, ""); edit_key(k, mods); }
}

static void left_down(int x, int y) {
    static uint32_t last;
    static int lx, ly;
    uint32_t now = __banana->ticks_ms();
    int twice = now - last < 400 && abs(x - lx) < 5 && abs(y - ly) < 5, i, shift = __banana->key_mods() & BANANA_MOD_SHIFT;
    last = twice ? now - 1000 : now;
    lx = x; ly = y;
    g_gen++;
    if (over_click(x, y)) return;
    if (g_pop == P_COLOR || g_pop == P_PAPER) { uint32_t c; int what = g_pop == P_COLOR ? SF_COLOR : SF_FILL; if (colors_click(x, y, &c)) restyle(what, c == COLOR_NONE ? NO_COLOR : c, NULL); return; }
    *g_say = 0;
    g_tabbed = -1;
    if (g_focus == F_RENAME && y < H - TABS_H) rename_done(1);
    if (g_focus == F_TITLE) title_done(1);
    if ((i = menu_at(x, y)) >= 0) { menu_open(i); return; }
    if ((i = tool_at(x, y))) { if (!off(i)) { g_menu = -1; do_it(i); } return; }
    if (find_click(x, y)) return;
    if (in(x, y, 0, MENU_H + TOOL_H, NAME_W + 4, BAR_H)) {
        if (g_edit && !edit_end(1)) return;
        char n[16];
        cell_name(view()->r, view()->c, n, sizeof(n));
        field_set(&g_name, n);
        g_focus = F_NAME;
        return;
    }
    g_focus = g_focus == F_RENAME ? F_RENAME : F_GRID;
    if (edit_down(x, y, shift)) return;
    if (y >= H - TABS_H) {
        for (i = g_tab_first; i < g_tab_end; i++) {
            if (x < g_tab_x[i] || x >= g_tab_x[i + 1]) continue;
            if (g_focus == F_RENAME) { if (i == B->active) { g_rename.all = 0; return; } rename_done(1); }
            if (g_edit && !edit_points() && !edit_end(1)) return;
            if (twice && i == B->active) do_it(CMD_SHEET_RENAME); else to_sheet(i);
            return;
        }
        if (g_focus == F_RENAME) rename_done(1);
        if (x >= g_plus_x && x < g_plus_x + 24) do_it(CMD_SHEET_NEW);
        return;
    }
    if (x < GRID_R && y < GRID_B && !edit_points()) { if (x < grid_left() || y < GRID_Y + HEAD_H) chart_leave(); else if (charts_down(x, y, twice)) return; }
    grid_down(x, y, shift, twice);
}
static void right_down(int x, int y) {
    if (g_pop || fc_active()) return;
    ctxmenu_close();
    g_gen++;
    g_menu = -1;
    *g_say = 0;
    if (y >= H - TABS_H) {
        for (int i = g_tab_first; i < g_tab_end; i++) if (x >= g_tab_x[i] && x < g_tab_x[i + 1]) { if (g_edit && !edit_end(1)) return; to_sheet(i); open_at(x, y, M_TAB, N(M_TAB)); }
        return;
    }
    if (g_focus == F_TITLE) title_done(1);
    if (x < GRID_R && y < GRID_B) { if (x < grid_left() || y < GRID_Y + HEAD_H) chart_leave(); else if (charts_menu(x, y)) return; }
    if (!grid_menu(x, y)) return;
    area_t a = chosen();
    if (SEL_ALL_COLS(a) && !SEL_ALL_ROWS(a)) open_at(x, y, M_ROWS, N(M_ROWS));
    else if (SEL_ALL_ROWS(a) && !SEL_ALL_COLS(a)) open_at(x, y, M_COLS, N(M_COLS));
    else open_at(x, y, M_CELL, N(M_CELL));
}
static void moved(int x, int y) {
    if (fc_active()) { g_mx = x; g_my = y; if (fc_mouse(x, y, g_left)) g_gen++; return; }
    int low = g_my >= H - TABS_H;
    if (over_moved(x, y) || low || y >= H - TABS_H) g_gen++;
    if (!g_left) { charts_over(x, y); return; }
    if (charts_busy()) charts_drag(x, y); else if (grid_busy()) grid_drag(x, y); else edit_drag(x, y);
}

/* 1,5 or 1.5: as the language has it (Switzerland: a point), or as chosen before */
static void choose_decimal(void) {
    char p[300], t[8] = "";
    const char* h = getenv("HOME");
    snprintf(p, sizeof(p), "%s/.config/sheets", h ? h : "");
    FILE* f = fopen(p, "r");
    if (f) { if (!fgets(t, sizeof(t), f)) *t = 0; fclose(f); }
    if (*t == ',' || *t == '.') { B->decimal = *t; return; }
    /* (the Swiss write 1.5: their keyboard says who they are, the language does not) */
    const char* l = i18n_lang();
    char line[200];
    int swiss = 0;
    if ((f = fopen("/proc/sysinfo", "r"))) {
        while (fgets(line, sizeof(line), f)) if (!strncmp(line, "keyboard: ", 10)) swiss = strstr(line, "_CH") || strstr(line, "Swiss");
        fclose(f);
    }
    B->decimal = (!strcmp(l, "fr") || !strcmp(l, "de") || !strcmp(l, "it")) && !swiss ? ',' : '.';
}
static void keep_decimal(void) {
    char p[300];
    const char* h = getenv("HOME");
    if (!g_comma_set || !h) return;
    snprintf(p, sizeof(p), "%s/.config", h);
    mkdir(p, 0700);
    snprintf(p, sizeof(p), "%s/.config/sheets", h);
    FILE* f = fopen(p, "w");
    if (f) { fprintf(f, "%c\n", B->decimal); fclose(f); }
    g_comma_set = 0;
}

static int  on_paper(int bold, int px, const char* s, int n) { return text_n(s, n, bold ? FONT_SANS_BOLD : FONT_SANS, px); }
static void letters(int px, int* above, int* line) { *above = text_up(px); *line = text_h(px); }

static const char* translated(const char* s) { return _(s); }
int main(int argc, char** argv) {
    paper_width = on_paper;
    paper_tall = letters;
    pdf_font = system_font;
    chart_word = translated;
    kport_refresh();                                 /* (the theme, and the language: the title is in it) */
    g_win = __banana->win_open(_("Sheets"), 900, 580);
    if (g_win < 0) { fputs("sheets: Sheets needs the desktop - run `startx` first\n", stderr); return 1; }
    __banana->win_set_resizable(g_win, 460, 300);
    __banana->win_wheel(g_win);
    target();
    gfx_init();
    B = book_new();
    choose_decimal();
    num_language(i18n_lang());
    take(book_new());
    if (argc > 1) file_first(argv[1]);
    uint32_t shown = 0, refreshed = __banana->ticks_ms();
    while (!g_quit) {
        banana_event_t ev;
        int any = 0;
        while (!g_quit && __banana->win_event(g_win, &ev)) {
            any = 1;
            switch (ev.type) {
            case BANANA_EV_CLOSE: over_close(); break;
            case BANANA_EV_RESIZE: target(); break;
            case BANANA_EV_FOCUS: g_gen++; break;
            case BANANA_EV_MOUSE_DOWN:
                g_mx = ev.x; g_my = ev.y;
                if (ev.button == 1) { g_left = 1; left_down(ev.x, ev.y); } else if (ev.button == 2) right_down(ev.x, ev.y);
                break;
            case BANANA_EV_MOUSE_UP: if (ev.button == 1) { if (g_left) { moved(ev.x, ev.y); charts_up(); grid_up(); } g_left = 0; fc_mouse(ev.x, ev.y, 0); } break;
            case BANANA_EV_MOUSE_MOVE: moved(ev.x, ev.y); break;
            case BANANA_EV_WHEEL:
                if (fc_active()) { fc_wheel(ev.y); g_gen++; }
                else if (!g_pop && !ctxmenu_is_open()) { if (__banana->key_mods() & BANANA_MOD_SHIFT) grid_scroll(0, ev.y); else grid_scroll(ev.y * 3, 0); charts_over(g_mx, g_my); }
                break;
            case BANANA_EV_DROP:
                if (!g_pop && !fc_active()) { char p[1024]; if (__banana->win_dropped(g_win, 0, p, sizeof(p)) == 0) file_open(p); }
                break;
            case BANANA_EV_KEY: key(ev.key); break;
            }
        }
        if (g_quit) break;
        if (g_clip_on && B->now != g_clip_now) { g_clip_on = 0; g_gen++; }
        if (g_left && grid_busy() && (g_mx >= GRID_R || g_my >= GRID_B || g_my < GRID_Y + HEAD_H)) grid_drag(g_mx, g_my);
        uint32_t now = __banana->ticks_ms();
        if (now - refreshed >= 1000) {
            refreshed = now;
            if (kport_refresh()) { num_language(i18n_lang()); charts_stale(); g_gen++; }
            keep_decimal();
        }
        file_title(g_win, _("Sheets"));
        uint32_t sig = over_sig() ^ B->now;
        if (sig != shown) { draw(); __banana->win_update(g_win); shown = sig; }
        else if (!any) __banana->sleep_ms(20);
    }
    keep_decimal();
    __banana->win_close(g_win);
    return 0;
}
