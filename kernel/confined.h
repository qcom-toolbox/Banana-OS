/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef CONFINED_H
#define CONFINED_H
/* What a program keeps of its user's rights once it has given up the rest for
 * good (the system call `confine`, docs/SECURITY.md): a program that reads what
 * strangers wrote - a web page, a picture - asks for this before it does, so that
 * whoever takes it over gets no more than that.
 *
 * What it keeps is a list of paths and BANANA_KEEP_* bits (banana_api.h). Its
 * children have the same, through fork and exec; it can only give up more: each
 * time adds a level, and every level must agree. Nobody takes it back.
 *
 * The paths are looked at with the rights of each file (fs/fs.c: fs_cred_t's
 * `only`), what it may call in kernel/app.c (confine_denies). */
#include "types.h"

#define CONFINE_RULES 64           /* paths a program may name at once */
#define CONFINE_TEXT  (16u << 10)  /* ... and how long all of them are */
#define CONFINE_DEEP  16           /* how often it may give up more */

typedef struct confine_rule { const char* path; uint16_t len; uint8_t may; } confine_rule_t;   /* ("/": no length) */
typedef struct confine {
    struct confine* up;            /* what it had given up before */
    volatile uint32_t refs;
    volatile uint32_t said;        /* how many refusals the log has */
    uint32_t keep, deep;
    uint32_t n;
    confine_rule_t rule[];
} confine_t;

/* May what is at path (absolute, as the file system has it: no link, no "..")
 * be read (want 4), written (2), run (1)? 0: is it known at all - a folder on the
 * way to a path of the list is, what is in it is not */
static inline int confine_path(const confine_t* c, const char* path, uint32_t want) {
    for (; c; c = c->up) {
        uint32_t got = 0, near = 0;
        for (uint32_t i = 0; i < c->n && !near; i++) {
            const char* r = c->rule[i].path;
            uint32_t l = c->rule[i].len, k = 0;
            while (k < l && path[k] == r[k]) k++;
            if (k == l && (!path[k] || path[k] == '/')) { got |= c->rule[i].may; near = !want; }
            else if (!want && !path[k] && (r[k] == '/' || (k == 1 && path[0] == '/'))) near = 1;
        }
        if (want ? (got & want) != want : !near) return 0;
    }
    return 1;
}

/* A level more over up (NULL: the first): keep, and `rules`, len bytes of
 * NUL-ended texts, each 'r' (read), 'x' (read and run) or 'w' (read and write) and
 * an absolute path. Its references: one, and up's goes into it. NULL: *err */
confine_t* confine_new(confine_t* up, uint32_t keep, const char* rules, uint32_t len, int* err);
confine_t* confine_ref(confine_t* c);
void       confine_put(confine_t* c);
int        confine_selftest(void);
#endif
