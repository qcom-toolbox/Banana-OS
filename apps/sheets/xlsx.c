/* SPDX-License-Identifier: GPL-3.0-or-later */
/* .xlsx (ECMA-376, Office Open XML): a ZIP of XML files. What is kept: cells,
 * formulas, how they look, widths, sheets, the rows and columns that stay in
 * view, charts (xchart.c). What a file has besides is named in the book's `lost`, for the person
 * to know before saving over it. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "files.h"
#include "formula.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ── what is read ── */

typedef struct { node_t* f; int row, col; } shared_t;
typedef struct { uint32_t color; int flags, size; } font_t;
typedef struct {
    zip_t z;
    book_t* b;
    char** str; int nstr, str_cap;
    int* xf; int nxf;                                                /* cellXfs: the book's styles */
    uint32_t theme[12]; int nindexed;
    shared_t* sh; int nsh;
    int date1904, unread;
    char drawing[SHEETS_MAX][64];                                    /* each sheet's: its name in the sheet's .rels */
    char lost[200];
} rd_t;

static void lose(rd_t* r, const char* what) {
    size_t l = strlen(what);
    for (const char* p = r->lost; (p = strstr(p, what)); p++) if ((p == r->lost || p[-1] == ' ') && (!p[l] || p[l] == ',')) return;
    size_t n = strlen(r->lost);
    snprintf(r->lost + n, sizeof(r->lost) - n, "%s%s", n ? ", " : "", what);
}

static void lose_it(void* r, const char* what) { lose((rd_t*)r, what); }

static uint32_t tinted(uint32_t c, double t) {                       /* lighter (t > 0) or darker, as a theme's colour is asked for */
    if (t < -1) t = -1;
    if (t > 1) t = 1;
    uint32_t o = 0;
    for (int i = 16; i >= 0; i -= 8) {
        double v = (double)(c >> i & 255);
        v = t < 0 ? v * (1 + t) : v + (255 - v) * t;
        o |= (uint32_t)(v + 0.5) << i;
    }
    return o;
}
static uint32_t color_of(rd_t* r, const xml_t* x, uint32_t none) {
    static const uint32_t OLD[64] = {
        0x000000, 0xFFFFFF, 0xFF0000, 0x00FF00, 0x0000FF, 0xFFFF00, 0xFF00FF, 0x00FFFF, 0x000000, 0xFFFFFF, 0xFF0000, 0x00FF00, 0x0000FF, 0xFFFF00, 0xFF00FF, 0x00FFFF,
        0x800000, 0x008000, 0x000080, 0x808000, 0x800080, 0x008080, 0xC0C0C0, 0x808080, 0x9999FF, 0x993366, 0xFFFFCC, 0xCCFFFF, 0x660066, 0xFF8080, 0x0066CC, 0xCCCCFF,
        0x000080, 0xFF00FF, 0xFFFF00, 0x00FFFF, 0x800080, 0x800000, 0x008080, 0x0000FF, 0x00CCFF, 0xCCFFFF, 0xCCFFCC, 0xFFFF99, 0x99CCFF, 0xFF99CC, 0xCC99FF, 0xFFCC99,
        0x3366FF, 0x33CCCC, 0x99CC00, 0xFFCC00, 0xFF9900, 0xFF6600, 0x666699, 0x969696, 0x003366, 0x339966, 0x003300, 0x333300, 0x993300, 0x993366, 0x333399, 0x333333 };
    char t[24];
    double tint = xml_attr_num(x, "tint", 0);
    if (xml_attr(x, "rgb", t, sizeof(t))) { size_t n = strlen(t); return tinted((uint32_t)strtoul(n > 6 ? t + n - 6 : t, NULL, 16), tint); }
    int i = xml_attr_int(x, "theme", -1);
    if (i >= 0 && i < 12) return tinted(r->theme[i], tint);
    i = xml_attr_int(x, "indexed", -1);
    return i >= 0 && i < 64 ? tinted(OLD[i], tint) : none;
}

static void read_theme(rd_t* r) {
    static const uint32_t OFFICE[12] = { 0xFFFFFF, 0x000000, 0xE7E6E6, 0x44546A, 0x4472C4, 0xED7D31, 0xA5A5A5, 0xFFC000, 0x5B9BD5, 0x70AD47, 0x0563C1, 0x954F72 };
    static const char* const NAMES[12] = { "lt1", "dk1", "lt2", "dk2", "accent1", "accent2", "accent3", "accent4", "accent5", "accent6", "hlink", "folHlink" };
    memcpy(r->theme, OFFICE, sizeof(OFFICE));
    size_t n;
    char* s = zip_take(&r->z, "xl/theme/theme1.xml", &n);
    if (!s) return;
    xml_t x = xml(s, n);
    int at = -1, k;
    char t[24];
    while ((k = xml_next(&x)) != X_END) {
        if (k == X_CLOSE && xml_is(&x, "clrScheme")) break;
        if (k != X_OPEN) continue;
        for (int i = 0; i < 12; i++) if (xml_is(&x, NAMES[i])) at = i;
        if (at < 0) continue;
        if ((xml_is(&x, "srgbClr") && xml_attr(&x, "val", t, sizeof(t))) || (xml_is(&x, "sysClr") && xml_attr(&x, "lastClr", t, sizeof(t)))) { r->theme[at] = (uint32_t)strtoul(t, NULL, 16) & 0xFFFFFF; at = -1; }
    }
    free(s);
}

static const char* builtin_format(int id) {
    static const struct { int id; const char* f; } K[] = {
        { 1, "0" }, { 2, "0.00" }, { 3, "#,##0" }, { 4, "#,##0.00" }, { 9, "0%" }, { 10, "0.00%" }, { 11, "0.00E+00" }, { 12, "# ?/?" }, { 13, "# ?" "?/?" "?" },
        { 14, "yyyy-mm-dd" }, { 15, "d-mmm-yy" }, { 16, "d-mmm" }, { 17, "mmm-yy" }, { 18, "h:mm AM/PM" }, { 19, "h:mm:ss AM/PM" }, { 20, "h:mm" }, { 21, "h:mm:ss" },
        { 22, "yyyy-mm-dd h:mm" }, { 37, "#,##0;(#,##0)" }, { 38, "#,##0;[Red](#,##0)" }, { 39, "#,##0.00;(#,##0.00)" }, { 40, "#,##0.00;[Red](#,##0.00)" },
        { 45, "mm:ss" }, { 46, "[h]:mm:ss" }, { 47, "mm:ss.0" }, { 48, "##0.0E+0" }, { 49, "@" } };
    for (size_t i = 0; i < sizeof(K) / sizeof(*K); i++) if (K[i].id == id) return K[i].f;
    return "";
}

#define MORE(list, n, cap) do { if ((n) == (cap)) { (cap) = (cap) ? (cap) * 2 : 16; void* p_ = realloc(list, (size_t)(cap) * sizeof(*(list))); if (!p_) abort(); (list) = p_; } } while (0)

static void read_styles(rd_t* r) {
    size_t n;
    char* s = zip_take(&r->z, "xl/styles.xml", &n);
    if (!s) return;
    struct { int id; char f[48]; }* fmt = NULL;
    font_t* font = NULL;
    uint32_t* fill = NULL;
    uint8_t* border = NULL;
    int nfmt = 0, cfmt = 0, nfont = 0, cfont = 0, nfill = 0, cfill = 0, nborder = 0, cborder = 0, cxf = 0, in = 0, solid = 0, k;
    char t[256];
    style_t st = { 0 };
    enum { NONE, FONTS, FILLS, BORDERS, XFS };
    xml_t x = xml(s, n);
    while ((k = xml_next(&x)) != X_END) {
        if (k == X_CLOSE) {
            if (xml_is(&x, "fonts") || xml_is(&x, "fills") || xml_is(&x, "borders") || xml_is(&x, "cellXfs")) in = NONE;
            else if (in == XFS && xml_is(&x, "xf")) { MORE(r->xf, r->nxf, cxf); r->xf[r->nxf++] = book_style(r->b, &st); }
            continue;
        }
        if (k != X_OPEN) continue;
        if (xml_is(&x, "numFmt") && in == NONE) {
            MORE(fmt, nfmt, cfmt);
            fmt[nfmt].id = xml_attr_int(&x, "numFmtId", -1);
            xml_attr(&x, "formatCode", t, sizeof(t));
            snprintf(fmt[nfmt].f, sizeof(fmt[nfmt].f), "%s", strlen(t) < sizeof(fmt[nfmt].f) ? t : "");
            nfmt++;
        } else if (xml_is(&x, "fonts")) in = FONTS;
        else if (xml_is(&x, "fills")) in = FILLS;
        else if (xml_is(&x, "borders")) in = BORDERS;
        else if (xml_is(&x, "cellXfs")) in = XFS;
        else if (xml_is(&x, "dxfs")) in = NONE;
        else if (in == FONTS) {
            if (xml_is(&x, "font")) { MORE(font, nfont, cfont); font[nfont++] = (font_t){ NO_COLOR, 0, 0 }; }
            if (!nfont) continue;
            font_t* f = &font[nfont - 1];
            if (xml_is(&x, "b") && xml_attr_yes(&x, "val", 1)) f->flags |= ST_BOLD;
            if (xml_is(&x, "i") && xml_attr_yes(&x, "val", 1)) f->flags |= ST_ITALIC;
            if (xml_is(&x, "strike") && xml_attr_yes(&x, "val", 1)) f->flags |= ST_STRIKE;
            if (xml_is(&x, "u") && !(xml_attr(&x, "val", t, sizeof(t)) && !strcmp(t, "none"))) f->flags |= ST_UNDERLINE;
            if (xml_is(&x, "sz")) f->size = xml_attr_round(&x, "val", 1);
            if (xml_is(&x, "color")) { char u[8]; if (!(xml_attr(&x, "theme", u, sizeof(u)) && !strcmp(u, "1") && !xml_attr(&x, "tint", u, sizeof(u)))) f->color = color_of(r, &x, NO_COLOR); }
        } else if (in == FILLS) {
            if (xml_is(&x, "fill")) { MORE(fill, nfill, cfill); fill[nfill++] = NO_COLOR; }
            if (xml_is(&x, "patternFill")) solid = xml_attr(&x, "patternType", t, sizeof(t)) && strcmp(t, "none") != 0;
            if (xml_is(&x, "fgColor") && solid && nfill) fill[nfill - 1] = color_of(r, &x, NO_COLOR);
        } else if (in == BORDERS) {
            if (xml_is(&x, "border")) { MORE(border, nborder, cborder); border[nborder++] = 0; }
            static const char* const SIDE[4] = { "left", "right", "top", "bottom" };
            for (int i = 0; i < 4 && nborder; i++) if (xml_is(&x, SIDE[i]) && xml_attr(&x, "style", t, sizeof(t)) && strcmp(t, "none")) border[nborder - 1] |= (uint8_t)(1 << i);
        } else if (in == XFS && xml_is(&x, "xf")) {
            st = r->b->styles[0];
            int id = xml_attr_int(&x, "numFmtId", 0), i = xml_attr_int(&x, "fontId", 0);
            const char* f = builtin_format(id);
            for (int j = 0; j < nfmt; j++) if (fmt[j].id == id) f = fmt[j].f;
            snprintf(st.fmt, sizeof(st.fmt), "%s", strcasecmp(f, "General") ? f : "");
            if (i >= 0 && i < nfont) {
                st.flags = (uint8_t)font[i].flags;
                st.color = font[i].color;
                st.size = (uint8_t)(font[i].size > 0 && font[i].size < 200 && font[i].size != font[0].size ? font[i].size : 0);
            }
            i = xml_attr_int(&x, "fillId", 0);
            if (i >= 0 && i < nfill) st.fill = fill[i];
            i = xml_attr_int(&x, "borderId", 0);
            if (i >= 0 && i < nborder) st.border = border[i];
        } else if (in == XFS && xml_is(&x, "alignment")) {
            xml_attr(&x, "horizontal", t, sizeof(t));
            st.align = !strcmp(t, "left") ? AL_LEFT : !strcmp(t, "right") ? AL_RIGHT : !strncmp(t, "center", 6) ? AL_CENTER : AL_AUTO;
            if (xml_attr_yes(&x, "wrapText", 0)) st.flags |= ST_WRAP;
        }
    }
    free(fmt); free(font); free(fill); free(border); free(s);
}

static void read_strings(rd_t* r, const char* path) {
    size_t n;
    char* s = zip_take(&r->z, path, &n);
    if (!s) return;
    xml_t x = xml(s, n);
    out_t o = { 0 };
    int k, in = 0, sound = 0;
    while ((k = xml_next(&x)) != X_END) {
        if (xml_is(&x, "rPh") && k != X_TEXT) sound = k == X_OPEN;                /* (how it is said, not what it says) */
        else if (k == X_OPEN && xml_is(&x, "si")) { o.n = 0; put_n(&o, "", 0); }
        else if (k != X_TEXT && xml_is(&x, "t")) in = k == X_OPEN;
        else if (k == X_TEXT && in && !sound) { if (x.raw) put_n(&o, x.name, x.n); else xml_text(&o, x.name, x.n, 1); }
        else if (k == X_CLOSE && xml_is(&x, "si")) { MORE(r->str, r->nstr, r->str_cap); r->str[r->nstr++] = need_str(o.s ? o.s : "", o.n); }
    }
    free(o.s);
    free(s);
}

/* a cell read: its type t, style, value and formula as they are written */
typedef struct { int row, col, style, has_f, si, master; char t[12]; out_t v, f; } one_t;

static void cell_done(rd_t* r, int s, one_t* c) {
    book_t* b = r->b;
    int style = c->style >= 0 && c->style < r->nxf ? r->xf[c->style] : 0;
    cell_t* x = sheet_make(b->sheet[s], c->row, c->col);
    if (!x) return;
    cell_empty(x);                                                  /* (a file may say one twice) */
    x->style = (uint16_t)style;
    const char* v = c->v.s && c->v.n ? c->v.s : NULL;
    if (v || !strcmp(c->t, "inlineStr") || !strcmp(c->t, "str")) {
        if (!v) v = "";
        if (!strcmp(c->t, "s")) { int i = atoi(v); x->type = V_STR; x->str = need_str(i >= 0 && i < r->nstr ? r->str[i] : "", i >= 0 && i < r->nstr ? strlen(r->str[i]) : 0); }
        else if (!strcmp(c->t, "str") || !strcmp(c->t, "inlineStr")) { if (*v || c->has_f) { x->type = V_STR; x->str = need_str(v, strlen(v)); } }
        else if (!strcmp(c->t, "b")) { x->type = V_BOOL; x->num = atoi(v) != 0 || *v == 't'; }
        else if (!strcmp(c->t, "e")) { x->type = V_ERR; x->err = (uint8_t)err_of(v, strlen(v)); if (!x->err) x->err = E_VALUE; }
        else if (!strcmp(c->t, "d")) {                                 /* 2026-12-31T10:30:00 */
            int y = 0, m = 0, d = 0, hh = 0, mm = 0; double ss = 0;
            sscanf(v, "%5d-%2d-%2dT%2d:%2d:%lf", &y, &m, &d, &hh, &mm, &ss);
            x->type = V_NUM;
            x->num = date_serial(y, m, d) + (hh * 3600 + mm * 60 + ss) / 86400;
        } else {
            x->type = V_NUM;
            x->num = num_in(v);
            if (r->date1904 && fmt_is_date(b->styles[style].fmt)) x->num += 1462;
        }
    }
    if (!c->has_f) return;
    node_t* f = NULL;
    if (c->f.n) f = formula_parse(b, s, c->f.s, '.', NULL, 0, NULL);
    else if (c->si >= 0 && c->si < r->nsh && r->sh[c->si].f) {
        f = formula_copy(r->sh[c->si].f);
        formula_shift(f, c->row - r->sh[c->si].row, c->col - r->sh[c->si].col);
    }
    if (f && c->f.n && c->si >= 0 && c->si < 1 << 20) {              /* others are written as this one, moved */
        if (c->si >= r->nsh) {
            int n = c->si + 64;
            shared_t* m = (shared_t*)realloc(r->sh, (size_t)n * sizeof(*m));
            if (!m) abort();
            memset(m + r->nsh, 0, (size_t)(n - r->nsh) * sizeof(*m));
            r->sh = m;
            r->nsh = n;
        }
        formula_free(r->sh[c->si].f);
        r->sh[c->si] = (shared_t){ formula_copy(f), c->row, c->col };
    }
    if (f) { x->f = f; x->done = 0; }
    else if (c->f.n || c->si >= 0) r->unread++;                       /* (what it gave is kept) */
}

static int px_of_width(double chars) { double p = floor(chars * 7 + 5.5); return p < 0 ? 0 : p > 2000 ? 2000 : (int)p; }

static void read_sheet(rd_t* r, int s, const char* path) {
    size_t n;
    char* text = zip_take(&r->z, path, &n);
    if (!text) { lose(r, "a sheet that is damaged"); return; }
    book_t* b = r->b;
    sheet_t* sh = b->sheet[s];
    xml_t x = xml(text, n);
    one_t c = { 0 };
    int k, row = -1, col = -1, in = 0, cell = 0;                      /* in: 1 a value, 2 a formula */
    char t[64];
    for (int i = 0; i < r->nsh; i++) formula_free(r->sh[i].f);
    free(r->sh);
    r->sh = NULL;
    r->nsh = 0;
    while ((k = xml_next(&x)) != X_END) {
        if (k == X_TEXT) { if (in) { out_t* o = in == 1 ? &c.v : &c.f; if (x.raw) put_n(o, x.name, x.n); else xml_text(o, x.name, x.n, in == 1); } continue; }
        if (k == X_CLOSE) {
            if (xml_is(&x, "v") || xml_is(&x, "f") || xml_is(&x, "t")) in = 0;
            else if (xml_is(&x, "c") && cell) { cell_done(r, s, &c); cell = 0; }
            continue;
        }
        if (cell) {
            if (xml_is(&x, "v") || xml_is(&x, "t")) in = 1;
            else if (xml_is(&x, "rPh")) { while ((k = xml_next(&x)) != X_END && !(k == X_CLOSE && xml_is(&x, "rPh"))) { } }
            else if (xml_is(&x, "f")) {
                in = 2;
                c.has_f = 1;
                if (xml_attr(&x, "t", t, sizeof(t)) && !strcmp(t, "shared")) c.si = xml_attr_int(&x, "si", -1);
                else if (!strcmp(t, "dataTable")) { c.has_f = 0; in = 0; }
            }
        } else if (xml_is(&x, "c")) {
            int rr, cc;
            if (xml_attr(&x, "r", t, sizeof(t)) && cell_parse(t, &rr, &cc)) { row = rr; col = cc; } else col++;
            c.row = row; c.col = col; c.style = xml_attr_int(&x, "s", 0); c.has_f = 0; c.si = -1;
            xml_attr(&x, "t", c.t, sizeof(c.t));
            c.v.n = c.f.n = 0;
            cell = 1;
        } else if (xml_is(&x, "row")) {
            row = xml_attr_int(&x, "r", row + 2) - 1;
            col = -1;
            int ht = xml_attr_round(&x, "ht", 1 / 0.75);
            if (ht > 0 && row >= 0 && row < ROWS_MAX && xml_attr_yes(&x, "customHeight", 0)) book_set_height(b, s, row, ht);
        } else if (xml_is(&x, "col")) {
            int a = xml_attr_int(&x, "min", 1) - 1, z = xml_attr_int(&x, "max", a + 1) - 1, st = xml_attr_int(&x, "style", 0);
            double w = xml_attr_num(&x, "width", 0);
            if (a < 0) a = 0;
            if (z >= COLS_MAX) z = COLS_MAX - 1;
            for (int i = a; i <= z; i++) if (w > 0) book_set_width(b, s, i, px_of_width(w));
            if (st > 0 && st < r->nxf && r->xf[st]) {
                if (!sh->colstyle) sh->colstyle = (uint16_t*)need(COLS_MAX * 2);
                for (int i = a; i <= z; i++) sh->colstyle[i] = (uint16_t)r->xf[st];
            }
        } else if (xml_is(&x, "pane")) {
            if (xml_attr(&x, "state", t, sizeof(t)) && !strncmp(t, "frozen", 6)) {
                sh->frozen_cols = xml_attr_round(&x, "xSplit", 1);
                sh->frozen_rows = xml_attr_round(&x, "ySplit", 1);
                if (sh->frozen_cols < 0 || sh->frozen_cols > 100) sh->frozen_cols = 0;
                if (sh->frozen_rows < 0 || sh->frozen_rows > 1000) sh->frozen_rows = 0;
            }
        } else if (xml_is(&x, "mergeCell")) {
            char* to = xml_attr(&x, "ref", t, sizeof(t)) ? strchr(t, ':') : NULL;
            area_t m = { s, 0, 0, 0, 0 };
            if (!to) continue;
            *to = 0;
            if (cell_parse(t, &m.r0, &m.c0) && cell_parse(to + 1, &m.r1, &m.c1)) sheet_add_merge(sh, m);
        } else if (xml_is(&x, "conditionalFormatting")) lose(r, "conditional formats");
        else if (xml_is(&x, "dataValidation")) lose(r, "lists of allowed values");
        else if (xml_is(&x, "autoFilter")) lose(r, "filters");
        else if (xml_is(&x, "hyperlink")) lose(r, "links");
        else if (xml_is(&x, "drawing")) xml_attr(&x, "id", r->drawing[s], sizeof(r->drawing[s]));
    }
    free(c.v.s); free(c.f.s); free(text);
}

void rels_of(const char* file, char* out, size_t cap) {
    const char* s = strrchr(file, '/');
    int dir = s ? (int)(s + 1 - file) : 0;
    snprintf(out, cap, "%.*s_rels/%s.rels", dir, file, file + dir);
}
int rel_target(const char* rels, size_t n, const char* id, const char* type, const char* file, char* out, size_t cap) {
    xml_t x = xml(rels, n);
    char t[256];
    int k;
    while ((k = xml_next(&x)) != X_END) {
        if (k != X_OPEN || !xml_is(&x, "Relationship")) continue;
        if (id ? !xml_attr(&x, "Id", t, sizeof(t)) || strcmp(t, id) : !xml_attr(&x, "Type", t, sizeof(t)) || !strrchr(t, '/') || strcmp(strrchr(t, '/') + 1, type)) continue;
        if (!xml_attr(&x, "Target", t, sizeof(t))) continue;
        if (*t == '/') { snprintf(out, cap, "%s", t + 1); return 1; }
        const char *s = strrchr(file, '/'), *p = t;
        int dir = s ? (int)(s + 1 - file) : 0;
        for (; !strncmp(p, "./", 2) || !strncmp(p, "../", 3); p += p[1] == '/' ? 2 : 3) if (p[1] == '.') { if (dir) dir--; while (dir && file[dir - 1] != '/') dir--; }
        snprintf(out, cap, "%.*s%s", dir, file, p);
        return 1;
    }
    return 0;
}

int xlsx_load(book_t** out, const uint8_t* d, size_t n, char* err, size_t cap) {
    rd_t r = { 0 };
    size_t wn, rn = 0, at = 0, e;
    char name[256], path[256] = "xl/workbook.xml", t[256];
    if (zip_open(&r.z, d, n)) { snprintf(err, cap, "The file is damaged: its end is missing."); return -1; }
    char* top = zip_take(&r.z, "_rels/.rels", &rn);
    if (top) rel_target(top, rn, NULL, "officeDocument", "", path, sizeof(path));
    free(top);
    char* wb = zip_take(&r.z, path, &wn);
    if (!wb || !memmem(wb, wn, "<", 1) || !(memmem(wb, wn, "workbook", 8))) {
        size_t mn;
        char* m = zip_take(&r.z, "mimetype", &mn);
        snprintf(err, cap, m && strstr(m, "opendocument.spreadsheet") ? "This is an OpenDocument table (.ods). Save it as .xlsx first." : "This is not a table (.xlsx).");
        free(m);
        free(wb);
        return -1;
    }
    char rel[520];
    rels_of(path, rel, sizeof(rel));
    char* rels = zip_take(&r.z, rel, &rn);
    if (!rels) rn = 0;

    book_t* b = r.b = book_new();
    b->quiet = 1;
    read_theme(&r);
    read_styles(&r);
    if (rels && rel_target(rels, rn, NULL, "sharedStrings", path, name, sizeof(name))) read_strings(&r, name);

    /* the sheets first, all of them: formulas name them */
    char (*from)[256] = (char(*)[256])need(SHEETS_MAX * 256);
    int k, ns = 0, active = 0;
    xml_t x = xml(wb, wn);
    while ((k = xml_next(&x)) != X_END) {
        if (k != X_OPEN) continue;
        if (xml_is(&x, "workbookPr")) r.date1904 = xml_attr_yes(&x, "date1904", 0);
        else if (xml_is(&x, "workbookView")) active = xml_attr_int(&x, "activeTab", 0);
        else if (xml_is(&x, "definedName")) { if (xml_attr(&x, "name", t, sizeof(t)) && strncmp(t, "_xlnm", 5)) lose(&r, "names for cells"); }
        else if (xml_is(&x, "sheet")) {
            char id[64], where[256];
            xml_attr(&x, "name", t, sizeof(t));
            xml_attr(&x, "id", id, sizeof(id));
            if (!rels || !rel_target(rels, rn, id, NULL, path, where, sizeof(where))) continue;
            if (!strstr(where, "worksheets/")) { lose(&r, "charts"); continue; }
            if (ns == SHEETS_MAX) { lose(&r, "sheets after the 64th"); break; }
            if (!ns) book_rename_sheet(b, 0, t); else if (book_add_sheet(b, t, ns) < 0) continue;
            snprintf(from[ns++], 256, "%s", where);
        }
    }
    for (int s = 0; s < ns; s++) read_sheet(&r, s, from[s]);
    for (int s = 0; s < ns; s++) {                                   /* (after all of them: a chart may speak of any) */
        if (!*r.drawing[s]) continue;
        size_t dn;
        rels_of(from[s], rel, sizeof(rel));
        char* d = zip_take(&r.z, rel, &dn);
        charts_in_t in = { b, &r.z, r.theme, lose_it, &r };
        if (d && rel_target(d, dn, r.drawing[s], NULL, from[s], name, sizeof(name))) charts_read(&in, s, name);
        free(d);
    }
    while (zip_next(&r.z, &at, name, sizeof(name), &e)) {
        if (strstr(name, "/media/")) lose(&r, "pictures");
        else if (strstr(name, "pivotTable")) lose(&r, "pivot tables");
        else if (strstr(name, "/comments")) lose(&r, "notes on cells");
        else if (strstr(name, "vbaProject")) lose(&r, "macros");
    }
    b->active = active >= 0 && active < b->nsheets ? active : 0;
    snprintf(b->lost, sizeof(b->lost), "%s", r.lost);
    b->unread = r.unread;
    b->quiet = 0;
    book_changed(b);
    for (int i = 0; i < r.nstr; i++) free(r.str[i]);
    for (int i = 0; i < r.nsh; i++) formula_free(r.sh[i].f);
    free(r.str); free(r.xf); free(r.sh); free(from); free(wb); free(rels);
    if (!ns) { book_free(b); snprintf(err, cap, "The file has no table in it."); return -1; }
    *out = b;
    return 0;
}

/* ── what is written ── */

#define HEAD "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
#define MAIN "http://schemas.openxmlformats.org/spreadsheetml/2006/main"
#define DOCS "http://schemas.openxmlformats.org/officeDocument/2006/relationships"
#define RELS "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"

/* functions Excel 2007 did not have are marked as such in the file */
static void put_formula(out_t* o, const char* f) {
    static const char* const NEWER[] = { "CONCAT", "DAYS", "IFNA", "IFS", "ISOWEEKNUM", "MAXIFS", "MINIFS", "STDEV.P", "STDEV.S", "SWITCH", "TEXTJOIN", "UNICHAR", "UNICODE", "VAR.P", "VAR.S", "XLOOKUP", "XOR" };
    out_t t = { 0 };
    put_n(&t, "", 0);
    char in = 0;
    while (*f) {
        if (in) { if (*f == in) in = 0; put_n(&t, f++, 1); continue; }
        if (*f == '"' || *f == '\'') { in = *f; put_n(&t, f++, 1); continue; }
        size_t n = strspn(f, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._");
        if (!n) { put_n(&t, f++, 1); continue; }
        if (f[n] == '(') for (size_t i = 0; i < sizeof(NEWER) / sizeof(*NEWER); i++) if (strlen(NEWER[i]) == n && !memcmp(NEWER[i], f, n)) { put_s(&t, "_xlfn."); break; }
        put_n(&t, f, n);
        f += n;
    }
    put_esc(o, t.s);
    free(t.s);
}

static void write_styles(const book_t* b, out_t* o) {
    put_s(o, HEAD "<styleSheet xmlns=\"" MAIN "\">");
    int own = 0;
    for (int i = 0; i < b->nstyles; i++) own += *b->styles[i].fmt != 0;
    if (own) {
        put_f(o, "<numFmts count=\"%d\">", own);
        for (int i = 0; i < b->nstyles; i++) if (*b->styles[i].fmt) { put_f(o, "<numFmt numFmtId=\"%d\" formatCode=\"", 164 + i); put_esc(o, b->styles[i].fmt); put_s(o, "\"/>"); }
        put_s(o, "</numFmts>");
    }
    put_f(o, "<fonts count=\"%d\">", b->nstyles);
    for (int i = 0; i < b->nstyles; i++) {
        const style_t* s = &b->styles[i];
        put_s(o, "<font>");
        if (s->flags & ST_BOLD) put_s(o, "<b/>");
        if (s->flags & ST_ITALIC) put_s(o, "<i/>");
        if (s->flags & ST_STRIKE) put_s(o, "<strike/>");
        if (s->flags & ST_UNDERLINE) put_s(o, "<u/>");
        put_f(o, "<sz val=\"%d\"/>", s->size ? s->size : 11);
        if (s->color != NO_COLOR) put_f(o, "<color rgb=\"FF%06X\"/>", s->color & 0xFFFFFF);
        put_s(o, "<name val=\"Calibri\"/><family val=\"2\"/></font>");
    }
    put_f(o, "</fonts><fills count=\"%d\"><fill><patternFill patternType=\"none\"/></fill><fill><patternFill patternType=\"gray125\"/></fill>", b->nstyles + 2);
    for (int i = 0; i < b->nstyles; i++) {
        if (b->styles[i].fill == NO_COLOR) put_s(o, "<fill><patternFill patternType=\"none\"/></fill>");
        else put_f(o, "<fill><patternFill patternType=\"solid\"><fgColor rgb=\"FF%06X\"/><bgColor indexed=\"64\"/></patternFill></fill>", b->styles[i].fill & 0xFFFFFF);
    }
    put_s(o, "</fills><borders count=\"16\">");
    for (int i = 0; i < 16; i++) {
        static const char* const SIDE[4] = { "left", "right", "top", "bottom" };
        put_s(o, "<border>");
        for (int k = 0; k < 4; k++) if (i & 1 << k) put_f(o, "<%s style=\"thin\"><color auto=\"1\"/></%s>", SIDE[k], SIDE[k]); else put_f(o, "<%s/>", SIDE[k]);
        put_s(o, "<diagonal/></border>");
    }
    put_f(o, "</borders><cellStyleXfs count=\"1\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\"/></cellStyleXfs><cellXfs count=\"%d\">", b->nstyles);
    for (int i = 0; i < b->nstyles; i++) {
        static const char* const AL[4] = { NULL, "left", "center", "right" };
        const style_t* s = &b->styles[i];
        int fill = s->fill != NO_COLOR;
        put_f(o, "<xf numFmtId=\"%d\" fontId=\"%d\" fillId=\"%d\" borderId=\"%d\" xfId=\"0\"%s%s%s%s", *s->fmt ? 164 + i : 0, i, fill ? i + 2 : 0, s->border & 15,
              *s->fmt ? " applyNumberFormat=\"1\"" : "", i ? " applyFont=\"1\"" : "", fill ? " applyFill=\"1\"" : "", s->border & 15 ? " applyBorder=\"1\"" : "");
        if (s->align || (s->flags & ST_WRAP)) {
            put_s(o, " applyAlignment=\"1\"><alignment");
            if (s->align) put_f(o, " horizontal=\"%s\"", AL[s->align & 3]);
            if (s->flags & ST_WRAP) put_s(o, " wrapText=\"1\"");
            put_s(o, "/></xf>");
        } else put_s(o, "/>");
    }
    put_s(o, "</cellXfs><cellStyles count=\"1\"><cellStyle name=\"Normal\" xfId=\"0\" builtinId=\"0\"/></cellStyles></styleSheet>");
}

static void write_sheet(book_t* b, int s, out_t* o) {
    sheet_t* t = b->sheet[s];
    char n[40];
    put_s(o, HEAD "<worksheet xmlns=\"" MAIN "\" xmlns:r=\"" DOCS "\"><sheetViews>");
    put_f(o, "<sheetView workbookViewId=\"0\"%s>", s == b->active ? " tabSelected=\"1\"" : "");
    if (t->frozen_rows || t->frozen_cols) {
        cell_name(t->frozen_rows, t->frozen_cols, n, sizeof(n));
        put_s(o, "<pane");
        if (t->frozen_cols) put_f(o, " xSplit=\"%d\"", t->frozen_cols);
        if (t->frozen_rows) put_f(o, " ySplit=\"%d\"", t->frozen_rows);
        put_f(o, " topLeftCell=\"%s\" activePane=\"%s\" state=\"frozen\"/>", n, t->frozen_rows && t->frozen_cols ? "bottomRight" : t->frozen_rows ? "bottomLeft" : "topRight");
    }
    put_s(o, "</sheetView></sheetViews><sheetFormatPr defaultRowHeight=\"15\"/>");
    int open = 0;
    for (int c = 0; c < COLS_MAX && (t->widths || t->colstyle); ) {
        int w = t->widths ? t->widths[c] : 0, st = t->colstyle ? t->colstyle[c] : 0, z = c + 1;
        while (z < COLS_MAX && (t->widths ? t->widths[z] : 0) == w && (t->colstyle ? t->colstyle[z] : 0) == st) z++;
        if (w || st) {
            if (!open++) put_s(o, "<cols>");
            num_out(((w ? w : COL_W) - 5) / 7.0, n, sizeof(n));
            put_f(o, "<col min=\"%d\" max=\"%d\" width=\"%s\"%s", c + 1, z, n, w ? " customWidth=\"1\"" : "");
            if (st) put_f(o, " style=\"%d\"", st);
            put_s(o, "/>");
        }
        c = z;
    }
    if (open) put_s(o, "</cols>");
    put_s(o, "<sheetData>");
    for (int r = 0; r < t->rows; r++) {
        if (!t->block[r / ROW_BLOCK]) { r |= ROW_BLOCK - 1; continue; }
        int h = t->heights ? t->heights[r] : 0;
        uint32_t cells = t->block[r / ROW_BLOCK][r % ROW_BLOCK].n;
        if (!cells && !h) continue;
        put_f(o, "<row r=\"%d\"", r + 1);
        if (h) { num_out(h * 0.75, n, sizeof(n)); put_f(o, " ht=\"%s\" customHeight=\"1\"", n); }
        put_s(o, ">");
        for (uint32_t i = 0; i < t->block[r / ROW_BLOCK][r % ROW_BLOCK].n; i++) {
            int col = t->block[r / ROW_BLOCK][r % ROW_BLOCK].c[i].col;
            book_calc(b, s, r, col);
            const cell_t* c = &t->block[r / ROW_BLOCK][r % ROW_BLOCK].c[i];
            cell_name(r, col, n, sizeof(n));
            put_f(o, "<c r=\"%s\"", n);
            if (c->style) put_f(o, " s=\"%d\"", c->style);
            if (c->type == V_STR) put_s(o, c->f ? " t=\"str\"" : " t=\"inlineStr\"");
            if (c->type == V_BOOL) put_s(o, " t=\"b\"");
            if (c->type == V_ERR) put_s(o, " t=\"e\"");
            if (c->type == V_EMPTY && !c->f) { put_s(o, "/>"); continue; }
            put_s(o, ">");
            if (c->f) {
                char* f = formula_text(b, s, c->f, '.');
                put_s(o, "<f>");
                put_formula(o, f);
                put_s(o, "</f>");
                free(f);
            }
            if (c->type == V_STR && !c->f) { put_s(o, "<is><t xml:space=\"preserve\">"); put_esc(o, c->str); put_s(o, "</t></is>"); }
            else if (c->type == V_STR) { put_s(o, "<v>"); put_esc(o, c->str); put_s(o, "</v>"); }
            else if (c->type == V_NUM) { num_out(c->num, n, sizeof(n)); put_f(o, "<v>%s</v>", n); }
            else if (c->type == V_BOOL) put_f(o, "<v>%d</v>", c->num != 0);
            else if (c->type == V_ERR) put_f(o, "<v>%s</v>", c->err == E_CIRC ? "#REF!" : err_name(c->err));
            put_s(o, "</c>");
        }
        put_s(o, "</row>");
    }
    put_s(o, "</sheetData>");
    if (t->nmerges) put_f(o, "<mergeCells count=\"%d\">", t->nmerges);
    for (int i = 0; i < t->nmerges; i++) {
        const area_t* m = &t->merges[i];
        cell_name(m->r0, m->c0, n, sizeof(n));
        put_f(o, "<mergeCell ref=\"%s:", n);
        cell_name(m->r1, m->c1, n, sizeof(n));
        put_f(o, "%s\"/>", n);
    }
    if (t->nmerges) put_s(o, "</mergeCells>");
    if (t->ncharts) put_s(o, "<drawing r:id=\"rId1\"/>");
    put_s(o, "</worksheet>");
}

int xlsx_text(book_t* b, out_t* out) {
    zipw_t z = { 0 };
    out_t o = { 0 };
    int bad = 0;
#define PUT(name) do { bad |= zip_put(&z, name, &o); o.n = 0; } while (0)
    put_s(&o, HEAD "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\"><Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
          "<Default Extension=\"xml\" ContentType=\"application/xml\"/><Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>"
          "<Override PartName=\"/xl/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml\"/>");
    for (int i = 0; i < b->nsheets; i++) put_f(&o, "<Override PartName=\"/xl/worksheets/sheet%d.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>", i + 1);
    for (int i = 0; i < b->nsheets; i++) if (b->sheet[i]->ncharts) put_f(&o, "<Override PartName=\"/xl/drawings/drawing%d.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.drawing+xml\"/>", i + 1);
    for (int i = 0, n = 0; i < b->nsheets; i++) for (int k = 0; k < b->sheet[i]->ncharts; k++) put_f(&o, "<Override PartName=\"/xl/charts/chart%d.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.drawingml.chart+xml\"/>", ++n);
    put_s(&o, "</Types>");
    PUT("[Content_Types].xml");
    put_s(&o, HEAD "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"><Relationship Id=\"rId1\" Type=\"" DOCS "/officeDocument\" Target=\"xl/workbook.xml\"/></Relationships>");
    PUT("_rels/.rels");
    put_s(&o, HEAD "<workbook xmlns=\"" MAIN "\" xmlns:r=\"" DOCS "\"><bookViews>");
    put_f(&o, "<workbookView activeTab=\"%d\"/></bookViews><sheets>", b->active);
    for (int i = 0; i < b->nsheets; i++) { put_s(&o, "<sheet name=\""); put_esc(&o, b->sheet[i]->name); put_f(&o, "\" sheetId=\"%d\" r:id=\"rId%d\"/>", i + 1, i + 1); }
    put_s(&o, "</sheets><calcPr calcId=\"0\" fullCalcOnLoad=\"1\"/></workbook>");
    PUT("xl/workbook.xml");
    put_s(&o, HEAD "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">");
    for (int i = 0; i < b->nsheets; i++) put_f(&o, "<Relationship Id=\"rId%d\" Type=\"" DOCS "/worksheet\" Target=\"worksheets/sheet%d.xml\"/>", i + 1, i + 1);
    put_f(&o, "<Relationship Id=\"rId%d\" Type=\"" DOCS "/styles\" Target=\"styles.xml\"/></Relationships>", b->nsheets + 1);
    PUT("xl/_rels/workbook.xml.rels");
    write_styles(b, &o);
    PUT("xl/styles.xml");
    for (int i = 0, charts = 0; i < b->nsheets; i++) {
        char name[60];
        write_sheet(b, i, &o);
        snprintf(name, sizeof(name), "xl/worksheets/sheet%d.xml", i + 1);
        PUT(name);
        const sheet_t* t = b->sheet[i];
        if (!t->ncharts) continue;
        put_s(&o, HEAD RELS);
        put_f(&o, "<Relationship Id=\"rId1\" Type=\"" DOCS "/drawing\" Target=\"../drawings/drawing%d.xml\"/></Relationships>", i + 1);
        snprintf(name, sizeof(name), "xl/worksheets/_rels/sheet%d.xml.rels", i + 1);
        PUT(name);
        drawing_write(&o, t);
        snprintf(name, sizeof(name), "xl/drawings/drawing%d.xml", i + 1);
        PUT(name);
        put_s(&o, HEAD RELS);
        for (int k = 0; k < t->ncharts; k++) put_f(&o, "<Relationship Id=\"rId%d\" Type=\"" DOCS "/chart\" Target=\"../charts/chart%d.xml\"/>", k + 1, charts + k + 1);
        put_s(&o, "</Relationships>");
        snprintf(name, sizeof(name), "xl/drawings/_rels/drawing%d.xml.rels", i + 1);
        PUT(name);
        for (int k = 0; k < t->ncharts; k++) {
            chart_write(&o, b, &t->charts[k]);
            snprintf(name, sizeof(name), "xl/charts/chart%d.xml", ++charts);
            PUT(name);
        }
    }
#undef PUT
    zip_end(&z);
    free(o.s);
    *out = z.o;
    return bad;
}
