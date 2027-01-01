/* SPDX-License-Identifier: GPL-3.0-or-later */
/* locale: which one programs run in, and what it says. Banana OS's C library
 * has two, "C" and "C.UTF-8", which write numbers and dates the same way. */
#include "tools.h"
#include <langinfo.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const struct { const char* name; } CATS[] = { { "LC_CTYPE" }, { "LC_NUMERIC" }, { "LC_TIME" }, { "LC_COLLATE" }, { "LC_MONETARY" }, { "LC_MESSAGES" } };
#define T(cat, name, item, count) { cat, name, item, count, 1 }

static const struct { const char *cat, *name; nl_item item; int count, text; } KEYS[] = {
    T("LC_CTYPE", "charmap", CODESET, 1),
    T("LC_NUMERIC", "decimal_point", RADIXCHAR, 1), T("LC_NUMERIC", "thousands_sep", THOUSEP, 1),
    T("LC_TIME", "abday", ABDAY_1, 7), T("LC_TIME", "day", DAY_1, 7), T("LC_TIME", "abmon", ABMON_1, 12), T("LC_TIME", "mon", MON_1, 12),
    T("LC_TIME", "am_pm", AM_STR, 2), T("LC_TIME", "d_t_fmt", D_T_FMT, 1), T("LC_TIME", "d_fmt", D_FMT, 1), T("LC_TIME", "t_fmt", T_FMT, 1),
    T("LC_TIME", "t_fmt_ampm", T_FMT_AMPM, 1),
    T("LC_MESSAGES", "yesexpr", YESEXPR, 1), T("LC_MESSAGES", "noexpr", NOEXPR, 1),
};

static void show(size_t k, int with) {
    if (with) printf("%s=", KEYS[k].name);
    for (int i = 0; i < KEYS[k].count; i++)
        printf(with ? "%s\"%s\"" : "%s%s", i ? ";" : "", nl_langinfo(KEYS[k].item + i));
    putchar('\n');
}

int locale_main(int argc, char** argv) {
    int c, cat = 0, key = 0, r = 0;
    setlocale(LC_ALL, "");
    while ((c = getopt(argc, argv, "amck")) != -1) {
        if (c == 'a') { puts("C\nC.UTF-8\nPOSIX"); return 0; }
        if (c == 'm') { puts("UTF-8"); return 0; }
        if (c == 'c') cat = 1;
        else if (c == 'k') key = 1;
        else { fputs("usage: locale [-a | -m]\n       locale [-ck] NAME...\n", stderr); return 1; }
    }
    if (optind == argc) {
        const char *lang = getenv("LANG"), *all = getenv("LC_ALL");
        printf("LANG=%s\n", lang ? lang : "");
        for (size_t i = 0; i < sizeof(CATS) / sizeof(CATS[0]); i++) {
            const char* v = getenv(CATS[i].name);
            if (all && *all) printf("%s=\"%s\"\n", CATS[i].name, all);
            else if (v && *v) printf("%s=%s\n", CATS[i].name, v);
            else printf("%s=\"%s\"\n", CATS[i].name, lang && *lang ? lang : "POSIX");
        }
        printf("LC_ALL=%s\n", all ? all : "");
        return 0;
    }
    for (int i = optind; i < argc; i++) {
        int found = 0;
        const char* last = "";
        for (size_t k = 0; k < sizeof(KEYS) / sizeof(KEYS[0]); k++) {
            if (strcmp(argv[i], KEYS[k].cat) && strcmp(argv[i], KEYS[k].name)) continue;
            if (cat && strcmp(last, KEYS[k].cat)) puts(last = KEYS[k].cat);
            show(k, key);
            found = 1;
        }
        for (size_t k = 0; !found && k < sizeof(CATS) / sizeof(CATS[0]); k++)
            if (!strcmp(argv[i], CATS[k].name)) { if (cat) puts(CATS[k].name); found = 1; }
        if (!found) { fprintf(stderr, "locale: %s is not known\n", argv[i]); r = 1; }
    }
    return r;
}
