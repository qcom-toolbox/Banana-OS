/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Sheets' window: main.c (the window, menus, files), grid.c (the cells, what
 * is chosen of them), edit.c (what is being typed). The workbook: book.h */
#ifndef SHEETS_UI_H
#define SHEETS_UI_H
#include <banana.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "book.h"
#include "../office/parts.h"

extern book_t* B;

#define BAR_H   28                       /* the cell's name and what is in it */
#define TABS_H  28
#define HEAD_H  22                       /* the columns' letters */
#define GRID_Y  (MENU_H + TOOL_H + BAR_H)
#define GRID_B  (H - TABS_H - SB)        /* the cells end there */
#define GRID_R  (W - SB)
#define NAME_W  92                       /* the box with the cell's name */


void step(int dr, int dc);               /* Enter, Tab: to the next cell */

enum {
    CMD_PASTE_VALUES = CMD_OWN, CMD_CLEAR_ALL, CMD_GOTO, CMD_FILL_DOWN, CMD_FILL_RIGHT,
    CMD_WRAP, CMD_FILL, CMD_BORDER_ALL, CMD_BORDER_BOX, CMD_BORDER_BOTTOM, CMD_BORDER_NONE,
    CMD_BORDERS, CMD_AUTO_WIDTH, CMD_FORMATS, CMD_MORE_DIGITS, CMD_LESS_DIGITS,
    CMD_F_GENERAL, CMD_F_NUMBER, CMD_F_THOUSANDS, CMD_F_CURRENCY, CMD_F_PERCENT, CMD_F_DATE, CMD_F_TIME, CMD_F_TEXT,
    CMD_SUM, CMD_AVERAGE, CMD_COUNT, CMD_MIN, CMD_MAX, CMD_FUNCTIONS, CMD_TODAY,
    CMD_ROW_ABOVE, CMD_ROW_BELOW, CMD_COL_LEFT, CMD_COL_RIGHT, CMD_DEL_ROWS, CMD_DEL_COLS, CMD_SORT_UP, CMD_SORT_DOWN, CMD_FREEZE, CMD_FREEZE_ROW, CMD_FREEZE_COL, CMD_UNFREEZE, CMD_MERGE,
    CMD_SHEET_NEW, CMD_SHEET_RENAME, CMD_SHEET_REMOVE, CMD_SHEET_LEFT, CMD_SHEET_RIGHT,
    CMD_CHART, CMD_CH_COLUMN, CMD_CH_BAR, CMD_CH_LINE, CMD_CH_AREA, CMD_CH_PIE, CMD_CH_POINTS,                /* (as CH_COLUMN and on) */
    CMD_CH_TITLE, CMD_CH_STACKED, CMD_CH_LEGEND, CMD_CH_TURN, CMD_CH_DELETE,
};

/* ── the cells (grid.c) ── */
typedef struct { int r, c, r2, c2, top, left; } view_t;                /* the active cell, the other corner of what is chosen, the first ones in view */
extern view_t V[SHEETS_MAX];
#define SEL_ALL_ROWS(a) ((a).r0 == 0 && (a).r1 == ROWS_MAX - 1)
#define SEL_ALL_COLS(a) ((a).c0 == 0 && (a).c1 == COLS_MAX - 1)

area_t chosen(void);                     /* in the sheet in view */
int    one_chosen(area_t a);             /* a cell, or cells made one */
void   grid_choose(int r, int c, int r2, int c2, int show);            /* show: and scrolled to */
void   grid_show(int r, int c);
void   grid_move(int dr, int dc, int extend, int jump);                /* jump: to the end of what is there (Ctrl) */
void   grid_page(int dir, int extend);
void   grid_scroll(int rows, int cols);
void   grid_layout(void);                /* which rows and columns are in view: before the rest */
int    grid_cell_at(int x, int y, int* r, int* c);                     /* 1; clamped: 0 it is outside the cells */
int    grid_rect(int r, int c, int* x, int* y, int* w, int* h);        /* 0: not in view */
void   grid_draw(void);
int    grid_down(int x, int y, int shift, int twice);                  /* the left button: 1 it was in the grid */
void   grid_drag(int x, int y);
void   grid_up(void);
int    grid_busy(void);                  /* the button is held on it: call grid_drag again and again (it scrolls) */
int    grid_menu(int x, int y);          /* the right button: 1 */
void   grid_fit(int c);                  /* a column as wide as what is in it */
int    grid_cursor(int x, int y);        /* 1: a border that can be dragged */
int    grid_place(int r, int c, int* x, int* y, int* x0, int* y0);     /* a cell's corner, in view or not; what is right of x0 and below y0 can be seen: 0 it is far away */
int    grid_left(void);                  /* where the cells begin */
void   grid_frame(area_t a, uint32_t color);

/* ── charts (charts.c) ── one may be chosen: keys and commands are for it then */
extern field_t g_title;                  /* its title, while it is being typed */
int    chart_on(void);                   /* its number, -1 none */
void   chart_leave(void);
void   charts_draw(void);                /* over the cells */
void   charts_tip(void);                 /* what is under the mouse, over all */
void   charts_stale(void);               /* the language is another one */
int    chart_title_box(int* x, int* y, int* w);                        /* where its title is typed: 0 not in view */
void   chart_titled(int keep);
int    charts_down(int x, int y, int twice);                           /* 1: it was on one */
int    charts_busy(void);
void   charts_drag(int x, int y);
void   charts_up(void);
void   charts_over(int x, int y);
int    charts_menu(int x, int y);
int    chart_do(int cmd);                /* 1: the command was for a chart */
int    chart_off(int cmd), chart_is(int cmd);
int    chart_key(int k, int mods, int code);
/* ... and what it asks main.c for */
area_t table_around(void);               /* what is chosen, or all around the active cell */
void   copy_cells(area_t a, int cut);    /* to the clipboard */
int    copied_here(void);                /* what the clipboard has is from here */

/* ── what is typed (edit.c) ── */
extern int g_edit;                       /* 0 not, 1 typed over the cell (arrows end it), 2 within it (F2) */
void   edit_begin(int how, const char* text);                          /* text NULL: what the cell has */
int    edit_end(int keep);               /* 0: a formula that cannot be read - it stays open */
void   edit_key(int k, int mods);
int    edit_down(int x, int y, int shift);                             /* a click in one of its fields, or on a suggestion: 1 */
void   edit_drag(int x, int y);
void   edit_draw_bar(void);              /* in the bar at the top */
void   edit_draw_cell(void);             /* and over the cell, with what it suggests */
int    edit_points(void);                /* a cell clicked now goes into the formula */
void   edit_point(int r, int c, int r2, int c2);
int    edit_refs(area_t* out, uint32_t* color, int max);               /* the cells the formula speaks of, in this sheet */
void   edit_text(const char* s);         /* typed at the cursor */
const char* edit_now(int* at);

#endif
