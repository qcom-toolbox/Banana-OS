/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A program's own words in the desktop's languages, for the programs that are
 * built with the SDK alone (the desktop's own use gui/i18n.h). The program's
 * words.h has its table, then includes this:
 *
 *     static const char* const WORDS[][5] = {
 *         { "Open", "Ouvrir", "Öffnen", "Apri", "Avrir" },    (en, fr, de, it, rm)
 *     };
 *     #include "../words.h"
 *
 * words_lang() reads the desktop's language - once a drawing, so a window
 * follows a change of language. tools/test_words.py looks for missing words. */
#ifndef APPS_WORDS_H
#define APPS_WORDS_H
#include <banana.h>
#include <string.h>

#define N_(s) s                                  /* a text in a table: translated where it is used, _(NAMES[i]) */

static int g_words_col;

static void words_lang(void) {
    static const char* const CODE[5] = { "en", "fr", "de", "it", "rm" };
    const char* l = banana_language();
    g_words_col = 0;
    for (int i = 1; i < 5; i++) if (!strcmp(l, CODE[i])) g_words_col = i;
}

static const char* _(const char* en) {
    if (g_words_col) for (unsigned i = 0; i < sizeof(WORDS) / sizeof(WORDS[0]); i++)
        if (WORDS[i][0][0] == en[0] && !strcmp(WORDS[i][0], en)) return WORDS[i][g_words_col];
    return en;
}

/* "%d song" / "%d songs" (none is singular in French) */
static inline const char* word_n(int n, const char* one, const char* many) { return _(n == 1 || (n == 0 && g_words_col == 1) ? one : many); }

/* how wide a button is for its words: at least min */
static inline int word_w(const char* label, int min) {
    int w = banana_font_width(BANANA_FONT_SANS, 13, label) + 20;
    return w > min ? w : min;
}

static inline void word_button(bwin_t* win, int x, int y, int w, int h, const char* label) {
    bwin_fill_rect(win, x + 1, y, w - 2, h, 0x2C3542u);
    bwin_fill_rect(win, x, y + 1, w, h - 2, 0x2C3542u);
    bwin_font(win, x + (w - banana_font_width(BANANA_FONT_SANS, 13, label)) / 2, y + (h - 16) / 2, BANANA_FONT_SANS, 13, label, 0xE8EEF6u);
}
#endif
