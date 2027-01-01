/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Sheets' workbook: cells, their formulas and formats, undo - plain C, no
 * window and no Banana OS in it (tools/tests/sheets.c tries it on the build
 * machine). Texts are UTF-8. Rows and columns count from 0. */
#ifndef BOOK_H
#define BOOK_H
#include <stddef.h>
#include <stdint.h>

#define ROWS_MAX 1048576
#define COLS_MAX 16384
#define SHEETS_MAX 64
#define SHEET_NAME 32            /* (31 letters and the end: as other programs) */

/* ── values ── */
enum { V_EMPTY, V_NUM, V_STR, V_BOOL, V_ERR, V_REF, V_ARR };        /* (the last two: while a formula is worked out) */
enum { E_NONE, E_NULL, E_DIV0, E_VALUE, E_REF, E_NAME, E_NUM, E_NA, E_CIRC };
const char* err_name(int e);
int         err_of(const char* s, size_t n);                         /* E_NONE: not one */

typedef struct node node_t;                                          /* a formula, taken apart (formula.c) */

/* ── a cell ── */
typedef struct {
    uint16_t col, style;
    uint8_t  type;               /* V_EMPTY (only a style) .. V_ERR: what it holds, or what its formula gave */
    uint8_t  err;                /* E_*: of V_ERR */
    uint8_t  busy;               /* being worked out */
    uint32_t done;               /* the book's `now` when its formula was last worked out */
    double   num;                /* V_NUM, V_BOOL */
    char*    str;                /* V_STR */
    node_t*  f;                  /* its formula, or NULL */
} cell_t;

typedef struct { cell_t* c; uint32_t n, cap; } row_t;                /* (sorted by column) */
#define ROW_BLOCK 1024

/* ── how it looks ── */
enum { AL_AUTO, AL_LEFT, AL_CENTER, AL_RIGHT };
enum { ST_BOLD = 1, ST_ITALIC = 2, ST_UNDERLINE = 4, ST_STRIKE = 8, ST_WRAP = 16 };
enum { BD_LEFT = 1, BD_RIGHT = 2, BD_TOP = 4, BD_BOTTOM = 8 };
#define NO_COLOR 0xFF000000u
typedef struct {
    char     fmt[48];            /* a number format as in other programs: "0.00", "yyyy-mm-dd"; "" General */
    uint32_t color, fill;        /* 0xRRGGBB, or NO_COLOR */
    uint8_t  flags, align, border, size;                              /* size: points, 0 the usual */
} style_t;

typedef struct { int sheet, r0, c0, r1, c1; } area_t;

/* ── charts ── (what they look like: chart.h) */
enum { CH_COLUMN, CH_BAR, CH_LINE, CH_AREA, CH_PIE, CH_POINTS, CH_KINDS };
enum { LEG_NONE, LEG_BOTTOM, LEG_RIGHT, LEG_TOP, LEG_LEFT };
#define SERIES_MAX 32
#define CHARTS_MAX 256           /* in a sheet */
#define CHART_LEAST_W 120
#define CHART_LEAST_H 80
typedef struct {
    area_t   name, cats, vals;   /* its name, what each number is called (of points: how far across), its numbers; sheet -1: nowhere */
    char     text[64];           /* its name where no cell has it */
    uint32_t color;              /* or NO_COLOR: by its place */
    uint8_t  kind;               /* (lines may go over columns) */
} series_t;
typedef struct {
    int      row, col, dx, dy, w, h;                                 /* its corner: in this cell, so many pixels further; its size */
    uint8_t  kind, stacked;      /* stacked: 1 on each other, 2 as parts of 100 % */
    uint8_t  legend, hole, joined, upward;                           /* LEG_*; of a pie; points with a line through them; bars from below */
    char     title[120], cat_title[80], num_title[80];               /* ... and its axes' */
    double   lo, hi;             /* where the numbers' axis begins and ends; NAN: as they ask for */
    int      n;
    series_t s[SERIES_MAX];
} chart_t;

typedef struct {
    char     name[SHEET_NAME];
    row_t*   block[ROWS_MAX / ROW_BLOCK];
    int      rows, cols;         /* all it has is in here */
    uint16_t* widths;            /* of columns, in pixels (0: the usual); COLS_MAX of them, or NULL */
    uint8_t*  heights;           /* of rows, likewise; ROWS_MAX of them, or NULL */
    uint16_t* colstyle;          /* of a column where no cell is; COLS_MAX of them, or NULL */
    int      frozen_rows, frozen_cols;
    area_t*  merges;             /* cells shown as one: the first has what they hold */
    int      nmerges;
    chart_t* charts;
    int      ncharts;
} sheet_t;

typedef struct undo undo_t;
typedef struct {
    sheet_t* sheet[SHEETS_MAX];
    int      nsheets, active;
    style_t* styles;             /* [0]: the plain one */
    int      nstyles, styles_cap;
    uint32_t now;                /* goes up with every change: older results are worked out again */
    int      dirty;              /* changed since it was saved */
    int      ids, saved, other;  /* each undo has a number: the last one's when it was saved; other: changed beside them */
    /* what can be taken back, and done again */
    undo_t*  undo;
    undo_t*  redo;
    undo_t*  group;              /* being put together (book_begin .. book_end) */
    int      depth, quiet;       /* quiet: nothing is kept to be taken back (a file being read) */
    char     decimal;            /* '.' or ',': how numbers are typed and shown */
    double (*clock)(void);       /* NOW(): the local time as a serial number; NULL: 0 */
    uint64_t seed;               /* RAND() */
    /* of the file it was read from */
    char     lost[200];          /* what it had that a workbook here does not keep: "charts, merged cells"; "" nothing */
    int      unread;             /* formulas not understood: what they gave is kept */
} book_t;

book_t*  book_new(void);         /* one sheet, "Sheet1" */
void     book_free(book_t* b);
book_t*  book_clip(const book_t* b, area_t a);                         /* what is in a, at its place, as a book of its own */

/* sheets: the index of a new one, -1 no more; a name is made fit and unlike the others */
int      book_add_sheet(book_t* b, const char* name, int at);
int      book_remove_sheet(book_t* b, int s);                         /* 0; -1 the only one */
int      book_rename_sheet(book_t* b, int s, const char* name);       /* 0; -1 not a name, or there is one */
int      book_move_sheet(book_t* b, int s, int to);
int      book_find_sheet(const book_t* b, const char* name, size_t n);

/* cells. Pointers hold until the next change */
cell_t*  sheet_at(const sheet_t* s, int row, int col);                /* NULL: nothing there */
cell_t*  sheet_make(sheet_t* s, int row, int col);
void     cell_empty(cell_t* c);
/* what a person typed: a number, a date, 50%, TRUE, 'text, =formula. 0, or -1
 * a formula that cannot be read: why in err, and where (a byte) in *at */
int      book_type(book_t* b, int s, int row, int col, const char* text, char* err, size_t cap, int* at);
int      book_set_formula(book_t* b, int s, int row, int col, const char* text);     /* without '='; 0, -1: kept as text */
void     book_set_num(book_t* b, int s, int row, int col, double v);
void     book_set_bool(book_t* b, int s, int row, int col, int v);
void     book_set_str(book_t* b, int s, int row, int col, const char* v);
void     book_set_err(book_t* b, int s, int row, int col, int err);
void     book_clear(book_t* b, area_t a, int styles_too);
void     book_calc(book_t* b, int s, int row, int col);                /* its formula worked out, if need be */
void     book_changed(book_t* b);                                      /* everything will be, again */
/* what is shown; what is edited (malloc'd): "=A1+1", "12.5", "2026-01-31" */
void     book_show(book_t* b, int s, int row, int col, char* out, size_t cap);
char*    book_edit_text(book_t* b, int s, int row, int col);

/* styles */
int      book_style(book_t* b, const style_t* st);                     /* its number (made if new) */
const style_t* book_style_at(const book_t* b, int s, int row, int col);
void     book_set_style(book_t* b, int s, int row, int col, int style);
enum { SF_FLAG_ON, SF_FLAG_OFF, SF_ALIGN, SF_COLOR, SF_FILL, SF_BORDER, SF_FMT, SF_SIZE, SF_PLAIN };
void     book_restyle(book_t* b, area_t a, int what, uint32_t v, const char* fmt);
int      col_width(const sheet_t* s, int col), row_height(const sheet_t* s, int row);
void     book_set_width(book_t* b, int s, int col, int px);
void     book_set_height(book_t* b, int s, int row, int px);
#define COL_W 88
#define ROW_H 22

/* cells made one, and apart again. 1: other values than the first one went */
int      book_merge(book_t* b, area_t a);
void     book_unmerge(book_t* b, area_t a);                            /* all that a touches */
const area_t* sheet_merge(const sheet_t* s, int row, int col);         /* what this cell is a part of, or NULL */
area_t   sheet_widen(const sheet_t* s, area_t a);                      /* a, with all of those it cuts through */
#define MERGES_MAX 20000
void     sheet_add_merge(sheet_t* s, area_t a);                        /* a file's: nothing is emptied, nothing to undo */

/* charts: a new one's number, -1: no more in this sheet */
int      book_add_chart(book_t* b, int s, const chart_t* c);
void     book_set_chart(book_t* b, int s, int i, const chart_t* c);
void     book_remove_chart(book_t* b, int s, int i);
int      sheet_add_chart(sheet_t* s, const chart_t* c);                /* a file's: nothing to undo */

/* rows and columns (n of them at `at`): formulas and charts follow. 0, -1: no room */
int      book_insert_rows(book_t* b, int s, int at, int n);
int      book_insert_cols(book_t* b, int s, int at, int n);
int      book_delete_rows(book_t* b, int s, int at, int n);
int      book_delete_cols(book_t* b, int s, int at, int n);

/* from: in src (book_clip), onto to: as often as it fits in there, once at least; cut:
  * moved: what was there goes, and formulas that spoke of it follow */
void     book_paste(book_t* b, const book_t* src, area_t from, area_t to, int cut);
int      book_fill(book_t* b, area_t from, area_t to);                 /* from's pattern over to: 1 2 -> 3 4, Mon -> Tue, formulas */
int      book_sort(book_t* b, area_t a, int key_col, int down, int header);     /* 0; -1: merged cells are in the way */
/* the next cell with it, from after (row, col), around: 1 */
int      book_find(book_t* b, int s, const char* text, int whole, int* row, int* col);

/* undo: what changes between book_begin and book_end is taken back at once */
void     book_begin(book_t* b);
void     book_end(book_t* b);
int      book_undo(book_t* b, area_t* where);                          /* 1; 0 nothing to take back. where r0 is -1: no cell changed */
int      book_redo(book_t* b, area_t* where);
void     book_saved(book_t* b);                                       /* it is in its file as it is now: not dirty, also when undo comes back here */
void     book_touched(book_t* b);                                     /* changed, and undo does not know */

/* names: "AB12" */
void     cell_name(int row, int col, char* out, size_t cap);
int      col_name(int col, char* out);                                 /* its length (3 at most, and the end) */
int      cell_parse(const char* s, int* row, int* col);                /* bytes read, 0: not one */

/* ── formulas (formula.c) ── */
typedef struct { uint8_t type, err; double num; char* str; struct arr* arr; area_t ref; } val_t;     /* (str, arr: its own) */
typedef struct arr { int rows, cols; val_t v[]; } arr_t;
void     val_free(val_t* v);
node_t*  formula_parse(const book_t* b, int s, const char* text, char decimal, char* err, size_t cap, int* at);
char*    formula_text(const book_t* b, int s, const node_t* n, char decimal);   /* malloc'd, without '='; decimal ',': 1,5 and ; between arguments */
node_t*  formula_copy(const node_t* n);
void     formula_free(node_t* n);
void     formula_shift(node_t* n, int drow, int dcol);                 /* copied elsewhere: its relative references move */
/* n rows (or columns) put in (n > 0) or taken out (n < 0) at `at` of sheet s; 1: it changed */
int      formula_follow(node_t* n, int home, int s, int columns, int at, int count);
/* sheet `gone` was removed (to < 0), or moved to `to` */
void     formula_sheets(node_t* n, int from, int to);
void     formula_home(node_t* n, int from, int to);                    /* moved to another sheet: what named none names it */
/* the cells of `from` went to sheet s, drow and dcol away: 1, it spoke of them */
int      formula_moved(node_t* n, int home, area_t from, int s, int drow, int dcol);
const char* formula_format(const book_t* b, int s, const node_t* n);   /* how its result is best shown: a date ... ("" as it is) */
void     formula_run(book_t* b, int s, int row, int col, cell_t* c);
const char* const* formula_names(int* n);                              /* its functions, by name */
const char* formula_help(const char* name);                            /* "SUM(number, ...)" */
double   book_rand(book_t* b);

/* ── numbers as text (numfmt.c) ── */
void     num_general(double v, char decimal, char* out, size_t cap);
/* v by a format; *color: what [Red] and the like ask for, or NO_COLOR */
void     num_format(const char* fmt, double v, char decimal, char* out, size_t cap, uint32_t* color);
void     str_format(const char* fmt, const char* v, char* out, size_t cap);
int      fmt_is_date(const char* fmt);
/* what somebody typed as a number: 1, and the format it asks for ("" none) */
int      num_parse(const char* s, char decimal, double* v, char* fmt, size_t cap);
void     num_language(const char* lang);                                 /* of months and days: "en" (at first), "fr", "de", "it" */
int      num_name(const char* s, int* list, int* i);                      /* "Mon", "January": 1; list 0-3: days, short, months, short */
const char* num_name_at(int list, int i);
/* days since 1899-12-30, as other programs count (1900 a leap year) */
double   date_serial(int y, int m, int d);
void     date_parts(double serial, int* y, int* m, int* d, int* hh, int* mm, int* ss, int* wday);

/* ── files (files.c, xlsx.c) ── 0; or what went wrong, in err */
int      book_load(book_t** out, const char* path, char* err, size_t cap);
int      book_save(book_t* b, const char* path, char* err, size_t cap);
int      csv_load(book_t* b, int s, const char* data, size_t n, char sep);      /* sep 0: found out */
char*    csv_text(book_t* b, int s, char sep, size_t* n);
#endif
