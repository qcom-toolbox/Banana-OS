/* SPDX-License-Identifier: BSD-2-Clause */
/* c89, c99, c17 - the C compiler by its names in POSIX: gcc, held to that
 * edition of the language */
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char** argv) {
    const char* me = strrchr(argv[0], '/') ? strrchr(argv[0], '/') + 1 : argv[0];
    char** v = malloc(sizeof(char*) * ((size_t)argc + 3));
    int n = 0;
    if (!v) { perror(me); return 1; }
    v[n++] = "gcc";
    v[n++] = !strcmp(me, "c89") ? "-std=c89" : !strcmp(me, "c17") ? "-std=c17" : "-std=c99";
    v[n++] = "-pedantic";
    for (int i = 1; i < argc; i++) {
        /* (-O takes its level as the next word too: "c99 -O 1") */
        if (!strcmp(argv[i], "-O") && i + 1 < argc && isdigit((unsigned char)argv[i + 1][0]) && !argv[i + 1][1]) {
            static char o[4] = "-O";
            o[2] = argv[++i][0];
            v[n++] = o;
        } else v[n++] = argv[i];
    }
    v[n] = NULL;
    execvp("gcc", v);
    if (errno == ENOENT) fprintf(stderr, "%s: GCC is not installed: doas apt install gcc\n", me);
    else perror("gcc");
    return 127;
}
