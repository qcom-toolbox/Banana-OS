/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Charts (chart.c): made of a table, and drawn with a pen - the window's
 * (charts.c) or a PDF's (paper.c). Plain C, as book.h's */
#ifndef SHEETS_CHART_H
#define SHEETS_CHART_H
#include "book.h"

/* a chart of the table in a: 0; -1 it has no numbers. across: 1 each row is a
 * series, 0 each column, -1 as it has fewer of them */
int  chart_of(book_t* b, area_t a, int kind, int across, chart_t* out);
int  chart_cells(const chart_t* c, area_t* all);                     /* all it is made of: 0; -1 not one table */
int  chart_across(const chart_t* c);                                 /* 1: its series are rows */
uint32_t chart_hue(int i, int dark);                                 /* of the i-th series without a colour of its own */

/* places are in 1/96 inch from the chart's corner, downwards */
typedef struct pen pen_t;
struct pen {
    void (*shape)(pen_t* p, const double* xy, int n, uint32_t c);              /* filled: n corners */
    void (*line)(pen_t* p, const double* xy, int n, double wide, uint32_t c);  /* through n points, round at its ends and bends */
    void (*text)(pen_t* p, double x, double foot, const char* s, int bold, int px, uint32_t c);
    int  (*width)(int bold, int px, const char* s, int n);
    uint32_t paper, ink, dim, grid;
    int  dark;                                                       /* the paper is */
};
/* what is under a place of it, for the box beside the mouse */
typedef struct { double x, y; int n; char head[120], line[8][160]; uint32_t hue[8]; } hit_t;
void chart_draw(book_t* b, const chart_t* c, int w, int h, pen_t* p);
int  chart_hit(book_t* b, const chart_t* c, int w, int h, pen_t* p, hit_t* hit);     /* x and y say where: 1 something is */
extern const char* (*chart_word)(const char* s);                     /* "Series", "Other" ... in the person's language */
#endif
