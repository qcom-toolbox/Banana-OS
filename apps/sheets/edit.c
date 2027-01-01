/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Sheets: what is being typed into a cell - in the bar at the top and over
 * the cell itself. A formula's cells can be clicked (or reached with the
 * arrows), functions are suggested, and their arguments shown. */
#include <ctype.h>
#include "ui.h"

#define TEXT_MAX 8192
int g_edit;
static char g_t[TEXT_MAX];
static int  g_len, g_cur, g_mark;        /* mark: the other end of what is chosen in it */
static int  g_sheet, g_row, g_col;       /* the cell it is for */
static int  g_ref_at = -1, g_ref_n;      /* the reference being pointed at: its place in the text */
static int  g_pr, g_pc, g_pr2, g_pc2;
static int  g_scroll;                    /* the bar's: pixels */
static int  g_pick, g_shut;              /* the suggestion chosen; Esc shut the list, until something is typed */
static int  g_cx, g_cy, g_cw, g_ch;      /* where the field over the cell was drawn */
static int  g_lx, g_ly, g_lw, g_ln;      /* and the list */
static int  g_field;                     /* the one the mouse is held in: 1 the bar, 2 the cell */

#define PX_T 13
#define LIST_ROW 20
#define LIST_MAX 8

const char* edit_now(int* at) { if (at) *at = g_cur; return g_t; }

static int before(int i) { while (i > 0 && ((unsigned char)g_t[--i] & 0xC0) == 0x80) {} return i; }
static int after(int i) { if (i < g_len) i++; while (i < g_len && ((unsigned char)g_t[i] & 0xC0) == 0x80) i++; return i; }
static void cut(int a, int b) {
    if (a > b) { int t = a; a = b; b = t; }
    memmove(g_t + a, g_t + b, (size_t)(g_len - b) + 1);
    g_len -= b - a;
    g_cur = g_mark = a;
}
static void put(const char* s, int n) {
    if (g_cur != g_mark) cut(g_cur, g_mark);
    if (g_len + n >= TEXT_MAX) return;
    memmove(g_t + g_cur + n, g_t + g_cur, (size_t)(g_len - g_cur) + 1);
    memcpy(g_t + g_cur, s, (size_t)n);
    g_len += n;
    g_mark = g_cur += n;
}
void edit_text(const char* s) { g_ref_at = -1; g_shut = 0; g_pick = 0; put(s, (int)strlen(s)); g_gen++; }

void edit_begin(int how, const char* text) {
    const view_t* v = &V[B->active];
    g_sheet = B->active; g_row = v->r; g_col = v->c;
    char* own = text ? NULL : book_edit_text(B, g_sheet, g_row, g_col);
    snprintf(g_t, sizeof(g_t), "%s", text ? text : own ? own : "");
    free(own);
    g_len = (int)strlen(g_t);
    while (g_len && ((unsigned char)g_t[g_len - 1] & 0xC0) == 0x80 && g_len >= TEXT_MAX - 4) g_t[--g_len] = 0;
    g_cur = g_mark = g_len;
    g_ref_at = -1; g_scroll = 0; g_pick = g_shut = 0;
    g_edit = how;
    grid_show(g_row, g_col);
}
int edit_end(int keep) {
    if (!g_edit) return 1;
    if (keep) {
        char err[200];
        int at = 0;
        char* was = book_edit_text(B, g_sheet, g_row, g_col);
        int same = was && !strcmp(was, g_t);
        free(was);
        if (!same) {
            book_begin(B);
            int rc = book_type(B, g_sheet, g_row, g_col, g_t, err, sizeof(err), &at);
            book_end(B);
            if (rc) { say(err, 1); g_cur = g_mark = least(most(at, 0), g_len); g_edit = 2; g_gen++; return 0; }
        }
    }
    g_edit = 0;
    if (B->active != g_sheet) B->active = g_sheet;
    V[g_sheet].r = V[g_sheet].r2 = g_row;
    V[g_sheet].c = V[g_sheet].c2 = g_col;
    g_gen++;
    return 1;
}

/* ── a formula's cells ── */
int edit_points(void) {                                              /* after = ( , ; + - ... a cell is meant */
    if (!g_edit || *g_t != '=') return 0;
    if (g_ref_at >= 0) return 1;
    int i = g_cur;
    while (i > 0 && g_t[i - 1] == ' ') i--;
    return i > 0 && strchr("=(,;+-*/^&<>:", g_t[i - 1]) && g_cur == g_mark;
}
void edit_point(int r, int c, int r2, int c2) {
    char a[16], b[16], t[96] = "";
    int r0 = least(r, r2), c0 = least(c, c2), r1 = most(r, r2), c1 = most(c, c2);
    cell_name(r0, c0, a, sizeof(a));
    cell_name(r1, c1, b, sizeof(b));
    if (B->active != g_sheet) {                                      /* another sheet's: 'its name'!A1 */
        const char* n = B->sheet[B->active]->name;
        size_t o = 0;
        t[o++] = '\'';
        for (; *n && o < sizeof(t) - 30; n++) { if (*n == '\'') t[o++] = '\''; t[o++] = *n; }
        snprintf(t + o, sizeof(t) - o, "'!");
    }
    size_t o = strlen(t);
    if (r0 == r1 && c0 == c1) snprintf(t + o, sizeof(t) - o, "%s", a); else snprintf(t + o, sizeof(t) - o, "%s:%s", a, b);
    if (g_ref_at >= 0) cut(g_ref_at, g_ref_at + g_ref_n);
    g_ref_at = g_cur;
    g_ref_n = (int)strlen(t);
    put(t, g_ref_n);
    g_pr = r; g_pc = c; g_pr2 = r2; g_pc2 = c2;
    g_gen++;
}
static const uint32_t REF_COLORS[] = { 0x4C8DF6, 0xE0554F, 0x3DA35D, 0xB565D9, 0xE08A2E, 0x23A6B5 };
/* the references of the text: a colour each, the same for the same cells */
static int refs(area_t* out, uint32_t* color, int* from, int* upto, int max, int* here) {
    int n = 0, kinds = 0;
    if (*g_t != '=') return 0;
    for (int i = 1; i < g_len && n < max; ) {
        char ch = g_t[i];
        int start = i, s = g_sheet;
        if (ch == '"') { for (i++; i < g_len && g_t[i] != '"'; i++) {} i++; continue; }
        if (ch == '\'' || isalpha((unsigned char)ch) || ch == '$' || ch == '_') {
            /* (a sheet's name, in quotes or not, before a !) */
            int k = i, quoted = ch == '\'';
            char name[80];
            size_t m = 0;
            if (quoted) { for (k++; k < g_len && (g_t[k] != '\'' || g_t[k + 1] == '\''); k++) { if (g_t[k] == '\'') k++; if (m < sizeof(name) - 1) name[m++] = g_t[k]; } k++; }
            else while (k < g_len && (isalnum((unsigned char)g_t[k]) || g_t[k] == '_' || g_t[k] == '.' || (unsigned char)g_t[k] >= 0x80)) { if (m < sizeof(name) - 1) name[m++] = g_t[k]; k++; }
            if (g_t[k] == '!') { s = book_find_sheet(B, name, m); i = k + 1; }
            else if (quoted) { i = k; continue; }
            area_t a = { s, 0, 0, 0, 0 };
            int got = cell_parse(g_t + i, &a.r0, &a.c0);
            if (got && !isalnum((unsigned char)g_t[i + got]) && g_t[i + got] != '_' && g_t[i + got] != '(') {
                i += got;
                a.r1 = a.r0; a.c1 = a.c0;
                int more = g_t[i] == ':' ? cell_parse(g_t + i + 1, &a.r1, &a.c1) : 0;
                if (more) i += 1 + more;
                if (a.r1 < a.r0) { int t = a.r0; a.r0 = a.r1; a.r1 = t; }
                if (a.c1 < a.c0) { int t = a.c0; a.c0 = a.c1; a.c1 = t; }
                if (s >= 0) {
                    int same = -1;
                    for (int j = 0; j < n; j++) if (!memcmp(&out[j], &a, sizeof(a))) same = j;
                    out[n] = a;
                    color[n] = same >= 0 ? color[same] : REF_COLORS[kinds++ % 6];
                    if (from) { from[n] = start; upto[n] = i; }
                    n++;
                }
                continue;
            }
            while (i < g_len && (isalnum((unsigned char)g_t[i]) || g_t[i] == '_' || g_t[i] == '.' || g_t[i] == '$')) i++;
            if (i == start) i++;
            continue;
        }
        if (isdigit((unsigned char)ch)) { while (i < g_len && (isalnum((unsigned char)g_t[i]) || g_t[i] == '.')) i++; continue; }
        i++;
    }
    (void)here;
    return n;
}
int edit_refs(area_t* out, uint32_t* color, int max) {
    int n = refs(out, color, NULL, NULL, max, NULL), k = 0;
    for (int i = 0; i < n; i++) if (out[i].sheet == B->active) { out[k] = out[i]; color[k++] = color[i]; }
    return k;
}

/* ── functions: those that begin as what is typed does ── */
static int word(char* w, size_t cap) {                               /* the letters before the cursor: where they begin, -1 none */
    if (!g_edit || *g_t != '=' || g_cur != g_mark || g_ref_at >= 0) return -1;
    int i = g_cur;
    while (i > 1 && (isalnum((unsigned char)g_t[i - 1]) || g_t[i - 1] == '.')) i--;
    if (i == g_cur || !isalpha((unsigned char)g_t[i]) || (i > 1 && strchr("$!:'", g_t[i - 1])) || isalnum((unsigned char)g_t[g_cur]) || g_t[g_cur] == '(') return -1;
    int n = 0;
    for (int k = 1; k < i; k++) n += g_t[k] == '"';
    if (n % 2) return -1;                                            /* (in a text) */
    snprintf(w, cap, "%.*s", g_cur - i, g_t + i);
    return i;
}
static int suggested(const char** out, int max) {
    char w[40];
    if (g_shut || word(w, sizeof(w)) < 0) return 0;
    int n, k = 0;
    const char* const* names = formula_names(&n);
    size_t l = strlen(w);
    for (int i = 0; i < n && k < max; i++) if (!strncasecmp(names[i], w, l)) out[k++] = names[i];
    return k;
}
static int take_suggestion(void) {
    const char* s[LIST_MAX];
    int n = suggested(s, LIST_MAX);
    char w[40];
    if (!n) return 0;
    int at = word(w, sizeof(w));
    if (g_pick >= n) g_pick = 0;
    char t[48];
    snprintf(t, sizeof(t), "%s(", s[g_pick]);
    cut(at, g_cur);
    put(t, (int)strlen(t));
    g_pick = 0;
    g_gen++;
    return 1;
}
static const char* inside(int* arg) {                                /* the function whose arguments the cursor is in, and which one */
    static char w[40];
    if (*g_t != '=') return NULL;
    int at[64], commas[64], d = 0, text = 0;
    for (int i = 1; i < g_cur; i++) {
        if (g_t[i] == '"') text = !text;
        if (text) continue;
        if (g_t[i] == '(' && d < 64) { at[d] = i; commas[d++] = 0; }
        else if (g_t[i] == ')' && d) d--;
        else if (d && (g_t[i] == ';' || (g_t[i] == ',' && B->decimal != ','))) commas[d - 1]++;
    }
    while (d--) {
        int e = at[d], b = e;
        while (b > 1 && (isalnum((unsigned char)g_t[b - 1]) || g_t[b - 1] == '.')) b--;
        if (b == e) continue;
        snprintf(w, sizeof(w), "%.*s", e - b, g_t + b);
        *arg = commas[d];
        return formula_help(w);
    }
    return NULL;
}

/* ── keys ── */
static void move(int to, int extend) { g_cur = to; if (!extend) g_mark = to; g_ref_at = -1; }
static void go(int dr, int dc) { if (edit_end(1)) step(dr, dc); }

void edit_key(int k, int mods) {
    int shift = mods & BANANA_MOD_SHIFT, ctrl = mods & BANANA_MOD_CTRL, a = least(g_cur, g_mark), b = most(g_cur, g_mark);
    const char* s[LIST_MAX];
    int list = suggested(s, LIST_MAX);
    g_gen++;
    if (list && (k == BANANA_KEY_DOWN || k == BANANA_KEY_UP)) { g_pick = (g_pick + (k == BANANA_KEY_DOWN ? 1 : list - 1)) % list; return; }
    if (k == '\t' && !ctrl && list && take_suggestion()) return;
    int dr = k == BANANA_KEY_DOWN ? 1 : k == BANANA_KEY_UP ? -1 : 0, dc = k == BANANA_KEY_RIGHT ? 1 : k == BANANA_KEY_LEFT ? -1 : 0;
    if ((dr || dc) && g_edit == 1) {                                 /* typed over the cell: the arrows point, or end it */
        if (edit_points()) {
            const view_t* v = &V[B->active];
            int r = g_ref_at >= 0 ? g_pr2 : v->r, c = g_ref_at >= 0 ? g_pc2 : v->c;
            r = least(most(r + dr, 0), ROWS_MAX - 1); c = least(most(c + dc, 0), COLS_MAX - 1);
            if (shift && g_ref_at >= 0) edit_point(g_pr, g_pc, r, c); else edit_point(r, c, r, c);
            grid_show(r, c);
            return;
        }
        if (edit_end(1)) grid_move(dr, dc, 0, 0);
        return;
    }
    switch (k) {
    case 27:
        if (list) { g_shut = 1; return; }
        edit_end(0);
        return;
    case '\r': case '\n':
        if (mods & BANANA_MOD_ALT) { put("\n", 1); return; }
        go(shift ? -1 : 1, 0);
        return;
    case '\t':
        if (ctrl) return;
        go(0, shift ? -1 : 1);
        return;
    case '\b': case 127:
        g_shut = 0; g_pick = 0; g_ref_at = -1;
        if (a != b) cut(a, b);
        else if (g_cur) { int p = before(g_cur); if (ctrl) while (p && g_t[p - 1] != ' ' && g_t[p - 1] != '(') p--; cut(p, g_cur); }
        return;
    case BANANA_KEY_DELETE: g_ref_at = -1; if (a != b) cut(a, b); else if (g_cur < g_len) cut(g_cur, after(g_cur)); return;
    case BANANA_KEY_LEFT:  move(!shift && a != b ? a : before(g_cur), shift); return;
    case BANANA_KEY_RIGHT: move(!shift && a != b ? b : after(g_cur), shift); return;
    case BANANA_KEY_HOME: case BANANA_KEY_UP: move(0, shift); return;
    case BANANA_KEY_END: case BANANA_KEY_DOWN: move(g_len, shift); return;
    case BANANA_KEY_F1 + 1: g_edit = g_edit == 1 ? 2 : 1; return;    /* F2 */
    case BANANA_KEY_F1 + 3: {                                        /* F4: A1 -> $A$1 -> A$1 -> $A1 */
        area_t out[32];
        uint32_t color[32];
        int from[32], upto[32], n = refs(out, color, from, upto, 32, NULL);
        for (int i = 0; i < n; i++) {
            if (g_cur < from[i] || g_cur > upto[i]) continue;
            char t[200], u[16];
            int o = 0, p = from[i];
            for (int e = upto[i] - 1; e > from[i]; e--) if (g_t[e] == '!') { p = e + 1; break; }
            int how = -1;
            while (p < upto[i]) {
                if (g_t[p] == ':') { t[o++] = ':'; p++; }
                int r, c, got = cell_parse(g_t + p, &r, &c), dc_ = g_t[p] == '$', dr_ = 0;
                if (!got) break;
                for (int q = p + 1; q < p + got; q++) dr_ |= g_t[q] == '$';
                if (how < 0) how = dc_ && dr_ ? 1 : dr_ ? 2 : dc_ ? 0 : 3;        /* the next: 3 $A$1, 1 A$1, 2 $A1, 0 A1 */
                col_name(c, u);
                o += snprintf(t + o, sizeof(t) - (size_t)o, "%s%s%s%d", how == 3 || how == 2 ? "$" : "", u, how == 3 || how == 1 ? "$" : "", r + 1);
                p += got;
            }
            int first = from[i];
            for (int e = upto[i] - 1; e > from[i]; e--) if (g_t[e] == '!') { first = e + 1; break; }
            cut(first, upto[i]);
            put(t, o);
            g_ref_at = -1;
            return;
        }
        return;
    }
    }
    if (ctrl || k < 32) switch (k) {
    case 1: g_mark = 0; g_cur = g_len; return;
    case 3: case 24: if (a != b) { __banana->clipboard_set(g_t + a, (unsigned long)(b - a)); if (k == 24) cut(a, b); } return;
    case 22: {
        unsigned long n = 0;
        const char* c = __banana->clipboard_get(&n);
        if (c && n) { while (n && (c[n - 1] == '\n' || c[n - 1] == '\r')) n--; g_ref_at = -1; put(c, (int)(n > 4000 ? 4000 : n)); }
        return;
    }
    }
    if (k < 32 || k > 255) return;
    char ch = (char)k;
    g_shut = 0; g_pick = 0; g_ref_at = -1;
    put(&ch, 1);
}

/* ── drawing: a line of the text, its references in their colours ── */
static int width(int from, int upto) {
    char t[TEXT_MAX];
    if (upto <= from) return 0;
    memcpy(t, g_t + from, (size_t)(upto - from));
    t[upto - from] = 0;
    for (char* p = t; *p; p++) if (*p == '\n') *p = ' ';
    return text_w(t, 0, PX_T);
}
static void line(int x, int y, int x0, int y0, int x1, int y1, uint32_t ink, uint32_t paper, int caret) {
    area_t out[32];
    uint32_t color[32];
    int from[32], upto[32], n = refs(out, color, from, upto, 32, NULL), i = 0, h = text_h(PX_T);
    int a = least(g_cur, g_mark), b = most(g_cur, g_mark);
    if (a != b) box(most(x + width(0, a), x0), most(y, y0), least(x + width(0, b), x1), least(y + h, y1), gfx_mix(paper, C_SEL, 130));
    /* (pieces are placed by the width of all before them: kerning and rounding stay the same as when it is measured) */
    char t[TEXT_MAX];
    for (int k = 0; i < g_len; ) {
        int e = k < n ? (i < from[k] ? from[k] : upto[k]) : g_len;
        uint32_t c = k < n && i >= from[k] ? color[k] : ink;
        if (k < n && i >= from[k]) k++;
        if (e <= i) continue;
        memcpy(t, g_t + i, (size_t)(e - i));
        t[e - i] = 0;
        for (char* p = t; *p; p++) if (*p == '\n') *p = ' ';
        text_at(x + width(0, i), y, x0, y0, x1, y1, t, 0, 0, PX_T, c);
        i = e;
    }
    if (caret) { int cx = x + width(0, g_cur); box(most(cx, x0), most(y, y0), least(cx + 1, x1), least(y + h, y1), ink); }
}
static int at_x(int x) {                                             /* the letter at x pixels of the text */
    int lo = 0;
    while (lo < g_len) { int nx = after(lo); if ((width(0, lo) + width(0, nx)) / 2 > x) break; lo = nx; }
    return lo;
}

#define BAR_X (NAME_W + 48)
void edit_draw_bar(void) {                                           /* (when nothing is typed: what the cell has) */
    int y = MENU_H + TOOL_H + 3, h = BAR_H - 6, x0 = BAR_X, x1 = W - 8, ty = y + (h - text_h(PX_T)) / 2;
    gfx_round_frame(x0 - 6, y, x1 - x0 + 10, h, 5, C_FIELD, g_edit ? C_SEL : C_EDGE);
    if (!g_edit) {
        const view_t* v = &V[B->active];
        char* t = book_edit_text(B, B->active, v->r, v->c);
        if (t) { for (char* p = t; *p; p++) if (*p == '\n') *p = ' '; if (strlen(t) > 900) { size_t e = 900; while (e && ((unsigned char)t[e] & 0xC0) == 0x80) e--; t[e] = 0; } text_at(x0, ty, x0, y, x1, y + h, t, 0, 0, PX_T, C_INK); }
        free(t);
        return;
    }
    int cx = width(0, g_cur), room = x1 - x0 - 4;
    if (cx - g_scroll > room) g_scroll = cx - room;
    if (cx < g_scroll) g_scroll = cx;
    line(x0 - g_scroll, ty, x0, y, x1, y + h, C_INK, C_FIELD, 1);
}
void edit_draw_cell(void) {
    if (!g_edit) return;
    int x, y, w, h;
    g_cw = g_ln = 0;
    if (B->active == g_sheet && grid_rect(g_row, g_col, &x, &y, &w, &h)) {
        int want = width(0, g_len) + 12, right = GRID_R;
        if (want > w) w = want;
        int shift = 0;
        if (x + w > right) { w = right - x; int cx = width(0, g_cur); if (cx > w - 12) shift = cx - (w - 12); }
        if (h < text_h(PX_T) + 4) h = text_h(PX_T) + 4;
        g_cx = x; g_cy = y; g_cw = w; g_ch = h;
        box(x - 1, y - 1, x + w + 1, y + h + 1, C_SEL);
        box(x + 1, y + 1, x + w - 1, y + h - 1, C_PAGE);
        line(x + 4 - shift, y + h - text_h(PX_T) - 2, x + 2, y + 1, x + w - 2, least(y + h - 1, GRID_B), C_INK, C_PAGE, 1);
        y += h + 3;
    } else { x = BAR_X; y = GRID_Y + 4; }
    /* what may be meant */
    const char* s[LIST_MAX];
    int n = suggested(s, LIST_MAX), arg = 0;
    if (n) {
        int lw = 200;
        for (int i = 0; i < n; i++) { const char* hp = formula_help(s[i]); lw = most(lw, text_w(hp ? hp : s[i], 0, 12) + 24); }
        lw = least(lw, W - 16);
        int lh = n * LIST_ROW + 8;
        if (x + lw > W - 8) x = W - 8 - lw;
        if (y + lh > H - TABS_H) y = most(GRID_Y, y - lh - g_ch - 6);
        if (g_pick >= n) g_pick = 0;
        gfx_soft_shadow(x, y, lw, lh, 6, 10, 3, 110);
        gfx_round_frame(x, y, lw, lh, 6, C_FIELD, C_EDGE);
        for (int i = 0; i < n; i++) {
            int ry = y + 4 + i * LIST_ROW;
            if (i == g_pick) gfx_round_rect(x + 3, ry, lw - 6, LIST_ROW, 4, C_SEL);
            const char* hp = formula_help(s[i]);
            text_at(x + 12, ry + (LIST_ROW - text_h(12)) / 2, x + 4, ry, x + lw - 6, ry + LIST_ROW, hp ? hp : s[i], 0, 0, 12, i == g_pick ? 0xFFFFFF : C_INK);
        }
        g_lx = x; g_ly = y + 4; g_lw = lw; g_ln = n;
        return;
    }
    const char* hp = inside(&arg);
    if (!hp) return;
    /* its arguments, the one being typed in bold */
    char t[300];
    int o = 0, k = -1, tw = text_w(hp, 1, 12) + 24, hh = text_h(12) + 8;
    if (x + tw > W - 8) x = most(4, W - 8 - tw);
    if (y + hh > H - TABS_H) y = most(GRID_Y, y - hh - g_ch - 6);
    gfx_soft_shadow(x, y, tw, hh, 5, 8, 2, 100);
    gfx_round_frame(x, y, tw, hh, 5, C_FIELD, C_EDGE);
    int cx = x + 10, last = 0;
    for (const char* p = hp; *p; p++) if (*p == ',') last++;
    int repeats = strstr(hp, "...") != NULL;
    if (repeats && arg > last - 1) arg = last - 1 > 0 ? last - 1 : 0;
    for (const char* p = hp; ; p++) {
        if (!*p || *p == ',' || *p == ')' || (*p == '(' && k < 0)) {
            t[o] = 0;
            int bold = k == arg;
            text_at(cx, y + 4, x, y, x + tw, y + hh, t, bold, 0, 12, bold ? C_INK : C_DIM);
            cx += text_w(t, bold, 12);
            if (!*p) break;
            char sep[3] = { *p, 0, 0 };
            if (*p == ',') sep[0] = B->decimal == ',' ? ';' : ',';
            text_at(cx, y + 4, x, y, x + tw, y + hh, sep, 0, 0, 12, C_DIM);
            cx += text_w(sep, 0, 12);
            o = 0;
            k++;
        } else if (o < (int)sizeof(t) - 1) t[o++] = *p;
    }
}

/* ── the mouse ── */
int edit_down(int x, int y, int shift) {
    int by = MENU_H + TOOL_H;
    g_field = 0;
    if (x >= BAR_X - 6 && y >= by && y < by + BAR_H) {
        if (!g_edit) { edit_begin(2, NULL); }
        g_edit = 2;
        g_field = 1;
        move(at_x(x - BAR_X + g_scroll), shift);
        g_gen++;
        return 1;
    }
    if (!g_edit) return 0;
    if (g_ln && x >= g_lx && x < g_lx + g_lw && y >= g_ly && y < g_ly + g_ln * LIST_ROW) { g_pick = (y - g_ly) / LIST_ROW; take_suggestion(); return 1; }
    if (g_cw && x >= g_cx && x < g_cx + g_cw && y >= g_cy && y < g_cy + g_ch) {
        g_edit = 2;
        g_field = 2;
        move(at_x(x - g_cx - 4), shift);
        g_gen++;
        return 1;
    }
    return 0;
}
void edit_drag(int x, int y) {
    (void)y;
    if (!g_edit || !g_field) return;
    int to = at_x(g_field == 1 ? x - BAR_X + g_scroll : x - g_cx - 4);
    if (to != g_cur) { g_cur = to; g_gen++; }
}
