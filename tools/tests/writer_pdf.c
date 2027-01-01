/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A document with something of every kind as a PDF: tools/test_writer.py has
 * other programs read it. writer_pdf FONTS PICTURE... OUT */
#include "../../apps/writer/files.h"
#include "../../apps/writer/layout.h"
#include "pdf_host.h"

static pos_t add(doc_t* d, const char* s) { look_t l = { .color = NO_COLOR, .mark = NO_COLOR }; return doc_type(d, doc_last(d), s, (int)strlen(s), l); }
static void look(doc_t* d, int p, const char* w, int what, uint32_t v) { const char* q = strstr(d->p[p]->t, w); if (!q) abort(); int o = (int)(q - d->p[p]->t); doc_set_look(d, (pos_t){ p, o }, (pos_t){ p, o + (int)strlen(w) }, what, v); }

int main(int argc, char** argv) {
    char err[200];
    if (argc < 4) return 2;
    fonts_from(argv[1]);
    lay_width = width_of;
    lay_face = height_of;
    doc_t* d = doc_new();
    add(d, "Une lettre (d'essai) \\ caf\xC3\xA9\nChapitre premier\nDu texte en gras, en italique, soulign\xC3\xA9, barr\xC3\xA9 et en rouge, avec H2O et un lien. AVAST, To, Wa.\nUne partie\n"
           "\xE4\xBD\xA0\xE5\xA5\xBD, \xED\x95\x9C\xEA\xB5\xAD\xEC\x96\xB4, \xF0\x9F\x98\x80 et \xCE\xB1\xCE\xB2\xCE\xB3 \xD0\x96.\npremier\ndeuxi\xC3\xA8me\nint main(void) { return 0; }\nUne citation.\nChapitre second\n");
    doc_set_shape(d, 0, 0, S_STYLE, PS_TITLE); doc_set_shape(d, 1, 1, S_STYLE, PS_H1); doc_set_shape(d, 3, 3, S_STYLE, PS_H2); doc_set_shape(d, 9, 9, S_STYLE, PS_H1);
    doc_set_shape(d, 5, 6, S_LIST, PL_NUMBER); doc_set_shape(d, 7, 7, S_STYLE, PS_CODE); doc_set_shape(d, 8, 8, S_STYLE, PS_QUOTE);
    look(d, 2, "gras", L_FLAG_ON, TF_BOLD); look(d, 2, "italique", L_FLAG_ON, TF_ITALIC); look(d, 2, "soulign\xC3\xA9", L_FLAG_ON, TF_UNDERLINE); look(d, 2, "barr\xC3\xA9", L_FLAG_ON, TF_STRIKE); look(d, 2, "rouge", L_COLOR, 0xC02020); look(d, 2, "rouge", L_MARK, 0xFFF0A0);
    look(d, 2, "lien", L_LINK, (uint32_t)doc_add_link(d, "https://example.org/a(b)?q=\xC3\xA9"));
    { const char* q = strstr(d->p[2]->t, "H2O"); int o = (int)(q - d->p[2]->t) + 1; doc_set_look(d, (pos_t){ 2, o }, (pos_t){ 2, o + 1 }, L_FLAG_ON, TF_SUB); }
    for (int i = 2; i < argc - 1; i++) {
        size_t n; int w, h;
        uint8_t* b = file_read(argv[i], &n, err, sizeof(err));
        const char* k = b ? image_kind(b, n, &w, &h) : NULL;
        if (!k) { printf("FAIL %s: %s\n", argv[i], err); return 1; }
        doc_add_image(d, b, n, k, 120, 120 * h / w);
        look_t l = { .color = NO_COLOR, .mark = NO_COLOR, .image = (uint16_t)d->nimage };
        doc_type(d, doc_last(d), "\xEF\xBF\xBC", 3, l);
        free(b);
    }
    for (int i = 0; i < 90; i++) { char t[80]; snprintf(t, sizeof(t), "\nLigne num\xC3\xA9ro %d de la suite, pour une autre page.", i); add(d, t); }
    if (doc_pdf(d, argv[argc - 1], err, sizeof(err))) { printf("FAIL %s\n", err); return 1; }
    doc_free(d);
    fonts_done();
    return 0;
}
