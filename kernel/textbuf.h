/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef TEXTBUF_H
#define TEXTBUF_H

/* A text of lines in a buffer of fixed size (cut when it is full): what the
 * drivers say of themselves, for /proc (kernel/procfs.c) and, on the 32-bit
 * system, the shell. */
typedef struct { char* b; int n, cap; } textbuf_t;

static inline void tb_line(textbuf_t* t, const char* s) {
    if (t->cap - t->n < 2) return;
    while (*s && t->n < t->cap - 2) t->b[t->n++] = *s++;
    t->b[t->n++] = '\n';
    t->b[t->n] = 0;
}

/* the same, without the end of the line */
static inline void tb_put(textbuf_t* t, const char* s) {
    while (*s && t->n < t->cap - 1) t->b[t->n++] = *s++;
    t->b[t->n] = 0;
}

#endif
