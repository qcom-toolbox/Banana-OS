/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A document: paragraphs one after the other, those of a table's cells too
 * (each says which cell it is in). A paragraph is never changed once made:
 * an edit puts others in its place, and undo has the old ones back.
 * doc.c: editing; layout.c: lines and pages; docx.c, files.c: its files */
#ifndef WRITER_DOC_H
#define WRITER_DOC_H
#include <stddef.h>
#include <stdint.h>

#define NO_COLOR 0xFFFFFFFFu

/* ── how letters look ── */
enum { TF_BOLD = 1, TF_ITALIC = 2, TF_UNDERLINE = 4, TF_STRIKE = 8, TF_MONO = 16, TF_SUPER = 32, TF_SUB = 64, TF_NO_BOLD = 128, TF_NO_ITALIC = 256 };      /* (the last two: where the style has it) */
typedef struct {
    uint16_t flags;
    uint16_t size;               /* half points; 0: the style's */
    uint32_t color, mark;        /* NO_COLOR: the style's, none */
    uint16_t link;               /* d->link[link - 1]; 0 none */
    uint16_t image;              /* the one U+FFFC stands for: d->image[image - 1] */
} look_t;
typedef struct { int end; look_t look; } run_t;                       /* up to byte `end` */

/* ── how a paragraph does ── */
enum { PS_NORMAL, PS_TITLE, PS_SUBTITLE, PS_H1, PS_H2, PS_H3, PS_H4, PS_QUOTE, PS_CODE, PS_STYLES };
enum { PA_AUTO, PA_LEFT, PA_CENTER, PA_RIGHT, PA_JUSTIFY };
enum { PL_NONE, PL_BULLET, PL_NUMBER, PL_LETTER, PL_ROMAN, PL_ULETTER, PL_UROMAN, PL_KINDS };
#define LEVELS 9
typedef struct {
    uint8_t  style, align, list, level;
    uint8_t  new_page;           /* begins a page */
    uint8_t  line;               /* a line's height in 1/20 of a usual one: 20, 30, 40; 0 the style's */
    uint8_t  indent;             /* in half centimetres */
    uint16_t num;                /* which list: those of one go on counting */
    uint16_t table, row, col;    /* d->table[table - 1]; 0 in none */
} shape_t;
typedef struct para {
    int          refs;
    shape_t      s;
    int          n, nr;          /* bytes; runs, at least one (of an empty one: what is typed there looks so) */
    run_t*       r;
    struct lay*  lay;            /* its lines (layout.c) */
    char         t[];            /* UTF-8, and a 0; U+2028: a line ends there, the paragraph does not */
} para_t;

typedef struct { uint16_t size, flags; uint32_t color; uint16_t before, after; uint8_t line, align, indent; } style_t;      /* before, after: 1/20 pt */
typedef struct { int cols; uint16_t w[63]; uint8_t lines; } table_t;  /* columns' widths, 1/96 inch; lines: drawn around the cells */
typedef struct { uint8_t* d; size_t n; char kind[8]; int w, h, of; } image_t;                                                 /* the file; w, h: as shown, 1/96 inch; of: the one whose file it is, in another size (0 its own) */

typedef struct { int p, o; } pos_t;                                   /* paragraph, byte */
typedef struct undo undo_t;
typedef struct {
    para_t** p;  int n, cap;
    style_t  st[PS_STYLES];
    table_t* table; int ntable;
    image_t* image; int nimage;
    char**   link;  int nlink;
    int      nums;               /* lists numbered so far */
    int      page_w, page_h, left, right, top, bottom;               /* 1/96 inch */
    undo_t  *undo, *redo, *group;
    int      ids, saved, other;                                       /* each undo has a number: the last one's when it was saved; other: changed beside them */
    int      depth, dirty;
    uint32_t now;                /* goes up with each change */
    char     font[64];           /* the letters it asks for: kept for who has them */
    char     lost[240];          /* what its file has that is not kept: "footnotes, comments" */
} doc_t;

extern const char* const STYLE_NAME[PS_STYLES];

doc_t*  doc_new(void);
void    doc_free(doc_t* d);
style_t doc_style(int style);                                          /* as it is in a new document */

/* made in a row, for a file being read: nothing to undo */
typedef struct { char* t; int n, cap; run_t* r; int nr, rcap; } build_t;
void    build_add(build_t* b, const char* s, int n, look_t l);
para_t* build_done(build_t* b, shape_t s, look_t empty);              /* and b is empty again */
void    doc_append(doc_t* d, para_t* p);
int     doc_add_table(doc_t* d, int cols, const uint16_t* w, int lines);                                                     /* its number, for shape_t.table */
int     doc_add_image(doc_t* d, const void* data, size_t n, const char* kind, int w, int h);                                 /* ... for look_t.image */
int     doc_add_link(doc_t* d, const char* to);
void    doc_clear(doc_t* d);                                          /* no paragraph at all: until doc_tidy() */
void    doc_forget(doc_t* d);                                         /* nothing to undo any more */
void    doc_tidy(doc_t* d);                                            /* what must hold: a paragraph at the end and between tables */

/* ── editing ── (several between begin and end: one undo) */
void    doc_begin(doc_t* d, pos_t at);
void    doc_end(doc_t* d, pos_t at);
look_t  doc_look(const doc_t* d, pos_t at);                            /* of what is typed there */
look_t  doc_look_of(const para_t* p, int o);                           /* of the letter at o */
pos_t   doc_type(doc_t* d, pos_t at, const char* s, int n, look_t l);  /* with \n: paragraphs */
pos_t   doc_enter(doc_t* d, pos_t at);                                 /* the key: a list ends, a title is over */
pos_t   doc_erase(doc_t* d, pos_t a, pos_t b);
enum { L_FLAG_ON, L_FLAG_OFF, L_SIZE, L_COLOR, L_MARK, L_LINK, L_PLAIN, L_IMAGE };
void    doc_set_look(doc_t* d, pos_t a, pos_t b, int what, uint32_t v);
void    doc_relook(look_t* l, int what, uint32_t v, int flags);        /* ... one; flags: its style's */
enum { S_STYLE, S_ALIGN, S_LIST, S_LEVEL, S_PAGE, S_LINE, S_INDENT };
void    doc_set_shape(doc_t* d, int from, int to, int what, int v);    /* S_LEVEL, S_INDENT: by v */
int     doc_undo(doc_t* d, pos_t* at);
int     doc_redo(doc_t* d, pos_t* at);
void    doc_saved(doc_t* d);                                          /* it is in its file as it is now: not dirty, also when undo comes back here */
void    doc_touched(doc_t* d);                                        /* changed, and undo does not know */
doc_t*  doc_clip(const doc_t* d, pos_t a, pos_t b);
pos_t   doc_paste(doc_t* d, pos_t at, const doc_t* what);
char*   doc_text(const doc_t* d, pos_t a, pos_t b, size_t* n);
pos_t   doc_new_table(doc_t* d, pos_t at, int rows, int cols, int width);
enum { T_ROW_ABOVE, T_ROW_BELOW, T_COL_LEFT, T_COL_RIGHT, T_DEL_ROW, T_DEL_COL, T_DEL_TABLE, T_LINES };
pos_t   doc_edit_table(doc_t* d, pos_t at, int what);
int     doc_rows(const doc_t* d, int p, int* first, int* last);        /* of the table p is in: how many, and its paragraphs */
pos_t   doc_image(doc_t* d, pos_t at, int image);
void    doc_resize(doc_t* d, pos_t at, int w, int h);                  /* the picture there */

/* ── going through it ── */
int     pos_cmp(pos_t a, pos_t b);
pos_t   doc_last(const doc_t* d);
pos_t   doc_step(const doc_t* d, pos_t at, int by, int words);         /* a letter, or a word, on or back */
void    doc_word(const doc_t* d, pos_t at, pos_t* a, pos_t* b);        /* around it */
int     doc_find(const doc_t* d, pos_t from, const char* what, pos_t* a, pos_t* b);                                           /* from there on, and from the top again */
void    doc_count(const doc_t* d, int* words, int* letters);
int     same_look(const look_t* a, const look_t* b);
int     doc_flags(const doc_t* d, const para_t* p, const look_t* l);   /* bold and so on, the style's too */
int     doc_clean(char* s, int n);                                     /* what comes from elsewhere: only UTF-8, \n and \t; its new length */
#define LINE_END "\xE2\x80\xA8"
#endif
