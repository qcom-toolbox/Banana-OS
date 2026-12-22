/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef TEXTBUF_H
#define TEXTBUF_H

#include "kstring.h"

/* A text of lines in a buffer of fixed size (cut when it is full): what the
 * drivers say of themselves, for /proc (kernel/procfs.c) and, on the 32-bit
 * system, the shell. */
typedef struct { char* b; int n, cap; } textbuf_t;

static inline void tb_line(textbuf_t* t, const char* s) {
    int len = (int)strlen(s);
    if (t->cap - t->n < 2) return;
    if (len > t->cap - t->n - 2) len = t->cap - t->n - 2;
    memcpy(t->b + t->n, s, (size_t)len);
    t->n += len;
    t->b[t->n++] = '\n';
    t->b[t->n] = 0;
}

#endif
