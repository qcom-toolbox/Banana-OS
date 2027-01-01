/* SPDX-License-Identifier: GPL-3.0-or-later */
/* IPP, which printers speak (RFC 8010, 8011): messages, and an answer's
 * attributes one after the other. ipp:// is HTTP on port 631. */
#ifndef PRINT_IPP_H
#define PRINT_IPP_H

/* what goes wrong is said in the language of the desktop by the window (../printgui, -DPRINT_WORDS), in English by `lp` */
#ifdef PRINT_WORDS
#include "i18n.h"
#else
#define _(s) s
#define N_(s) s
#endif
#include <stddef.h>
#include <stdint.h>

enum { OP_PRINT_JOB = 2, OP_VALIDATE = 4, OP_CREATE_JOB = 5, OP_SEND_DOCUMENT = 6, OP_CANCEL_JOB = 8, OP_JOB = 9, OP_JOBS = 10, OP_PRINTER = 11 };
enum { G_OPERATION = 1, G_JOB = 2, G_END = 3, G_PRINTER = 4, G_UNSUPPORTED = 5 };
enum { T_INTEGER = 0x21, T_BOOLEAN = 0x22, T_ENUM = 0x23, T_RESOLUTION = 0x32, T_RANGE = 0x33, T_COLLECTION = 0x34, T_COLLECTION_END = 0x37, T_TEXT = 0x41,
       T_NAME = 0x42, T_KEYWORD = 0x44, T_URI = 0x45, T_CHARSET = 0x47, T_LANGUAGE = 0x48, T_MIME = 0x49, T_MEMBER = 0x4A };

/* a message being made; bad: there was no memory */
typedef struct { uint8_t* d; size_t n, cap; int bad; } msg_t;
void ipp_begin(msg_t* m, int op, const char* uri, int job);      /* for that printer, and that job of its (0: none) */
void ipp_group(msg_t* m, int group);
void ipp_text(msg_t* m, int tag, const char* name, const char* value);      /* name "": one more value of the last one */
void ipp_int(msg_t* m, int tag, const char* name, int32_t value);           /* (a boolean: one byte) */
void ipp_range(msg_t* m, const char* name, int32_t from, int32_t to);

/* an answer; status: below 0x100 is well */
typedef struct { uint8_t* d; size_t n; int status; } reply_t;
/* asks uri; doc (-1: none), its size bytes follow the message: 0, or -1 and why */
int ipp_ask(const char* uri, msg_t* m, int doc, long long size, reply_t* r, char* err, size_t cap);
const char* ipp_status(int status);                      /* in words */

/* its attributes. path: the name; of a collection's members "name.member" */
typedef struct {
    const uint8_t *p, *end;
    int    group, tag, depth;
    size_t at[8];
    char   path[192];
    const uint8_t* v;                                    /* the value, n bytes */
    size_t n;
} attr_t;
void ipp_first(attr_t* a, const reply_t* r);
int  ipp_next(attr_t* a);                                /* 1, 0 at the end */
int  ipp_is(const attr_t* a, const char* text);          /* its value is that text */
long ipp_number(const attr_t* a, int i);                 /* the i'th 32-bit number in the value */
char* ipp_copy(const attr_t* a, char* out, size_t cap);  /* the value as text */
/* what another says, for a terminal and a file's line: whole letters only, no
 * control characters (the C1 ones too, which some terminals obey), "?" for the rest */
char* text_clean(const uint8_t* s, size_t n, char* out, size_t cap);

/* the parts of an address; path begins with "/": 1, 0 if it is none for a printer */
typedef struct { int tls, port; char host[128], path[256]; } uri_t;
int uri_parse(const char* s, uri_t* u);
#endif
