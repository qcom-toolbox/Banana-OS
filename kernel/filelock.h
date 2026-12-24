/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef FILELOCK_H
#define FILELOCK_H

#include "types.h"

/* Advisory file locks: flock(2)'s, on the whole file, an open description's
 * (a kfile_t: every descriptor for it, a fork's too, until the last closes);
 * and fcntl(2)'s, on a range of bytes, a process's (F_SETLK: gone when it
 * closes any descriptor of the file) or a description's (F_OFD_SETLK). The
 * two kinds do not see each other, as on Linux. They keep nobody from reading
 * or writing: programs that ask agree among themselves. */

#define FLK_END 0x7FFFFFFFFFFFFFFFull      /* to: however long the file gets */
#define FLK_ANY (-1)                       /* flk_drop: whatever file */

typedef struct {
    int         ranges;                    /* 0: flock's, 1: fcntl's */
    int         excl;                      /* 1: nobody else, 0: shared */
    int64_t     file;                      /* fs/fs.c's index (its links' count as the same), or what stands for something else */
    const void* owner;                     /* the kfile_t, or the process's number */
    int         pid;                       /* the process, 0: a description's */
    uint64_t    from, to;                  /* the first and the last byte */
} flk_t;

/* takes it, over what the owner had there: 0, -11 when someone else has it
 * (*by: the process's number, 0 a description's), -12, -37 (too many) */
int  flk_set(const flk_t* want, int* by);
/* the owner's locks of that kind on file, from..to, go */
void flk_clear(const flk_t* what);
/* the first lock that is in want's way: 1 and *got, or 0 */
int  flk_find(const flk_t* want, flk_t* got);
/* the owner closed the file (FLK_ANY: all it has) */
void flk_drop(const void* owner, int64_t file);
/* process pid waits for one process `on` has (0: no more). flk_circle: `on`
 * waits, itself or through others, for pid (EDEADLK) */
void flk_waits(int pid, int on);
int  flk_circle(int pid, int on);
int  flk_count(void);                      /* locks there are (tests) */

#endif
