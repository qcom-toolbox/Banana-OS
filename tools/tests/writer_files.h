/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ... its lines and pages, and its files (writer.c) */
#include "layout.h"
#include "files.h"

/* (what ../../kernel/deflate.c asks of the kernel) */
void* kmalloc(size_t n) { return malloc(n ? n : 1); }
void* krealloc(void* p, size_t n) { return realloc(p, n ? n : 1); }
void  kfree(void* p) { free(p); }

/* letters half as wide as they are high: what fits can be counted */
static int fake_width(int face, int px, const char* s, int n) { (void)face; int c = 0; for (int i = 0; i < n; i++) c += ((unsigned char)s[i] & 0xC0) != 0x80; return c * px / 2; }
static void fake_face(int face, int px, int* above, int* line) { (void)face; *above = px; *line = px * 5 / 4; }

static const char* lay_wrong(const view_t* v, const doc_t* d) {
    for (int i = 0; i < d->n; i++) {
        const para_t* p = d->p[i];
        int at = 0, y = 0;
        if (!p->lay || p->lay->n < 1) return "no line";
        for (int k = 0; k < p->lay->n; k++) {
            const line_t* l = &p->lay->l[k];
            if (l->from != at || l->to < at || l->y != y || l->h < 1) return "lines in disorder";
            if (l->to == l->from && k < p->lay->n - 1) return "an empty line in the middle";
            if (l->to < p->n && ((unsigned char)p->t[l->to] & 0xC0) == 0x80) return "a letter cut";
            at = l->to; y += l->h;
            frag_t f[256];
            int n = lay_frags(d, p, l, f, 256), a = l->from;
            for (int q = 0; q < n; q++) { if (f[q].from != a || f[q].to <= a) return "pieces in disorder"; a = f[q].to; if (q && f[q].x != f[q - 1].x + f[q - 1].w) return "a hole between two pieces"; }
        }
        if (at != p->n) return "text without a line";
    }
    for (int k = 0, p = 0, l = 0, page = 0; k < v->ns; k++) {
        const slot_t* s = &v->s[k];
        if (s->p != p) { if (l != d->p[p]->lay->n || s->p != p + 1) return "a paragraph is not all there"; p = s->p; l = 0; }
        if (s->l0 != l || s->l1 <= l) return "lines left out";
        l = s->l1;
        if (s->page < page || s->page >= v->pages) return "pages in disorder";
        page = s->page;
        if (s->y < d->top || s->y + d->p[p]->lay->l[s->l1 - 1].y + d->p[p]->lay->l[s->l1 - 1].h - d->p[p]->lay->l[s->l0].y > v->page[page] - d->bottom + 4) return "over the page's edge";
    }
    return NULL;
}
static void lines_of(int p, const char* want) {                       /* "0-11 11-20" */
    char t[400] = "";
    for (int k = 0; k < D->p[p]->lay->n; k++) snprintf(t + strlen(t), sizeof(t) - strlen(t), "%s%d-%d", k ? " " : "", D->p[p]->lay->l[k].from, D->p[p]->lay->l[k].to);
    if (strcmp(t, want)) { g_bad++; printf("FAIL lines %s, not %s\n", t, want); } else g_ok++;
}
static void layouts(void) {
    view_t v = { 0 };
    lay_width = fake_width; lay_face = fake_face;
    fresh(); D->page_w = 300; D->left = D->right = 50; D->now++;       /* 200 wide: of 22 half points (15 px, 7 wide), 28 letters */
    type(at(0, 0), "aaaa bbbb cccc dddd eeee ffff gggg hhhh"); lay_doc(&v, D); lines_of(0, "0-25 25-39"); ok(!lay_wrong(&v, D), "sound");
    int end; spot_t s = lay_find(&v, D, at(0, 25), 0); ok(s.line == 1 && s.x == 50, "at the next line's start"); s = lay_find(&v, D, at(0, 25), 1); ok(!s.line && s.x == 50 + 187, "or at this one's end");
    pos_t p = lay_hit(&v, D, 0, 1000, D->top + 2, &end); ok(p.o == 24, "right of a line"); p = lay_hit(&v, D, 0, 50 + 53, D->top + 2, &end); ok(p.o == 7, "a letter"); p = lay_updown(&v, D, at(0, 7), 0, 50 + 49, 1, &end); ok(p.o == 32, "a line down"); p = lay_updown(&v, D, p, 0, 50 + 49, -1, &end); ok(p.o == 7, "and up");
    ok(lay_edge(&v, D, at(0, 7), 0, 1, &end).o == 24 && lay_edge(&v, D, at(0, 30), 0, 0, &end).o == 25 && lay_edge(&v, D, at(0, 30), 0, 1, &end).o == 39, "a line's ends");
    fresh(); D->page_w = 300; D->left = D->right = 50; type(at(0, 0), "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijkl"); lay_doc(&v, D); lines_of(0, "0-26 26-52 52-64");
    fresh(); D->page_w = 300; D->left = D->right = 50; type(at(0, 0), "one" LINE_END "two" LINE_END); lay_doc(&v, D); lines_of(0, "0-6 6-12 12-12"); ok(!lay_wrong(&v, D), "ended lines"); has("one\ntwo\n"); ok(lay_hit(&v, D, 0, 900, D->top + 2, &end).o == 3, "before its end"); ok(lay_edge(&v, D, at(0, 1), 0, 1, &end).o == 3, "End: before it");
    /* set to the right, in the middle, on both sides */
    fresh(); D->page_w = 300; D->left = D->right = 50; type(at(0, 0), "aaaa bbbb cccc dddd eeee ffff"); doc_set_shape(D, 0, 0, S_ALIGN, PA_RIGHT); lay_doc(&v, D); ok(D->p[0]->lay->l[1].x == 200 - 30, "to the right"); doc_set_shape(D, 0, 0, S_ALIGN, PA_CENTER); lay_doc(&v, D); ok(D->p[0]->lay->l[1].x == 85, "in the middle");
    doc_set_shape(D, 0, 0, S_ALIGN, PA_JUSTIFY); lay_doc(&v, D); frag_t f[256]; int n = lay_frags(D, D->p[0], &D->p[0]->lay->l[0], f, 256); ok(n == 6 && f[n - 2].x + f[n - 2].w == 200, "on both sides"); ok(!D->p[0]->lay->l[1].gaps, "not the last line"); ok(!lay_wrong(&v, D), "sound");
    /* pages */
    fresh(); for (int i = 0; i < 200; i++) doc_type(D, at(i, 0), i < 199 ? "line\n" : "line", i < 199 ? 5 : 4, PLAIN); lay_doc(&v, D); ok(v.pages > 4 && !lay_wrong(&v, D), "pages"); n = v.pages; doc_set_shape(D, 3, 3, S_PAGE, 1); lay_doc(&v, D); ok(v.s[3].page == 1 && v.s[3].y == D->top && v.pages >= n, "begins a page");
    for (int i = 0; i < 200; i += 7) { spot_t a = lay_find(&v, D, at(i, 2), 0); ok(!pos_cmp(lay_hit(&v, D, a.page, a.x, a.y + 2, NULL), at(i, 2)), "there and back"); }
    /* lists */
    fresh(); type(at(0, 0), "a\nb\nc\nd\ne"); doc_set_shape(D, 0, 4, S_LIST, PL_NUMBER); doc_set_shape(D, 1, 2, S_LEVEL, 1); lay_doc(&v, D); char t[24], all[100] = "";
    for (int i = 0; i < 5; i++) { lay_label(D, &v, i, t, sizeof(t)); strcat(all, t); strcat(all, " "); } ok(!strcmp(all, "1. 1. 2. 2. 3. "), all); doc_set_shape(D, 0, 4, S_LIST, PL_UROMAN); lay_doc(&v, D); lay_label(D, &v, 4, t, sizeof(t)); ok(!strcmp(t, "III."), t);
    /* a table */
    fresh(); doc_new_table(D, at(0, 0), 2, 2, 400); type(at(0, 0), "a long text that needs more than one line in this cell"); type(at(1, 0), "x"); lay_doc(&v, D); ok(!lay_wrong(&v, D) && v.nr == 2 && v.r[0].h > v.r[1].h && v.r[1].y == v.r[0].y + v.r[0].h, "rows as high as their highest cell"); ok(v.s[1].cx0 == D->left + 200 && v.s[1].y == v.s[0].y, "cells side by side");
    ok(lay_hit(&v, D, 0, D->left + 300, v.r[0].y + v.r[0].h - 4, NULL).p == 1, "below a cell's text: that cell"); p = lay_updown(&v, D, at(1, 1), 0, D->left + 210, 1, &end); ok(p.p == 3, "down: the cell below"); p = lay_updown(&v, D, p, 0, D->left + 210, 1, &end); ok(p.p == 4, "down: out of it"); p = lay_updown(&v, D, p, 0, D->left + 210, -1, &end); ok(p.p == 3, "and back in");
    lay_end(&v);
}

static int alike(const doc_t* a, const doc_t* b, char* why, size_t cap) {
    if (a->n != b->n) { snprintf(why, cap, "%d paragraphs, then %d", a->n, b->n); return 0; }
    for (int i = 0; i < a->n; i++) {
        const para_t *p = a->p[i], *q = b->p[i];
        if (p->n != q->n || memcmp(p->t, q->t, (size_t)p->n)) { snprintf(why, cap, "paragraph %d: '%s', then '%s'", i, p->t, q->t); return 0; }
        shape_t s = p->s, t = q->s;
        if (!s.table != !t.table || s.row != t.row || s.col != t.col) { snprintf(why, cap, "paragraph %d: another cell", i); return 0; }
        if (s.style != t.style || s.list != t.list || s.level != t.level || s.new_page != t.new_page || s.line != t.line || s.indent != t.indent) { snprintf(why, cap, "paragraph %d: style %d %d, list %d %d, level %d %d, page %d %d, line %d %d, indent %d %d", i, s.style, t.style, s.list, t.list, s.level, t.level, s.new_page, t.new_page, s.line, t.line, s.indent, t.indent); return 0; }
        if ((s.align ? s.align : a->st[s.style].align) != (t.align ? t.align : b->st[t.style].align)) { snprintf(why, cap, "paragraph %d: align %d, then %d", i, s.align, t.align); return 0; }
        if (p->nr != q->nr) { snprintf(why, cap, "paragraph %d ('%s'): %d runs, then %d", i, p->t, p->nr, q->nr); return 0; }
        for (int k = 0; k < p->nr; k++) {
            look_t l = p->r[k].look, m = q->r[k].look;
            if (p->r[k].end != q->r[k].end) { snprintf(why, cap, "paragraph %d: run %d ends at %d, then %d", i, k, p->r[k].end, q->r[k].end); return 0; }
            if (l.size == a->st[s.style].size) l.size = 0;
            l.flags = (uint16_t)doc_flags(a, p, &l); m.flags = (uint16_t)doc_flags(b, q, &m);        /* (bold in a bold title says nothing) */
            if (l.color == a->st[s.style].color) l.color = NO_COLOR;
            if (l.flags != m.flags || l.size != m.size || l.color != m.color || l.mark != m.mark || !l.link != !m.link || (l.link && strcmp(a->link[l.link - 1], b->link[m.link - 1]))) { snprintf(why, cap, "paragraph %d: run %d looks %x %d %x %x, then %x %d %x %x", i, k, l.flags, l.size, l.color, l.mark, m.flags, m.size, m.color, m.mark); return 0; }
            if (!l.image != !m.image || (l.image && (a->image[l.image - 1].n != b->image[m.image - 1].n || a->image[l.image - 1].w != b->image[m.image - 1].w || memcmp(a->image[l.image - 1].d, b->image[m.image - 1].d, a->image[l.image - 1].n)))) { snprintf(why, cap, "paragraph %d: another picture", i); return 0; }
        }
    }
    return 1;
}
static const uint8_t DOT[] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 3, 0, 0, 0, 2, 8, 2, 0, 0, 0, 1, 2, 3, 4 };

static void round_trip(const char* path, const char* when) {
    char err[200], why[400];
    doc_t* b;
    if (doc_save(D, path, err, sizeof(err)) || doc_load(&b, path, err, sizeof(err))) { g_bad++; printf("FAIL %s: %s\n", when, err); return; }
    if (!alike(D, b, why, sizeof(why))) { g_bad++; printf("FAIL %s: %s\n", when, why); } else g_ok++;
    const char* w = wrong(b);
    if (w || *b->lost) { g_bad++; printf("FAIL %s, read again: %s %s\n", when, w ? w : "", b->lost); } else g_ok++;
    doc_free(b);
}
static doc_t* from_parts(const char* const* part, const char* path, const char* when) {
    zipw_t z = { 0 };
    out_t o = { 0 };
    char err[200];
    doc_t* b = NULL;
    for (; *part; part += 2) { o.n = 0; put_s(&o, part[1]); zip_put(&z, part[0], &o); }
    zip_end(&z);
    file_write(path, z.o.s, z.o.n, err, sizeof(err));
    if (doc_load(&b, path, err, sizeof(err))) { g_bad++; printf("FAIL %s: %s\n", when, err); }
    free(o.s); free(z.o.s);
    return b;
}
#define NS "xmlns:w=\"w\" xmlns:r=\"r\" xmlns:wp=\"wp\" xmlns:a=\"a\" xmlns:mc=\"mc\" xmlns:wps=\"wps\""
static const char* const WORD[] = {
    "_rels/.rels", "<Relationships><Relationship Id=\"rId1\" Type=\"http://x/officeDocument\" Target=\"word/document.xml\"/></Relationships>",
    "word/_rels/document.xml.rels", "<Relationships><Relationship Id=\"rId1\" Type=\"http://x/styles\" Target=\"styles.xml\"/><Relationship Id=\"rId2\" Type=\"http://x/numbering\" Target=\"numbering.xml\"/><Relationship Id=\"rId9\" Type=\"http://x/hyperlink\" Target=\"https://example.org/?a=1&amp;b=2\" TargetMode=\"External\"/></Relationships>",
    "word/styles.xml", "<w:styles " NS "><w:docDefaults><w:rPrDefault><w:rPr><w:rFonts w:asciiTheme=\"minorHAnsi\"/><w:sz w:val=\"24\"/></w:rPr></w:rPrDefault><w:pPrDefault><w:pPr><w:spacing w:after=\"160\" w:line=\"259\" w:lineRule=\"auto\"/></w:pPr></w:pPrDefault></w:docDefaults>"
        "<w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"Standard\"><w:name w:val=\"Normal\"/></w:style><w:style w:type=\"paragraph\" w:styleId=\"Titre1\"><w:name w:val=\"heading 1\"/><w:basedOn w:val=\"Standard\"/><w:pPr><w:spacing w:before=\"240\" w:after=\"0\"/></w:pPr><w:rPr><w:b/><w:color w:val=\"2F5496\"/><w:sz w:val=\"32\"/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:customStyle=\"1\" w:styleId=\"Mine\"><w:name w:val=\"Mine\"/><w:basedOn w:val=\"Titre1\"/><w:rPr><w:i/></w:rPr></w:style><w:style w:type=\"paragraph\" w:styleId=\"Liste\"><w:name w:val=\"List Bullet\"/><w:basedOn w:val=\"Standard\"/><w:pPr><w:numPr><w:numId w:val=\"2\"/></w:numPr></w:pPr></w:style>"
        "<w:style w:type=\"character\" w:styleId=\"Strong\"><w:name w:val=\"Strong\"/><w:rPr><w:b/></w:rPr></w:style><w:style w:type=\"character\" w:styleId=\"Lien\"><w:name w:val=\"Hyperlink\"/><w:rPr><w:color w:val=\"0000FF\"/><w:u w:val=\"single\"/></w:rPr></w:style><w:style w:type=\"table\" w:styleId=\"Grille\"><w:name w:val=\"Table Grid\"/><w:tblPr><w:tblBorders><w:top w:val=\"single\"/></w:tblBorders></w:tblPr></w:style></w:styles>",
    "word/numbering.xml", "<w:numbering " NS "><w:abstractNum w:abstractNumId=\"0\"><w:lvl w:ilvl=\"0\"><w:numFmt w:val=\"decimal\"/></w:lvl><w:lvl w:ilvl=\"1\"><w:numFmt w:val=\"lowerLetter\"/></w:lvl></w:abstractNum><w:abstractNum w:abstractNumId=\"5\"><w:lvl w:ilvl=\"0\"><w:numFmt w:val=\"bullet\"/></w:lvl></w:abstractNum><w:num w:numId=\"1\"><w:abstractNumId w:val=\"0\"/></w:num><w:num w:numId=\"2\"><w:abstractNumId w:val=\"5\"/></w:num><w:num w:numId=\"3\"><w:abstractNumId w:val=\"0\"/><w:lvlOverride w:ilvl=\"0\"><w:startOverride w:val=\"1\"/></w:lvlOverride></w:num></w:numbering>",
    "word/document.xml", "<?xml version=\"1.0\"?><w:document " NS "><w:body><w:p><w:pPr><w:pStyle w:val=\"Titre1\"/></w:pPr><w:r><w:t>Chapitre</w:t></w:r></w:p>\n<w:p><w:r><w:t xml:space=\"preserve\">Un </w:t></w:r><w:r><w:rPr><w:rStyle w:val=\"Strong\"/></w:rPr><w:t>mot</w:t></w:r><w:r><w:t xml:space=\"preserve\"> &amp; un </w:t></w:r><w:hyperlink r:id=\"rId9\"><w:r><w:rPr><w:rStyle w:val=\"Lien\"/></w:rPr><w:t>lien</w:t></w:r></w:hyperlink><w:r><w:t>.</w:t></w:r><w:del><w:r><w:delText>parti</w:delText></w:r></w:del><w:ins><w:r><w:t>venu</w:t></w:r></w:ins></w:p>"
        "<w:p><w:pPr><w:pStyle w:val=\"Mine\"/><w:jc w:val=\"center\"/></w:pPr><w:r><w:t>A moi</w:t></w:r></w:p><w:p><w:pPr><w:numPr><w:ilvl w:val=\"0\"/><w:numId w:val=\"1\"/></w:numPr></w:pPr><w:r><w:t>un</w:t></w:r></w:p><w:p><w:pPr><w:numPr><w:ilvl w:val=\"1\"/><w:numId w:val=\"1\"/></w:numPr></w:pPr><w:r><w:t>a</w:t></w:r></w:p><w:p><w:pPr><w:numPr><w:ilvl w:val=\"0\"/><w:numId w:val=\"3\"/></w:numPr></w:pPr><w:r><w:t>encore un</w:t></w:r></w:p><w:p><w:pPr><w:pStyle w:val=\"Liste\"/></w:pPr><w:r><w:t>point</w:t></w:r></w:p>"
        "<w:p><w:r><w:br w:type=\"page\"/></w:r></w:p><w:p><w:r><w:t>page deux</w:t><w:br/><w:t>et sa suite</w:t><w:tab/><w:t>loin</w:t><w:br w:type=\"page\"/><w:t>page trois</w:t></w:r></w:p>"
        "<w:tbl><w:tblPr><w:tblStyle w:val=\"Grille\"/></w:tblPr><w:tblGrid><w:gridCol w:w=\"3000\"/><w:gridCol w:w=\"1500\"/><w:gridCol w:w=\"1500\"/></w:tblGrid><w:tr><w:tc><w:tcPr><w:gridSpan w:val=\"2\"/></w:tcPr><w:p><w:r><w:t>large</w:t></w:r></w:p></w:tc><w:tc><w:p><w:r><w:t>c</w:t></w:r></w:p><w:p><w:r><w:t>c2</w:t></w:r></w:p></w:tc></w:tr><w:tr><w:tc><w:p><w:r><w:t>d</w:t></w:r></w:p></w:tc><w:tc><w:tbl><w:tblGrid><w:gridCol/></w:tblGrid><w:tr><w:tc><w:p><w:r><w:t>dedans</w:t></w:r></w:p></w:tc></w:tr></w:tbl><w:p/></w:tc></w:tr></w:tbl>"
        "<w:p><w:r><mc:AlternateContent><mc:Choice Requires=\"wps\"><w:drawing><wp:inline><a:graphic><wps:txbx><w:txbxContent><w:p><w:r><w:t>boite</w:t></w:r></w:p></w:txbxContent></wps:txbx></a:graphic></wp:inline></w:drawing></mc:Choice><mc:Fallback><w:pict/></mc:Fallback></mc:AlternateContent></w:r><w:r><w:t>fin</w:t></w:r><w:r><w:footnoteReference w:id=\"2\"/></w:r></w:p><w:sectPr><w:headerReference r:id=\"rId8\"/><w:pgSz w:w=\"12240\" w:h=\"15840\"/><w:pgMar w:top=\"1440\" w:right=\"1440\" w:bottom=\"1440\" w:left=\"1440\"/></w:sectPr></w:body></w:document>", NULL };

static void files(const char* dir) {
    char path[600], err[200];
    layouts();
    /* ours, and back */
    fresh();
    pos_t p = type(at(0, 0), "Report\nIntroduction\nSome bold, red and marked text.\nfirst\nsecond\ninside\nx\nquoted\n  int main(void) { return 0; }  \nA & B < C > \"D\" 'E'\n" "a line" LINE_END "and another\tfar\n\nlast");
    doc_set_shape(D, 0, 0, S_STYLE, PS_TITLE); doc_set_shape(D, 1, 1, S_STYLE, PS_H1); doc_set_shape(D, 3, 6, S_LIST, PL_NUMBER); doc_set_shape(D, 5, 5, S_LEVEL, 1); doc_set_shape(D, 6, 6, S_LIST, PL_BULLET); doc_set_shape(D, 7, 7, S_STYLE, PS_QUOTE); doc_set_shape(D, 8, 8, S_STYLE, PS_CODE); doc_set_shape(D, 9, 9, S_ALIGN, PA_CENTER); doc_set_shape(D, 9, 9, S_LINE, 30); doc_set_shape(D, 10, 10, S_INDENT, 3); doc_set_shape(D, 11, 11, S_PAGE, 1);
    doc_set_look(D, at(2, 5), at(2, 9), L_FLAG_ON, TF_BOLD); doc_set_look(D, at(2, 11), at(2, 14), L_COLOR, 0xC00000); doc_set_look(D, at(2, 19), at(2, 25), L_MARK, 0xFFFF00); doc_set_look(D, at(2, 19), at(2, 30), L_SIZE, 40); doc_set_look(D, at(1, 0), at(1, 5), L_FLAG_OFF, TF_BOLD); ok(doc_look_of(D->p[1], 0).flags == TF_NO_BOLD, "a title that is not bold"); doc_set_look(D, at(0, 0), at(0, 3), L_FLAG_ON, TF_UNDERLINE | TF_STRIKE); doc_set_look(D, at(3, 0), at(3, 2), L_FLAG_ON, TF_SUPER); doc_set_look(D, at(4, 0), at(4, 2), L_FLAG_ON, TF_SUB | TF_MONO); doc_set_look(D, at(9, 0), at(9, 5), L_LINK, (uint32_t)doc_add_link(D, "https://example.org/?q=\"a\"&b=<c>"));
    p = doc_image(D, at(2, 4), doc_add_image(D, DOT, sizeof(DOT), "png", 120, 80)); ok(p.o == 7, "a picture is one letter");
    p = doc_new_table(D, doc_last(D), 3, 2, 600); type(p, "cell\nof two"); type(at(p.p + 2, 0), "right"); doc_set_look(D, at(p.p, 0), at(p.p, 4), L_FLAG_ON, TF_BOLD); doc_set_shape(D, p.p + 2, p.p + 2, S_ALIGN, PA_RIGHT); sound("before it is saved");
    snprintf(path, sizeof(path), "%s/ours.docx", dir); round_trip(path, "ours");
    /* anything */
    for (int round = 0; round < 40; round++) {
        static const char* const TEXT[] = { "a", " ", "word", "two\nlines", "\xC3\xA9", "\xE2\x82\xAC 5", "\n", "<&>\"'", "\xF0\x9F\x98\x80", "\t", LINE_END, "  two spaces  " };
        fresh();
        for (int i = 0; i < 60; i++) {
            pos_t a = some(), b = some();
            switch (rnd(9)) {
            case 0: case 1: case 2: type(a, TEXT[rnd(12)]); break;
            case 3: doc_set_look(D, a, b, rnd(3) ? L_FLAG_ON : L_FLAG_OFF, 1u << rnd(7)); break;
            case 4: doc_set_look(D, a, b, rnd(2) ? L_COLOR : L_MARK, (uint32_t)rnd(0xFFFFFF)); break;
            case 5: doc_set_look(D, a, b, L_SIZE, (uint32_t)(10 + rnd(60))); break;
            case 6: { int w = rnd(7); doc_set_shape(D, a.p, b.p, w, w == S_STYLE ? rnd(PS_STYLES) : w == S_LINE ? 20 + 10 * rnd(3) : w == S_PAGE ? rnd(2) : w == S_LIST ? rnd(PL_KINDS) : w == S_ALIGN ? rnd(5) : 1); break; }
            case 7: if (i < 20) doc_new_table(D, a, 1 + rnd(3), 1 + rnd(3), 600); else doc_edit_table(D, a, rnd(5)); break;
            case 8: doc_erase(D, a, b); break;
            }
        }
        /* (what the file cannot say: a page that begins in a cell, a line set to what the style has, an indent in a list) */
        for (int i = 0; i < D->n; i++) { shape_t* s = &D->p[i]->s; if (s->table) s->new_page = 0; if (s->list) s->indent = 0; if (s->line == (s->table && !s->style ? 20 : D->st[s->style].line)) s->line = 0; if (!i && s->new_page) s->new_page = 0; }
        view_t v = { 0 };
        D->now++;
        lay_doc(&v, D);
        const char* w = lay_wrong(&v, D);
        if (w) { g_bad++; printf("FAIL round %d: %s\n", round, w); } else g_ok++;
        lay_end(&v);
        char name[40];
        snprintf(path, sizeof(path), "%s/any%d.docx", dir, round);
        snprintf(name, sizeof(name), "round %d", round);
        round_trip(path, name);
    }
    /* Word's */
    snprintf(path, sizeof(path), "%s/word.docx", dir);
    doc_t* b = from_parts(WORD, path, "Word's");
    if (b) {
        doc_free(D); D = b; sound("Word's");
        has("Chapitre\nUn mot & un lien.venu\nA moi\nun\na\nencore un\npoint\npage deux\net sa suite\tloin\npage trois\nlarge\t\tc\nc2\nd\tdedans\n\t\nfin");
        ok(D->p[0]->s.style == PS_H1 && D->st[PS_H1].size == 32 && D->st[PS_H1].color == 0x2F5496 && D->st[PS_H1].before == 240 && D->st[PS_H1].line == 22 && (D->st[PS_H1].flags & TF_BOLD), "its titles look as they do there"); ok(D->st[0].size == 24 && D->st[0].after == 160, "and its text");
        ok(doc_look_of(D->p[1], 4).flags == TF_BOLD && !doc_look_of(D->p[1], 0).flags, "a style of letters"); look_t l = doc_look_of(D->p[1], 13); ok(l.link && !strcmp(D->link[l.link - 1], "https://example.org/?a=1&b=2") && l.color == NO_COLOR && !l.flags, "a link"); ok(D->p[2]->s.style == PS_H1 && D->p[2]->s.align == PA_CENTER && doc_look_of(D->p[2], 0).flags == TF_ITALIC, "a style based on another");
        ok(D->p[3]->s.list == PL_NUMBER && D->p[4]->s.list == PL_LETTER && D->p[4]->s.level == 1 && D->p[5]->s.num != D->p[3]->s.num && D->p[6]->s.list == PL_BULLET, "lists"); ok(D->p[7]->s.new_page && D->p[8]->s.new_page && !D->p[9]->s.new_page, "pages");
        ok(D->table[0].lines && D->table[0].cols == 3 && D->table[0].w[0] == 200, "a table"); ok(D->page_w == 816 && D->page_h == 1056 && D->left == 96, "its page");
        ok(strstr(D->lost, "text boxes") && strstr(D->lost, "notes") && strstr(D->lost, "headers") && strstr(D->lost, "merged cells") && strstr(D->lost, "tables in tables") && strstr(D->lost, "tracked changes"), D->lost);
        *D->lost = 0; snprintf(path, sizeof(path), "%s/word2.docx", dir); round_trip(path, "Word's, saved");
    }
    /* text */
    snprintf(path, sizeof(path), "%s/a.txt", dir);
    file_write(path, "\xEF\xBB\xBFun\r\ndeux \xC3\xA9\r\n\r\ntrois\1\r\n", 26, err, sizeof(err)); doc_free(D); D = NULL; if (doc_load(&D, path, err, sizeof(err))) { g_bad++; puts(err); D = doc_new(); } has("un\ndeux \xC3\xA9\n\ntrois"); ok(!doc_undo(D, NULL) && !D->dirty, "as if nothing was done to it"); ok(!doc_save(D, path, err, sizeof(err)), err);
    size_t n; uint8_t* d = file_read(path, &n, err, sizeof(err)); ok(d && n == 18 && !memcmp(d, "un\ndeux \xC3\xA9\n\ntrois\n", 18), "text saved"); free(d); file_write(path, "caf\xE9\n", 5, err, sizeof(err)); doc_free(D); D = NULL; doc_load(&D, path, err, sizeof(err)); has("caf\xC3\xA9");
    doc_t* x; file_write(path, "%PDF-1.4\n", 9, err, sizeof(err)); ok(doc_load(&x, path, err, sizeof(err)) && strstr(err, "PDF"), "a PDF is not opened"); file_write(path, "PK\3\4junk", 8, err, sizeof(err)); ok(doc_load(&x, path, err, sizeof(err)) && *err, "a broken file is not opened"); file_write(path, "a\0b", 3, err, sizeof(err)); ok(doc_load(&x, path, err, sizeof(err)) && *err, "nor what is not text"); ok(doc_load(&x, "/nowhere/a.docx", err, sizeof(err)) && *err, "nor what is not there");
    /* a file cut or changed anywhere: refused or read, never a fault */
    snprintf(path, sizeof(path), "%s/ours.docx", dir); d = file_read(path, &n, err, sizeof(err)); snprintf(path, sizeof(path), "%s/bad.docx", dir);
    for (int i = 0; d && i < 300; i++) { uint8_t* c = (uint8_t*)malloc(n + 1); memcpy(c, d, n); size_t m = i % 3 ? n : (size_t)rnd((int)n); for (int k = rnd(6); k; k--) c[rnd((int)n)] = (uint8_t)rnd(256); if (!docx_load(&x, c, m, err, sizeof(err))) { const char* w = wrong(x); if (w) { g_bad++; printf("FAIL damaged file %d: %s\n", i, w); } doc_free(x); } free(c); }
    free(d); g_ok++;
}
