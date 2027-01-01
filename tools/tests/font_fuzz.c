/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Fonts that lie: gui/ttf.c and what gui/font.c reads of a font file, on this
 * PC with the sanitizers (tools/test_font_fuzz.py). A user can install any
 * .ttf file, and the kernel reads it.
 *   font_fuzz SEED ROUNDS FONT.ttf...
 * The good font draws its letters. Then some of its numbers are changed: the
 * places and lengths of its tables, its map of letters, its glyphs (moved,
 * huge, made of parts that are made of themselves), or the file ends early.
 * Nothing outside the file or a picture is touched, and no letter takes long. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>
#include "../../gui/font8x8.h"
#include "../../gui/ttf.c"
#include "../../gui/font.c"

static uint32_t seed;
static uint32_t R(uint32_t n) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return n ? seed % n : 0; }
static void fail(const char* what, const char* file, unsigned long round) { fprintf(stderr, "FAIL (%s, round %lu): %s\n", file, round, what); abort(); }

static void put(uint8_t* d, uint32_t len, uint32_t o, uint32_t v, int n) { for (int i = 0; i < n; i++) if (o + (uint32_t)i < len && o + (uint32_t)i >= o) d[o + (uint32_t)i] = (uint8_t)(v >> 8 * (n - 1 - i)); }
static uint32_t odd(uint32_t len) {                                   /* a number that is likely to be wrong in an interesting way */
    switch (R(8)) {
    case 0: return R(64);
    case 1: return 0u - 1 - R(64);
    case 2: return len - 1 - R(64);
    case 3: return len + R(64);
    case 4: return 0x7FFFFFFFu + R(3);
    case 5: return 1u << R(32);
    case 6: return R(len);
    default: return R(0) ^ seed;
    }
}
static uint32_t entry(const ttf_t* f, const char* tag) {              /* of the table in the file's list */
    for (uint32_t i = 0; i < u16(f, 4); i++) if (!memcmp(f->d + 12 + i * 16, tag, 4)) return 12 + i * 16;
    return 0;
}
static const uint32_t LETTERS[] = { 'A', 'a', 'g', '0', '%', 0xE9, 0x416, 0x3C9, 0x1F600, 0x4E00, 0xAC00, 0xFFFF, 0x10FFFF };
#define LN (sizeof(LETTERS) / sizeof(*LETTERS))

static void spoil(uint8_t* d, uint32_t* len, const ttf_t* f) {
    static const char* const T[] = { "head", "maxp", "hhea", "cmap", "loca", "glyf", "hmtx", "kern", "name" };
    for (int k = 1 + (int)R(3); k > 0; k--) {
        int g = ttf_glyph(f, LETTERS[R(6)]);
        uint32_t gl, go = glyph_off(f, g, &gl), t = entry(f, T[R(9)]), at;
        switch (R(10)) {
        case 0: if (t) put(d, *len, t + 8, odd(*len), 4); break;      /* where a table is */
        case 1: if (t) put(d, *len, t + 12, odd(*len), 4); break;     /* how long */
        case 2: at = u32(f, t + 8); put(d, *len, at + R(64), odd(*len), 1 + (int)R(4)); break;
        case 3: put(d, *len, f->cmap_sub + R(40), odd(*len), 1 + (int)R(4)); break;
        case 4: put(d, *len, f->loca + (uint32_t)g * (f->loca_long ? 4 : 2), odd(*len), f->loca_long ? 4 : 2); break;
        case 5: case 6: for (int i = 1 + (int)R(6); gl && i > 0; i--) put(d, *len, go + R(gl), R(3) ? R(256) : 0xFF, 1); break;
        case 7: {                                                     /* parts of parts of parts */
            uint32_t o = go, e = go + 1 + R(40000), flags = 0x20 | 1 | 2 | (R(2) ? 0x80 : 8);
            put(d, *len, f->loca + (uint32_t)g * (f->loca_long ? 4 : 2) + (f->loca_long ? 4 : 2), f->loca_long ? e - f->glyf : (e - f->glyf) / 2, f->loca_long ? 4 : 2);
            put(d, *len, o, 0xFFFF, 2);
            for (o += 10; o + 20 < e; ) {
                put(d, *len, o, flags, 2); put(d, *len, o + 2, R(4) ? (uint32_t)g : (uint32_t)ttf_glyph(f, LETTERS[R(6)]), 2);
                put(d, *len, o + 4, R(0) ^ seed, 4); o += 8;
                for (int i = 0; i < (flags & 8 ? 1 : 4); i++, o += 2) put(d, *len, o, R(3) ? 0x7FFF : R(65536), 2);
            }
            break;
        }
        case 8: if (!R(4)) *len = R(*len); break;
        default: put(d, *len, u32(f, entry(f, "head") + 8) + 18, R(2) ? 16 : R(65536), 2); break;      /* very large letters */
        }
    }
}

/* everything the system asks of a font; the letters that were drawn */
static int use(const uint8_t* d, uint32_t len) {
    static uint32_t px[200 * 60];
    ttf_t f;
    char name[48];
    int drawn = 0;
    font_name(d, len, name, sizeof(name));
    if (strlen(name) >= sizeof(name)) abort();
    if (ttf_init(&f, d, len) != 0) return -1;
    for (unsigned i = 0; i < LN; i++) {
        int g = ttf_glyph(&f, LETTERS[i]), size = (int[]){ 1, 9, 16, 48, 400 }[R(5)];
        ttf_bitmap_t b;
        (void)ttf_advance(&f, g); (void)ttf_kern(&f, g, ttf_glyph(&f, 'V'));
        if (ttf_render(&f, g, size, &b) != 0) continue;
        unsigned sum = 0;
        for (int k = 0; k < b.w * b.h; k++) sum += b.alpha[k];
        drawn += sum != 0;
        free(b.alpha);
    }
    font_register(FONT_SANS, d, len);                                 /* text as the desktop draws it */
    font_draw(px, 200, 0, 0, 200, 60, FONT_SANS, 20, 4, 40, "Ag\xC3\xA9 0%", 7, 0, (int)R(2));
    (void)font_text_width(FONT_SANS, 20, "Ag\xC3\xA9 0%", 7); (void)font_fit(FONT_SANS, 20, "Ag 0%", 5, 30);
    int a, b, c;
    font_metrics(FONT_SANS, 20, &a, &b, &c);
    for (int i = 0; i < CACHE; i++) if (g_cache[i].key) { free(g_cache[i].alpha); memset(&g_cache[i], 0, sizeof(g_cache[i])); }
    g_ok[FONT_SANS] = 0;
    return drawn;
}

int main(int n, char** v) {
    if (n < 4) return 2;
    unsigned long rounds = strtoul(v[2], NULL, 10), taken = 0, drawn = 0;
    double longest = 0;
    for (int k = 3; k < n; k++) {
        FILE* h = fopen(v[k], "rb");
        if (!h) { perror(v[k]); return 2; }
        fseek(h, 0, SEEK_END);
        uint32_t len = (uint32_t)ftell(h);
        rewind(h);
        uint8_t* good = malloc(len);
        if (!good || fread(good, 1, len, h) != len) return 2;
        fclose(h);
        seed = (uint32_t)strtoul(v[1], NULL, 10) * 2654435761u ^ (uint32_t)k ^ 0x5A5A5A5A;
        ttf_t f;
        if (use(good, len) < 4 || ttf_init(&f, good, len)) fail("a good font does not draw", v[k], 0);
        for (unsigned long r = 1; r <= rounds; r++) {
            uint32_t m = len;
            uint8_t* d = malloc(len);
            memcpy(d, good, len);
            spoil(d, &m, &f);
            uint8_t* x = malloc(m ? m : 1);                           /* (exactly as long as it is) */
            memcpy(x, d, m);
            free(d);
            struct timespec a, b;
            alarm(20);
            clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &a);
            int got = use(x, m);
            clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &b);
            double s = (double)(b.tv_sec - a.tv_sec) + (double)(b.tv_nsec - a.tv_nsec) / 1e9;
            if (s > longest) longest = s;
            if (s > 8) fail("a font takes that long", v[k], r);
            if (got >= 0) { taken++; drawn += (unsigned long)got; }
            free(x);
        }
        free(good);
    }
    printf("seed %s: %lu spoiled fonts, %lu taken all the same, %lu letters drawn, the slowest in %.2f s: nothing wrong\n", v[1], rounds * (unsigned long)(n - 3), taken, drawn, longest);
    return 0;
}
