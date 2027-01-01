/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Workbooks as PDFs: tools/test_sheets.py has other programs read them.
 * sheets_pdf FONTS FOLDER */
#include "../../apps/sheets/files.h"
#include "../../apps/sheets/chart.h"
#include "pdf_host.h"

static int  wide(int bold, int px, const char* s, int n) { return width_of(bold ? 1 : 0, px, s, n); }
static void tall(int px, int* above, int* line) { height_of(0, px, above, line); }
static book_t* B;
static void put(int s, int r, int c, const char* t) { char e[100]; int at; if (book_type(B, s, r, c, t, e, sizeof(e), &at)) { printf("FAIL %s\n", t); exit(1); } }
static void out(const char* dir, const char* name) {
    char path[700], err[200];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    if (book_pdf(B, path, err, sizeof(err))) { printf("FAIL %s: %s\n", name, err); exit(1); }
    book_free(B);
    B = book_new();
}

int main(int argc, char** argv) {
    char t[100];
    if (argc < 3) return 2;
    fonts_from(argv[1]);
    paper_width = wide;
    paper_tall = tall;
    B = book_new();
    /* small: numbers, colours, borders, a text over its neighbours, one cut off, cells made one, lines */
    B->decimal = ',';
    put(0, 0, 0, "D\xC3\xA9penses du mois"); book_restyle(B, (area_t){ 0, 0, 0, 0, 3 }, SF_FLAG_ON, ST_BOLD, NULL); book_merge(B, (area_t){ 0, 0, 0, 0, 3 }); book_restyle(B, (area_t){ 0, 0, 0, 0, 3 }, SF_ALIGN, AL_CENTER, NULL); book_restyle(B, (area_t){ 0, 0, 0, 0, 3 }, SF_FILL, 0x1F3F66, NULL);
    put(0, 1, 0, "Loyer"); put(0, 1, 1, "850,5"); put(0, 2, 0, "Une ligne beaucoup trop longue pour sa cellule"); put(0, 2, 1, "49,5"); put(0, 3, 0, "Total"); put(0, 3, 1, "=SUM(B2:B3)"); put(0, 4, 0, "Un commentaire qui d\xC3\xA9passe sur les voisines");
    book_restyle(B, (area_t){ 0, 1, 0, 3, 1 }, SF_BORDER, 15, NULL); book_restyle(B, (area_t){ 0, 1, 1, 3, 1 }, SF_FMT, 0, "0.00"); put(0, 5, 0, "=1/0"); put(0, 5, 1, "123456789012"); book_set_width(B, 0, 1, 70);
    put(0, 6, 0, "Ce texte est long et va sur plusieurs lignes de la cellule"); book_restyle(B, (area_t){ 0, 6, 0, 6, 0 }, SF_FLAG_ON, ST_WRAP, NULL); book_set_height(B, 0, 6, 70);
    book_add_sheet(B, "Vide", 1); book_add_sheet(B, "Autre", 2); put(2, 2, 1, "Une autre feuille");
    out(argv[2], "small.pdf");
    /* long: its first row is on each page */
    for (int r = 0; r < 200; r++) for (int c = 0; c < 5; c++) { snprintf(t, sizeof(t), r ? "%d" : "Col%d", r ? r * 10 + c : c); put(0, r, c, t); }
    B->sheet[0]->frozen_rows = 1;
    out(argv[2], "long.pdf");
    /* wide: on its side, smaller */
    for (int c = 0; c < 14; c++) { snprintf(t, sizeof(t), "W%d", c); put(0, 0, c, t); }
    out(argv[2], "wide.pdf");
    /* wider: beside each other, its first column on each page */
    for (int r = 0; r < 3; r++) for (int c = 0; c < 60; c++) { snprintf(t, sizeof(t), c ? "R%dC%d" : "Nom%d", r, c); put(0, r, c, t); }
    B->sheet[0]->frozen_cols = 1;
    out(argv[2], "wider.pdf");
    out(argv[2], "nothing.pdf");
    /* charts: one of each kind, two beside each other; one where a page would end goes to the next whole */
    static const char* const MONTHS[] = { "Month", "January", "February", "March", "April", "May", "June", "July" };
    static const double SOLD[] = { 1250, 1480, 990.5, 1720, 2105, 1890, 2240 }, SPENT[] = { 900, 1100, 1050, 980, 1400, 1310, 1275 }, LEFT[] = { 350, 380, -59.5, 740, 705, 580, 965 };
    for (int r = 0; r < 8; r++) put(0, r, 0, MONTHS[r]);
    put(0, 0, 1, "Sold"); put(0, 0, 2, "Spent"); put(0, 0, 3, "Left over");
    for (int r = 0; r < 7; r++) { book_set_num(B, 0, r + 1, 1, SOLD[r]); book_set_num(B, 0, r + 1, 2, SPENT[r]); book_set_num(B, 0, r + 1, 3, LEFT[r]); }
    for (int k = 0; k < 8; k++) {
        chart_t c;
        int kind = k < CH_KINDS ? k : k == 6 ? CH_COLUMN : CH_PIE;
        if (chart_of(B, (area_t){ 0, 0, kind == CH_POINTS ? 1 : 0, 7, kind == CH_PIE || kind == CH_BAR ? 1 : 3 }, kind, -1, &c)) return 1;
        snprintf(c.title, sizeof(c.title), "Chart %d of this year", k);
        c.row = 9 + k / 2 * 14; c.col = k % 2 * 4; c.w = 340; c.h = 250;
        if (k == 6) { c.stacked = 1; c.s[2].kind = CH_LINE; snprintf(c.num_title, sizeof(c.num_title), "CHF"); snprintf(c.cat_title, sizeof(c.cat_title), "First half of the year"); }
        if (k == 7) c.hole = 1;
        book_add_chart(B, 0, &c);
    }
    out(argv[2], "charts.pdf");
    book_free(B);
    fonts_done();
    return 0;
}
