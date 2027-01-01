/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Where everything of a document is: lines, pages (layout.c). In 1/96 inch,
 * measured with the letters as they are at 100%: what is on a line does not
 * depend on how large it is shown */
#ifndef WRITER_LAYOUT_H
#define WRITER_LAYOUT_H
#include "doc.h"

enum { FACE_SANS, FACE_BOLD, FACE_MONO, FACE_MONO_BOLD };
/* the window's (or a test's): a text's width, a face's height */
extern int  (*lay_width)(int face, int px, const char* s, int n);
extern void (*lay_face)(int face, int px, int* above, int* line);

typedef struct { int from, to, y, h, base, x, w, room, gaps; } line_t; /* bytes; top, height and letters' foot in the paragraph; where it begins, its width; room: to share between its gaps (justified) */
typedef struct lay { int width; uint32_t key; line_t* l; int n, h; } lay_t;

typedef struct { int p, l0, l1, page, x, y; int cx0, cx1; } slot_t;    /* lines l0..l1 - 1 of a paragraph: the left of its column and the top of line l0, on a page; cx0..cx1: its cell, or the page's width */
typedef struct { int page, x, y, h, table, row; } row_t;               /* of a table */
typedef struct {
    slot_t* s; int ns, scap;
    row_t*  r; int nr, rcap;
    int*    page; int pages, pcap;                                     /* each one's height */
    int*    num; int* first; int ncap;                                 /* of each paragraph: its number in its list; its first slot */
    uint32_t now; const doc_t* of;
} view_t;

/* a piece of a line, all alike: drawn at once */
typedef struct { int from, to, x, w; look_t look; int px, face, up; } frag_t;      /* x: from the paragraph's left; up: above the line's foot */

void  lay_doc(view_t* v, const doc_t* d);                              /* again if the document changed */
void  lay_end(view_t* v);
int   lay_frags(const doc_t* d, const para_t* p, const line_t* l, frag_t* f, int max);
style_t lay_style(const doc_t* d, const para_t* p);
int   lay_left(const doc_t* d, const para_t* p);                       /* its indent */
void  lay_label(const doc_t* d, const view_t* v, int p, char* t, size_t cap);                                                  /* "3.", "b." or a bullet */
int   lay_px(const doc_t* d, const para_t* p, const look_t* l, int* face);

typedef struct { int page, x, y, h, slot, line; } spot_t;
spot_t lay_find(const view_t* v, const doc_t* d, pos_t at, int end);   /* the cursor; end: at a line's end rather than at the next one's start */
pos_t lay_hit(const view_t* v, const doc_t* d, int page, int x, int y, int* end);
pos_t lay_updown(const view_t* v, const doc_t* d, pos_t at, int is_end, int x, int dir, int* end);                            /* a line up or down, at x */
pos_t lay_edge(const view_t* v, const doc_t* d, pos_t at, int is_end, int right, int* end);                                    /* the line's start or end */
#define CELL_X 7
#define CELL_Y 3
#endif
