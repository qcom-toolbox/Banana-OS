/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef NAMEORDER_H
#define NAMEORDER_H

#include "kstring.h"

/* files' names in the order a person expects: capitals or not, and numbers by
 * their value ("note 9" before "note 10"). <0, 0 or >0 */
static inline int name_order(const char* a, const char* b) {
    const char *s = a, *t = b;
    while (*s && *t) {
        if (*s >= '0' && *s <= '9' && *t >= '0' && *t <= '9') {
            int m = 0, n = 0;
            while (*s == '0') s++;
            while (*t == '0') t++;
            while (s[m] >= '0' && s[m] <= '9') m++;
            while (t[n] >= '0' && t[n] <= '9') n++;
            if (m != n) return m - n;
            for (; m; m--, s++, t++) if (*s != *t) return *s - *t;
            continue;
        }
        int c = (unsigned char)*s, d = (unsigned char)*t;
        if (c >= 'A' && c <= 'Z') c += 32;
        if (d >= 'A' && d <= 'Z') d += 32;
        if (c != d) return c - d;
        s++; t++;
    }
    return *s ? 1 : *t ? -1 : strcmp(a, b);                          /* (1 and 01: always in the same order) */
}

#endif
