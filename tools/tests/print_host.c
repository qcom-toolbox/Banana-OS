/* SPDX-License-Identifier: GPL-3.0-or-later */
/* For tools/test_print.py: lp on another system, with the fonts of $FONTS */
#include "../../apps/office/pdf.h"
#include <stdio.h>
#include <stdlib.h>

void* kmalloc(size_t n) { return malloc(n); }
void* krealloc(void* p, size_t n) { return realloc(p, n); }
void  kfree(void* p) { free(p); }

uint8_t* system_font(int face, size_t* n) {
    static const char* const NAMES[] = { "DejaVuSans", "DejaVuSans-Bold", "DejaVuSansMono", "DejaVuSansMono-Bold", "NotoEmoji-Regular", "DroidSansFallbackFull", "NanumGothic-Regular" };
    char path[600], err[200];
    if (face >= 7) return NULL;
    snprintf(path, sizeof(path), "%s/%s.ttf", getenv("FONTS"), NAMES[face]);
    return file_read(path, n, err, sizeof(err));
}
