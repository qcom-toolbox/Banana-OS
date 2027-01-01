/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What files.c and xlsx.c share */
#ifndef SHEETS_FILES_H
#define SHEETS_FILES_H
#include "book.h"
#include "../office/pack.h"

int    xlsx_load(book_t** out, const uint8_t* d, size_t n, char* err, size_t cap);
int    xlsx_text(book_t* b, out_t* o);

int    rel_target(const char* rels, size_t n, const char* id, const char* type, const char* file, char* out, size_t cap);              /* where an entry of file's .rels leads: 1 */
void   rels_of(const char* file, char* out, size_t cap);               /* "xl/a/_rels/b.xml.rels" of "xl/a/b.xml" */

/* the charts of .xlsx files (xchart.c) */
typedef struct { book_t* b; const zip_t* z; const uint32_t* theme; void (*lose)(void* who, const char* what); void* who; } charts_in_t;
void   charts_read(charts_in_t* in, int s, const char* path);         /* those of a sheet's drawing */
void   drawing_write(out_t* o, const sheet_t* s);
void   chart_write(out_t* o, book_t* b, const chart_t* c);

/* all its sheets on paper (paper.c); how wide a text is, how high the letters are: the program says */
int    book_pdf(book_t* b, const char* path, char* err, size_t cap);
extern int  (*paper_width)(int bold, int px, const char* s, int n);
extern void (*paper_tall)(int px, int* above, int* line);
#endif
