/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef CTL_H
#define CTL_H

#include "textbuf.h"
#include "types.h"

/* What the last orders written to a /proc file said, by the process that
 * gave them: it reads the same file for its answer (deskctl.c, hwctl.c). */
#define CTL_ANSWERS 16
typedef struct {
    struct { int pid; uint32_t used; char* text; } said[CTL_ANSWERS];
    uint32_t tick;
} ctl_t;

/* text (kmalloc'ed) is the calling process's answer now: kept in its size,
 * the oldest one makes room */
void ctl_keep(ctl_t* c, char* text);
void ctl_answer(ctl_t* c, textbuf_t* tb);       /* the calling process's */

#endif
