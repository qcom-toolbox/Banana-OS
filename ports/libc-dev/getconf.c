/* SPDX-License-Identifier: BSD-2-Clause */
/* getconf NAME [PATH] - what sysconf(3) and pathconf(3) answer; -a: all */
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const struct { const char* name; int id; } SYS[] = {
    { "ARG_MAX", _SC_ARG_MAX }, { "CHILD_MAX", _SC_CHILD_MAX }, { "CLK_TCK", _SC_CLK_TCK },
    { "NGROUPS_MAX", _SC_NGROUPS_MAX }, { "OPEN_MAX", _SC_OPEN_MAX }, { "PAGESIZE", _SC_PAGESIZE },
    { "PAGE_SIZE", _SC_PAGESIZE }, { "_NPROCESSORS_CONF", _SC_NPROCESSORS_CONF },
    { "NPROCESSORS_CONF", _SC_NPROCESSORS_CONF }, { "_NPROCESSORS_ONLN", _SC_NPROCESSORS_ONLN },
    { "NPROCESSORS_ONLN", _SC_NPROCESSORS_ONLN }, { "_PHYS_PAGES", _SC_PHYS_PAGES },
    { "HOST_NAME_MAX", _SC_HOST_NAME_MAX }, { "LOGIN_NAME_MAX", _SC_LOGIN_NAME_MAX },
};
static const struct { const char* name; long v; } FIXED[] = {
    { "CHAR_BIT", CHAR_BIT }, { "INT_MAX", INT_MAX }, { "LONG_BIT", 8 * (long)sizeof(long) }, { "LONG_MAX", LONG_MAX },
    { "NAME_MAX", 255 }, { "PATH_MAX", 4096 }, { "PIPE_BUF", 4096 }, { "WORD_BIT", 8 * (long)sizeof(int) },
};
#define N(a) (int)(sizeof(a) / sizeof((a)[0]))

int main(int argc, char** argv) {
    int all = argc == 2 && !strcmp(argv[1], "-a");
    if (argc < 2 || argc > 3) { fputs("usage: getconf NAME [PATH] | getconf -a\n", stderr); return 2; }
    for (int i = 0; i < N(SYS); i++)
        if (all || !strcmp(argv[1], SYS[i].name)) {
            long v = sysconf(SYS[i].id);
            if (all) printf("%-24s ", SYS[i].name);
            if (v < 0) puts("undefined");
            else printf("%ld\n", v);
            if (!all) return 0;
        }
    for (int i = 0; i < N(FIXED); i++)
        if (all || !strcmp(argv[1], FIXED[i].name)) {
            if (all) printf("%-24s ", FIXED[i].name);
            printf("%ld\n", FIXED[i].v);
            if (!all) return 0;
        }
    if (all || !strcmp(argv[1], "PATH")) { printf(all ? "%-24s %s\n" : "%.0s%s\n", "PATH", "/bin"); return 0; }
    fprintf(stderr, "getconf: %s: not a name it knows\n", argv[1]);
    return 2;
}
