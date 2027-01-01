/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host test of apps/cron: the tables' lines, and the times `at` takes. */
#include "../../apps/cron/cron.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_bad, g_ok;
#define OK(c, ...) do { if (c) g_ok++; else { g_bad++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); putchar('\n'); } } while (0)

static struct tm at(int y, int mo, int d, int h, int m) {
    struct tm t = { .tm_year = y - 1900, .tm_mon = mo - 1, .tm_mday = d, .tm_hour = h, .tm_min = m, .tm_isdst = -1 };
    mktime(&t);
    return t;
}
static int due(const char* l, int y, int mo, int d, int h, int m) {
    tab_t t;
    char e[120], b[200];
    snprintf(b, sizeof(b), "%s true\n", l);
    if (tab_parse(&t, b, 0, e, sizeof(e)) != 0) return -1;
    struct tm tm = at(y, mo, d, h, m);
    int r = tab_due(&t.e[0], &tm);
    tab_free(&t);
    return r;
}
static void wrong(const char* text, const char* says) {
    tab_t t;
    char e[120] = "accepted";
    int r = tab_parse(&t, text, 0, e, sizeof(e));
    OK(r == -1 && !strcmp(e, says), "%s -> %s", text, e);
    if (!r) tab_free(&t);
}
static void when(const char* w, const char* want) {
    struct tm now = at(2027, 1, 1, 14, 20), tm;                  /* a Friday */
    now.tm_sec = 30;
    time_t n = mktime(&now), t;
    char e[200], b[40];
    if (when_parse(w, n, &t, e, sizeof(e)) != 0) strcpy(b, strstr(e, "passed") ? "passed" : "no");
    else { localtime_r(&t, &tm); strftime(b, sizeof(b), "%Y-%m-%d %H:%M:%S", &tm); }
    OK(!strcmp(b, want), "at %s -> %s, not %s", w, b, want);
}
static void stamp(const char* w, const char* want) {
    struct tm now = at(2027, 1, 1, 14, 20), tm;
    time_t t;
    char b[40] = "no";
    if (when_stamp(w, mktime(&now), &t) == 0) { localtime_r(&t, &tm); strftime(b, sizeof(b), "%Y-%m-%d %H:%M:%S", &tm); }
    OK(!strcmp(b, want), "at -t %s -> %s", w, b);
}

int main(void) {
    setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1);
    tzset();
    /* 2027-01-01 is a Friday */
    OK(due("* * * * *", 2027, 1, 1, 0, 0) == 1, "every minute");
    OK(due("*/10 * * * *", 2027, 1, 1, 5, 20) == 1 && due("*/10 * * * *", 2027, 1, 1, 5, 21) == 0, "*/10");
    OK(due("5/20 * * * *", 2027, 1, 1, 5, 45) == 1 && due("5/20 * * * *", 2027, 1, 1, 5, 40) == 0, "5/20");
    OK(due("0-30/15,59 8 * * *", 2027, 1, 1, 8, 59) == 1 && due("0-30/15,59 8 * * *", 2027, 1, 1, 8, 45) == 0, "lists and ranges");
    OK(due("30 7 * * 1-5", 2027, 1, 1, 7, 30) == 1 && due("30 7 * * 1-5", 2027, 1, 2, 7, 30) == 0, "weekdays");
    OK(due("0 0 * * 7", 2027, 1, 3, 0, 0) == 1 && due("0 0 * * 0", 2027, 1, 3, 0, 0) == 1 && due("0 0 * * sun", 2027, 1, 3, 0, 0) == 1, "Sunday, three ways");
    OK(due("0 0 * * fri-sat", 2027, 1, 2, 0, 0) == 1, "fri-sat");
    OK(due("0 0 1 * *", 2027, 1, 1, 0, 0) == 1 && due("0 0 1 * *", 2027, 1, 2, 0, 0) == 0, "the first of the month");
    OK(due("0 0 13 * fri", 2027, 1, 13, 0, 0) == 1 && due("0 0 13 * fri", 2027, 1, 1, 0, 0) == 1 && due("0 0 13 * fri", 2027, 1, 12, 0, 0) == 0, "a day or a weekday: either");
    OK(due("0 0 * feb,Dec *", 2027, 12, 9, 0, 0) == 1 && due("0 0 * feb,Dec *", 2027, 1, 9, 0, 0) == 0, "months by name");
    OK(due("@daily", 2027, 1, 9, 0, 0) == 1 && due("@daily", 2027, 1, 9, 1, 0) == 0 && due("@hourly", 2027, 1, 9, 1, 0) == 1, "@daily, @hourly");
    OK(due("@weekly", 2027, 1, 3, 0, 0) == 1 && due("@monthly", 2027, 1, 3, 0, 0) == 0 && due("@yearly", 2027, 1, 1, 0, 0) == 1, "@weekly, @monthly, @yearly");
    OK(due("@reboot", 2027, 1, 1, 0, 0) == 0, "@reboot is no time");

    wrong("60 * * * * x\n", "line 1: bad minute");
    wrong("# hello\n\n* 24 * * * x\n", "line 3: bad hour");
    wrong("* * 0 * * x\n", "line 1: bad day of the month");
    wrong("* * * 13 * x\n", "line 1: bad month");
    wrong("* * * * 8 x\n", "line 1: bad day of the week");
    wrong("* * * * *\n", "line 1: no command");
    wrong("* * *\n", "line 1: bad month");
    wrong("5-1 * * * * x\n", "line 1: bad minute");
    wrong("*/0 * * * * x\n", "line 1: bad minute");
    wrong("1, * * * * x\n", "line 1: bad minute");
    wrong("@often x\n", "line 1: no such @word");
    wrong("hello\n", "line 1: bad minute");
    wrong("99999999999999999999 * * * * x\n", "line 1: bad minute");

    tab_t t;
    char e[120];
    OK(tab_parse(&t, "MAILTO=\"\"\nA = 'b c' \n* * * * * cat%one%two \\% 2\r\n  B=2\n@daily B=3 run\n", 0, e, sizeof(e)) == 0, "%s", e);
    OK(t.n == 2 && t.nenv == 3 && !strcmp(t.env[0], "MAILTO=") && !strcmp(t.env[1], "A=b c") && !strcmp(t.env[2], "B=2"), "settings");
    OK(!strcmp(t.e[0].cmd, "cat") && t.e[0].input && !strcmp(t.e[0].input, "one\ntwo % 2") && t.e[0].env == 2, "%% is the input: %s", t.e[0].input ? t.e[0].input : "none");
    OK(!strcmp(t.e[1].cmd, "B=3 run") && !t.e[1].input && t.e[1].env == 3, "a command that sets");
    tab_free(&t);
    OK(tab_parse(&t, "17 * * * * root  cd / && run\n@reboot www-data x y\n", 1, e, sizeof(e)) == 0 && t.n == 2 && !strcmp(t.e[0].user, "root") &&
       !strcmp(t.e[0].cmd, "cd / && run") && !strcmp(t.e[1].user, "www-data") && t.e[1].reboot, "the system's table");
    tab_free(&t);
    OK(tab_parse(&t, "", 0, e, sizeof(e)) == 0 && t.n == 0, "nothing");
    tab_free(&t);

    when("now", "2027-01-01 14:20:30");
    when("now + 1 minute", "2027-01-01 14:21:30");
    when("now+2hours", "2027-01-01 16:20:30");
    when("now + 3 days", "2027-01-04 14:20:30");
    when("now next week", "2027-01-08 14:20:30");
    when("now + 1 month", "2027-02-01 14:20:30");
    when("15:30", "2027-01-01 15:30:00");
    when("1530", "2027-01-01 15:30:00");
    when("8", "2027-01-02 08:00:00");
    when("8:15am", "2027-01-02 08:15:00");
    when("5pm", "2027-01-01 17:00:00");
    when("5 PM tomorrow", "2027-01-02 17:00:00");
    when("12am", "2027-01-02 00:00:00");
    when("12:10pm today", "passed");
    when("noon", "2027-01-02 12:00:00");
    when("midnight", "2027-01-02 00:00:00");
    when("noon fri", "2027-01-08 12:00:00");
    when("4pm friday", "2027-01-01 16:00:00");
    when("8 sun", "2027-01-03 08:00:00");
    when("noon jan 5", "2027-01-05 12:00:00");
    when("noon Jan 1", "passed");
    when("0815am Jan 24", "2027-01-24 08:15:00");
    when("noon dec 24, 2028", "2028-12-24 12:00:00");
    when("noon june 3 2029", "2029-06-03 12:00:00");
    when("noon feb 30", "no");
    when("13pm", "no");
    when("24:00", "no");
    when("12:60", "no");
    when("teatime", "no");
    when("now + 2 potatoes", "no");
    when("now + hours", "no");
    when("noon tomorrow please", "no");
    when("", "no");
    when("14:00 + 1 hour", "2027-01-01 15:00:00");
    when("10:00 + 1 week", "2027-01-08 10:00:00");
    when("15:00 utc", "2027-01-01 16:00:00");
    when("2:30 mar 28", "2027-03-28 03:30:00");                  /* (the hour that is not) */
    stamp("01011500", "2027-01-01 15:00:00");
    stamp("2801021504.05", "2028-01-02 15:04:05");
    stamp("202812312359", "2028-12-31 23:59:00");
    stamp("1301", "no");
    stamp("13011500", "no");
    stamp("0101150", "no");
    printf("%d checks passed, %d failed\n", g_ok, g_bad);
    return g_bad != 0;
}
