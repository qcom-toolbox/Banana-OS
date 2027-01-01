/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Files of the office programs: bytes put together, ZIP, XML (pack.c) */
#ifndef OFFICE_PACK_H
#define OFFICE_PACK_H
#include <stddef.h>
#include <stdint.h>

#define FILE_MOST (512u << 20)

typedef struct { char* s; size_t n, cap; } out_t;
void   put_n(out_t* o, const void* s, size_t n);
void   put_s(out_t* o, const char* s);
void   put_char(out_t* o, uint32_t c);                               /* as UTF-8 */
double num_in(const char* s);
void   num_out(double v, char* t, size_t cap);

typedef struct { const uint8_t* d; size_t n, dir; int files; } zip_t;
int    zip_open(zip_t* z, const uint8_t* d, size_t n);
int    zip_next(const zip_t* z, size_t* at, char* name, size_t cap, size_t* entry);
char*  zip_take(const zip_t* z, const char* name, size_t* n);
typedef struct { out_t o, dir; int files; } zipw_t;
int    zip_put(zipw_t* z, const char* name, const out_t* what);
void   zip_end(zipw_t* z);                                           /* z->o: the file */


/* XML, piece by piece: each xml_next() is a tag, its end, or a text between */
enum { X_END, X_OPEN, X_CLOSE, X_TEXT };
typedef struct {
    const char* p; const char* e;
    const char* name; size_t n;      /* of a tag, without its prefix; a text */
    const char* at; size_t an;       /* its attributes */
    int empty;                       /* <this/>: an X_CLOSE follows it all the same */
    int raw, pending;
} xml_t;
xml_t  xml(const char* s, size_t n);
int    xml_next(xml_t* x);
int    xml_is(const xml_t* x, const char* name);                     /* this tag (whatever its prefix) */
void   xml_text(out_t* o, const char* s, size_t n, int esc);         /* &lt; and the like; esc: _x000D_ too (as Excel writes what XML cannot say) */
int    xml_attr(const xml_t* x, const char* want, char* t, size_t cap);
int    xml_attr_int(const xml_t* x, const char* want, int none);
double xml_attr_num(const xml_t* x, const char* want, double none);
int    xml_attr_round(const xml_t* x, const char* want, double scale);  /* times `scale`, 0: it is not there */
int    xml_attr_yes(const xml_t* x, const char* want, int none);
void   put_esc(out_t* o, const char* s);                             /* as XML has it */
void   put_f(out_t* o, const char* f, ...) __attribute__((format(printf, 2, 3)));

/* ── files ── */
char*    as_utf8(const uint8_t* d, size_t n, size_t* len);           /* a text file's letters, whatever they are in */
uint8_t* file_read(const char* path, size_t* n, char* err, size_t cap);      /* NULL: err says why */
int      file_write(const char* path, const void* d, size_t n, char* err, size_t cap);
#endif
