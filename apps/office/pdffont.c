/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The system's fonts for a PDF (pdf.h): /proc/fonts has each one's file, the
 * four by what they are for, then all there are, 0, 1, 2 ... */
#include "pdf.h"
#include <stdio.h>
#include <stdlib.h>

uint8_t* system_font(int face, size_t* n) {
    static const char* const NAMES[] = { "sans", "sans-bold", "mono", "mono-bold" };
    char path[40];
    size_t cap = 1 << 20, k;
    if (face < 4) snprintf(path, sizeof(path), "/proc/fonts/%s", NAMES[face]); else snprintf(path, sizeof(path), "/proc/fonts/%d", face - 4);
    FILE* f = fopen(path, "rb");
    uint8_t* d = f ? malloc(cap) : NULL;
    for (*n = 0; d && (k = fread(d + *n, 1, cap - *n, f)) > 0; ) {
        uint8_t* more;
        if ((*n += k) < cap) continue;
        if (!(more = realloc(d, cap *= 2))) free(d);
        d = more;
    }
    if (f) fclose(f);
    return d;
}
