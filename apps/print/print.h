/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Printing: the printers people know (printers.c), what one of them can do and
 * a document sent to it (job.c), and files made into PDFs for it (topdf.c), or
 * into pictures of their pages (raster.c).
 * For `lp` and its like (main.c). */
#ifndef PRINT_PRINT_H
#define PRINT_PRINT_H
#include "ipp.h"
#include "mdns.h"
#include <stdio.h>

/* ── the printers: ~/.config/printers.conf, then everybody's /etc/printers.conf ── */
#define PRINTERS_MAX 64
typedef struct { char name[64], uri[420]; int mine; } printer_t;
typedef struct { printer_t p[PRINTERS_MAX]; int n; char usual[64]; } printers_t;       /* usual: the one meant when none is named */
void printers_read(printers_t* l);
/* changed in the user's own file, root's in everybody's: 0, or -1 and why */
int  printers_add(const char* name, const char* uri, char* err, size_t cap);
int  printers_remove(const char* name, char* err, size_t cap);
int  printers_usual(const char* name, char* err, size_t cap);
int  printer_name_ok(const char* s);
void printer_name(const found_t* f, char* out, size_t cap);          /* one for a printer that was found: "HP_LaserJet_4" */
/* the one meant by a name or an address, or (want NULL) by LPDEST, PRINTER, the
 * usual one, the only one there is: 0, or -1 and why */
int  printer_choose(const char* want, printer_t* p, char* err, size_t cap);

/* ── what a printer says of itself ── */
enum { F_PDF = 1, F_JPEG = 2, F_TEXT = 4, F_PS = 8, F_PWG = 16, F_URF = 32, F_ANY = 64 };
/* pictures of pages, as it takes them: colors: 1 gray, 2 colors; back: how the
 * other side of a sheet comes, 0 as the first, 1 flipped, 2 rotated, 3 rotated
 * when it is turned along the short edge */
typedef struct { int n, dpi[8], colors, back; } raster_t;
typedef struct {
    int  state;                                          /* 3 idle, 4 printing, 5 stopped */
    int  refuses, jobs, formats, color, copies, create;  /* create: jobs of several documents */
    int  long_edge, short_edge;                          /* it prints on both sides */
    char info[128], make[128], where[128];
    char reasons[256];                                   /* "media-empty, toner-low", or "" */
    char paper[96];                                      /* the one in it: "iso_a4_210x297mm" */
    raster_t pwg, urf;
} caps_t;
int  printer_ask(const char* uri, caps_t* c, char* err, size_t cap);
const char* reason_text(const char* reason, char* out, size_t cap);  /* "media-empty-error" as people say it */

/* ── jobs ── */
#define OPTIONS_MAX 24
typedef struct {
    int  copies, landscape, from, to, quality;           /* quality: 3 draft, 4 normal, 5 high; 0: the printer's */
    int  raw;                                            /* the files as they are, whatever they are */
    int  sides;                                          /* 0 the printer's, 1, 2 along the long edge, 3 along the short one */
    int  color;                                          /* 0 the printer's, 1 color, 2 black and white */
    char paper[96];
    char title[200];
    struct { char name[64], value[128]; } more[OPTIONS_MAX];         /* any other attribute: a keyword or a number */
    int  nmore;
} options_t;
int  option_set(options_t* o, const char* text, char* err, size_t cap);      /* "landscape", "sides=one-sided" ... */
typedef struct { FILE* f; long long size; const char* type; char title[200]; int drawn; } document_t;     /* drawn: pages chosen and turned already */
/* the documents as one job (or one each, when it takes one only): how many jobs, their numbers in ids; -1 and why */
int  job_send(const printer_t* p, const caps_t* c, const options_t* o, document_t* d, int n, int* ids, char* err, size_t cap);
int  job_state(const printer_t* p, int id, char* err, size_t cap);   /* 3 waiting ... 7 cancelled, 8 failed, 9 printed; -1 */
int  job_cancel(const printer_t* p, int id, char* err, size_t cap);
typedef struct { int id, state, kb; char user[64], title[128]; } job_t;
int  jobs_read(const printer_t* p, int mine, int done, job_t* out, int max, char* err, size_t cap);

/* ── a file as something this printer prints ── */
/* d->f is set (the file itself, or a PDF made of it); name: for the title and what goes wrong */
int  document_open(FILE* f, const char* name, const caps_t* c, const options_t* o, document_t* d, char* err, size_t cap);
/* does it print such a file (jpeg: a picture it may take as it is)? 1, 0, or -1: once MuPDF is installed */
int  printer_prints(const caps_t* c, int jpeg);
/* a PDF as pictures of its pages, for a printer that takes those only (raster.c): 0, or -1 and why */
int  raster_can(const caps_t* c);                        /* 1, 0, or -1: once MuPDF is installed */
int  raster_make(document_t* d, const caps_t* c, const options_t* o, char* err, size_t cap);
/* a paper's size in 1/96 inch; A4 for one that is not known */
void paper_size(const char* paper, int* w, int* h);
void paper_hmm(const char* paper, int* w, int* h);       /* (and in 1/100 mm) */
#endif
