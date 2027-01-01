/* SPDX-License-Identifier: GPL-3.0-or-later */
/* PDF files (pdf.c): pages of text, boxes, pictures and links. Places are in
 * 1/96 inch from a page's top left corner */
#ifndef OFFICE_PDF_H
#define OFFICE_PDF_H
#include "pack.h"

enum { PDF_SANS, PDF_BOLD, PDF_MONO, PDF_MONO_BOLD, PDF_FACES = 24 };
/* a font's file, malloc'd: of one of the four above, or - from PDF_MONO_BOLD + 1
 * on - of the next one of all there are, for letters the four lack; NULL: none */
extern uint8_t* (*pdf_font)(int face, size_t* n);

typedef struct pdf pdf_t;
pdf_t* pdf_new(void);
void   pdf_page(pdf_t* p, int w, int h);                             /* the next one: what follows is on it */
void   pdf_box(pdf_t* p, double x, double y, double w, double h, uint32_t color);
void   pdf_shape(pdf_t* p, const double* xy, int n, uint32_t color); /* filled: n corners, each at x, y */
void   pdf_line(pdf_t* p, const double* xy, int n, double wide, uint32_t color);      /* through n points, round at its ends and bends */
/* n bytes of UTF-8 with the letters' foot there, px high */
void   pdf_text(pdf_t* p, int face, double px, double x, double foot, const char* s, int n, int italic, uint32_t color);
int    pdf_jpeg(pdf_t* p, const uint8_t* d, size_t n);               /* a picture: its number; 0: not one that can be taken as it is */
int    pdf_pixels(pdf_t* p, const uint32_t* px, int w, int h);       /* 0xRRGGBB each */
void   pdf_picture(pdf_t* p, int picture, double x, double y, double w, double h);
/* what follows shows only inside, until pdf_unclip() */
void   pdf_clip(pdf_t* p, double x, double y, double w, double h);
void   pdf_unclip(pdf_t* p);
void   pdf_link(pdf_t* p, double x, double y, double w, double h, const char* to);
void   pdf_mark(pdf_t* p, int level, double y, const char* title, int n);      /* a heading, for the list of contents beside the pages; level from 0 */
/* the file, and p is gone; title and time may be NULL and 0: -1 no memory */
int    pdf_end(pdf_t* p, const char* title, const char* program, long long time, out_t* o);

/* the system's fonts, for pdf_font (pdffont.c) */
uint8_t* system_font(int face, size_t* n);
#endif
