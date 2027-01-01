/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "cron.h"
#include <stdio.h>
#include <string.h>

int main(int argc, char** argv) {
    static const struct { const char* name; int (*run)(int, char**); } T[] = {
        { "crond", crond_main }, { "crontab", crontab_main }, { "at", at_main }, { "batch", at_main }, { "atq", at_main }, { "atrm", at_main },
        { "mailx", mail_main }, { "mail", mail_main },
    };
    for (int pass = 0; pass < 2 && argc > 0; pass++) {          /* (cron crontab ... too) */
        const char* n = strrchr(argv[0], '/');
        n = n ? n + 1 : argv[0];
        for (unsigned i = 0; i < sizeof(T) / sizeof(T[0]); i++)
            if (!strcmp(n, T[i].name)) return T[i].run(argc, argv);
        argc--;
        argv++;
    }
    fputs("usage: crontab, at, batch, atq, atrm or mail\n", stderr);
    return 2;
}
