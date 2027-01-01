/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Sheets' workbook on the build machine (tools/test_sheets.py): formulas,
 * formats, what is typed, undo, copies, rows and columns, files */
#include "../../apps/sheets/book.h"
#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_ok, g_bad;
static book_t* B;
static int S;

static void at(const char* name, int* r, int* c) { if (!cell_parse(name, r, c)) { printf("no cell %s\n", name); exit(2); } }
static area_t area(const char* a, const char* z) { area_t x = { S, 0, 0, 0, 0 }; at(a, &x.r0, &x.c0); at(z, &x.r1, &x.c1); return x; }
static void ok(int yes, const char* what) { if (yes) g_ok++; else { g_bad++; printf("FAIL %s\n", what); } }
static void put(const char* cell, const char* text) {
    int r, c, p = 0;
    char err[128] = "";
    at(cell, &r, &c);
    if (book_type(B, S, r, c, text, err, sizeof(err), &p)) { g_bad++; printf("FAIL %s: %s is refused at %d: %s\n", cell, text, p, err); }
}
static const char* shown(const char* cell) { static char t[1024]; int r, c; at(cell, &r, &c); book_show(B, S, r, c, t, sizeof(t)); return t; }
static void is(const char* cell, const char* want) { const char* s = shown(cell); if (!strcmp(s, want)) g_ok++; else { g_bad++; printf("FAIL %s shows %s, not %s\n", cell, s, want); } }
static void edits(const char* cell, const char* want) { int r, c; at(cell, &r, &c); char* s = book_edit_text(B, S, r, c); if (!strcmp(s, want)) g_ok++; else { g_bad++; printf("FAIL %s is edited as %s, not %s\n", cell, s, want); } free(s); }
/* a formula alone, in a cell far away */
static void f(const char* text, const char* want) {
    char t[512];
    snprintf(t, sizeof(t), "=%s", text);
    book_set_style(B, S, 999, 50, 0);
    book_clear(B, (area_t){ S, 999, 50, 999, 50 }, 1);
    put("AY1000", t);
    book_set_style(B, S, 999, 50, 0);
    const char* s = shown("AY1000");
    if (!strcmp(s, want)) g_ok++; else { g_bad++; printf("FAIL %s gives %s, not %s\n", text, s, want); }
}
static void bad(const char* text) {
    char err[128];
    int p = -1;
    if (book_type(B, S, 999, 50, text, err, sizeof(err), &p) == -1 && *err && p >= 0 && p <= (int)strlen(text)) g_ok++;
    else { g_bad++; printf("FAIL %s was taken (at %d)\n", text, p); }
}
static void fmt(const char* f_, double v, const char* want) {
    char t[256];
    num_format(f_, v, B->decimal, t, sizeof(t), NULL);
    if (!strcmp(t, want)) g_ok++; else { g_bad++; printf("FAIL %.10g as %s is %s, not %s\n", v, f_, t, want); }
}
static void typed(const char* s, double want, const char* fm) {
    char f_[64];
    double v = -1;
    if (num_parse(s, B->decimal, &v, f_, sizeof(f_)) && fabs(v - want) < 1e-9 && !strcmp(f_, fm)) g_ok++;
    else { g_bad++; printf("FAIL %s typed is %.10g (%s), not %.10g (%s)\n", s, v, f_, want, fm); }
}
static void not_num(const char* s) { double v; char f_[64]; if (num_parse(s, B->decimal, &v, f_, sizeof(f_))) { g_bad++; printf("FAIL %s is a number: %g\n", s, v); } else g_ok++; }
static double noon(void) { return date_serial(2026, 12, 31) + 0.5; }
static void fresh(void) { book_free(B); B = book_new(); B->clock = noon; S = 0; }

static void formulas(void) {
    fresh();
    f("1+2*3", "7"); f("(1+2)*3", "9"); f("2^3^2", "64"); f("-2^2", "4"); f("10/4", "2.5"); f("50%", "0.5"); f("200*10%", "20"); f("1/0", "#DIV/0!");
    f("0.1+0.2", "0.3"); f("0.3-0.2-0.1", "0"); f("1e3", "1000"); f("\"a\"&\"b\"&1", "ab1"); f("\"say \"\"hi\"\"\"", "say \"hi\""); f("1=1", "TRUE"); f("\"a\"=\"A\"", "TRUE");
    f("2>10", "FALSE"); f("\"2\">10", "TRUE"); f("1<>2", "TRUE"); f("TRUE+1", "2"); f("\"3\"*2", "6"); f("\"x\"*2", "#VALUE!"); f("nothing", "#NAME?"); f("NOSUCH(1)", "#NAME?");
    f("#N/A", "#N/A"); f("1+#REF!", "#REF!"); f(" 1 + 1 ", "2"); f("1<2=TRUE", "TRUE"); f("--3", "3"); f("+4", "4"); f("5-3-1", "1"); f("100/10/5", "2");
    bad("=1+"); bad("=(1"); bad("=SUM(1"); bad("=1 2"); bad("=\"x"); bad("=NoSheet!A1"); bad("=IF()"); bad("=ABS(1,2)"); bad("=1+*2"); bad("=)"); bad("=A1:"); bad("='x");
    put("A1", "1"); put("A2", "2"); put("A3", "3"); put("A4", "text"); put("A5", "=A1+A2"); put("B1", "10"); put("B2", "20"); put("B3", "30");
    f("SUM(A1:A5)", "9"); f("SUM(A:A)", "9"); f("SUM(1:1)", "11"); f("SUM(A1:B3)", "66"); f("AVERAGE(A1:A3)", "2"); f("COUNT(A1:A9)", "4"); f("COUNTA(A1:A9)", "5"); f("COUNTBLANK(A1:A9)", "4");
    f("MIN(A1:B3)", "1"); f("MAX(A1:B3)", "30"); f("PRODUCT(A1:A3)", "6"); f("MEDIAN(1,2,3,10)", "2.5"); f("MODE(1,2,2,3)", "2"); f("STDEV(2,4,4,4,5,5,7,9)", "2.138089935"); f("STDEVP(2,4,4,4,5,5,7,9)", "2");
    f("VAR(1,2,3)", "1"); f("SUMSQ(3,4)", "25"); f("SUM(1,\"2\",TRUE)", "4"); f("SUM(A4)", "0"); f("AVERAGE(A4)", "#DIV/0!"); f("LARGE(B1:B3,2)", "20"); f("SMALL(B1:B3,1)", "10"); f("RANK(20,B1:B3)", "2");
    f("PERCENTILE(B1:B3,0.5)", "20"); f("QUARTILE(B1:B3,1)", "15"); f("SUMPRODUCT(A1:A3,B1:B3)", "140"); f("SUMPRODUCT((A1:A3>1)*B1:B3)", "50"); f("SUMPRODUCT(--(A1:A3>1))", "2");
    f("SUMIF(A1:A3,\">1\",B1:B3)", "50"); f("SUMIF(A1:A3,2)", "2"); f("COUNTIF(A1:A5,\"te*\")", "1"); f("COUNTIF(A1:A5,3)", "2"); f("COUNTIF(A1:A5,\"<>3\")", "3"); f("AVERAGEIF(A1:A3,\"<3\",B1:B3)", "15");
    f("SUMIFS(B1:B3,A1:A3,\">=2\",B1:B3,\"<30\")", "20"); f("COUNTIFS(A1:A3,\">1\",B1:B3,\">20\")", "1"); f("MAXIFS(B1:B3,A1:A3,\"<3\")", "20"); f("COUNTIF(A:A,\"\")", "1048571");
    f("IF(A1=1,\"yes\",\"no\")", "yes"); f("IF(A1=2,\"yes\")", "FALSE"); f("IF(FALSE,1/0,5)", "5"); f("IFERROR(1/0,\"oops\")", "oops"); f("IFNA(NA(),1)", "1"); f("IFNA(1/0,1)", "#DIV/0!"); f("IFS(A1>5,1,TRUE,2)", "2");
    f("SWITCH(A2,1,\"one\",2,\"two\",\"many\")", "two"); f("SWITCH(9,1,\"one\",\"many\")", "many"); f("AND(TRUE,A1=1)", "TRUE"); f("OR(FALSE,A1=2)", "FALSE"); f("NOT(TRUE)", "FALSE"); f("XOR(TRUE,TRUE)", "FALSE");
    f("ISBLANK(C9)", "TRUE"); f("ISNUMBER(A1)", "TRUE"); f("ISTEXT(A4)", "TRUE"); f("ISERROR(1/0)", "TRUE"); f("ISNA(NA())", "TRUE"); f("ISEVEN(4)", "TRUE");
    f("ROUND(2.675,2)", "2.68"); f("ROUND(-2.5,0)", "-3"); f("ROUND(1234,-2)", "1200"); f("ROUNDUP(1.21,1)", "1.3"); f("ROUNDDOWN(1.29,1)", "1.2"); f("ROUND(1.005,2)", "1.01"); f("INT(-1.5)", "-2"); f("TRUNC(-1.5)", "-1");
    f("MOD(-3,5)", "2"); f("MOD(5,0)", "#DIV/0!"); f("CEILING(4.1,2)", "6"); f("FLOOR(5.9,2)", "4"); f("MROUND(7,3)", "6"); f("SQRT(16)", "4"); f("SQRT(-1)", "#NUM!"); f("ABS(-2)", "2"); f("POWER(2,10)", "1024");
    f("LOG(8,2)", "3"); f("LOG10(1000)", "3"); f("LN(EXP(2))", "2"); f("PI()", "3.141592654"); f("SIN(PI()/2)", "1"); f("ATAN2(1,1)*4", "3.141592654"); f("FACT(5)", "120"); f("COMBIN(5,2)", "10"); f("PERMUT(5,2)", "20");
    f("GCD(12,18)", "6"); f("LCM(4,6)", "12"); f("QUOTIENT(7,2)", "3"); f("SIGN(-3)", "-1"); f("EVEN(3)", "4"); f("ODD(4)", "5"); f("DEGREES(PI())", "180");
    put("D1", "apple"); put("D2", "Banana"); put("D3", "cherry"); put("E1", "1.5"); put("E2", "2.5"); put("E3", "3.5");
    f("VLOOKUP(\"banana\",D1:E3,2,FALSE)", "2.5"); f("VLOOKUP(\"kiwi\",D1:E3,2,FALSE)", "#N/A"); f("VLOOKUP(2.5,A1:B3,2)", "20"); f("VLOOKUP(\"ch*\",D1:E3,2,0)", "3.5"); f("VLOOKUP(1,A1:B3,3,0)", "#REF!");
    f("HLOOKUP(10,A1:B3,3,0)", "30"); f("MATCH(\"cherry\",D1:D3,0)", "3"); f("MATCH(25,B1:B3)", "2"); f("MATCH(25,B1:B3,0)", "#N/A"); f("INDEX(D1:E3,2,1)", "Banana"); f("INDEX(B1:B3,3)", "30"); f("SUM(INDEX(A1:B3,0,2))", "60");
    f("INDEX(E1:E3,MATCH(\"apple\",D1:D3,0))", "1.5"); f("XLOOKUP(\"apple\",D1:D3,E1:E3)", "1.5"); f("XLOOKUP(\"kiwi\",D1:D3,E1:E3,\"none\")", "none"); f("XLOOKUP(25,B1:B3,A1:A3,0,-1)", "2"); f("XLOOKUP(25,B1:B3,A1:A3,0,1)", "3");
    f("CHOOSE(2,\"a\",\"b\")", "b"); f("SUM(OFFSET(A1,0,1,3,1))", "60"); f("INDIRECT(\"B\"&2)", "20"); f("SUM(INDIRECT(\"A1:A3\"))", "6"); f("ROW(B7)", "7"); f("COLUMN(C1)", "3"); f("ROWS(A1:A9)", "9"); f("ROW()", "1000"); f("ADDRESS(2,3)", "$C$2");
    f("LEN(\"été\")", "3"); f("LEFT(\"élan\",2)", "él"); f("RIGHT(\"élan\",2)", "an"); f("MID(\"abcdef\",2,3)", "bcd"); f("UPPER(\"été\")", "ÉTÉ"); f("LOWER(\"ABC\")", "abc"); f("PROPER(\"hello wORLD\")", "Hello World"); f("TRIM(\"  a   b \")", "a b");
    f("CONCATENATE(\"a\",1,TRUE)", "a1TRUE"); f("TEXTJOIN(\", \",TRUE,D1:D4)", "apple, Banana, cherry"); f("REPT(\"ab\",3)", "ababab"); f("SUBSTITUTE(\"a-b-c\",\"-\",\"+\")", "a+b+c"); f("SUBSTITUTE(\"a-b-c\",\"-\",\"+\",2)", "a-b+c");
    f("REPLACE(\"abcdef\",2,3,\"X\")", "aXef"); f("FIND(\"c\",\"abc\")", "3"); f("FIND(\"C\",\"abc\")", "#VALUE!"); f("SEARCH(\"C\",\"abc\")", "3"); f("SEARCH(\"b?d\",\"abcd\")", "2"); f("EXACT(\"a\",\"A\")", "FALSE"); f("CHAR(233)", "é"); f("CODE(\"A\")", "65");
    f("VALUE(\"12.5\")", "12.5"); f("VALUE(\"x\")", "#VALUE!"); f("TEXT(1234.5,\"#,##0.00\")", "1,234.50"); f("TEXT(DATE(2026,1,31),\"dd/mm/yyyy\")", "31/01/2026"); f("FIXED(1234.567,1)", "1,234.6");
    f("DATE(2026,1,31)", "46053"); f("YEAR(46053)", "2026"); f("MONTH(46053)", "1"); f("DAY(46053)", "31"); f("WEEKDAY(DATE(2026,12,31))", "5"); f("WEEKDAY(DATE(2026,12,31),2)", "4"); f("DATE(2026,14,1)-DATE(2027,2,1)", "0"); f("DATE(2026,3,0)-DATE(2026,2,28)", "0");
    f("EDATE(DATE(2026,1,31),1)-DATE(2026,2,28)", "0"); f("EOMONTH(DATE(2028,1,15),1)-DATE(2028,2,29)", "0"); f("DATEDIF(DATE(2000,5,20),DATE(2026,5,19),\"y\")", "25"); f("DAYS(DATE(2026,12,31),DATE(2026,1,1))", "364"); f("DATE(1900,1,1)", "1"); f("DATE(1900,3,1)", "61");
    f("NETWORKDAYS(DATE(2026,12,1),DATE(2026,12,31))", "23"); f("WORKDAY(DATE(2026,12,31),1)-DATE(2027,1,1)", "0"); f("WORKDAY(DATE(2026,12,31),2)-DATE(2027,1,4)", "0"); f("ISOWEEKNUM(DATE(2026,12,31))", "53"); f("WEEKNUM(DATE(2026,1,1))", "1"); f("ISOWEEKNUM(DATE(2027,1,1))", "53");
    f("HOUR(0.75)", "18"); f("MINUTE(TIME(10,42,7))", "42"); f("SECOND(TIME(10,42,7))", "7"); f("TODAY()", "46387"); f("NOW()-TODAY()", "0.5");
    f("ROUND(PMT(5%/12,360,200000),2)", "-1073.64"); f("ROUND(FV(5%,10,-100),2)", "1257.79"); f("ROUND(PV(5%,10,-100),2)", "772.17"); f("ROUND(NPER(1%,-100,1000),4)", "10.5886"); f("ROUND(RATE(360,-1073.64,200000)*12,4)", "0.05");
    f("ROUND(NPV(10%,-100,50,70),4)", "3.0053"); f("ROUND(IPMT(5%/12,1,360,200000),2)", "-833.33"); f("ROUND(PPMT(5%/12,1,360,200000),2)", "-240.31");
    put("G1", "-100"); put("G2", "60"); put("G3", "60"); f("ROUND(IRR(G1:G3),4)", "0.1307"); f("ROUND(CORREL(A1:A3,B1:B3),6)", "1"); f("SLOPE(B1:B3,A1:A3)", "10"); f("INTERCEPT(B1:B3,A1:A3)", "0");
    f("SOMME(A1:A3)", "6"); f("SI(A1=1;\"oui\";\"non\")", "oui"); f("SUM(A1;A2;1.5)", "4.5"); f("MOYENNE(1;2;3)", "2"); f("ANNÉE(46053)", "2026"); f("ZÄHLENWENN(A1:A3;\">1\")", "2"); f("_xlfn.CONCAT(\"a\",\"b\")", "ab");
    f("RAND()<1", "TRUE"); f("AND(RANDBETWEEN(1,6)>=1,RANDBETWEEN(1,6)<=6)", "TRUE");
    put("H1", "=H1+1"); is("H1", "#CIRC!"); put("H1", "=H2"); put("H2", "=H1"); is("H1", "#CIRC!"); is("H2", "#CIRC!"); put("H2", "7"); is("H1", "7");
    /* a long chain, from its far end */
    book_begin(B);
    put("J1", "1");
    for (int r = 1; r < 20000; r++) { char t[24]; snprintf(t, sizeof(t), "J%d+1", r); book_set_formula(B, S, r, 9, t); }
    book_end(B);
    is("J20000", "20000"); is("J5", "5");
    put("J1", "=J20000"); is("J300", "#CIRC!"); put("J1", "3"); is("J20000", "20002");
    /* every function has a name in its order, and help */
    int n;
    const char* const* names = formula_names(&n);
    for (int i = 0; i < n; i++) { ok(!i || strcmp(names[i - 1], names[i]) < 0, names[i]); ok(formula_help(names[i]) != NULL, names[i]); }
    /* read, written, read again: the same */
    static const char* const SAME[] = { "1+2*3", "(1+2)*3", "1-(2-3)", "-A1^2", "$A$1+B$2+$C3", "SUM(A1:B2,C:C,3:4)", "IF(A1>1,\"a\"\"b\",)", "50%", "A1&\" \"&B1", "2^(3^2)", "SUM($A:$B)", "NOSUCH(1,2)", "1E+20", "0.1", "-(1+2)" };
    for (size_t i = 0; i < sizeof(SAME) / sizeof(*SAME); i++) {
        node_t* x = formula_parse(B, 0, SAME[i], '.', NULL, 0, NULL);
        char* t = x ? formula_text(B, 0, x, '.') : NULL;
        if (t && !strcmp(t, SAME[i])) g_ok++; else { g_bad++; printf("FAIL %s is written back as %s\n", SAME[i], t ? t : "(nothing)"); }
        char* u = x ? formula_text(B, 0, x, ',') : NULL;
        node_t* y = u ? formula_parse(B, 0, u, ',', NULL, 0, NULL) : NULL;
        char* v = y ? formula_text(B, 0, y, '.') : NULL;
        if (v && !strcmp(v, SAME[i])) g_ok++; else { g_bad++; printf("FAIL %s, with a decimal comma %s, is read as %s\n", SAME[i], u ? u : "?", v ? v : "(nothing)"); }
        free(t); free(u); free(v);
        formula_free(x); formula_free(y);
    }
}

static void numbers(void) {
    fresh();
    fmt("", 1234.5, "1234.5"); fmt("", 1.0 / 3, "0.3333333333"); fmt("", 1e20, "1E+20"); fmt("", -0.0, "0"); fmt("", 123456789012.0, "123456789012"); fmt("General", 0.1 + 0.2, "0.3");
    fmt("0", 2.5, "3"); fmt("0.00", 1.005, "1.01"); fmt("0.00", -0.001, "0.00"); fmt("0.0#", 1.5, "1.5"); fmt("0.0#", 1.234, "1.23"); fmt("#,##0", 1234567, "1,234,567"); fmt("#,##0.00", 999.995, "1,000.00"); fmt("#", 0, ""); fmt("000", 7, "007");
    fmt("0%", 0.256, "26%"); fmt("0.0%", 0.256, "25.6%"); fmt("$#,##0.00", -1234.5, "-$1,234.50"); fmt("#,##0.00 €", 12, "12.00 €"); fmt("\"CHF \"#,##0.00", 5, "CHF 5.00"); fmt("0.00E+00", 12345, "1.23E+04"); fmt("0.00E+00", 0.00012, "1.20E-04"); fmt("0.0E+0", 9.99, "1.0E+1");
    fmt("#,##0;(#,##0)", -5, "(5)"); fmt("0;-0;\"none\"", 0, "none"); fmt("#,##0,", 1234567, "1,235"); fmt("0.0,,\" M\"", 2500000, "2.5 M"); fmt("[Red]0", 3, "3"); fmt("[>=100]\"big\";\"small\"", 5, "small"); fmt("[$€-407] 0", 3, "€ 3"); fmt("# ?/?", 2.5, "2 1/2"); fmt("# ?/?", 0.75, "3/4"); fmt("0\\x", 2, "2x");
    double d = date_serial(2026, 3, 5) + (14 * 3600 + 7 * 60 + 9) / 86400.0;
    fmt("yyyy-mm-dd", d, "2026-03-05"); fmt("dd.mm.yy", d, "05.03.26"); fmt("d/m/yyyy", d, "5/3/2026"); fmt("hh:mm", d, "14:07"); fmt("h:mm AM/PM", d, "2:07 PM"); fmt("yyyy-mm-dd hh:mm:ss", d, "2026-03-05 14:07:09"); fmt("dddd d mmmm yyyy", d, "Thursday 5 March 2026"); fmt("ddd, mmm d", d, "Thu, Mar 5"); fmt("mm:ss", d, "07:09"); fmt("[h]:mm", 1.5, "36:00"); fmt("yyyy-mm-dd", 60, "1900-02-29");
    fmt("yyyy-mm-dd", 1, "1900-01-01"); fmt("hh:mm:ss", 0.999999999, "00:00:00"); fmt("ss.00", 1.257 / 86400, "01.26");
    num_language("fr"); fmt("dddd d mmmm yyyy", d, "jeudi 5 mars 2026"); num_language("en");
    for (int k = 0; k < 2958466; k += 97) { int y, m, dd, h, mi, s, w; date_parts(k, &y, &m, &dd, &h, &mi, &s, &w); if (k != 60 && k > 0 && date_serial(y, m, dd) != k) { ok(0, "a day and back"); break; } }
    typed("12", 12, ""); typed("-3.5", -3.5, ""); typed("1,234.50", 1234.5, "#,##0.00"); typed("1 234", 1234, "#,##0"); typed("1'234.5", 1234.5, "#,##0.00"); typed("(5)", -5, ""); typed("50%", 0.5, "0%"); typed("12.5 %", 0.125, "0.0%"); typed("$5", 5, "$#,##0"); typed("-$5.25", -5.25, "$#,##0.00");
    typed("12 €", 12, "#,##0 €"); typed("CHF 5", 5, "\"CHF \"#,##0"); typed("5.50 CHF", 5.5, "#,##0.00 \"CHF\""); typed("1e3", 1000, "0.00E+00"); typed(".5", 0.5, ""); typed("5.", 5, ""); typed(" 7 ", 7, "");
    typed("2026-01-31", 46053, "yyyy-mm-dd"); typed("31.01.2026", 46053, "dd.mm.yyyy"); typed("31/1/26", 46053, "dd/mm/yyyy"); typed("1/31/2026", 46053, "mm/dd/yyyy"); typed("12:30", 0.520833333333333, "hh:mm"); typed("2:07 PM", 0.588194444444444, "h:mm AM/PM"); typed("2026-01-31 06:00", 46053.25, "yyyy-mm-dd hh:mm"); typed("30:00", 1.25, "[h]:mm");
    not_num("abc"); not_num(""); not_num("1,23"); not_num("1.2.3.4"); not_num("12a"); not_num("31.02.2026"); not_num("1,2345"); not_num("-"); not_num("%"); not_num("$"); not_num("1e"); not_num("25:99"); not_num("1/2"); not_num("1 2"); not_num("inf"); not_num("0x10");
    B->decimal = ',';
    typed("1,5", 1.5, ""); typed("1 234,50", 1234.5, "#,##0.00"); typed("1.234,5", 1234.5, "#,##0.00"); fmt("#,##0.00", 1234.5, "1 234,50"); not_num("1.5");
    put("A1", "1,5"); put("A2", "=A1*2,5"); put("A3", "=SUM(A1;0,5)"); put("A4", "=ROUND(A2;1)"); is("A2", "3,75"); is("A3", "2"); is("A4", "3,8"); edits("A1", "1,5"); edits("A3", "=SUM(A1;0,5)"); put("A5", "=A1&\"\""); is("A5", "1,5");
}

static void cells(void) {
    fresh();
    put("A1", "TRUE"); is("A1", "TRUE"); put("A1", "'12"); is("A1", "12"); edits("A1", "'12"); f("ISTEXT(A1)", "TRUE"); put("A1", "#N/A"); is("A1", "#N/A"); put("A1", "hello"); edits("A1", "hello"); put("A1", ""); is("A1", ""); put("A1", "="); is("A1", "="); put("A1", "'=1+1"); is("A1", "=1+1"); edits("A1", "'=1+1");
    put("B1", "50%"); is("B1", "50%"); edits("B1", "50%"); put("B1", "7"); is("B1", "7%"); put("B2", "2026-01-31"); is("B2", "2026-01-31"); edits("B2", "2026-01-31"); put("B3", "=B2+1"); is("B3", "2026-02-01"); put("B4", "=B3-B2"); is("B4", "1"); put("B5", "12:30"); edits("B5", "12:30");
    put("B6", "=TODAY()"); is("B6", "2026-12-31"); put("B7", "$5"); put("B8", "=SUM(B7:B7)*2"); is("B8", "$10"); put("B9", "0.1"); edits("B9", "0.1"); put("B9", "1234567890.123"); edits("B9", "1234567890.123");
    ok(book_undo(B, NULL), "undo"); is("B9", "0.1"); ok(book_redo(B, NULL), "redo"); is("B9", "1234567890"); while (book_undo(B, NULL)) ; is("B9", ""); is("B2", ""); is("A1", ""); ok(!book_undo(B, NULL), "nothing left"); while (book_redo(B, NULL)) ; is("B2", "2026-01-31"); is("B3", "2026-02-01"); is("A1", "=1+1");
    /* copied: relative and fixed */
    fresh();
    put("A1", "1"); put("A2", "2"); put("B1", "=A1*$A$2"); put("C1", "=A$1+$A1");
    book_t* c = book_clip(B, area("B1", "C1"));
    book_paste(B, c, area("B1", "C1"), area("B2", "B2"), 0); edits("B2", "=A2*$A$2"); edits("C2", "=A$1+$A2"); is("B2", "4"); is("C2", "3");
    book_paste(B, c, area("B1", "C1"), area("B3", "C6"), 0); edits("B6", "=A6*$A$2");
    book_paste(B, c, area("B1", "C1"), area("A9", "A9"), 0); edits("A9", "=#REF!*$A$2"); is("A9", "#REF!"); ok(book_undo(B, NULL), "undo a paste"); is("A9", "");
    book_free(c);
    /* cut: what spoke of it follows */
    put("E1", "=SUM(A1:A2)"); put("E2", "=A1");
    c = book_clip(B, area("A1", "A2"));
    book_paste(B, c, area("A1", "A2"), area("G5", "G5"), 1); book_free(c);
    is("A1", ""); is("G5", "1"); edits("E1", "=SUM(G5:G6)"); edits("E2", "=G5"); is("E1", "3"); edits("B1", "=G5*$G$6"); ok(book_undo(B, NULL), "undo a cut"); edits("E1", "=SUM(A1:A2)"); is("A1", "1"); is("G5", "");
    /* rows and columns */
    book_insert_rows(B, S, 1, 2); is("A4", "2"); edits("E1", "=SUM(A1:A4)"); edits("B4", "=A4*$A$4"); is("E1", "3"); ok(book_undo(B, NULL), "undo rows"); is("A2", "2"); edits("E1", "=SUM(A1:A2)");
    book_delete_rows(B, S, 0, 1); edits("E1", "=#REF!"); is("A1", "2"); ok(book_undo(B, NULL), "undo a removed row"); edits("E2", "=A1");
    book_delete_rows(B, S, 1, 1); edits("E1", "=SUM(A1:A1)"); ok(book_undo(B, NULL), "undo");
    book_insert_cols(B, S, 0, 1); is("B1", "1"); edits("F1", "=SUM(B1:B2)"); book_delete_cols(B, S, 0, 1); edits("E1", "=SUM(A1:A2)"); is("A2", "2"); book_delete_cols(B, S, 0, 1); edits("D1", "=SUM(#REF!)"); ok(book_undo(B, NULL) && book_undo(B, NULL) && book_undo(B, NULL), "undo columns"); edits("E1", "=SUM(A1:A2)");
    book_set_num(B, S, ROWS_MAX - 1, 0, 1); ok(book_insert_rows(B, S, 0, 1) == -1, "no room"); f("SUM(A:A)", "4");
    /* sheets */
    fresh();
    put("A1", "5");
    int two = book_add_sheet(B, "My data", -1); S = two; put("A1", "=Sheet1!A1*2"); is("A1", "10"); put("B1", "3"); S = 0; put("B1", "='My data'!B1+1"); is("B1", "4"); edits("B1", "='My data'!B1+1");
    ok(book_rename_sheet(B, two, "It's") == 0, "rename"); edits("B1", "='It''s'!B1+1"); ok(book_rename_sheet(B, two, "sheet1") == -1, "a name twice"); ok(book_add_sheet(B, "Sheet1", -1) == 2 && !strcmp(B->sheet[2]->name, "Sheet1 (2)"), "another name");
    ok(book_move_sheet(B, two, 0) == 0, "move"); S = 1; edits("B1", "='It''s'!B1+1"); is("B1", "4"); ok(book_remove_sheet(B, 0) == 0, "remove"); S = 0; edits("B1", "=#REF!+1"); ok(book_undo(B, NULL), "undo"); S = 1; is("B1", "4");
    /* fills */
    fresh();
    put("A1", "1"); put("A2", "3"); book_fill(B, area("A1", "A2"), area("A1", "A5")); is("A5", "9"); put("B1", "2026-01-30"); book_fill(B, area("B1", "B1"), area("B1", "B3")); is("B3", "2026-02-01"); put("C1", "Mon"); book_fill(B, area("C1", "C1"), area("C1", "C8")); is("C7", "Sun"); is("C8", "Mon"); put("D1", "Item 9"); book_fill(B, area("D1", "D1"), area("D1", "D3")); is("D3", "Item 11");
    put("E1", "=A1*2"); book_fill(B, area("E1", "E1"), area("E1", "E5")); is("E5", "18"); put("F1", "x"); put("F2", "y"); book_fill(B, area("F1", "F2"), area("F1", "F5")); is("F5", "x"); put("G5", "10"); put("G6", "20"); book_fill(B, area("G5", "G6"), area("G3", "G6")); is("G3", "-10"); put("H1", "5"); book_fill(B, area("H1", "H1"), area("H1", "K1")); is("K1", "5"); put("H2", "January"); book_fill(B, area("H2", "H2"), area("H2", "J2")); is("J2", "March");
    /* sorted */
    fresh();
    put("A1", "name"); put("B1", "n"); put("A2", "b"); put("B2", "2"); put("A3", "C"); put("B3", "3"); put("A4", "a"); put("B4", "1"); put("C2", "=B2*10"); put("C3", "=B3*10"); put("C4", "=B4*10");
    book_sort(B, area("A1", "C4"), 0, 0, 1); is("A1", "name"); is("A2", "a"); is("A4", "C"); is("C2", "10"); edits("C2", "=B2*10"); book_sort(B, area("A1", "C4"), 1, 1, 1); is("A2", "C"); is("C2", "30"); ok(book_undo(B, NULL), "undo a sort"); is("A2", "a");
    int r = 0, k = 0; ok(book_find(B, S, "c", 0, &r, &k) && r == 3 && k == 0, "find"); r = 0; k = -1; ok(!book_find(B, S, "zebra", 0, &r, &k), "find nothing"); ok(book_find(B, S, "NAME", 1, &r, &k) && r == 0 && k == 0, "find, capitals");
    /* cells made one */
    fresh();
    put("A1", "1"); put("B1", "2"); put("C3", "9"); put("D1", "=SUM(A1:C2)"); is("D1", "3");
    ok(book_merge(B, area("A1", "B2")) == 1, "merge: a value went"); is("A1", "1"); is("B1", ""); is("D1", "1"); ok(B->sheet[S]->nmerges == 1 && sheet_merge(B->sheet[S], 1, 1) && !sheet_merge(B->sheet[S], 2, 1), "merged");
    ok(book_undo(B, NULL), "undo"); ok(!B->sheet[S]->nmerges, "undone"); is("B1", "2"); ok(book_redo(B, NULL) && B->sheet[S]->nmerges == 1, "again"); is("B1", "");
    area_t w = sheet_widen(B->sheet[S], area("B2", "C3")); ok(w.r0 == 0 && w.c0 == 0 && w.r1 == 2 && w.c1 == 2, "widened");
    ok(book_merge(B, area("B3", "C3")) == 0, "merge: nothing went"); is("B3", "9"); is("C3", "");
    book_insert_rows(B, S, 1, 2); ok(B->sheet[S]->merges[0].r1 == 3 && B->sheet[S]->merges[1].r0 == 4, "rows come in it"); ok(book_undo(B, NULL) && B->sheet[S]->merges[0].r1 == 1, "undo rows");
    book_delete_rows(B, S, 1, 1); ok(B->sheet[S]->nmerges == 2 && B->sheet[S]->merges[0].r1 == 0 && B->sheet[S]->merges[1].r0 == 1, "a row of it goes"); book_delete_cols(B, S, 1, 1); ok(!B->sheet[S]->nmerges, "down to one cell"); ok(book_undo(B, NULL) && book_undo(B, NULL) && B->sheet[S]->nmerges == 2, "undo both");
    book_insert_cols(B, S, 0, 1); ok(B->sheet[S]->merges[0].c0 == 1 && B->sheet[S]->merges[0].c1 == 2, "moved by a column"); book_undo(B, NULL);
    { book_t* c = book_clip(B, area("A1", "B2")); book_paste(B, c, area("A1", "B2"), area("F5", "F5"), 0); ok(B->sheet[S]->nmerges == 3 && sheet_merge(B->sheet[S], 5, 6), "pasted merged"); is("F5", "1"); book_free(c);
      c = book_clip(B, area("B3", "B3")); book_paste(B, c, area("B3", "B3"), area("F5", "F5"), 0); is("F5", "9"); ok(B->sheet[S]->nmerges == 3, "a value into it: still one"); book_free(c);
      c = book_clip(B, area("F5", "G6")); book_paste(B, c, area("F5", "G6"), area("H9", "H9"), 1); is("H9", "9"); is("F5", ""); ok(!sheet_merge(B->sheet[S], 4, 5) && sheet_merge(B->sheet[S], 9, 8), "cut and pasted"); book_free(c); }
    ok(book_sort(B, area("A1", "C3"), 0, 0, 0) == -1 && book_fill(B, area("A1", "A2"), area("A1", "A5")) == -1, "sort and fill refuse");
    book_unmerge(B, area("B2", "B2")); ok(!sheet_merge(B->sheet[S], 0, 0) && sheet_merge(B->sheet[S], 2, 1), "apart again"); is("A1", "1");
    /* looks */
    fresh(); put("F9", "");
    book_restyle(B, area("A1", "A2"), SF_FLAG_ON, ST_BOLD, NULL); ok(book_style_at(B, S, 0, 0)->flags == ST_BOLD, "bold"); area_t whole = { S, 0, 5, ROWS_MAX - 1, 5 }; book_restyle(B, whole, SF_FMT, 0, "0.00"); put("F9", "2"); is("F9", "2.00"); ok(book_undo(B, NULL) && book_undo(B, NULL), "undo"); put("F9", "2"); is("F9", "2");
    book_set_width(B, S, 0, 200); ok(col_width(B->sheet[S], 0) == 200, "width"); ok(book_undo(B, NULL), "undo"); ok(col_width(B->sheet[S], 0) == COL_W, "width back");
}

#include "sheets_files.h"
#include "sheets_charts.h"

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    setlocale(LC_CTYPE, "C.UTF-8");
    formulas();
    numbers();
    cells();
    files(argc > 1 ? argv[1] : ".");
    charts();
    book_free(B);
    printf("sheets: %d passed, %d failed\n", g_ok, g_bad);
    return g_bad != 0;
}
