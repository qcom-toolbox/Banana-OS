/* SPDX-License-Identifier: GPL-3.0-or-later */
/* For writer_pdf.c and sheets_pdf.c: the system's fonts from fonts/, and a
 * text's width as the system measures it (gui/font.c) */
#include "../../apps/office/pdf.h"
#include "../../gui/ttf.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void* kmalloc(size_t n) { return malloc(n); }
void* krealloc(void* p, size_t n) { return realloc(p, n); }
void  kfree(void* p) { free(p); }

static const char* g_fonts;
static uint8_t* font_from(int face, size_t* n) {
    static const char* const NAMES[] = { "DejaVuSans", "DejaVuSans-Bold", "DejaVuSansMono", "DejaVuSansMono-Bold", "NotoEmoji-Regular", "DroidSansFallbackFull", "NanumGothic-Regular" };
    char path[600], err[200];
    if (face >= 7) return NULL;
    snprintf(path, sizeof(path), "%s/%s.ttf", g_fonts, NAMES[face]);
    return file_read(path, n, err, sizeof(err));
}
static ttf_t g_f[7];
static void fonts_from(const char* dir) {
    g_fonts = dir;
    pdf_font = font_from;
    for (int i = 0; i < 7; i++) { size_t n; uint8_t* d = font_from(i, &n); if (!d || ttf_init(&g_f[i], d, (uint32_t)n)) { printf("FAIL no font %d in %s\n", i, dir); exit(2); } }
}
static void fonts_done(void) { for (int i = 0; i < 7; i++) free((void*)g_f[i].d); }
static int width_of(int face, int px, const char* s, int n) {
    long long w = 0;
    int before = 0, was = -1;
    for (int i = 0; i < n; ) {
        unsigned c = (unsigned char)s[i], k = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4, u = k == 1 ? c : c & (0x7Fu >> k);
        for (unsigned j = 1; j < k; j++) u = u << 6 | ((unsigned char)s[i + (int)j] & 63u);
        int f = face, g = ttf_glyph(&g_f[f], u);
        for (int o = 0; !g && o < 7; o++) if ((g = ttf_glyph(&g_f[o], u))) f = o;
        w += ((ttf_advance(&g_f[f], g) + (before && was == f ? ttf_kern(&g_f[f], before, g) : 0)) * px * 64 + g_f[f].upem / 2) / g_f[f].upem;
        before = g;
        was = f;
        i += (int)k;
    }
    return (int)((w + 32) / 64);
}
static void height_of(int face, int px, int* above, int* line) { const ttf_t* f = &g_f[face]; *above = (f->ascent * px + f->upem - 1) / f->upem; *line = *above + (-f->descent * px + f->upem - 1) / f->upem; }
