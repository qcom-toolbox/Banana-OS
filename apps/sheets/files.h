/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What files.c and xlsx.c share */
#ifndef SHEETS_FILES_H
#define SHEETS_FILES_H
#include "book.h"
#include "../office/pack.h"

int    xlsx_load(book_t** out, const uint8_t* d, size_t n, char* err, size_t cap);
int    xlsx_text(book_t* b, out_t* o);
#endif
