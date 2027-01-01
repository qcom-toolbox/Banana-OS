/* files: what was saved is read again the same; one as Excel writes it (made
 * by tools/test_sheets.py); damaged ones */
/* (what kernel/deflate.c takes its memory from) */
void* kmalloc(size_t n) { return malloc(n ? n : 1); }
void* krealloc(void* p, size_t n) { return realloc(p, n ? n : 1); }
void  kfree(void* p) { free(p); }
static const char* DIR_;
static char* file(const char* name) { static char p[4][600]; static int k; k = (k + 1) & 3; snprintf(p[k], sizeof(p[k]), "%s/%s", DIR_, name); return p[k]; }
static void load(const char* name) {
    char err[200];
    book_t* b;
    int rc = book_load(&b, file(name), err, sizeof(err));
    ok(!rc && b, name);
    if (rc) { printf("     %s\n", err); exit(1); }
    book_free(B);
    B = b;
    B->clock = noon;
    S = 0;
}
static void refused(const char* name, const char* why) {
    char err[200] = "";
    book_t* b;
    int rc = book_load(&b, file(name), err, sizeof(err));
    if (rc && !b && strstr(err, why)) g_ok++; else { g_bad++; printf("FAIL %s is not refused for '%s' but '%s'\n", name, why, err); }
    book_free(b);
}
static void save(const char* name) { char err[200]; int rc = book_save(B, file(name), err, sizeof(err)); ok(!rc, name); if (rc) printf("     %s\n", err); }
static void write_file(const char* name, const void* d, size_t n) { FILE* f = fopen(file(name), "wb"); if (!f || fwrite(d, 1, n, f) != n) exit(2); fclose(f); }
static char* read_file(const char* name, size_t* n) {
    FILE* f = fopen(file(name), "rb");
    char* d = (char*)calloc(1, 4 << 20);
    *n = f ? fread(d, 1, (4 << 20) - 1, f) : 0;
    if (f) fclose(f);
    return d;
}
static void holds(const char* name, const char* want) {
    size_t n;
    char* d = read_file(name, &n);
    if (!strcmp(d, want)) g_ok++; else { g_bad++; printf("FAIL %s holds:\n%s\nnot:\n%s\n", name, d, want); }
    free(d);
}
static void text(const char* data, const char* cells) {               /* a CSV, and what its cells show: "a|b/c|d" */
    write_file("t.csv", data, strlen(data));
    load("t.csv");
    char got[2000] = "", t[500];
    for (int r = 0; r < B->sheet[0]->rows; r++) for (int c = 0; c < B->sheet[0]->cols; c++) {
        if (r || c) strcat(got, c ? "|" : "/");
        book_show(B, 0, r, c, t, sizeof(t));
        strcat(got, t);
    }
    if (!strcmp(got, cells)) g_ok++; else { g_bad++; printf("FAIL the CSV %s is %s, not %s\n", data, got, cells); }
}
static const style_t* look(const char* cell) { int r, c; at(cell, &r, &c); return book_style_at(B, S, r, c); }
static int kind(const char* cell) { int r, c; at(cell, &r, &c); const cell_t* x = sheet_at(B->sheet[S], r, c); return x ? x->type : -1; }

static void files(const char* dir) {
    DIR_ = dir;
    /* .xlsx, there and back */
    fresh();
    put("A1", "Name"); put("B1", "Amount"); put("A2", "'00123"); put("B2", "12.5"); put("A3", "<&\"' é 日本 _x0041_"); put("B3", "=B2*2"); put("A4", "2026-12-31"); put("B4", "15%");
    put("A5", "TRUE"); put("B5", "=1/0"); put("A6", "=CONCAT(A1,\"<b>\")"); put("B6", "=IF(B2>10,\"yes\",\"no\")"); put("C1", "'  two  spaces "); put("C2", "0.1"); put("C3", "=SUM(B2:B3)*$C$2");
    put("C4", "-1e-20"); put("C5", "123456789012345678"); put("D2", "#N/A");
    int s2 = book_add_sheet(B, "My sheet", 1);
    ok(s2 == 1, "a second sheet");
    S = 0; put("D1", "='My sheet'!A1+1");
    S = 1; put("A1", "41"); S = 0;
    book_restyle(B, area("A1", "B1"), SF_FLAG_ON, ST_BOLD, NULL);
    book_restyle(B, area("A1", "B1"), SF_FILL, 0xFFEE00, NULL);
    book_restyle(B, area("B2", "B3"), SF_FMT, 0, "#,##0.00");
    book_restyle(B, area("B2", "B2"), SF_COLOR, 0x2040C0, NULL);
    book_restyle(B, area("B3", "B3"), SF_BORDER, BD_TOP | BD_BOTTOM, NULL);
    book_restyle(B, area("A3", "A3"), SF_FLAG_ON, ST_WRAP | ST_ITALIC | ST_UNDERLINE | ST_STRIKE, NULL);
    book_restyle(B, area("A3", "A3"), SF_ALIGN, AL_CENTER, NULL);
    book_restyle(B, area("A2", "A2"), SF_SIZE, 20, NULL);
    book_set_width(B, 0, 0, 200); book_set_height(B, 0, 2, 60);
    B->sheet[0]->frozen_rows = 1; B->sheet[0]->frozen_cols = 2;
    B->active = 1;
    ok(B->dirty, "it is changed");
    save("a.xlsx");
    ok(!B->dirty, "saved: it is not");
    { book_t* now = B; B = book_new(); area_t w;
      put("A1", "1"); book_saved(B); put("A1", "2"); ok(B->dirty, "changed after that");
      book_undo(B, &w); ok(!B->dirty, "undone as far as what was saved: not changed");
      book_undo(B, &w); ok(B->dirty, "further: changed");
      book_redo(B, &w); ok(!B->dirty, "redone: not");
      put("A1", "12"); put("B1", "=A1*0.8"); put("C1", "0.1234567890123456"); put("D1", "=1/3");
      { size_t n; char* c = csv_text(B, 0, ',', &n);
        ok(!strcmp(c, "12,9.6,0.1234567890123456,0.333333333333333\r\n"), "a .csv: a result as it is shown, a number typed with all its digits"); free(c); }
      book_free(B); B = now; }
    char* before[2][60];
    for (int s = 0; s < 2; s++) for (int i = 0; i < 60; i++) { before[s][i] = (char*)malloc(300); book_show(B, s, i / 6, i % 6, before[s][i], 300); }
    load("a.xlsx");
    ok(B->nsheets == 2 && B->active == 1 && !strcmp(B->sheet[1]->name, "My sheet") && !B->dirty && !*B->lost && !B->unread, "sheets and what is in view");
    int same = 1;
    for (int s = 0; s < 2; s++) for (int i = 0; i < 60; i++) {
        char t[300];
        book_show(B, s, i / 6, i % 6, t, sizeof(t));
        if (strcmp(t, before[s][i])) { same = 0; printf("     %d %d %d: %s, was %s\n", s, i / 6, i % 6, t, before[s][i]); }
        free(before[s][i]);
    }
    ok(same, "all cells show the same");
    edits("B3", "=B2*2"); edits("A6", "=CONCAT(A1,\"<b>\")"); edits("C3", "=SUM(B2:B3)*$C$2"); edits("D1", "='My sheet'!A1+1"); edits("A2", "'00123"); edits("A3", "<&\"' é 日本 _x0041_"); is("D1", "42");
    ok(kind("A2") == V_STR && kind("A5") == V_BOOL && kind("D2") == V_ERR && kind("C1") == V_STR, "kinds");
    ok(look("A1")->flags == ST_BOLD && look("A1")->fill == 0xFFEE00 && look("B2")->color == 0x2040C0 && !strcmp(look("B2")->fmt, "#,##0.00") && look("B3")->border == (BD_TOP | BD_BOTTOM) &&
       look("A3")->flags == (ST_WRAP | ST_ITALIC | ST_UNDERLINE | ST_STRIKE) && look("A3")->align == AL_CENTER && look("A2")->size == 20 && !look("A1")->size && look("C1")->fill == NO_COLOR, "how they look");
    ok(col_width(B->sheet[0], 0) == 200 && col_width(B->sheet[0], 1) == COL_W && row_height(B->sheet[0], 2) == 60 && B->sheet[0]->frozen_rows == 1 && B->sheet[0]->frozen_cols == 2, "widths and what stays in view");
    put("B2", "20"); is("B3", "40.00"); is("B6", "yes");
    book_merge(B, area("D7", "F9"));
    save("a.xlsx"); save("a.xlsx");
    load("a.xlsx"); ok(B->sheet[0]->nmerges == 1 && B->sheet[0]->merges[0].r1 == 8 && B->sheet[0]->merges[0].c0 == 3, "merged cells, saved and read");

    /* as Excel writes it */
    load("excel.xlsx");
    ok(B->nsheets == 3 && !strcmp(B->sheet[0]->name, "Data & more") && !strcmp(B->sheet[2]->name, "Last"), "its sheets");
    is("A1", "Hello"); is("A2", "rich text"); is("A3", "1 < 2"); is("B1", "10"); is("B2", "20"); is("B3", "30"); is("C1", "20"); is("C2", "40"); is("C3", "60"); edits("C3", "=B3*2"); edits("C2", "=B2*2");
    is("D1", "2026-12-31"); is("D2", "50%"); is("D3", "1,234.50"); is("E1", "TRUE"); is("E2", "#DIV/0!"); is("E3", "in line"); is("F1", "b"); is("F2", "60"); edits("F2", "=SUM(B1:B3)"); is("F3", "77"); edits("F3", "77");
    ok(B->unread == 1, "one formula it does not know: its result stays");
    ok(look("A1")->flags == ST_BOLD && look("A1")->color == 0xFF0000 && look("A2")->fill == 0x4472C4 && look("A3")->color == NO_COLOR && look("A2")->border == 15, "its colours");
    ok(col_width(B->sheet[0], 0) == 145 && B->sheet[0]->frozen_rows == 1, "its widths");
    ok(B->sheet[0]->nmerges == 1 && sheet_merge(B->sheet[0], 4, 1) && !sheet_merge(B->sheet[0], 4, 2), "its merged cells");
    ok(!strstr(B->lost, "merged") && strstr(B->lost, "charts") && !strstr(B->lost, "macros"), B->lost);
    S = 1; is("A1", "60"); is("B7", "7"); S = 0;

    /* damaged, or something else */
    size_t n;
    char* d = read_file("excel.xlsx", &n);
    int crashes = 0;
    for (size_t cut = 0; cut < n; cut += 1 + n / 150) {
        char err[200];
        book_t* b;
        write_file("cut.xlsx", d, cut);
        if (!book_load(&b, file("cut.xlsx"), err, sizeof(err))) crashes += cut > 4;
        book_free(b);
    }
    ok(!crashes, "a file cut short is refused");
    for (size_t i = 0; i < 400; i++) {
        char err[200];
        book_t* b;
        size_t p = (i * 7919) % n;
        d[p] ^= (char)(1 << i % 8);
        write_file("cut.xlsx", d, n);
        if (!book_load(&b, file("cut.xlsx"), err, sizeof(err))) for (int s = 0; s < b->nsheets; s++) for (int k = 0; k < 60; k++) { char t[100]; book_show(b, s, k / 6, k % 6, t, sizeof(t)); }
        book_free(b);
        d[p] ^= (char)(1 << i % 8);
    }
    ok(1, "damaged files do no harm");
    free(d);
    refused("other.zip", "not a table"); refused("open.ods", "OpenDocument"); refused("nothing.xlsx", "No such file"); refused(".", "directory");
    write_file("old.xls", "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8); refused("old.xls", "old .xls");
    write_file("bin.csv", "\x7F" "ELF\0\0\0\1", 8); refused("bin.csv", "not a table");

    /* CSV */
    text("a,b,c\r\n1,2.5,x\r\n", "a|b|c/1|2.5|x"); text("a;b\n1,5;x\n2,25;y", "a|b/1.5|x/2.25|y"); text("a\tb\n1\t2\n", "a|b/1|2"); text("\xEF\xBB\xBFn,m\n1,2\n", "n|m/1|2");
    text("\"a, \"\"b\"\"\",c\n\"two\nlines\",d\n", "a, \"b\"|c/two\nlines|d"); text("00123,+41791234567,12345678901234567890\n1,2,3\n", "00123|+41791234567|12345678901234567890/1|2|3");
    text("=1+1,x\n@a,-5\n", "=1+1|x/@a|-5"); ok(kind("A1") == V_STR && kind("B2") == V_NUM, "a formula in a CSV is only text");
    text("2026-12-31,50%,TRUE\n", "2026-12-31|50%|TRUE"); text("caf\xE9;\x80\n", "café|€"); text("sep=;\na;b\n", "a|b"); text("", ""); text("one\n", "one"); text("a,b", "a|b"); text("x,\"1\"\n", "x|1"); ok(kind("B1") == V_STR, "what is in quotes is text");
    ok(!strcmp(B->sheet[0]->name, "t"), "the sheet has the file's name");
    static const char U16[] = "\xFF\xFE" "a\0\t\0\xE9\0\n\0" "1\0\t\0" "2\0";
    write_file("u.txt", U16, sizeof(U16) - 1); load("u.txt"); is("A1", "a"); is("B1", "é"); is("B2", "2");
    fresh();
    put("A1", "x,y"); put("B1", "say \"hi\""); put("A2", "'007"); put("B2", "1.25"); put("A3", "2026-12-31"); put("B3", "=B2*2"); put("C2", "0.1"); put("D4", "' a"); put("D3", "'12");
    book_restyle(B, area("C2", "C2"), SF_FMT, 0, "0"); book_restyle(B, area("H9", "H9"), SF_FILL, 0xFF, NULL);
    save("o.csv"); holds("o.csv", "\"x,y\",\"say \"\"hi\"\"\",,\r\n007,1.25,0.1,\r\n2026-12-31,2.5,,\"12\"\r\n,,,\" a\"\r\n");
    B->decimal = ',';
    save("o.csv"); holds("o.csv", "x,y;\"say \"\"hi\"\"\";;\r\n007;1,25;0,1;\r\n2026-12-31;2,5;;\"12\"\r\n;;;\" a\"\r\n");
    save("o.tsv"); load("o.tsv"); is("A1", "x,y"); is("A2", "007"); is("B2", "1.25");
    /* over what cannot be written: the old one stays */
    char err[200];
    ok(book_save(B, file("no/such/folder.xlsx"), err, sizeof(err)) == -1 && *err, "a folder that is not there");
}
