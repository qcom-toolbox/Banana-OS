/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Small commands POSIX asks for that no other package of the image brings,
 * each in a file of its own; which one, the name it is started by says. */
#include "tools.h"
#include <stdio.h>
#include <string.h>

int main(int argc, char** argv) {
    static const struct { const char* name; int (*run)(int, char**); } T[] = {
        { "getconf", getconf_main }, { "gencat", gencat_main }, { "iconv", iconv_main }, { "locale", locale_main },
        { "uuencode", uuencode_main }, { "uudecode", uudecode_main },
        { "compress", compress_main }, { "uncompress", uncompress_main }, { "time", time_main }, { "asa", asa_main },
        { "write", write_main }, { "talk", talk_main }, { "newgrp", newgrp_main }, { "sg", sg_main }, { "localedef", localedef_main }, { "ctags", ctags_main }, { "cxref", cxref_main }, { "confine", confine_main },
    };
    for (int pass = 0; pass < 2 && argc > 0; pass++) {          /* (unixtools getconf ... too) */
        const char* n = strrchr(argv[0], '/');
        n = n ? n + 1 : argv[0];
        for (unsigned i = 0; i < sizeof(T) / sizeof(T[0]); i++)
            if (!strcmp(n, T[i].name)) return T[i].run(argc, argv);
        argc--;
        argv++;
    }
    fputs("usage: getconf, gencat, iconv, locale, uuencode, uudecode, compress, uncompress, time, asa, write, talk, newgrp, sg, localedef, ctags, cxref or confine\n", stderr);
    return 2;
}
