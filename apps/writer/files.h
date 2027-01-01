/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Documents' files: .docx (docx.c), text (files.c) */
#ifndef WRITER_FILES_H
#define WRITER_FILES_H
#include "doc.h"
#include "../office/pack.h"

/* *out: a new document, doc_free() it; on failure err says why, in words for
 * the person */
int  doc_load(doc_t** out, const char* path, char* err, size_t cap);
int  doc_save(doc_t* d, const char* path, char* err, size_t cap);
int  doc_keeps_looks(const char* path);                              /* this kind of file keeps more than the text */

int  doc_pdf(const doc_t* d, const char* path, char* err, size_t cap);   /* as it is on paper (print.c) */

int  docx_load(doc_t** out, const uint8_t* d, size_t n, char* err, size_t cap);
int  docx_text(doc_t* d, out_t* o);
/* a picture's kind ("png", "jpg", "gif", "bmp"; NULL: another) and its size */
const char* image_kind(const uint8_t* d, size_t n, int* w, int* h);
#endif
